/* den_lcd.c — the LCD interface controller and the PL080 channel that feeds it.
 *
 * Register addresses and command values are the donor's knowledge (§16.6),
 * carried as knowledge and re-expressed as den_ functions (§15.4). The donor
 * paths are named at each block so a later reader can check a value instead of
 * trusting it.
 *
 * One deliberate departure from the donor, and it is the point of the file:
 * the display-on command is not inside the init sequence. On this design the
 * light comes after the picture, always, and a sequence cannot be reordered by
 * accident if "on" is its own function (§10.7).
 */
#include "den_lcd.h"
#include "den_clock.h"
#include "den_hw.h"
#include "den_time.h"

/* --- the chip, as addresses (§12.3: nowhere above this file) --------------- */

/* S5L8702 LCD interface controller. Donor firmware/export/s5l87xx.h, LCD_BASE
 * for CONFIG_CPU == S5L8702. */
#define DEN_LCD_BASE 0x38300000u
#define DEN_LCD_CON (DEN_LCD_BASE + 0x00u)      /* control: bus and pixel mode */
#define DEN_LCD_WCMD (DEN_LCD_BASE + 0x04u)     /* write command */
#define DEN_LCD_STATUS (DEN_LCD_BASE + 0x1Cu)   /* bit 1 ready, bit 4 busy */
#define DEN_LCD_PHTIME (DEN_LCD_BASE + 0x20u)   /* phase timing */
#define DEN_LCD_WDATA (DEN_LCD_BASE + 0x40u)    /* write data, and the DMA's
                                                 * destination (§ DMA) */

#define DEN_LCD_STATUS_CONFIG_READY 0x00000002u
#define DEN_LCD_STATUS_BUSY 0x00000010u

/* Bus and pixel modes. Donor lcd-s5l8702.c: LCD_MODE_P8 for the 8-bit command
 * set, LCD_MODE_P18 for the 16-bit register set, LCD_MODE_P16 for RGB565
 * pixel data on an 18-bit parallel panel. */
#define DEN_LCD_MODE_CMD_8 0x80000c20u
#define DEN_LCD_MODE_CMD_16 0x80000da8u
#define DEN_LCD_MODE_PIXELS 0x80100db0u

/* PL080 controller, channel 0. Donor firmware/export/pl080.h and
 * firmware/target/arm/s5l8702/pl080.c: channel registers at base + 0x100. */
#define DEN_DMA0_BASE 0x38200000u
#define DEN_DMA_CH_BASE (DEN_DMA0_BASE + 0x100u)
#define DEN_DMA_CH_SRC (DEN_DMA_CH_BASE + 0x00u)
#define DEN_DMA_CH_DST (DEN_DMA_CH_BASE + 0x04u)
#define DEN_DMA_CH_LINK (DEN_DMA_CH_BASE + 0x08u)
#define DEN_DMA_CH_CONTROL (DEN_DMA_CH_BASE + 0x0Cu)
#define DEN_DMA_CH_CONFIG (DEN_DMA_CH_BASE + 0x10u)

#define DEN_DMA_INTTCCLR (DEN_DMA0_BASE + 0x08u)
#define DEN_DMA_INTERRCLR (DEN_DMA0_BASE + 0x10u)
#define DEN_DMA_RAWINTTCSTS (DEN_DMA0_BASE + 0x14u)
#define DEN_DMA_RAWINTERRSTS (DEN_DMA0_BASE + 0x18u)
#define DEN_DMA_CONFIG (DEN_DMA0_BASE + 0x30u)
#define DEN_DMA_CONFIG_E 0x00000001u

#define DEN_DMA_CFG_DESTPERI_LCD_WR (3u << 6)   /* DMAC0 peripheral 3 */
#define DEN_DMA_CFG_FLOW_MEM_TO_PERI (1u << 11)
/* DMACCxCONFIG IE (bit 14) and ITC (bit 15): a terminal count is signalled as
 * an interrupt request. Donor pl080.c:264 spells the pair `(3u << 14)`. The
 * driver polls rather than takes the interrupt, but the request has to be
 * enabled for the controller to raise it at all. */
#define DEN_DMA_CFG_IE_ITC (3u << 14)
#define DEN_DMA_CFG_ENABLE (DEN_DMA_CFG_DESTPERI_LCD_WR \
                            | DEN_DMA_CFG_FLOW_MEM_TO_PERI | DEN_DMA_CFG_IE_ITC \
                            | DEN_DMA_CONFIG_E)
#define DEN_DMA_CH_ACTIVE 0x00020000u           /* DMACCxCONFIG.A */

/* Control word: 16-bit transfers both ways, source increments, destination
 * fixed. Bit 31 is DMACCxControl.I, the terminal-count interrupt enable, and
 * the PL080 raises no terminal-count request for a descriptor that clears it
 * — DMACRawIntTCSTS then never latches and the poll below waits for ever
 * (PL080 TRM; donor pl080.c:404). It is set on the last descriptor of the
 * chain and nowhere else; completion is still polled from the yield loop
 * (§12.12). */
#define DEN_DMA_CTRL_TC_ENABLE (1u << 31)
#define DEN_DMA_CTRL_WIDTH_16 (1u << 21) | (1u << 18)
#define DEN_DMA_CTRL_SRC_INC (1u << 26)
#define DEN_DMA_CTRL_PROT (7u << 28)
#define DEN_DMA_CTRL_BASE (DEN_DMA_CTRL_PROT | DEN_DMA_CTRL_SRC_INC \
                           | DEN_DMA_CTRL_WIDTH_16)

/* Panel registers, per command set (§16.6: donor lcd-s5l8702.c). */
#define DEN_PANEL_COL_ADDR_8 0x2Au
#define DEN_PANEL_ROW_ADDR_8 0x2Bu
#define DEN_PANEL_WRITE_GRAM_8 0x2Cu
#define DEN_PANEL_H_START_16 0x210u
#define DEN_PANEL_H_END_16 0x211u
#define DEN_PANEL_V_START_16 0x212u
#define DEN_PANEL_V_END_16 0x213u
#define DEN_PANEL_H_GRAM_16 0x200u
#define DEN_PANEL_V_GRAM_16 0x201u
#define DEN_PANEL_WRITE_GRAM_16 0x202u

/* A register handshake that has not finished inside this many reads is a
 * refusal, not a longer wait (§10.9). At the speeds in question this is a
 * generous bound; the point is that it is finite and counted. */
#define DEN_LCD_POLL_LIMIT 100000u

/* A DRAM address as the DMA controller sees it. Through size_t so the host
 * build's 64-bit pointers do not turn every descriptor into a warning: the
 * narrowing is the device's, and it is intentional and single. */
static uint32_t bus_address(const void *p)
{
    return (uint32_t)(size_t)p;
}

/* --- register-level helpers ------------------------------------------------ */

static den_err lcd_wait(den_lcd *lcd, uint32_t mask, uint32_t want_set)
{
    uint32_t i;

    for (i = 0u; i < DEN_LCD_POLL_LIMIT; i++)
    {
        uint32_t hit = den_hw_read32(DEN_LCD_STATUS) & mask;

        lcd->stat.busy_polls++;
        if ((want_set != 0u) ? (hit != 0u) : (hit == 0u))
        {
            return DEN_OK;
        }
    }
    return DEN_ERR_TIMEOUT;
}

static den_err lcd_set_mode(den_lcd *lcd, uint32_t mode)
{
    den_err err = lcd_wait(lcd, DEN_LCD_STATUS_CONFIG_READY, 1u);

    if (err != DEN_OK)
    {
        return err;
    }
    /* Donor s5l_lcd_write_config(): one microsecond between the ready bit and
     * the control write. It is not a settle for the bus mode — it is the gap
     * the panel's controller needs before it samples the new mode. */
    den_hw_wait_us(1u);
    den_hw_write32(DEN_LCD_CON, mode);
    return DEN_OK;
}

static den_err lcd_write_reg(den_lcd *lcd, uint32_t reg_addr, uint16_t value)
{
    den_err err = lcd_wait(lcd, DEN_LCD_STATUS_BUSY, 0u);

    if (err != DEN_OK)
    {
        return err;
    }
    den_hw_write32(reg_addr, (uint32_t)value);
    lcd->stat.cmd_writes++;
    return DEN_OK;
}

static den_err lcd_write_command(den_lcd *lcd, uint16_t value)
{
    return lcd_write_reg(lcd, DEN_LCD_WCMD, value);
}

static den_err lcd_write_data(den_lcd *lcd, uint16_t value)
{
    return lcd_write_reg(lcd, DEN_LCD_WDATA, value);
}

static uint32_t lcd_command_mode(const den_lcd *lcd)
{
    return (lcd->panel->cmd_width == (uint8_t)DEN_LCD_CMD_16)
               ? DEN_LCD_MODE_CMD_16
               : DEN_LCD_MODE_CMD_8;
}

/* Run one of the panel's sequences. Data, not code: the same runner walks the
 * init, the sleep, the awake and the display-on tables. */
static den_err lcd_run_sequence(den_lcd *lcd, const uint16_t *seq)
{
    uint32_t n;
    uint16_t insn;

    if (seq == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }

    for (;;)
    {
        den_err err = DEN_OK;

        insn = *seq++;
        n = (uint32_t)(insn >> 8);

        switch ((uint32_t)(insn & 0xFFu))
        {
            case DEN_LCD_OP_END:
                return DEN_OK;

            case DEN_LCD_OP_CMD:
            {
                uint32_t i;
                uint16_t command = *seq++;

                err = lcd_write_command(lcd, command);
                for (i = 0u; (i < n) && (err == DEN_OK); i++)
                {
                    err = lcd_write_data(lcd, *seq++);
                }
                if (err != DEN_OK)
                {
                    return err;
                }
                break;
            }

            case DEN_LCD_OP_US:
                den_hw_wait_us(n);
                break;

            case DEN_LCD_OP_MS:
                den_hw_wait_us(n * 1000u);
                break;

            default:
                /* A table this file does not understand is a wrong table, not
                 * a slow panel. */
                return DEN_ERR_ARGUMENT;
        }
    }
}

static den_err lcd_write_register(den_lcd *lcd, uint16_t reg, uint16_t value)
{
    den_err err = lcd_write_command(lcd, reg);

    if (err != DEN_OK)
    {
        return err;
    }
    return lcd_write_data(lcd, value);
}

/* --- the public half ------------------------------------------------------- */

den_err den_lcd_probe(den_lcd *lcd, const den_lcd_panel *panel,
                      den_dma_lli *lli_arena, uint32_t lli_count)
{
    if ((lcd == NULL) || (panel == NULL) || (lli_arena == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    /* A full frame must never be the call that runs out of descriptors. */
    if (lli_count < DEN_LCD_MAX_LLI)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((panel->cmd_width != (uint8_t)DEN_LCD_CMD_8)
        && (panel->cmd_width != (uint8_t)DEN_LCD_CMD_16))
    {
        return DEN_ERR_ARGUMENT;
    }

    lcd->panel = panel;
    lcd->t_start = 0u;
    lcd->push_polls = 0u;
    lcd->push_error = DEN_OK;
    lcd->lli = lli_arena;
    lcd->lli_count = lli_count;
    lcd->chunk = 0u;
    lcd->initialised = 0u;
    lcd->display_on = 0u;
    lcd->powered = 0u;
    lcd->push_pending = 0u;
    lcd->has_frame = 0u;

    /* Named counters, zeroed in one place (§14.10). */
    lcd->stat.pushes = 0u;
    lcd->stat.frames = 0u;
    lcd->stat.rows = 0u;
    lcd->stat.pixels = 0u;
    lcd->stat.bytes = 0u;
    lcd->stat.llis = 0u;
    lcd->stat.cache_lines = 0u;
    lcd->stat.cmd_writes = 0u;
    lcd->stat.busy_polls = 0u;
    lcd->stat.window_setups = 0u;
    lcd->stat.us_last = 0u;
    lcd->stat.us_max = 0u;

    return DEN_OK;
}

den_err den_lcd_power_on(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (lcd->panel == NULL)
    {
        return DEN_ERR_STATE;
    }

    /* Ungate the LCD and DMAC0 controller clocks: bits are active low (§16.6).
     * GPIO is also ungated so PDAT6 strap reads remain valid. */
    err = den_clock_enable(DEN_CLOCK_GATE_LCD);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_DMAC0);
    if (err != DEN_OK)
    {
        return err;
    }
    err = den_clock_enable(DEN_CLOCK_GATE_GPIO);
    if (err != DEN_OK)
    {
        return err;
    }

    /* Put DMAC0 in little-endian enabled state with channel 0 idle. */
    den_hw_write32(DEN_DMA_CH_CONFIG, 0u);
    den_hw_write32(DEN_DMA_INTTCCLR, 0xFFu);
    den_hw_write32(DEN_DMA_INTERRCLR, 0xFFu);
    den_hw_write32(DEN_DMA_CONFIG, DEN_DMA_CONFIG_E);

    /* Phase timing, as the donor sets it for this board. */
    den_hw_write32(DEN_LCD_PHTIME, 0x33u);

    /* The controller has to be in command mode before a panel hears anything. */
    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err == DEN_OK)
    {
        lcd->powered = 1u;
    }
    return err;
}

den_err den_lcd_attach(den_lcd *lcd, const den_lcd_panel *panel,
                       den_dma_lli *lli_arena, uint32_t lli_count)
{
    den_err err;

    /* The same validation probe does, in the same order, so a warm handoff
     * cannot accept arguments a cold boot refuses. */
    err = den_lcd_probe(lcd, panel, lli_arena, lli_count);
    if (err != DEN_OK)
    {
        return err;
    }

    /* Clock gates and bus mode only. Everything the panel needs to keep its
     * picture — init sequence, GRAM, display on — already happened before the
     * handoff, and this function must not repeat any of it (§10.7). */
    err = den_lcd_power_on(lcd);
    if (err != DEN_OK)
    {
        return err;
    }

    lcd->initialised = 1u;
    lcd->display_on = 1u;
    lcd->has_frame = 1u;
    return DEN_OK;
}

den_err den_lcd_init_panel(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (lcd->panel == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (lcd->initialised != 0u)
    {
        /* A second init is how a wake turns into a flash (§10.7). */
        return DEN_ERR_STATE;
    }

    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err != DEN_OK)
    {
        return err;
    }
    err = lcd_run_sequence(lcd, lcd->panel->seq_init);
    if (err != DEN_OK)
    {
        return err;
    }

    lcd->initialised = 1u;
    return DEN_OK;
}

den_err den_lcd_display_on(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->initialised == 0u))
    {
        return DEN_ERR_STATE;
    }
    if (lcd->has_frame == 0u)
    {
        /* The light goes on after the picture, never before it (§10.7). */
        return DEN_ERR_STATE;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }

    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err != DEN_OK)
    {
        return err;
    }
    err = lcd_run_sequence(lcd, lcd->panel->seq_on);
    if (err != DEN_OK)
    {
        return err;
    }
    lcd->display_on = 1u;
    return DEN_OK;
}

den_err den_lcd_display_off(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->powered == 0u) || (lcd->display_on == 0u))
    {
        return DEN_ERR_STATE;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }

    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err != DEN_OK)
    {
        return err;
    }
    err = lcd_run_sequence(lcd, lcd->panel->seq_off);
    if (err != DEN_OK)
    {
        return err;
    }
    lcd->display_on = 0u;
    return DEN_OK;
}

den_err den_lcd_window(den_lcd *lcd, uint16_t x, uint16_t y,
                       uint16_t w, uint16_t h)
{
    den_err err;
    uint16_t xe;
    uint16_t ye;
    uint32_t i;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->powered == 0u))
    {
        return DEN_ERR_STATE;
    }
    if ((w == 0u) || (h == 0u) || (x >= lcd->panel->width)
        || (y >= lcd->panel->height)
        || ((uint32_t)x + (uint32_t)w > (uint32_t)lcd->panel->width)
        || ((uint32_t)y + (uint32_t)h > (uint32_t)lcd->panel->height))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }

    xe = (uint16_t)((uint32_t)x + (uint32_t)w - 1u);
    ye = (uint16_t)((uint32_t)y + (uint32_t)h - 1u);

    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err != DEN_OK)
    {
        return err;
    }

    if (lcd->panel->cmd_width == (uint8_t)DEN_LCD_CMD_16)
    {
        static const uint16_t regs[4] = {
            DEN_PANEL_H_START_16, DEN_PANEL_H_END_16,
            DEN_PANEL_V_START_16, DEN_PANEL_V_END_16
        };
        const uint16_t values[4] = { x, xe, y, ye };

        for (i = 0u; (i < 4u) && (err == DEN_OK); i++)
        {
            err = lcd_write_register(lcd, regs[i], values[i]);
        }
        if (err == DEN_OK)
        {
            err = lcd_write_register(lcd, DEN_PANEL_H_GRAM_16, x);
        }
        if (err == DEN_OK)
        {
            err = lcd_write_register(lcd, DEN_PANEL_V_GRAM_16, y);
        }
        if (err == DEN_OK)
        {
            err = lcd_write_command(lcd, DEN_PANEL_WRITE_GRAM_16);
        }
    }
    else
    {
        /* 8-bit command set: four bytes per address, high byte first. */
        err = lcd_write_command(lcd, DEN_PANEL_COL_ADDR_8);
        for (i = 0u; (i < 4u) && (err == DEN_OK); i++)
        {
            uint16_t v = (i == 0u) ? (uint16_t)(x >> 8)
                       : (i == 1u) ? (uint16_t)(x & 0xFFu)
                       : (i == 2u) ? (uint16_t)(xe >> 8)
                                   : (uint16_t)(xe & 0xFFu);
            err = lcd_write_data(lcd, v);
        }
        if (err == DEN_OK)
        {
            err = lcd_write_command(lcd, DEN_PANEL_ROW_ADDR_8);
        }
        for (i = 0u; (i < 4u) && (err == DEN_OK); i++)
        {
            uint16_t v = (i == 0u) ? (uint16_t)(y >> 8)
                       : (i == 1u) ? (uint16_t)(y & 0xFFu)
                       : (i == 2u) ? (uint16_t)(ye >> 8)
                                   : (uint16_t)(ye & 0xFFu);
            err = lcd_write_data(lcd, v);
        }
        if (err == DEN_OK)
        {
            err = lcd_write_command(lcd, DEN_PANEL_WRITE_GRAM_8);
        }
    }

    if (err == DEN_OK)
    {
        lcd->stat.window_setups++;
    }
    return err;
}

den_err den_lcd_push_start(den_lcd *lcd, const void *pixels, uint32_t n_pixels)
{
    uint32_t left;
    uint32_t src;
    uint32_t used;
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->powered == 0u) || (lcd->initialised == 0u))
    {
        return DEN_ERR_STATE;
    }
    if ((pixels == NULL) || (n_pixels == 0u))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }
    if (n_pixels > (DEN_LCD_MAX_LLI * DEN_LCD_DMA_MAX_COUNT))
    {
        return DEN_ERR_ARGUMENT;
    }

    /* Frame mode: the controller has to be told these are pixels, not commands. */
    err = lcd_set_mode(lcd, DEN_LCD_MODE_PIXELS);
    if (err != DEN_OK)
    {
        return err;
    }

    /* The DMA reads DRAM, not the cache (§12.4): clean exactly the range that
     * changed, which is the whole cost advantage of a dirty row. */
    den_hw_clean_dcache(pixels, n_pixels * 2u);
    lcd->stat.cache_lines += ((n_pixels * 2u) + 31u) / 32u;

    /* Build the chain. The first descriptor goes into the channel registers —
     * the controller copies it there itself (§16.6: donor pl080.c
     * dmac_ch_run) — and the rest are gathered by `link`. */
    src = bus_address(pixels);
    left = n_pixels;
    used = 0u;
    while ((left != 0u) && (used < lcd->lli_count))
    {
        uint32_t count = (left > DEN_LCD_DMA_MAX_COUNT)
                             ? DEN_LCD_DMA_MAX_COUNT
                             : left;

        lcd->lli[used].src = src;
        lcd->lli[used].dst = DEN_LCD_WDATA;
        lcd->lli[used].control = DEN_DMA_CTRL_BASE | count;
        lcd->lli[used].link = 0u;
        if (used != 0u)
        {
            lcd->lli[used - 1u].link = bus_address(&lcd->lli[used]);
        }

        src += count * 2u;
        left -= count;
        used++;
    }
    if (left != 0u)
    {
        return DEN_ERR_ARGUMENT;    /* provably unreachable: probe refuses a
                                     * smaller arena than a full frame needs */
    }

    /* The chain's last descriptor is the one that asks for a terminal count.
     * Setting it on an intermediate descriptor would ask once per chunk for a
     * transfer that is not finished, which is noise the poll would have to
     * ignore; setting it nowhere is a frame that never completes. */
    lcd->lli[used - 1u].control |= DEN_DMA_CTRL_TC_ENABLE;

    /* The controller reads the descriptors from DRAM too. */
    den_hw_clean_dcache(lcd->lli, used * (uint32_t)sizeof(den_dma_lli));
    lcd->stat.cache_lines += ((used * (uint32_t)sizeof(den_dma_lli)) + 31u) / 32u;

    /* Both status words are write-one-to-clear and neither is cleared by a
     * channel disable, so whatever the previous push left latched is still
     * there. A stale terminal count would let the first poll of this push see
     * the last push's completion and hand the source buffer back while the
     * DMA is reading it. */
    den_hw_write32(DEN_DMA_INTTCCLR, 1u);
    den_hw_write32(DEN_DMA_INTERRCLR, 1u);

    /* Program the channel from descriptor 0 and enable it. */
    den_hw_write32(DEN_DMA_CONFIG, DEN_DMA_CONFIG_E);
    den_hw_write32(DEN_DMA_CH_SRC, lcd->lli[0].src);
    den_hw_write32(DEN_DMA_CH_DST, lcd->lli[0].dst);
    den_hw_write32(DEN_DMA_CH_LINK, lcd->lli[0].link);
    den_hw_write32(DEN_DMA_CH_CONTROL, lcd->lli[0].control);
    den_hw_write32(DEN_DMA_CH_CONFIG, DEN_DMA_CFG_ENABLE);

    lcd->chunk = used;
    lcd->push_polls = 0u;
    lcd->push_error = DEN_OK;
    lcd->push_pending = 1u;
    lcd->t_start = den_time_now();

    lcd->stat.pushes++;
    lcd->stat.pixels += n_pixels;
    lcd->stat.bytes += n_pixels * 2u;
    lcd->stat.llis += used;
    return DEN_OK;
}

/* Disable a failed push and retain its source until ACTIVE falls. Clearing the
 * channel enable does not necessarily retire the in-flight PL080 transfer, so
 * returning the error immediately could let the caller overwrite live DMA
 * memory. The error is sticky while the stop drains; done is the release.
 *
 * The drain is bounded (§10.9): push_polls is reset here and counted again in
 * den_lcd_push_poll's sticky-error path. A controller that never drops ACTIVE
 * force-retires at DEN_LCD_POLL_LIMIT rather than holding the source buffer
 * hostage forever — a wedged DMA must not become an infinite DEN_OK. */
static den_err lcd_stop_push(den_lcd *lcd, uint32_t cfg, den_err error,
                             uint8_t *done)
{
    lcd->push_error = error;
    lcd->push_polls = 0u;
    den_hw_write32(DEN_DMA_CH_CONFIG, cfg & ~(DEN_DMA_CONFIG_E | DEN_DMA_CH_ACTIVE));
    den_hw_write32(DEN_DMA_INTTCCLR, 1u);
    den_hw_write32(DEN_DMA_INTERRCLR, 1u);

    cfg = den_hw_read32(DEN_DMA_CH_CONFIG);
    if ((cfg & DEN_DMA_CH_ACTIVE) != 0u)
    {
        *done = 0u;
        return DEN_OK;
    }

    lcd->push_pending = 0u;
    lcd->push_error = DEN_OK;
    *done = 1u;
    return error;
}

den_err den_lcd_push_poll(den_lcd *lcd, uint8_t *done)
{
    uint32_t cfg;

    if ((lcd == NULL) || (done == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    if (lcd->push_pending == 0u)
    {
        *done = 1u;
        return DEN_OK;
    }

    lcd->stat.busy_polls++;
    cfg = den_hw_read32(DEN_DMA_CH_CONFIG);
    if (lcd->push_error != DEN_OK)
    {
        den_err error = lcd->push_error;

        /* The disable was already written when the error was latched. Only
         * retire the source here; writing disable again must not restart or
         * prolong the controller's stop. The drain is bounded: a controller
         * that never drops ACTIVE force-retires at the poll limit rather than
         * returning DEN_OK forever with the source still DMA-owned (§10.9). */
        if ((cfg & DEN_DMA_CH_ACTIVE) != 0u)
        {
            lcd->push_polls++;
            if (lcd->push_polls >= DEN_LCD_POLL_LIMIT)
            {
                den_hw_write32(DEN_DMA_INTTCCLR, 1u);
                den_hw_write32(DEN_DMA_INTERRCLR, 1u);
                lcd->push_pending = 0u;
                lcd->push_error = DEN_OK;
                *done = 1u;
                return error;
            }
            *done = 0u;
            return DEN_OK;
        }
        den_hw_write32(DEN_DMA_INTTCCLR, 1u);
        den_hw_write32(DEN_DMA_INTERRCLR, 1u);
        lcd->push_pending = 0u;
        lcd->push_error = DEN_OK;
        *done = 1u;
        return error;
    }

    /* A bus error outranks the active bit: the frame in GRAM is then not the
     * frame that was asked for. Stop and drain it like a timeout. */
    if ((den_hw_read32(DEN_DMA_RAWINTERRSTS) & 1u) != 0u)
    {
        return lcd_stop_push(lcd, cfg, DEN_ERR_STATE, done);
    }

    /* Two facts, not one: the channel is no longer active *and* the terminal
     * count is latched. The ACTIVE bit alone drops a cycle before the
     * controller has finished with the last word (donor pl080.h: separate
     * DMACINTTCSTS and DMACRAWINTTCSTS), so a push that stopped at ACTIVE
     * would clear the source range under a transfer that is still reading.
     * The raw bit is only ever set because push_start put the I bit on the
     * last descriptor; on hardware without it this read is zero for ever. */
    if (((cfg & DEN_DMA_CH_ACTIVE) != 0u)
        || ((den_hw_read32(DEN_DMA_RAWINTTCSTS) & 1u) == 0u))
    {
        lcd->push_polls++;
        if (lcd->push_polls >= DEN_LCD_POLL_LIMIT)
        {
            return lcd_stop_push(lcd, cfg, DEN_ERR_TIMEOUT, done);
        }
        *done = 0u;
        return DEN_OK;
    }

    /* Idle with the terminal count latched: disable the channel, acknowledge
     * the count, and only then is the source range free to change. */
    den_hw_write32(DEN_DMA_CH_CONFIG, cfg & ~(DEN_DMA_CONFIG_E | DEN_DMA_CH_ACTIVE));
    den_hw_write32(DEN_DMA_INTTCCLR, 1u);

    {
        uint32_t elapsed = den_time_since(lcd->t_start);

        lcd->stat.us_last = elapsed;
        if (elapsed > lcd->stat.us_max)
        {
            lcd->stat.us_max = elapsed;
        }
    }

    lcd->push_pending = 0u;
    lcd->has_frame = 1u;
    *done = 1u;
    return DEN_OK;
}

den_err den_lcd_sleep(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->initialised == 0u))
    {
        return DEN_ERR_STATE;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }

    err = lcd_set_mode(lcd, lcd_command_mode(lcd));
    if (err != DEN_OK)
    {
        return err;
    }
    err = lcd_run_sequence(lcd, lcd->panel->seq_sleep);
    if (err != DEN_OK)
    {
        return err;
    }
    lcd->display_on = 0u;

    /* A sleep sequence that cuts the panel's supply takes its GRAM with it.
     * That is the one fact a wake needs, so it is recorded here, where the
     * sequence and the panel table meet, rather than inferred again by the
     * caller. */
    if (lcd->panel->sleep_powers_off != 0u)
    {
        lcd->has_frame = 0u;
    }

    /* The controller's clock is the last thing to go, so nothing can be written
     * into a gated peripheral. */
    err = den_clock_disable(DEN_CLOCK_GATE_LCD);
    if (err == DEN_OK)
    {
        lcd->powered = 0u;
    }
    return err;
}

den_err den_lcd_wake_prepare(den_lcd *lcd)
{
    den_err err;

    if (lcd == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((lcd->panel == NULL) || (lcd->initialised == 0u))
    {
        return DEN_ERR_STATE;
    }
    if (lcd->push_pending != 0u)
    {
        return DEN_ERR_BUSY;
    }

    err = den_lcd_power_on(lcd);
    if (err != DEN_OK)
    {
        return err;
    }
    err = lcd_run_sequence(lcd, lcd->panel->seq_awake);
    if (err != DEN_OK)
    {
        return err;
    }

    /* Deliberately no display-on, no window and no GRAM write here: the
     * caller repaints first, then calls den_lcd_display_on() (§10.7). */
    lcd->display_on = 0u;
    return DEN_OK;
}
