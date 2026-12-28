/* den_i2s.c — two halves, one channel, and a completion bit that is polled.
 *
 * The register values are the donor's (`pcm-s5l8702.c` for the transmitter,
 * `pl080.c` and `dma-s5l8702.h` for the channel). What this module changes is
 * the arbitration: the donor queues tasks through a callback and lets the
 * interrupt chain the next LLI; here the feeder calls, the driver looks at the
 * controller's Active bit, and a retired half is recycled on that call. The
 * consequence is that the module never runs from an interrupt, which is what
 * §12.11 requires and what makes the whole path testable on a host.
 */
#include <stdint.h>

#include <stddef.h>

#include "den_clock.h"
#include "den_hw.h"
#include "den_i2s.h"
#include "den_regs_s5l8702.h"

/* --- the channel's constant fields ---------------------------------------- */

/* DMACCxControl, composed from `pl080.h`'s fields in the donor's order:
 *
 *   SBSIZE 8, DBSIZE 4        bus bursts
 *   SWIDTH 16, DWIDTH 16      one halfword per transfer, stereo pairs
 *   source increment on       the buffer walks forward
 *   destination increment off I2STXDB0 is one address
 *   both buses AHB1 (0)       DMAC_MASTER_AHB1=0 (PL080; donor pcm-s5l8702.c,
 *                             as den_lcd.c's control word already has it)
 *   PROT cacheable|bufferable|privileged
 *   terminal count request on (I), so the controller records the completion we
 *   poll; CONFIG below enables the request (IE|ITC) but no handler is taken,
 *   so raising it costs no vector.
 *
 * Source: `dma_play_ch_cfg` in `pcm-s5l8702.c` and `dmac_ch_init()`.
 */
#define DMAC_CONTROL_VALUE  (((uint32_t)2u << 12)   /* SBSIZE 8 */ \
                           | ((uint32_t)1u << 15)   /* DBSIZE 4 */ \
                           | ((uint32_t)1u << 18)   /* SWIDTH 16 */ \
                           | ((uint32_t)1u << 21)   /* DWIDTH 16 */ \
                           | ((uint32_t)1u << 26)   /* source inc */ \
                           | ((uint32_t)7u << 28)   /* PROT */ \
                           | ((uint32_t)1u << 31))  /* terminal count */

/* DMACCxConfig for memory -> peripheral DMA. The source peripheral field is
 * masked to four bits (`DMAC_PERI_NONE` is 0x80, of which only the low nibble
 * is written by the donor too); IIS0 TX is peripheral 0xA. IE|ITC (bits
 * 14|15) lets a terminal count be signalled as a request, as in `pl080.c`.
 * Source: `dma_play_ch_cfg` and `s5l8702_dmac0` in `dma-s5l8702.h`. */
#define DMAC_CONFIG_VALUE   (((uint32_t)0x0Au << 6)   /* destination IIS0 TX */ \
                           | ((uint32_t)1u << 11)    /* flow: memory -> peri */ \
                           | ((uint32_t)1u << 14)    /* IE */ \
                           | ((uint32_t)1u << 15))   /* ITC */

#define DMAC_CONFIG_E_BIT ((uint32_t)1u << 0)
#define DMAC_CONFIG_A_BIT ((uint32_t)1u << 17)
#define DMAC_TC_BIT_CH2 ((uint32_t)1u << 2)

/* How long `stop` waits for Active to fall. A transfer in flight is at most one
 * half of a buffer, so this is many times the wait a working controller needs;
 * reaching it means the channel is wedged and §10.9 says that is a refusal. */
#define DEN_I2S_STOP_POLLS 4096u

/* The PL080 transfer count is 12 bits (max 4095 halfword transfers; the LCD
 * driver states the same limit in den_lcd.h and chains descriptors for a
 * frame). At 16-bit width one descriptor therefore carries at most 2047
 * stereo pairs (4094 transfers, pair-aligned), and a full 4096-pair half
 * chains three descriptors: 2047 + 2047 + 2. The terminal-count bit (31)
 * is set only on the last descriptor of the chain. */
#define DEN_I2S_DMAC_MAX_PAIRS 2047u
#define DEN_I2S_DMAC_TC_BIT ((uint32_t)1u << 31)

/* --- the rate ------------------------------------------------------------- */

/* 12 MHz / 44100 = 272.108..., 12 MHz / 48000 = 250 exactly. The quotients are
 * written as literals, not as a division: a constant division would fold, but a
 * literal cannot be miscompiled into a runtime one, and the donor's own integer
 * division produces these two values (`I2SCLKDIV = MCLK_FREQ / hw_freq_sampr`).
 *
 * 32 kHz is §11.5's 48 kHz-codec + 8 MHz-MCLK path (§11.5, Rockbox
 * `pcm-s5l8702.c` `sink_set_freq()`): the donor replaces HW_FREQ_32 with
 * HW_FREQ_48 before computing I2SCLKDIV, so it is the same 250 as 48 kHz;
 * 8 MHz / 250 = 32 kHz LRCK. */
#define DEN_I2S_DIV_44100 272u
#define DEN_I2S_DIV_48000 250u
#define DEN_I2S_DIV_32000 250u

static den_err i2s_divider(uint32_t sample_rate_hz, uint32_t *divider)
{
    if (sample_rate_hz == 44100u) {
        *divider = DEN_I2S_DIV_44100;
        return DEN_OK;
    }
    if (sample_rate_hz == 48000u) {
        *divider = DEN_I2S_DIV_48000;
        return DEN_OK;
    }
    if (sample_rate_hz == 32000u) {
        *divider = DEN_I2S_DIV_32000;
        return DEN_OK;
    }
    return DEN_ERR_UNSUPPORTED;
}

/* --- the channel ---------------------------------------------------------- */

static void i2s_channel_stop(void)
{
    uint32_t config = den_hw_read32(DEN_DMAC0_CH2_CONFIG);

    den_hw_write32(DEN_DMAC0_CH2_CONFIG, config & ~DMAC_CONFIG_E_BIT);
}

/* Arm one half: clear any latched terminal count, program the four descriptor
 * words from the LLI in memory, then enable the channel. Source:
 * `dmac_ch_run()`, whose `*DMACCxLLI = *lli` is the same four writes without
 * the pointer.
 *
 * Enable is an edge. PL080 clears Active when a transfer retires but leaves
 * Enable set, so re-arming an already-enabled channel would program a new
 * descriptor the controller never loads. The donor's `dmac_ch_disable()`
 * clears Enable and waits for Active before every launch; the wait is already
 * done here, because arm is only reached when the caller saw Active low. */
static void i2s_arm(den_i2s *i2s, uint8_t half)
{
    const den_i2s_lli *lli = &i2s->lli[half];
    uint32_t config = den_hw_read32(DEN_DMAC0_CH2_CONFIG);

    if ((config & DMAC_CONFIG_E_BIT) != 0u) {
        den_hw_write32(DEN_DMAC0_CH2_CONFIG, config & ~DMAC_CONFIG_E_BIT);
    }
    if ((den_hw_read32(DEN_DMAC0_RAWINTTCSTS) & DMAC_TC_BIT_CH2) != 0u) {
        den_hw_write32(DEN_DMAC0_INTTCCLR, DMAC_TC_BIT_CH2);
    }
    den_hw_write32(DEN_DMAC0_CH2_SRCADDR, lli->srcaddr);
    den_hw_write32(DEN_DMAC0_CH2_DSTADDR, lli->dstaddr);
    den_hw_write32(DEN_DMAC0_CH2_LINK, lli->link);
    den_hw_write32(DEN_DMAC0_CH2_CONTROL, lli->control);
    den_hw_write32(DEN_DMAC0_CH2_CONFIG, DMAC_CONFIG_VALUE | DMAC_CONFIG_E_BIT);

    i2s->ready[half] = 0u;
    i2s->active = half;
    i2s->dma_starts++;
}

/* Look once at the channel. Active falls when the transfer retires, and that is
 * the completion this module polls — not the interrupt, which no handler takes.
 * A retired transfer with nothing queued behind it is an underrun; it
 * is counted once, because the next call sees the channel idle (0xFF) and
 * returns before counting again. */
static void i2s_recycle(den_i2s *i2s)
{
    uint32_t config;

    if (i2s->active == 0xFFu) {
        return;
    }
    config = den_hw_read32(DEN_DMAC0_CH2_CONFIG);
    if ((config & DMAC_CONFIG_A_BIT) != 0u) {
        return;
    }

    if ((den_hw_read32(DEN_DMAC0_RAWINTTCSTS) & DMAC_TC_BIT_CH2) != 0u) {
        den_hw_write32(DEN_DMAC0_INTTCCLR, DMAC_TC_BIT_CH2);
    }
    i2s->active = 0xFFu;

    if ((i2s->ready[0] == 0u) && (i2s->ready[1] == 0u)) {
        i2s->underruns++;
    }
}

/* Recycle a retired half, then hand the controller the next one if there is
 * one. Called at the start and the end of every write, so the state a caller
 * sees after a write is the state the controller will be in when it wants more
 * data. */
static void i2s_pump(den_i2s *i2s)
{
    uint8_t half;

    if (i2s->running == 0u) {
        return;
    }
    i2s_recycle(i2s);
    if (i2s->active != 0xFFu) {
        return;
    }
    for (half = 0u; half < 2u; half++) {
        if (i2s->ready[half] != 0u) {
            i2s_arm(i2s, half);
            return;
        }
    }
}

/* --- the API -------------------------------------------------------------- */

den_err den_i2s_init(den_i2s *i2s, uint32_t sample_rate_hz)
{
    den_err err;
    uint32_t divider = 0u;

    if (i2s == NULL) {
        return DEN_ERR_ARGUMENT;
    }
    err = i2s_divider(sample_rate_hz, &divider);
    if (err != DEN_OK) {
        return err;
    }

    i2s->sample_rate_hz = sample_rate_hz;
    i2s->frames_submitted = 0u;
    i2s->underruns = 0u;
    i2s->dma_starts = 0u;
    i2s->initialised = 0u;
    i2s->running = 0u;
    i2s->active = 0xFFu;
    i2s->ready[0] = 0u;
    i2s->ready[1] = 0u;

    /* Gate, then transmitter, then channel. The donor's `pcm_play_dma_init()`
     * does the same three things in the same order. */
    err = den_clock_enable(DEN_I2S_CLOCK_GATE);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(DEN_I2S_CLKCON, DEN_I2S_CLKCON_ON);
    den_hw_write32(DEN_I2S_TXCON, DEN_I2S_TXCON_16BIT_STEREO);
    den_hw_write32(DEN_I2S_TXCOM, DEN_I2S_TXCOM_STOP);
    den_hw_write32(DEN_I2S_CLKDIV, divider);

    /* DMAC0's own gate, before any DMAC0 register is programmed. */
    err = den_clock_enable(DEN_CLOCK_GATE_DMAC0);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(DEN_DMAC0_CH2_CONFIG, DMAC_CONFIG_VALUE);
    den_hw_write32(DEN_DMAC0_CONFIG,
                   den_hw_read32(DEN_DMAC0_CONFIG) | DMAC_CONFIG_E_BIT);

    i2s->initialised = 1u;
    return DEN_OK;
}

den_err den_i2s_set_rate(den_i2s *i2s, uint32_t sample_rate_hz)
{
    den_err err;
    uint32_t divider = 0u;

    if ((i2s == NULL) || (i2s->initialised == 0u)) {
        return DEN_ERR_STATE;
    }
    err = i2s_divider(sample_rate_hz, &divider);
    if (err != DEN_OK) {
        return err;
    }
    if (i2s->running != 0u) {
        return DEN_ERR_STATE;
    }

    err = den_clock_enable(DEN_I2S_CLOCK_GATE);
    if (err != DEN_OK) {
        return err;
    }
    den_hw_write32(DEN_I2S_CLKDIV, divider);
    i2s->sample_rate_hz = sample_rate_hz;
    return DEN_OK;
}

den_err den_i2s_start(den_i2s *i2s)
{
    den_err err;

    if ((i2s == NULL) || (i2s->initialised == 0u)) {
        return DEN_ERR_STATE;
    }
    if (i2s->running != 0u) {
        return DEN_OK;
    }

    err = den_clock_enable(DEN_I2S_CLOCK_GATE);
    if (err != DEN_OK) {
        return err;
    }

    /* A fresh start does not inherit a half from a previous run. */
    i2s->ready[0] = 0u;
    i2s->ready[1] = 0u;
    i2s->active = 0xFFu;

    den_hw_write32(DEN_DMAC0_CONFIG,
                   den_hw_read32(DEN_DMAC0_CONFIG) | DMAC_CONFIG_E_BIT);
    den_hw_write32(DEN_I2S_CLKCON, DEN_I2S_CLKCON_ON);
    den_hw_write32(DEN_I2S_TXCOM, DEN_I2S_TXCOM_START);
    i2s->running = 1u;
    i2s_pump(i2s);
    return DEN_OK;
}

den_err den_i2s_stop(den_i2s *i2s)
{
    den_err err = DEN_OK;
    uint32_t budget;

    if ((i2s == NULL) || (i2s->initialised == 0u)) {
        return DEN_ERR_STATE;
    }

    if (i2s->running != 0u) {
        i2s_channel_stop();
        for (budget = 0u; budget < DEN_I2S_STOP_POLLS; budget++) {
            if ((den_hw_read32(DEN_DMAC0_CH2_CONFIG) & DMAC_CONFIG_A_BIT) == 0u) {
                break;
            }
        }
        if (budget == DEN_I2S_STOP_POLLS) {
            err = DEN_ERR_TIMEOUT;
        }
    }

    /* The transmitter and its clock come down whether or not a transfer was
     * running: init ungated the clock and raised CLKCON, and a stop that
     * returned early here would leave both on, spending power for nothing.
     * Writing STOP and clearing CLKCON are idempotent, and the clock disable
     * is a read-modify-write that is safe on an already-gated block, so a
     * second stop remains the same DEN_OK. */
    den_hw_write32(DEN_I2S_TXCOM, DEN_I2S_TXCOM_STOP);
    den_hw_write32(DEN_I2S_CLKCON, 0u);
    (void)den_clock_disable(DEN_I2S_CLOCK_GATE);

    i2s->active = 0xFFu;
    i2s->ready[0] = 0u;
    i2s->ready[1] = 0u;
    i2s->running = 0u;
    return err;
}

uint32_t den_i2s_write(den_i2s *i2s, const int16_t *stereo_frames,
                       uint32_t frame_pairs)
{
    uint32_t half;
    uint32_t pairs;
    uint32_t i;

    if ((i2s == NULL) || (stereo_frames == NULL) || (frame_pairs == 0u)) {
        return 0u;
    }
    if ((i2s->initialised == 0u) || (i2s->running == 0u)) {
        return 0u;
    }

    i2s_pump(i2s);

    /* A half is free when the controller is not reading it and nothing is
     * waiting in it. The other half may be playing or queued; that is the point
     * of two. */
    for (half = 0u; half < 2u; half++) {
        if ((i2s->active != (uint8_t)half) && (i2s->ready[half] == 0u)) {
            break;
        }
    }
    if (half >= 2u) {
        return 0u;
    }

    pairs = frame_pairs;
    if (pairs > DEN_I2S_BUFFER_FRAMES) {
        pairs = DEN_I2S_BUFFER_FRAMES;
    }

    /* Copy one stereo pair (one 32-bit word: L in the low halfsword, R in
     * the high) at a time while both sides are word-aligned; the buffer is
     * 32-byte aligned by construction, so only the caller's pointer decides.
     * An unaligned caller falls back to the halfword loop. No divide. */
    if (((uintptr_t)stereo_frames & 3u) == 0u) {
        uint32_t *dst_words = (uint32_t *)i2s->buf[half];
        const uint32_t *src_words = (const uint32_t *)stereo_frames;

        for (i = 0u; i < pairs; i++) {
            dst_words[i] = src_words[i];
        }
    } else {
        for (i = 0u; i < (pairs * 2u); i++) {
            i2s->buf[half][i] = stereo_frames[i];
        }
    }

    /* The controller reads the buffer and the descriptors from memory, so
     * they must reach the point of coherency before it is enabled. */
    den_hw_clean_dcache(i2s->buf[half], pairs * 4u);

    /* Build the descriptor chain for this half: chunks of at most
     * DEN_I2S_DMAC_MAX_PAIRS, each linked to the next, the last with the
     * terminal-count bit and a zero link. The first descriptor stays in
     * `lli[half]` (where `i2s_arm` and suites read it); the rest live in
     * `lli_rest`. The channel follows the links itself, so the CPU arms
     * the half exactly once however many descriptors it chains. */
    {
        uint32_t remaining = pairs;
        uint32_t offset_bytes = 0u;
        uint32_t chunk_index = 0u;
        den_i2s_lli *prev = NULL;
        const uint32_t buf_addr = (uint32_t)(uintptr_t)i2s->buf[half];

        while (remaining != 0u) {
            uint32_t chunk_pairs = DEN_I2S_DMAC_MAX_PAIRS;
            uint32_t after;
            den_i2s_lli *desc;

            if (chunk_pairs > remaining) {
                chunk_pairs = remaining;
            }
            after = remaining - chunk_pairs;

            if (chunk_index == 0u) {
                desc = &i2s->lli[half];
            } else {
                desc = &i2s->lli_rest[half][chunk_index - 1u];
            }
            desc->srcaddr = buf_addr + offset_bytes;
            desc->dstaddr = DEN_I2S_TXDB0;
            desc->link = 0u;
            desc->control = DMAC_CONTROL_VALUE | (chunk_pairs * 2u);
            if (after != 0u) {
                desc->control &= ~DEN_I2S_DMAC_TC_BIT;
            }
            if (prev != NULL) {
                prev->link = (uint32_t)(uintptr_t)desc;
                /* The link word changed after `prev` was cleaned on its own
                 * iteration, so clean it again with its final value. */
                den_hw_clean_dcache(prev, 16u);
            }
            den_hw_clean_dcache(desc, 16u);

            prev = desc;
            offset_bytes += chunk_pairs * 4u;
            remaining = after;
            chunk_index++;
        }
    }

    i2s->ready[half] = 1u;
    i2s->frames_submitted += pairs;

    i2s_pump(i2s);
    return pairs;
}
