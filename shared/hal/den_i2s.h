/* den_i2s.h — the S5L8702's IIS transmitter and the PL080 channel that feeds it.
 *
 * §11.2 fixes the shape of this path: fixed point, 16-bit, stereo, one ring
 * between the decoder and the wire, and no second thread. This module is the
 * last jump before the codec, and it is deliberately tiny:
 *
 *   - **Polled, not interrupt-driven.** §12.11's main loop asks each device
 *     whether it needs anything, and a transfer that has retired is noticed the
 *     next time the feeder calls `den_i2s_write`. There is no vector, no
 *     callback and no locking on this side of the DMA.
 *   - **Two halves, owned by the caller.** The 32 KiB of ping-pong buffer and
 *     the PL080 descriptors live inside `den_i2s`, so the audio arena of §12.8
 *     pays for them in one known place instead of in a malloc that does not
 *     exist. One half plays while the feeder fills the other; a third write
 *     before the controller has retired anything is refused by returning fewer
 *     pairs, which is back-pressure and not an error (§12.12). A half is
 *     4096 stereo pairs (16 KiB): at 44.1 kHz that is ~92.9 ms of audio per
 *     DMA arm instead of ~23.2 ms at the old 1024 pairs, so the feeder arms
 *     the channel a quarter as often. The PL080 transfer-count field is
 *     12 bits (max 4095 — see den_lcd.h), so a full half chains up to three
 *     descriptors of at most 2047 pairs each; the channel still retires
 *     the half as one transfer and the CPU still arms it once.
 *   - **The cache is cleaned, not flushed.** Only the half being handed to the
 *     DMA is cleaned, and only the descriptor that describes it, which is the
 *     reason §12.17's `den_hw_clean_dcache` takes a range.
 *
 * The codec is not touched here. Its sample rate is set through `den_codec.h`
 * by whoever owns both, because one module setting another module's registers
 * is how a rate change becomes two different rates for a millisecond.
 */
#ifndef DEN_I2S_H_INCLUDED
#define DEN_I2S_H_INCLUDED

#include <stdint.h>

#include "den_err.h"

/* The gate the IIS0 clock lives behind: PWRCON(1) bit 7, which is gate 39.
 * Source: `s5l87xx.h` CLOCKGATE_I2S0 and the donor's `PWRCON(1) &= ~(1 << 7)`
 * in `pcm_play_dma_start()`. Named here for the same reason `den_ata_6g.h`
 * names its gate: `den_clock.h` lists the gates the tree already used and a
 * lane does not edit another lane's shared header for one more. */
#define DEN_I2S_CLOCK_GATE 39u

/* Frames (stereo pairs) in one half of the ping-pong buffer. 4096 frames is
 * 16 KiB per half (32 KiB for both), so the two halves plus the descriptors
 * are what §12.8's working set counts, and at 44.1 kHz a half is ~92.9 ms.
 * One stereo pair is one 32-bit word in the buffer (L then R), so the
 * buffer also reads as 4096 words per half. */
#define DEN_I2S_BUFFER_FRAMES 4096u
#define DEN_I2S_HALF_FRAMES DEN_I2S_BUFFER_FRAMES

/* One PL080 linked-list item, laid out exactly as the controller reads it.
 * Source: `pl080.h` `struct dmac_lli`. It is part of this module's contract
 * because it lives in the caller-owned state, and a suite reads it to prove
 * what was handed to the controller. */
typedef struct den_i2s_lli
{
    uint32_t srcaddr;
    uint32_t dstaddr;
    uint32_t link;
    uint32_t control;
} den_i2s_lli;

typedef struct den_i2s
{
    uint32_t sample_rate_hz;
    uint32_t frames_submitted; /* stereo pairs accepted by `den_i2s_write` */
    uint32_t underruns;        /* a transfer retired with both halves empty */
    uint32_t dma_starts;       /* times a half was handed to the controller */

    uint8_t initialised;
    uint8_t running;
    uint8_t active;            /* 0 or 1: the half the controller is reading;
                                * 0xFF when it is idle */
    uint8_t ready[2];          /* filled and waiting for the controller */

    /* 32-byte aligned: one ARM926EJ-S cache line, so cleaning a half never
     * touches the other half's line (§12.17). */
    int16_t buf[2][DEN_I2S_BUFFER_FRAMES * 2] __attribute__((aligned(32)));
    den_i2s_lli lli[2] __attribute__((aligned(32)));
    /* Descriptors 2 and 3 of each half's chain (`lli[half]` is the first).
     * A full half needs three at the PL080's 12-bit count limit; a short
     * write uses only the first and leaves these unlinked. */
    den_i2s_lli lli_rest[2][2] __attribute__((aligned(32)));
} den_i2s;

/* Bring up IIS0 transmit for 16-bit stereo and the DMAC0 channel that feeds it:
 * ungate the clock, write the transmitter's configuration, load the divider for
 * the rate, and leave both the transmitter and the channel stopped.
 *
 * 44100 and 48000 are accepted because §11.1 makes them the two native rates;
 * 32000 is accepted via §11.5's 48 kHz-codec / 8 MHz-MCLK path and uses the
 * same divider value as 48 kHz (250). Any other rate is DEN_ERR_UNSUPPORTED
 * and nothing is written. Returns DEN_ERR_ARGUMENT for a NULL. */
den_err den_i2s_init(den_i2s *i2s, uint32_t sample_rate_hz);

/* Change the divider. Refused with DEN_ERR_STATE while a transfer is running,
 * because the divider is what the frames in flight are timed by; stop first.
 * Same rate rule as init. */
den_err den_i2s_set_rate(den_i2s *i2s, uint32_t sample_rate_hz);

/* Start the transmitter. Any halves left from a previous run are dropped — a
 * start begins from silence, not from a stale fragment. Idempotent. */
den_err den_i2s_start(den_i2s *i2s);

/* Stop the channel, wait (bounded) for it to go inactive, stop the transmitter
 * and gate its clock — the donor's order. Idempotent. Returns DEN_ERR_TIMEOUT
 * if the controller never reported itself inactive; the shutdown is completed
 * anyway, because a clock left running is worse than a reported refusal. */
den_err den_i2s_stop(den_i2s *i2s);

/* Queue up to DEN_I2S_BUFFER_FRAMES stereo pairs into a free half, clean the
 * cache for the bytes and the descriptor, and arm the channel if it is idle.
 * Returns the number of pairs accepted: 0 when there is no free half, which is
 * the caller's signal to come back after the next refill, and 0 when the module
 * is not running. `frames_submitted`, `underruns` and `dma_starts` are the
 * evidence a suite reads. */
uint32_t den_i2s_write(den_i2s *i2s, const int16_t *stereo_frames,
                       uint32_t frame_pairs);

#endif /* DEN_I2S_H_INCLUDED */
