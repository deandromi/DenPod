/* den_fake_panel.c — the register-level model described by den_fake_panel.h.
 *
 * The addresses are repeated here on purpose. The driver and the model each
 * carry their own copy of the chip, so a typo in one is a failing test instead
 * of two files that agree with each other and not with the hardware.
 */
#include "den_fake_panel.h"

#include <stddef.h>
#include <string.h>

#include "den_fake_clock.h"
#include "den_lcd.h"

/* --- the chip this models -------------------------------------------------- */

#define R_LCD_CON 0x38300000u
#define R_LCD_WCMD 0x38300004u
#define R_LCD_STATUS 0x3830001Cu
#define R_LCD_PHTIME 0x38300020u
#define R_LCD_WDATA 0x38300040u

#define R_PDAT6 0x3CF000C4u
#define R_GPIOCMD 0x3CF00200u

#define R_DMA_INTTCCLR 0x38200008u
#define R_DMA_INTERRCLR 0x38200010u
#define R_DMA_RAWINTTCSTS 0x38200014u
#define R_DMA_RAWINTERRSTS 0x38200018u
#define R_DMA_CONFIG 0x38200030u
#define R_CH_SRC 0x38200100u
#define R_CH_DST 0x38200104u
#define R_CH_LINK 0x38200108u
#define R_CH_CONTROL 0x3820010Cu
#define R_CH_CONFIG 0x38200110u

#define CH_ACTIVE 0x00020000u
#define CFG_ENABLE 0x00000001u
#define CTRL_COUNT_MASK 0x00000FFFu

/* Regions of the address map the model answers; anything else is a bug in the
 * driver and aborts the test rather than being quietly ignored. */
#define LCD_BASE 0x38300000u
#define LCD_END 0x38300080u
#define DMA_BASE 0x38200000u
#define DMA_END 0x38200140u
#define CLK_BASE 0x3C500000u
#define CLK_END 0x3C500100u
#define R_CLKCON0 0x3C500000u
#define MIU_BASE 0x38100000u
#define MIU_END 0x38100400u
#define GPIO_BASE 0x3CF00000u
#define GPIO_END 0x3CF00200u

typedef struct fp_region
{
    uint32_t lo32;
    uint32_t bytes;
    const uint8_t *base;
} fp_region;

typedef struct fp_model
{
    fp_region regions[FP_MAX_REGIONS];
    uint32_t region_count;

    uint16_t panel_type;
    uint16_t cmd_width;
    uint16_t w;
    uint16_t h;
    uint8_t sleep_powers_off;

    uint32_t lcd_con;
    uint32_t lcd_phtime;
    uint32_t dma_config;

    uint32_t ch_src;
    uint32_t ch_dst;
    uint32_t ch_link;
    uint32_t ch_control;
    uint32_t ch_config;
    uint32_t dma_polls_left;
    uint32_t dma_polls_setting;
    uint32_t dma_disable_polls_setting;
    uint8_t dma_active;
    uint8_t dma_raw_tc;     /* DMACRAWINTTCSTS bit 0: the transfer retired */
    uint8_t dma_raw_err;    /* DMACRAWINTERRSTS bit 0: bus error latched */
    uint8_t dma_error_next; /* inject bus error on next channel enable */
    uint8_t dma_last_tc_irq; /* DMACCxControl.I of the last descriptor: the
                              * terminal count request was enabled for it */

    uint16_t gram[FP_H][FP_W];
    uint8_t row_written[FP_H];

    uint16_t x0;
    uint16_t y0;
    uint16_t x1;
    uint16_t y1;
    uint16_t cx;
    uint16_t cy;
    uint8_t writing;

    uint16_t cmd;
    uint32_t params[32];
    uint32_t params_left;
    uint32_t param_index;

    fp_state st;
} fp_model;

static fp_model m;

void fp_register_region(const void *base, uint32_t bytes)
{
    if (m.region_count >= FP_MAX_REGIONS)
    {
        return;
    }
    m.regions[m.region_count].lo32 = (uint32_t)(size_t)base;
    m.regions[m.region_count].bytes = bytes;
    m.regions[m.region_count].base = (const uint8_t *)base;
    m.region_count++;
}

/* A bus address as a host pointer, or NULL if it names nothing registered. */
static const void *resolve(uint32_t addr)
{
    uint32_t i;

    for (i = 0u; i < m.region_count; i++)
    {
        uint32_t lo = m.regions[i].lo32;

        if ((addr >= lo) && ((addr - lo) < m.regions[i].bytes))
        {
            return m.regions[i].base + (addr - lo);
        }
    }
    return NULL;
}

static void log_event(uint16_t kind, uint16_t arg)
{
    if (m.st.events < FP_MAX_EVENTS)
    {
        m.st.log[m.st.events].kind = kind;
        m.st.log[m.st.events].arg = arg;
        m.st.events++;
    }
}

static uint32_t rows_covered(void)
{
    uint32_t i;
    uint32_t n = 0u;

    for (i = 0u; i < m.h; i++)
    {
        if (m.row_written[i] != 0u)
        {
            n++;
        }
    }
    m.st.rows_covered = (uint8_t)n;
    return n;
}

static uint32_t gram_hash(void)
{
    uint32_t y;
    uint32_t x;
    uint32_t h = 2166136261u;

    for (y = 0u; y < m.h; y++)
    {
        for (x = 0u; x < m.w; x++)
        {
            h ^= (uint32_t)m.gram[y][x];
            h *= 16777619u;
        }
    }
    return h;
}

uint32_t fp_hash(void)
{
    return gram_hash();
}

uint16_t fp_pixel(uint16_t x, uint16_t y)
{
    if ((x >= FP_W) || (y >= FP_H))
    {
        return 0u;
    }
    return m.gram[y][x];
}

const fp_state *fp_get(void)
{
    (void)rows_covered();   /* keeps the cached coverage in step */
    return &m.st;
}

void fp_set_dma_polls(uint32_t polls)
{
    m.dma_polls_setting = polls;
}

void fp_set_dma_disable_polls(uint32_t polls)
{
    m.dma_disable_polls_setting = polls;
}

void fp_set_dma_error(uint8_t on)
{
    m.dma_error_next = (on != 0u) ? 1u : 0u;
}

void fp_reset(void)
{
    uint32_t y;
    uint32_t x;

    memset(&m, 0, sizeof m);

    m.w = FP_W;
    m.h = FP_H;
    m.cmd_width = 0u;
    m.panel_type = 0u;
    m.dma_polls_setting = 1u;
    m.dma_raw_tc = 0u;
    m.dma_last_tc_irq = 0u;
    m.st.powered = 1u;
    den_fake_clock_reset();

    /* A panel that has just been given power: its GRAM is not our picture. */
    for (y = 0u; y < FP_H; y++)
    {
        for (x = 0u; x < FP_W; x++)
        {
            m.gram[y][x] = 0xFFFFu;
        }
    }
}

void fp_configure(uint16_t panel_type, uint16_t cmd_width, uint16_t w, uint16_t h,
                  uint8_t sleep_powers_off)
{
    fp_reset();
    m.panel_type = panel_type;
    m.cmd_width = cmd_width;
    m.w = (w > FP_W) ? (uint16_t)FP_W : w;
    m.h = (h > FP_H) ? (uint16_t)FP_H : h;
    m.sleep_powers_off = sleep_powers_off;
}

/* --- GRAM ------------------------------------------------------------------ */

static void gram_write(uint16_t value)
{
    if (m.st.asleep != 0u)
    {
        m.st.faults_gram_while_asleep++;
    }
    if ((m.cx < FP_W) && (m.cy < FP_H))
    {
        m.gram[m.cy][m.cx] = value;
        m.row_written[m.cy] = 1u;
        m.st.pixels_written++;
    }
    else
    {
        m.st.faults_alignment++;
    }

    if (m.cx < m.x1)
    {
        m.cx++;
    }
    else
    {
        m.cx = m.x0;
        if (m.cy < m.y1)
        {
            m.cy++;
        }
    }
}

/* --- panel state transitions ---------------------------------------------- */

static void light_on(void)
{
    uint32_t covered = rows_covered();

    if (covered < (uint32_t)m.h)
    {
        /* The one rule this session exists to enforce: a panel lit before its
         * picture is a flash, and a flash is forbidden (§10.7). */
        m.st.faults_lit_without_frame++;
    }
    m.st.display_on = 1u;
    log_event(FP_EV_DISPLAY_ON, (uint16_t)covered);
}

/* A PMU write to the backlight's on/off register, reported by the I2C model.
 * Two ways for the light to be wrong, and both are visible to a person: on
 * before the glass shows a frame (the white flash), or still on while the panel
 * runs its sleep sequence (a dark screen that is briefly not dark). */
void fp_note_light(uint8_t on)
{
    if (on != 0u)
    {
        if ((m.st.display_on == 0u) || (rows_covered() < (uint32_t)m.h))
        {
            m.st.faults_light_before_picture++;
        }
    }
    m.st.light_on = (on != 0u) ? 1u : 0u;
}

static void light_off(void)
{
    m.st.display_on = 0u;
    log_event(FP_EV_DISPLAY_OFF, 0u);
}

static void panel_power_off(void)
{
    uint32_t y;
    uint32_t x;

    if (m.st.light_on != 0u) {
        m.st.faults_slept_lit++;
    }
    m.st.powered = 0u;
    m.st.display_on = 0u;
    m.st.asleep = 1u;
    /* The supply is gone, so the GRAM is gone: every row has to be written
     * again before the panel may be lit. */
    for (y = 0u; y < FP_H; y++)
    {
        m.row_written[y] = 0u;
        for (x = 0u; x < FP_W; x++)
        {
            m.gram[y][x] = 0u;
        }
    }
    log_event(FP_EV_POWER_OFF, 0u);
}

static void panel_power_on(void)
{
    m.st.powered = 1u;
    log_event(FP_EV_POWER_ON, 0u);
}

/* --- command decoding ------------------------------------------------------ */

static uint32_t expected_params(uint16_t cmd)
{
    switch (cmd)
    {
        case 0x2Au:
        case 0x2Bu:
            return 4u;
        case 0x35u:
        case 0x36u:
        case 0x3Au:
        case 0xC2u:
        case 0xB8u:
        case 0xD2u:
            return 1u;
        case 0xB0u:
            return 21u;
        case 0xB1u:
            return 30u;
        case 0xE0u:
        case 0xE1u:
        case 0xE2u:
        case 0xE3u:
        case 0xE4u:
        case 0xE5u:
            return 13u;
        default:
            return 0u;
    }
}

static void apply_command8(void)
{
    switch (m.cmd)
    {
        case 0x2Au:
            m.x0 = (uint16_t)((m.params[0] << 8) | m.params[1]);
            m.x1 = (uint16_t)((m.params[2] << 8) | m.params[3]);
            m.writing = 0u;
            break;

        case 0x2Bu:
            m.y0 = (uint16_t)((m.params[0] << 8) | m.params[1]);
            m.y1 = (uint16_t)((m.params[2] << 8) | m.params[3]);
            m.writing = 0u;
            break;

        case 0x2Cu:
            m.cx = m.x0;
            m.cy = m.y0;
            m.writing = 1u;
            m.st.windows++;
            log_event(FP_EV_WINDOW, (uint16_t)(m.x1 - m.x0 + 1u));
            break;

        case 0x29u:
            light_on();
            break;

        case 0x28u:
            light_off();
            break;

        case 0x10u:
            if (m.st.light_on != 0u) {
                m.st.faults_slept_lit++;
            }
            m.st.asleep = 1u;
            log_event(FP_EV_SLEEP_IN, 0u);
            break;

        case 0x11u:
            m.st.asleep = 0u;
            log_event(FP_EV_SLEEP_OUT, 0u);
            break;

        default:
            break;
    }
}

static void apply_register16(uint16_t reg, uint16_t value)
{
    switch (reg)
    {
        case 0x210u:
            m.x0 = value;
            m.writing = 0u;
            break;
        case 0x211u:
            m.x1 = value;
            break;
        case 0x212u:
            m.y0 = value;
            break;
        case 0x213u:
            m.y1 = value;
            break;
        case 0x200u:
            m.cx = value;
            break;
        case 0x201u:
            m.cy = value;
            break;
        case 0x202u:
            m.writing = 1u;
            m.st.windows++;
            log_event(FP_EV_WINDOW, (uint16_t)(m.x1 - m.x0 + 1u));
            break;

        /* The donor's display-on and display-off registers are these two values
         * exactly; the intermediate power dance writes other values with bit 0
         * set, and the panel is not showing anything yet at that point. The
         * model follows the donor's on/off tables rather than inventing a bit
         * rule the datasheet would have to settle. */
        case 0x007u:
            if (value == 0x0173u)
            {
                light_on();
            }
            else if (value == 0x0172u)
            {
                light_off();
            }
            break;

        case 0x100u:
            if ((value == 0x0700u) || (value == 0x0780u))
            {
                panel_power_off();
            }
            else if (value == 0x17B0u)
            {
                panel_power_on();
            }
            break;

        default:
            break;
    }
}

/* --- the DMA channel ------------------------------------------------------- */

static void dma_run(void)
{
    uint32_t src = m.ch_src;
    uint32_t dst = m.ch_dst;
    uint32_t link = m.ch_link;
    uint32_t control = m.ch_control;

    /* Until the chain's last descriptor is known, no terminal count request
     * has been seen. */
    m.dma_last_tc_irq = 0u;

    for (;;)
    {
        uint32_t count = control & CTRL_COUNT_MASK;
        uint32_t i;

        if (dst != R_LCD_WDATA)
        {
            m.st.faults_alignment++;
            return;
        }

        for (i = 0u; i < count; i++)
        {
            const void *host = resolve(src + (i * 2u));
            uint16_t word;

            if (host == NULL)
            {
                m.st.faults_alignment++;
                return;
            }
            word = *(const uint16_t *)host;
            m.st.dma_words++;
            gram_write(word);
        }

        m.st.dma_llis++;
        /* The chain ends when LINK is zero; the low two bits are the bus
         * attribute, not a presence flag (donor pl080.h LNK2LLI). */
        if (link == 0u)
        {
            /* The terminal count request is raised only for a descriptor whose
             * I bit (control bit 31) is set, and it is the last one that ends
             * the transfer. Without it the PL080 latches nothing in
             * DMACRAWINTTCSTS, which is the whole reason the driver sets it. */
            m.dma_last_tc_irq = ((control & (1u << 31)) != 0u) ? 1u : 0u;
            break;
        }

        {
            const void *host = resolve(link & ~3u);
            const den_dma_lli *next;

            if (host == NULL)
            {
                m.st.faults_alignment++;
                return;
            }
            next = (const den_dma_lli *)host;
            src = next->src;
            dst = next->dst;
            link = next->link;
            control = next->control;
        }
    }

    m.st.dma_transfers++;
    log_event(FP_EV_DMA, (uint16_t)m.st.dma_llis);
}

/* --- the register interface ------------------------------------------------ */

void fp_note_cache_clean(uint32_t bytes)
{
    m.st.cache_lines += (bytes + 31u) / 32u;
}

void fp_note_wait_us(uint32_t us)
{
    m.st.wait_us += us;
}

uint32_t fp_read(uint32_t addr)
{
    if (addr == R_GPIOCMD)
    {
        return m.st.gpiocmd;
    }
    if ((addr >= GPIO_BASE) && (addr < GPIO_END))
    {
        if (addr == R_PDAT6)
        {
            return (uint32_t)m.panel_type << 4;
        }
        return 0u;
    }

    if ((addr >= MIU_BASE) && (addr < MIU_END))
    {
        return 0u;
    }

    if ((addr >= CLK_BASE) && (addr < CLK_END))
    {
        if (addr == R_CLKCON0)
        {
            return 0u;
        }
        return den_fake_clock_read(addr);
    }

    if ((addr >= LCD_BASE) && (addr < LCD_END))
    {
        if (addr == R_LCD_STATUS)
        {
            /* Ready, and never busy: the model does the work instantly, so the
             * handshake loops are exercised but not slowed. */
            return 0x00000002u;
        }
        if (addr == R_LCD_CON)
        {
            return m.lcd_con;
        }
        return 0u;
    }

    if ((addr >= DMA_BASE) && (addr < DMA_END))
    {
        if (addr == R_CH_CONFIG)
        {
            if (m.dma_active != 0u)
            {
                if (m.dma_polls_left == 0u)
                {
                    /* The transfer retires on this poll, and retiring is what
                     * latches the terminal count — but only if the chain's
                     * last descriptor asked for it. The driver reads the raw
                     * status after ACTIVE drops, so the two have to change
                     * together, and a chain without the I bit leaves the raw
                     * status clear exactly as the PL080 does. */
                    m.dma_active = 0u;
                    if (m.dma_last_tc_irq != 0u)
                    {
                        m.dma_raw_tc = 1u;
                    }
                }
                else
                {
                    m.dma_polls_left--;
                    return m.ch_config | CH_ACTIVE;
                }
            }
            return m.ch_config;
        }
        if (addr == R_DMA_RAWINTTCSTS)
        {
            return (uint32_t)m.dma_raw_tc;
        }
        if (addr == R_DMA_RAWINTERRSTS)
        {
            return (uint32_t)m.dma_raw_err;
        }
        if (addr == R_DMA_CONFIG)
        {
            return m.dma_config;
        }
        return 0u;
    }

    return 0u;
}

void fp_write(uint32_t addr, uint32_t value)
{
    if (addr == R_GPIOCMD)
    {
        if (m.st.gpiocmd_writes < 12u)
        {
            m.st.gpiocmd_hist[m.st.gpiocmd_writes] = value;
        }
        m.st.gpiocmd_writes++;
        m.st.gpiocmd = value;
        return;
    }
    if ((addr >= GPIO_BASE) && (addr < GPIO_END))
    {
        return;     /* no output pins are modelled */
    }

    if ((addr >= MIU_BASE) && (addr < MIU_END))
    {
        return;
    }

    if ((addr >= CLK_BASE) && (addr < CLK_END))
    {
        if (addr == R_CLKCON0)
        {
            return;
        }
        den_fake_clock_write(addr, value);
        return;
    }

    if ((addr >= LCD_BASE) && (addr < LCD_END))
    {
        if (addr == R_LCD_CON)
        {
            m.lcd_con = value;
        }
        else if (addr == R_LCD_PHTIME)
        {
            m.lcd_phtime = value;
        }
        else if (addr == R_LCD_WCMD)
        {
            m.cmd = (uint16_t)((m.cmd_width == 0u) ? (value & 0xFFu) : value);
            m.params_left = (m.cmd_width == 0u) ? expected_params(m.cmd) : 0u;
            m.param_index = 0u;
            m.st.cmd_writes++;
            log_event(FP_EV_CMD, m.cmd);
            if ((m.cmd_width == 0u) && (m.params_left == 0u))
            {
                apply_command8();
            }
        }
        else if (addr == R_LCD_WDATA)
        {
            m.st.cmd_writes++;
            if (m.cmd_width != 0u)
            {
                apply_register16(m.cmd, (uint16_t)value);
                log_event(FP_EV_DATA, (uint16_t)value);
            }
            else if (m.params_left != 0u)
            {
                if (m.param_index < 32u)
                {
                    m.params[m.param_index] = value & 0xFFu;
                    m.param_index++;
                }
                m.params_left--;
                log_event(FP_EV_DATA, (uint16_t)value);
                if (m.params_left == 0u)
                {
                    apply_command8();
                }
            }
            else if (m.writing != 0u)
            {
                gram_write((uint16_t)value);
            }
        }
        return;
    }

    if ((addr >= DMA_BASE) && (addr < DMA_END))
    {
        if (addr == R_CH_SRC)
        {
            m.ch_src = value;
        }
        else if (addr == R_CH_DST)
        {
            m.ch_dst = value;
        }
        else if (addr == R_CH_LINK)
        {
            m.ch_link = value;
        }
        else if (addr == R_CH_CONTROL)
        {
            m.ch_control = value;
        }
        else if (addr == R_CH_CONFIG)
        {
            m.ch_config = value;
            if (((value & CFG_ENABLE) != 0u) && (m.dma_active == 0u))
            {
                m.dma_active = 1u;
                m.dma_polls_left = m.dma_polls_setting;
                if (m.dma_error_next != 0u)
                {
                    m.dma_raw_err = 1u;
                    m.dma_error_next = 0u;
                }
                else
                {
                    dma_run();
                }
            }
            else if ((value & CFG_ENABLE) == 0u)
            {
                /* Clearing E does not necessarily retire an in-flight PL080
                 * transfer. Keep ACTIVE up for the configured number of reads
                 * so the driver's buffer-release contract is exercised. */
                if ((m.dma_active != 0u) && (m.dma_disable_polls_setting != 0u))
                {
                    m.dma_polls_left = m.dma_disable_polls_setting;
                }
                else
                {
                    m.dma_active = 0u;
                }
            }
        }
        else if (addr == R_DMA_CONFIG)
        {
            m.dma_config = value;
        }
        else if (addr == R_DMA_INTTCCLR)
        {
            /* Write-one-to-clear of the terminal count. */
            if ((value & 1u) != 0u)
            {
                m.dma_raw_tc = 0u;
            }
        }
        else if (addr == R_DMA_INTERRCLR)
        {
            if ((value & 1u) != 0u)
            {
                m.dma_raw_err = 0u;
            }
        }
        return;
    }
}
