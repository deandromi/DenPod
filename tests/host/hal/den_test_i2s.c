/* Host suite: IIS0 transmit and the PL080 channel that feeds it.
 *
 * The model is the controller, not the driver: the I2S registers, the DMAC0
 * channel-2 registers and the Active bit are answered by this file, and
 * `den_i2s.c` runs unchanged. Completion is driven by the test — the model
 * retires a transfer only when `complete()` is called — so a half that is still
 * being read cannot be overwritten by accident in a case that did not intend
 * it.
 *
 * What a green run says is that the sequence, the descriptor fields, the bounds
 * and the back-pressure are what the donor describes. What it does not say is
 * that a codec hears anything: that is the device's (§14.5, §14.7).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_check.h"
#include "den_clock.h"
#include "den_fake_clock.h"
#include "den_i2s.h"

/* --- the fake HAL --------------------------------------------------------- */

#define R_I2S_CLKCON 0x3CA00000u
#define R_I2S_TXCON 0x3CA00004u
#define R_I2S_TXCOM 0x3CA00008u
#define R_I2S_TXDB0 0x3CA00010u
#define R_I2S_CLKDIV 0x3CA00040u

#define R_DMAC_CONFIG 0x38200030u
#define R_DMAC_RAWTC 0x38200014u
#define R_DMAC_TCCLR 0x38200008u
#define R_CH2_SRC 0x38200140u
#define R_CH2_DST 0x38200144u
#define R_CH2_LINK 0x38200148u
#define R_CH2_CONTROL 0x3820014Cu
#define R_CH2_CONFIG 0x38200150u

#define FAKE_PWRCON_LO 0x3C500048u
#define FAKE_PWRCON_HI 0x3C500050u

#define CONFIG_E (1u << 0)
#define CONFIG_A (1u << 17)
#define TC_CH2 (1u << 2)

static uint32_t s_clkcon;
static uint32_t s_txcon;
static uint32_t s_txcom;
static uint32_t s_clkdiv;
static uint32_t s_dmac_config;
static uint32_t s_ch_config;
static uint32_t s_ch_src;
static uint32_t s_ch_dst;
static uint32_t s_ch_link;
static uint32_t s_ch_control;
static uint32_t s_writes;
static uint32_t s_gated_writes;
static uint32_t s_e_clears; /* Enable 1 -> 0 transitions: a re-arm's first half */
static uint32_t s_cache_bytes;
static uint32_t s_cache_calls;
static uint8_t s_active;
static uint8_t s_stuck;
static uint8_t s_raw_tc;

static void unexpected(uint32_t address)
{
    fprintf(stderr, "i2s suite: 0x%08x is outside the model\n",
            (unsigned)address);
    abort();
}

uint32_t den_hw_read32(uint32_t address)
{
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        return den_fake_clock_read(address);
    }

    switch (address) {
        case R_I2S_CLKCON:
            return s_clkcon;
        case R_I2S_TXCON:
            return s_txcon;
        case R_I2S_TXCOM:
            return s_txcom;
        case R_I2S_CLKDIV:
            return s_clkdiv;
        case R_DMAC_CONFIG:
            return s_dmac_config;
        case R_DMAC_RAWTC:
            return s_raw_tc;
        case R_CH2_SRC:
            return s_ch_src;
        case R_CH2_DST:
            return s_ch_dst;
        case R_CH2_LINK:
            return s_ch_link;
        case R_CH2_CONTROL:
            return s_ch_control;
        case R_CH2_CONFIG:
            return s_ch_config | ((s_active != 0u) ? CONFIG_A : 0u);
        default:
            unexpected(address);
            return 0u;
    }
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    if ((address >= FAKE_PWRCON_LO) && (address < FAKE_PWRCON_HI)) {
        den_fake_clock_write(address, value);
        return;
    }

    s_writes++;
    switch (address) {
        case R_I2S_CLKCON:
        case R_I2S_TXCON:
        case R_I2S_TXCOM:
        case R_I2S_CLKDIV:
            if (!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE)) {
                s_gated_writes++;
                return;
            }
            if (address == R_I2S_CLKCON) {
                s_clkcon = value;
            } else if (address == R_I2S_TXCON) {
                s_txcon = value;
            } else if (address == R_I2S_TXCOM) {
                s_txcom = value;
            } else {
                s_clkdiv = value;
            }
            return;
        case R_DMAC_CONFIG:
            s_dmac_config = value;
            return;
        case R_DMAC_TCCLR:
            if ((value & TC_CH2) != 0u) {
                s_raw_tc = 0u;
            }
            return;
        case R_CH2_SRC:
            s_ch_src = value;
            return;
        case R_CH2_DST:
            s_ch_dst = value;
            return;
        case R_CH2_LINK:
            s_ch_link = value;
            return;
        case R_CH2_CONTROL:
            s_ch_control = value;
            return;
        case R_CH2_CONFIG:
            if (((s_ch_config & CONFIG_E) != 0u) && ((value & CONFIG_E) == 0u)) {
                s_e_clears++;
            }
            s_ch_config = value;
            if ((value & CONFIG_E) != 0u) {
                s_active = 1u;
            } else if (s_stuck == 0u) {
                s_active = 0u;
            }
            return;
        default:
            unexpected(address);
            return;
    }
}

void den_hw_clean_dcache(const void *base, uint32_t bytes)
{
    (void)base;
    s_cache_bytes += bytes;
    s_cache_calls++;
}

void den_hw_wait_us(uint32_t us)
{
    (void)us;
}

/* --- the fixture ---------------------------------------------------------- */

static den_i2s g_i2s;
static int16_t g_frames[DEN_I2S_BUFFER_FRAMES * 2];

static void fresh(void)
{
    den_fake_clock_reset();
    memset(&g_i2s, 0, sizeof g_i2s);
    s_clkcon = 0u;
    s_txcon = 0u;
    s_txcom = 0u;
    s_clkdiv = 0u;
    s_dmac_config = 0u;
    s_ch_config = 0u;
    s_ch_src = 0u;
    s_ch_dst = 0u;
    s_ch_link = 0u;
    s_ch_control = 0u;
    s_writes = 0u;
    s_gated_writes = 0u;
    s_e_clears = 0u;
    s_cache_bytes = 0u;
    s_cache_calls = 0u;
    s_active = 0u;
    s_stuck = 0u;
    s_raw_tc = 0u;
}

/* The controller retires the transfer it is reading. */
static void complete(void)
{
    if ((s_active != 0u) && (s_stuck == 0u)) {
        s_active = 0u;
        s_raw_tc = TC_CH2;
    }
}

static void fill_frames(int16_t base)
{
    uint32_t i;

    for (i = 0u; i < (DEN_I2S_BUFFER_FRAMES * 2u); i++) {
        g_frames[i] = (int16_t)(base + (int16_t)i);
    }
}

static void boot(uint32_t rate)
{
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, rate), DEN_OK);
    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
}

/* The channel's configuration word's fields, as `pl080.h` numbers them:
 * peripheral 0xA at <<6, flow at <<11, IE|ITC at (3u<<14). */
#define DMAC_CONFIG_MEM_TO_IIS0 0x0000CA80u
#define CONTROL_COUNT_MASK 0x00000FFFu

/* --- init ----------------------------------------------------------------- */

static void case_init(void)
{
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);

    DEN_CHECK_EQ(s_clkcon, 1u);
    DEN_CHECK_EQ(s_txcon, 0x0B100019u); /* 16-bit stereo transmit */
    DEN_CHECK_EQ(s_txcom, 0x0Au);       /* stopped */
    DEN_CHECK_EQ(s_clkdiv, 272u);       /* 12 MHz / 44100 */
    DEN_CHECK_EQ(s_ch_config, DMAC_CONFIG_MEM_TO_IIS0);
    DEN_CHECK_EQ(s_ch_config & (3u << 14), (3u << 14)); /* IE|ITC */
    DEN_CHECK_EQ(s_dmac_config, 1u);    /* the controller is enabled */

    DEN_CHECK(den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK(den_fake_clock_enabled(DEN_CLOCK_GATE_DMAC0));
    DEN_CHECK_EQ(g_i2s.initialised, 1u);
    DEN_CHECK_EQ(g_i2s.running, 0u);
    DEN_CHECK_EQ(g_i2s.active, 0xFFu);
    DEN_CHECK_EQ(g_i2s.frames_submitted, 0u);
    DEN_CHECK_EQ(g_i2s.underruns, 0u);
    DEN_CHECK_EQ(g_i2s.dma_starts, 0u);

    /* A half is 4096 stereo pairs now (16 KiB): ~92.9 ms at 44.1 kHz, a
     * quarter of the DMA arms of the old 1024-pair half. */
    DEN_CHECK_EQ(DEN_I2S_BUFFER_FRAMES, 4096u);
    DEN_CHECK_EQ(DEN_I2S_HALF_FRAMES, DEN_I2S_BUFFER_FRAMES);

    /* The buffers are one cache line apart at least, and the descriptors are
     * where the controller may read them. */
    DEN_CHECK_EQ(((uint32_t)(uintptr_t)g_i2s.buf[0] & 31u), 0u);
    DEN_CHECK_EQ(((uint32_t)(uintptr_t)g_i2s.buf[1] & 31u), 0u);
    DEN_CHECK_EQ(((uint32_t)(uintptr_t)&g_i2s.lli[0] & 3u), 0u);

    /* A second rate is the other native one. */
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 48000u), DEN_OK);
    DEN_CHECK_EQ(s_clkdiv, 250u);

    /* 32 kHz uses the 48 kHz-codec / 8 MHz-MCLK path with the same divider
     * value as 48 kHz (8 MHz / 250 = 32 kHz LRCK, §11.5). */
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 32000u), DEN_OK);
    DEN_CHECK_EQ(s_clkdiv, 250u);
    DEN_CHECK_EQ(g_i2s.sample_rate_hz, 32000u);
}

static void case_init_refuses_other_rates(void)
{
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 22050u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 96000u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 0u), DEN_ERR_UNSUPPORTED);
    DEN_CHECK_EQ(s_writes, 0u); /* nothing reached the chip */
    DEN_CHECK_EQ(g_i2s.initialised, 0u);

    DEN_CHECK_EQ(den_i2s_init(NULL, 44100u), DEN_ERR_ARGUMENT);
}

/* --- start and stop ------------------------------------------------------- */

static void case_start_and_stop(void)
{
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);

    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(s_txcom, 0xEu);
    DEN_CHECK_EQ(g_i2s.running, 1u);
    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK); /* idempotent */

    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(s_txcom, 0x0Au);
    DEN_CHECK_EQ(s_clkcon, 0u);
    DEN_CHECK_EQ(s_ch_config & CONFIG_E, 0u);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(g_i2s.running, 0u);
    DEN_CHECK_EQ(g_i2s.active, 0xFFu);

    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK); /* idempotent */
}

static void case_stop_reports_a_wedged_channel(void)
{
    fresh();
    boot(44100u);
    fill_frames(0);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 64u), 64u);

    /* The channel answers Active for ever: the bounded wait must refuse rather
     * than spin, and the shutdown must still happen. */
    s_stuck = 1u;
    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_ERR_TIMEOUT);
    DEN_CHECK_EQ(g_i2s.running, 0u);
    DEN_CHECK_EQ(s_txcom, 0x0Au);
    DEN_CHECK_EQ(s_clkcon, 0u);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
}

/* --- writing -------------------------------------------------------------- */

static void case_write_arms_one_half(void)
{
    uint32_t src;

    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);

    /* Nothing is queued before start. */
    fill_frames(0);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 16u), 0u);

    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    fill_frames(1000);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, DEN_I2S_BUFFER_FRAMES),
                 DEN_I2S_BUFFER_FRAMES);

    DEN_CHECK_EQ(g_i2s.frames_submitted, DEN_I2S_BUFFER_FRAMES);
    DEN_CHECK_EQ(g_i2s.dma_starts, 1u);
    DEN_CHECK_EQ(g_i2s.active, 0u);
    DEN_CHECK_EQ(g_i2s.ready[0], 0u);
    DEN_CHECK_EQ(g_i2s.ready[1], 0u);

    src = (uint32_t)(uintptr_t)g_i2s.buf[0];
    DEN_CHECK_EQ(s_ch_src, src);
    DEN_CHECK_EQ(s_ch_dst, R_I2S_TXDB0);
    /* The PL080 count field is 12 bits (4095 halfword transfers at most), so
     * a full 4096-pair half chains three descriptors — 2047 + 2047 + 2
     * pairs — and this first one's link points at the second. The channel
     * follows the chain itself; the CPU armed it once (dma_starts == 1). */
    DEN_CHECK_EQ(s_ch_link,
                 (uint32_t)(uintptr_t)&g_i2s.lli_rest[0][0]);
    DEN_CHECK_EQ(s_ch_control & CONTROL_COUNT_MASK, 2047u * 2u);
    DEN_CHECK_EQ(g_i2s.lli_rest[0][0].srcaddr, src + (2047u * 4u));
    DEN_CHECK_EQ(g_i2s.lli_rest[0][0].dstaddr, R_I2S_TXDB0);
    DEN_CHECK_EQ(g_i2s.lli_rest[0][0].control & CONTROL_COUNT_MASK,
                 2047u * 2u);
    DEN_CHECK_EQ(g_i2s.lli_rest[0][0].link,
                 (uint32_t)(uintptr_t)&g_i2s.lli_rest[0][1]);
    DEN_CHECK_EQ(g_i2s.lli_rest[0][1].srcaddr, src + (4094u * 4u));
    DEN_CHECK_EQ(g_i2s.lli_rest[0][1].control & CONTROL_COUNT_MASK, 2u * 2u);
    DEN_CHECK_EQ(g_i2s.lli_rest[0][1].link, 0u);
    /* Both buses AHB1 (0): neither master bit is set. */
    DEN_CHECK_EQ(s_ch_control & ((1u << 24) | (1u << 25)), 0u);
    /* Terminal-count request only on the chain's last descriptor. */
    DEN_CHECK_EQ(s_ch_control & (1u << 31), 0u);
    DEN_CHECK((g_i2s.lli_rest[0][1].control & (1u << 31)) != 0u);
    DEN_CHECK((s_ch_control & (1u << 26)) != 0u); /* source increments */
    DEN_CHECK((s_ch_control & (1u << 27)) == 0u); /* destination fixed */
    DEN_CHECK((s_ch_config & CONFIG_E) != 0u);

    /* The bytes were copied, the cache was cleaned for the half and every
     * descriptor in its chain. */
    DEN_CHECK_EQ(g_i2s.buf[0][0], g_frames[0]);
    DEN_CHECK_EQ(g_i2s.buf[0][DEN_I2S_BUFFER_FRAMES * 2u - 1u],
                 g_frames[DEN_I2S_BUFFER_FRAMES * 2u - 1u]);
    DEN_CHECK(g_i2s.buf[0][0] != g_i2s.buf[1][0]);
    DEN_CHECK(s_cache_bytes >= ((DEN_I2S_BUFFER_FRAMES * 4u) + 16u));
    DEN_CHECK(s_cache_calls >= 4u); /* buffer + three chained descriptors */
}

static void case_ping_pong_refills_the_finished_half(void)
{
    fresh();
    boot(44100u);

    fill_frames(0);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, DEN_I2S_BUFFER_FRAMES),
                 DEN_I2S_BUFFER_FRAMES);
    fill_frames(5000);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, DEN_I2S_BUFFER_FRAMES),
                 DEN_I2S_BUFFER_FRAMES);
    DEN_CHECK_EQ(g_i2s.active, 0u);
    DEN_CHECK_EQ(g_i2s.ready[1], 1u);
    DEN_CHECK_EQ(g_i2s.buf[1][0], g_frames[0]);

    /* Both halves are busy: the third write is refused with the count of
     * pairs it accepted, which is zero. */
    fill_frames(9000);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 32u), 0u);
    DEN_CHECK_EQ(g_i2s.frames_submitted, DEN_I2S_BUFFER_FRAMES * 2u);
    DEN_CHECK_EQ(g_i2s.dma_starts, 1u);

    /* Half zero retires. The queued half one is armed, and the refill goes to
     * zero because it is the free one now. */
    complete();
    fill_frames(12000);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 512u), 512u);
    DEN_CHECK_EQ(g_i2s.dma_starts, 2u);
    DEN_CHECK_EQ(g_i2s.active, 1u);
    DEN_CHECK_EQ(g_i2s.ready[0], 1u);
    DEN_CHECK_EQ(g_i2s.underruns, 0u); /* there was a half waiting */
    /* Enable is an edge: the re-arm disabled the channel before programming
     * the new descriptor. A set bit written over a set bit starts nothing. */
    DEN_CHECK_EQ(s_e_clears, 1u);
    DEN_CHECK_EQ(s_ch_src, (uint32_t)(uintptr_t)g_i2s.buf[1]);
    DEN_CHECK_EQ(g_i2s.buf[0][0], g_frames[0]);
    DEN_CHECK_EQ(g_i2s.frames_submitted,
                 (DEN_I2S_BUFFER_FRAMES * 2u) + 512u);

    /* And the next completion arms the half that was just refilled. */
    complete();
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 8u), 8u);
    DEN_CHECK_EQ(g_i2s.dma_starts, 3u);
    DEN_CHECK_EQ(g_i2s.active, 0u);

    /* Both halves are busy again: back-pressure, not an error. */
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 8u), 0u);
    DEN_CHECK_EQ(g_i2s.underruns, 0u);
}

static void case_write_counts_an_underrun_once(void)
{
    fresh();
    boot(44100u);
    fill_frames(0);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 100u), 100u);

    complete();
    /* The first call after a retire with nothing queued is the underrun; it
     * fills and arms in the same call. */
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 100u), 100u);
    DEN_CHECK_EQ(g_i2s.underruns, 1u);
    DEN_CHECK_EQ(g_i2s.dma_starts, 2u);

    /* A second call while that half plays is back-pressure, not a second
     * underrun. */
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 100u), 100u);
    DEN_CHECK_EQ(g_i2s.underruns, 1u);
}

static void case_write_clamps_and_guards(void)
{
    fresh();
    boot(44100u);

    DEN_CHECK_EQ(den_i2s_write(NULL, g_frames, 1u), 0u);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, NULL, 1u), 0u);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 0u), 0u);

    /* 9000 pairs requested, one half accepted: the count says so, and the
     * first descriptor of the chain carries the PL080-maximum chunk. */
    fill_frames(0);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 9000u),
                 DEN_I2S_BUFFER_FRAMES);
    DEN_CHECK_EQ(s_ch_control & CONTROL_COUNT_MASK, 2047u * 2u);
}

/* The word-wise copy (one 32-bit word per stereo pair when the source is
 * word-aligned) and its unaligned fallback; a short write is one descriptor
 * with a zero link and the terminal-count bit on it. */
static void case_write_word_copy_and_fallback(void)
{
    static int16_t aligned_frames[16] __attribute__((aligned(4)));
    uint32_t i;

    fresh();
    boot(44100u);

    for (i = 0u; i < 16u; i++) {
        aligned_frames[i] = (int16_t)(300 + (int)i);
    }
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, aligned_frames, 5u), 5u);
    DEN_CHECK_EQ(s_ch_control & CONTROL_COUNT_MASK, 10u);
    DEN_CHECK_EQ(s_ch_link, 0u);
    DEN_CHECK((s_ch_control & (1u << 31)) != 0u); /* sole descriptor: TC on */
    for (i = 0u; i < 10u; i++) {
        DEN_CHECK_EQ(g_i2s.buf[0][i], aligned_frames[i]);
    }
    DEN_CHECK_EQ(g_i2s.frames_submitted, 5u);

    /* The same half again from a source that is only halfword-aligned
     * (odd int16 index): the fallback loop must land the same samples. */
    complete();
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, aligned_frames + 1, 3u), 3u);
    DEN_CHECK_EQ(s_ch_control & CONTROL_COUNT_MASK, 6u);
    for (i = 0u; i < 6u; i++) {
        DEN_CHECK_EQ(g_i2s.buf[0][i], aligned_frames[1u + i]);
    }
    DEN_CHECK_EQ(g_i2s.frames_submitted, 8u);
}

/* --- rate while running --------------------------------------------------- */

static void case_rate_change(void)
{
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);

    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 48000u), DEN_OK);
    DEN_CHECK_EQ(s_clkdiv, 250u);
    DEN_CHECK_EQ(g_i2s.sample_rate_hz, 48000u);

    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 32000u), DEN_OK);
    DEN_CHECK_EQ(s_clkdiv, 250u);
    DEN_CHECK_EQ(g_i2s.sample_rate_hz, 32000u);

    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 96000u), DEN_ERR_UNSUPPORTED);

    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 44100u), DEN_ERR_STATE);
    DEN_CHECK_EQ(s_clkdiv, 250u); /* untouched mid-transfer */

    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 44100u), DEN_OK);
    DEN_CHECK_EQ(s_clkdiv, 272u);
    DEN_CHECK_EQ(s_gated_writes, 0u);
}

static void case_restart_ungates_clock(void)
{
    /* Pause/resume without rate change: stop gates the block, start must
     * re-enable the clock gate before touching CLKCON or TXCOM. */
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);
    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));

    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK(den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(s_clkcon, 1u);
    DEN_CHECK_EQ(s_txcom, 0xEu);
    DEN_CHECK_EQ(s_gated_writes, 0u);
    fill_frames(100);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 128u), 128u);

    /* Track change with rate change after stop: set_rate then start must both
     * run with the gate enabled. */
    complete();
    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(den_i2s_set_rate(&g_i2s, 48000u), DEN_OK);
    DEN_CHECK(den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(s_clkdiv, 250u);
    DEN_CHECK_EQ(s_gated_writes, 0u);

    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK_EQ(s_clkcon, 1u);
    DEN_CHECK_EQ(s_txcom, 0xEu);
    DEN_CHECK_EQ(s_gated_writes, 0u);
    fill_frames(200);
    DEN_CHECK_EQ(den_i2s_write(&g_i2s, g_frames, 128u), 128u);
}

/* H2 regression: init ungates the clock and raises CLKCON. A stop that
 * returned early because running==0 left both on, spending power for nothing.
 * The stop contract applies whether or not a transfer was ever started. */
static void case_stop_after_init_without_start_gates_clock(void)
{
    fresh();
    DEN_CHECK_EQ(den_i2s_init(&g_i2s, 44100u), DEN_OK);
    DEN_CHECK(den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(s_clkcon, 1u);
    DEN_CHECK_EQ(g_i2s.running, 0u);

    /* Stop without ever starting: the clock must come down anyway. */
    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(g_i2s.running, 0u);
    DEN_CHECK_EQ(g_i2s.active, 0xFFu);

    /* A second stop is still the same idempotent DEN_OK. Its register writes
     * land on an already-gated block — harmless on hardware, where a gated
     * write is ignored — so s_gated_writes may count them; the contract is
     * the return value and the clock state, not the write count. */
    DEN_CHECK_EQ(den_i2s_stop(&g_i2s), DEN_OK);
    DEN_CHECK(!den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));

    /* And the module can still be started afterwards: start re-enables the
     * gate before touching CLKCON or TXCOM. */
    s_gated_writes = 0u;
    DEN_CHECK_EQ(den_i2s_start(&g_i2s), DEN_OK);
    DEN_CHECK(den_fake_clock_enabled(DEN_I2S_CLOCK_GATE));
    DEN_CHECK_EQ(s_clkcon, 1u);
    DEN_CHECK_EQ(s_txcom, 0xEu);
    DEN_CHECK_EQ(s_gated_writes, 0u);
}

int main(void)
{
    case_init();
    case_init_refuses_other_rates();
    case_start_and_stop();
    case_stop_reports_a_wedged_channel();
    case_write_arms_one_half();
    case_ping_pong_refills_the_finished_half();
    case_write_counts_an_underrun_once();
    case_write_clamps_and_guards();
    case_write_word_copy_and_fallback();
    case_rate_change();
    case_restart_ungates_clock();
    case_stop_after_init_without_start_gates_clock();

    return den_check_report("den_test_i2s");
}
