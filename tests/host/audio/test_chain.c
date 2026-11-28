/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_chain.c — §11.2's claim end to end, §11.8's seam, and §11.13's slice.
 *
 * The per-format suites prove each decoder against its corpus. This suite
 * proves the thing between them: the chain of §11.2, composed from the modules
 * that already exist, changes nothing on its way to the DAC.
 *
 * Nothing here re-proves a decoder against its corpus. The counts this suite
 * sums are the ones the per-format suites already check, and the stream it
 * calls "the decoder's output" is exactly what `pull` handed over. The subject
 * is the composition; the per-format suites remain the anchor underneath it.
 *
 *   1. **Bit-exact, six formats.** A corpus file is decoded twice. The first
 *      decode is the definition: it is the decoder's own output. The second is
 *      pushed through the equaliser with its switch off, its headroom at unity,
 *      and the ring; the ring is drained — that drain is where the DAC stands
 *      on a host. The drained bytes must equal the first decode, sample for
 *      sample. The equaliser's multiply counter must stand at zero and its
 *      attenuation at unity afterwards: §11.11's "bypassed means no multiply"
 *      is checked here as a counted fact inside a live chain, not as a claim
 *      about a module in isolation.
 *
 *      There is no trim stage and no gain stage between the decoder and the
 *      equaliser. The decoders' own `pull` already stops at the music window —
 *      MP3's LAME lead and tail, AAC's priming — so the chain's job is to add
 *      nothing, not to trim again. The exact pair count per file is the proof:
 *      a decoder that handed over a padded frame would make the chain's count
 *      disagree with the corpus's.
 *
 *      Every format runs with two feed windows: 64 bytes, which forces the
 *      decoder to be resumed across the window it asked to grow, and the whole
 *      file, which is the other extreme. The two decodes are compared with
 *      each other as well, so a window-dependent decoder fails before the chain
 *      is even involved.
 *
 *   2. **Gapless across formats (§11.8).** Three consecutive tracks of three
 *      different formats — FLAC, then MP3, then AAC-LC — go through one chain
 *      and one ring, neither of them re-initialised at a track boundary. Each
 *      decoder's pull already stops at its own music window, and the seam is
 *      handed to the ring with no flush, no fade and no inserted frame. The
 *      output length is the sum of the three decoders' counts and the output is
 *      their concatenation. The run is done twice: once with a chunk size that
 *      puts both seams exactly on chunk boundaries, and once with a size that
 *      puts both inside a chunk, so the seam is proved not to be an artefact of
 *      where the ring happens to split.
 *
 *      What a host cannot prove is the part of §11.8 that is about the buffer:
 *      that the next track is in the ring before the current one ends (§11.7).
 *      This suite proves the sample stream has nothing inserted; the buffering
 *      and the device's deadline stay `unproven` in §14.7.
 *
 *      §11.8's other half is the honest silence. The MP3 corpus has a file with
 *      no LAME or Xing timing, so the decoder cannot know where the music ends
 *      and keeps the encoder's padding; the chain is required to pass it
 *      through unchanged, which means neither inventing nor erasing a silence
 *      that was not the chain's to decide.
 *
 *   3. **The slice (§11.13).** A playlist of eighteen tracks — three cycles of
 *      all six formats — runs through one chain while the ring is drained
 *      between feed calls. The suite measures the bound that matters on a host:
 *      the largest number of pairs one `feed` call produced, per format, and
 *      requires it not to exceed the bound the decoder's own header declares.
 *      It also counts the producer stalls: with the ring drained every slice
 *      there must be none. The measured number is printed, because §14.2 wants
 *      a number and the sentence that produced it. The device's slice deadline
 *      and §6.7's 33 ms under load remain `unproven` (§14.7); a host run says
 *      nothing about cycles on the ARM.
 *
 * The order of the stages is §11.2's: decoder, equaliser, ring. The equaliser
 * owns the headroom stage (den_audio_eq.h), and in these runs its switch is off
 * and its attenuation is unity, so the composition is the decoder's samples in
 * and the decoder's samples out — which is exactly why the claim can be tested
 * this way.
 *
 * §11.2's rate stage is v1's nothing (§11.5): the file's rate is played as it
 * is, and there is no converter to compose. The equaliser sleeps, headroom and
 * all.
 *
 * The analog volume of §11.10 is the codec's, after the DAC. A host chain
 * cannot reach it, and at 0 dB it is not in the sample path at all; what this
 * suite proves is the digital path up to the ring. The ladder itself stays
 * `unproven` in §14.7.
 *
 * "tested, not run": a host suite, no device (§14.5).
 */
#include "den_test.h"

#include "den_audio_drive.h"
#include "den_audio_eq.h"
#include "den_audio_ring.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The corpus files are small; the largest reference here is the eighteen-track
 * slice, 410,130 pairs, so 420,000 leaves room without pretending to be a
 * general-purpose buffer (§12.10: the test owns its memory, and there is no
 * heap in the modules). */
#define MAX_FILE   (1024u * 1024u)
#define MAX_PAIRS  420000u
#define MAX_SAMPLES (2u * MAX_PAIRS)

/* A chunk of 2,048 int16 is 1,024 stereo frames — four chunks to a 4,096-frame
 * FLAC block, and the ring of eight therefore holds two such blocks. The
 * gapless case changes the size on purpose; the array is the maximum. */
#define RING_CHUNKS       8u
#define MAX_CHUNK_SAMPLES 4096u

/* The small window. 64 bytes is small enough that no frame arrives whole and
 * every decoder has to be resumed; §11.13's "bounded slices" is the same
 * property seen from the caller's side. */
#define SMALL_WINDOW 64u

/* The small window. 64 bytes is small enough that no frame arrives whole and
 * every decoder has to be resumed; §11.13's "bounded slices" is the same
 * property seen from the caller's side. */
#define SMALL_WINDOW 64u

static uint8_t  s_file[MAX_FILE];
static int16_t  s_ref[MAX_SAMPLES];
static int16_t  s_ref2[MAX_SAMPLES];
static int16_t  s_out[MAX_SAMPLES];
static int16_t  s_expect[MAX_SAMPLES];

/* --- the decoders, behind one contract ---------------------------------- */
/* The machinery is den_audio_drive.h's. These six rows are this suite's set:
 * one per format §11.3 plays, each naming its header's own bound, staging flag
 * and DONE status. */
DEFINE_OPS(den_flac, den_flac, DEN_FLAC_MAX_BLOCK, has_frame, DEN_FLAC_DONE);
DEFINE_OPS(den_alac, den_alac, DEN_ALAC_MAX_BLOCK, has_frame, DEN_ALAC_DONE);
DEFINE_OPS(den_wav, den_wav, DEN_WAV_MAX_BLOCK, has_frame, DEN_WAV_DONE);
DEFINE_OPS(den_aiff, den_aiff, DEN_AIFF_MAX_BLOCK, has_frame, DEN_AIFF_DONE);
DEFINE_OPS(den_mp3, den_mp3, DEN_MP3_MAX_SAMPLES, has_frame, DEN_MP3_DONE);
DEFINE_OPS(den_aac, den_aac, DEN_AAC_MAX_SAMPLES, has_frame, DEN_AAC_DONE);

/* --- the sink that is only the decoder's own output --------------------- */
typedef struct
{
    int16_t *out;
    uint32_t pairs;
    uint32_t cap;   /* pairs the caller's buffer can take */
} plain_sink;

static int plain_frame(void *v, int16_t *block, uint32_t pairs)
{
    plain_sink *sink = (plain_sink *)v;

    if ((sink->pairs > sink->cap) || (pairs > (sink->cap - sink->pairs)))
    {
        return 0;
    }
    memcpy(sink->out + (2u * sink->pairs), block, (size_t)pairs * 4u);
    sink->pairs += pairs;
    return 1;
}

static int32_t decode_plain(const decoder_ops *ops, const uint8_t *file,
                            uint32_t len, uint32_t window, int16_t *out,
                            uint32_t cap, uint32_t *pairs)
{
    sink_ops sink;
    plain_sink plain;
    int32_t status;

    sink.frame = plain_frame;
    sink.slice = 0;
    plain.out = out;
    plain.pairs = 0u;
    plain.cap = cap;

    status = drive(ops, file, len, window, &sink, &plain, 0, 0);
    *pairs = plain.pairs;
    return status;
}

/* --- the ring, with the memory the module deliberately does not own ----- */
/* §12.9's ring is indices and cursors; the chunks are the caller's. Here the
 * caller is the suite, and `out` is the DMA: a drained chunk is appended in
 * the order it was published, which is the only order a DAC ever sees. */
typedef struct
{
    den_audio_ring ring;
    int16_t  chunk[RING_CHUNKS][MAX_CHUNK_SAMPLES];
    uint32_t valid[RING_CHUNKS];
    uint32_t chunk_samples; /* this run's chunk, in int16 values */
    uint32_t fill;
    uint32_t write_index;
    int      open;          /* a chunk is being filled */
    int16_t *out;
    uint32_t out_samples;
    uint32_t out_cap;
    uint32_t publishes;
    uint32_t drains;
    uint32_t stalls;        /* the producer had to wait for the consumer */
    uint32_t drained;       /* samples handed to the DAC so far */
    uint32_t seam_at;       /* sample index of the next track's first frame */
    int      seam_in_chunk; /* that seam was inside one chunk, not on an edge */
} chain;

static int chain_init(chain *c, uint32_t chunk_samples, int16_t *out,
                      uint32_t out_cap)
{
    if ((chunk_samples == 0u) || (chunk_samples > MAX_CHUNK_SAMPLES) ||
        ((chunk_samples & 1u) != 0u))
    {
        return 0;
    }
    if (den_audio_ring_init(&c->ring, RING_CHUNKS) == 0)
    {
        return 0;
    }
    c->chunk_samples = chunk_samples;
    c->fill = 0u;
    c->write_index = 0u;
    c->open = 0;
    c->out = out;
    c->out_samples = 0u;
    c->out_cap = out_cap;
    c->publishes = 0u;
    c->drains = 0u;
    c->stalls = 0u;
    c->drained = 0u;
    c->seam_at = 0u;
    c->seam_in_chunk = 0;
    return 1;
}

/* One chunk to the DAC. Returns 1 when a chunk was drained, 0 when the ring
 * was empty, and -1 when the caller's output buffer is too small (a test bug;
 * it is reported rather than written past). */
static int chain_drain_one(chain *c)
{
    uint32_t index = 0u;
    uint32_t n;

    if (den_audio_ring_next_read(&c->ring, &index) == 0)
    {
        return 0;
    }
    n = c->valid[index];
    if ((c->out_samples > c->out_cap) ||
        (n > (c->out_cap - c->out_samples)))
    {
        return -1;
    }
    memcpy(c->out + c->out_samples, c->chunk[index],
           (size_t)n * sizeof(int16_t));
    if ((c->seam_at > c->drained) && (c->seam_at < (c->drained + n)))
    {
        c->seam_in_chunk = 1;
    }
    c->out_samples += n;
    c->drained += n;
    den_audio_ring_consume(&c->ring);
    c->drains++;
    return 1;
}

static int chain_drain_all(chain *c)
{
    int r;

    while ((r = chain_drain_one(c)) != 0)
    {
        if (r < 0)
        {
            return 0;
        }
    }
    return 1;
}

/* Appends interleaved samples to the ring, publishing every full chunk. When
 * the ring is full the producer waits for the consumer — the DMA is the thing
 * that never stops, and §11.13's "sound is never the thing that gives way"
 * means the producer must not overwrite an unplayed chunk to avoid the wait. */
static int chain_write(chain *c, const int16_t *samples, uint32_t count)
{
    while (count > 0u)
    {
        uint32_t take;

        if (c->open == 0)
        {
            uint32_t index = 0u;

            if (den_audio_ring_next_write(&c->ring, &index) == 0)
            {
                c->stalls++;
                if (chain_drain_one(c) != 1)
                {
                    return 0;
                }
                continue;
            }
            c->open = 1;
            c->write_index = index;
            c->fill = 0u;
        }

        take = c->chunk_samples - c->fill;
        if (take > count)
        {
            take = count;
        }
        memcpy(c->chunk[c->write_index] + c->fill, samples,
               (size_t)take * sizeof(int16_t));
        c->fill += take;
        samples += take;
        count -= take;

        if (c->fill == c->chunk_samples)
        {
            c->valid[c->write_index] = c->fill;
            if (den_audio_ring_publish(&c->ring) == 0)
            {
                return 0;
            }
            c->publishes++;
            c->open = 0;
            c->fill = 0u;
        }
    }
    return 1;
}

static int chain_finish(chain *c)
{
    if (c->open != 0)
    {
        if (c->fill > 0u)
        {
            c->valid[c->write_index] = c->fill;
            while (den_audio_ring_publish(&c->ring) == 0)
            {
                if (chain_drain_one(c) != 1)
                {
                    return 0;
                }
            }
            c->publishes++;
        }
        c->open = 0;
        c->fill = 0u;
    }
    return chain_drain_all(c);
}

/* --- the chain's stages ------------------------------------------------- */
typedef struct
{
    den_audio_eq   eq;
    chain          c;
    uint32_t       feed_calls;
    uint32_t       max_feed_pairs; /* the last track's, reset before each */
    uint32_t       kept_pairs;
} chain_run;

typedef struct
{
    chain_run *run;
    int        drain_each_slice;
} track_ctx;

/* One decoded unit through the stages. There is no trim: the decoder's pull is
 * already the music window, and a chain that trimmed again would be the second
 * opinion this suite exists to rule out. The equaliser is bypassed in these
 * runs, so it writes nothing (§11.11). */
static int track_frame(void *v, int16_t *block, uint32_t pairs)
{
    track_ctx *ctx = (track_ctx *)v;

    if (den_audio_eq_apply(&ctx->run->eq, block, 2u * pairs) != (2u * pairs))
    {
        return 0;
    }
    ctx->run->kept_pairs += pairs;
    return chain_write(&ctx->run->c, block, 2u * pairs);
}

static int track_slice(void *v)
{
    track_ctx *ctx = (track_ctx *)v;

    if (ctx->drain_each_slice == 0)
    {
        return 1;
    }
    return chain_drain_all(&ctx->run->c);
}

/* Runs one track through a chain that may already hold the tail of the last
 * one. The expected count is exact because the pull stream is already the
 * music: FLAC, ALAC, WAV and AIFF have no padding to account for, and MP3's
 * LAME tag and AAC's container tables were applied by the decoder at pull. A
 * decoder that hands over a frame outside the window fails the count here — the
 * chain has no trim to hide it. */
static int run_track(chain_run *run, const decoder_ops *ops,
                     const uint8_t *file, uint32_t len, uint32_t window,
                     uint32_t expected_pairs, int drain_each_slice)
{
    track_ctx ctx;
    sink_ops sink;
    uint32_t calls = 0u;
    uint32_t max_pairs = 0u;
    uint32_t kept_before = run->kept_pairs;
    int32_t status;

    ctx.run = run;
    ctx.drain_each_slice = drain_each_slice;

    sink.frame = track_frame;
    sink.slice = track_slice;
    status = drive(ops, file, len, window, &sink, &ctx, &calls, &max_pairs);

    run->feed_calls += calls;
    run->max_feed_pairs = max_pairs;

    if (status != ops->done)
    {
        fprintf(stderr, "  chain: %s track ended with status %d\n",
                ops->name, (int)status);
        return 0;
    }
    if ((run->kept_pairs - kept_before) != expected_pairs)
    {
        fprintf(stderr,
                "  chain: %s produced %lu pairs, expected %lu (the decoder's "
                "pull is the music window)\n", ops->name,
                (unsigned long)(run->kept_pairs - kept_before),
                (unsigned long)expected_pairs);
        return 0;
    }
    return 1;
}

static int run_once(const decoder_ops *ops, const uint8_t *file, uint32_t len,
                    uint32_t window, uint32_t rate, uint32_t expected_pairs,
                    uint32_t chunk_samples, int drain_each_slice, int16_t *out,
                    uint32_t *out_pairs, chain_run *run)
{
    memset(run, 0, sizeof(*run));
    if (den_audio_eq_init(&run->eq, rate) != 1)
    {
        return 0;
    }
    if (den_audio_eq_set_enabled(&run->eq, 0u) != 1)
    {
        return 0;
    }
    if (chain_init(&run->c, chunk_samples, out, MAX_SAMPLES) == 0)
    {
        return 0;
    }
    if (run_track(run, ops, file, len, window, expected_pairs,
                  drain_each_slice) == 0)
    {
        return 0;
    }
    if (chain_finish(&run->c) == 0)
    {
        return 0;
    }
    *out_pairs = run->c.out_samples / 2u;
    return 1;
}

/* §11.2 is a statement about samples; these are the counters that make the
 * claim about the stages rather than about the arithmetic happening to agree.
 * A multiply that is exact but performed is still a multiply, and §11.11 says
 * bypassed means none. The equaliser owns the headroom stage, so its
 * attenuation standing at unity is what §11.2's "headroom at 0 dB" means here. */
static int stages_untouched(const chain_run *run)
{
    if (den_audio_eq_is_bypassed(&run->eq) != 1)
    {
        fprintf(stderr, "  chain: the equaliser is not bypassed\n");
        return 0;
    }
    if (den_audio_eq_multiplies(&run->eq) != 0u)
    {
        fprintf(stderr, "  chain: the equaliser multiplied %lu times\n",
                (unsigned long)den_audio_eq_multiplies(&run->eq));
        return 0;
    }
    if (den_audio_eq_clipped(&run->eq) != 0u)
    {
        fprintf(stderr, "  chain: the equaliser clipped %lu samples\n",
                (unsigned long)den_audio_eq_clipped(&run->eq));
        return 0;
    }
    if (run->eq.attenuation_q30 != DEN_AUDIO_EQ_UNITY_Q30)
    {
        fprintf(stderr, "  chain: the equaliser's attenuation is not unity\n");
        return 0;
    }
    if (run->eq.headroom_q16 != DEN_AUDIO_EQ_UNITY_Q16)
    {
        fprintf(stderr, "  chain: the equaliser's headroom is not unity\n");
        return 0;
    }
    return 1;
}

static int same_pcm(const int16_t *a, const int16_t *b, uint32_t pairs,
                    const char *label)
{
    uint32_t i;

    for (i = 0u; i < (2u * pairs); i++)
    {
        if (a[i] != b[i])
        {
            fprintf(stderr,
                    "  %s: sample %lu differs (%d != %d)\n", label,
                    (unsigned long)i, (int)a[i], (int)b[i]);
            return 0;
        }
    }
    return 1;
}

static int read_file(const char *path, uint8_t *buf, uint32_t cap,
                     uint32_t *len)
{
    FILE *fp = fopen(path, "rb");
    size_t got;

    if (fp == 0)
    {
        return 0;
    }
    got = fread(buf, 1, cap - 1u, fp);
    fclose(fp);
    if (got == 0u)
    {
        return 0;
    }
    *len = (uint32_t)got;
    return 1;
}

/* --- the per-format cases ---------------------------------------------- */
/* Each file is decoded twice with each window: once as the definition, once
 * through the chain. The definition and the chain output are compared, and the
 * two definitions are compared with each other so the window itself cannot be
 * hiding a disagreement. */
static int check_format(const decoder_ops *ops, const char *dir,
                        const char *name, uint32_t rate)
{
    char path[512];
    uint32_t len = 0u;
    uint32_t ref_pairs = 0u;
    uint32_t ref2_pairs = 0u;
    uint32_t out_pairs = 0u;
    chain_run run;

    if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path))
    {
        return 1;
    }
    if (read_file(path, s_file, MAX_FILE, &len) == 0)
    {
        fprintf(stderr, "  chain: missing corpus file %s\n", path);
        return 1;
    }

    CHECK(decode_plain(ops, s_file, len, SMALL_WINDOW, s_ref, MAX_PAIRS,
                       &ref_pairs) == ops->done);
    CHECK(ref_pairs > 0u);
    CHECK(ref_pairs <= MAX_PAIRS);

    CHECK(decode_plain(ops, s_file, len, len, s_ref2, MAX_PAIRS,
                       &ref2_pairs) == ops->done);
    CHECK_EQ(ref2_pairs, ref_pairs);
    CHECK(same_pcm(s_ref, s_ref2, ref_pairs, "the two decode windows"));

    CHECK(run_once(ops, s_file, len, SMALL_WINDOW, rate, ref_pairs,
                   2048u, 1, s_out, &out_pairs, &run));
    CHECK_EQ(out_pairs, ref_pairs);
    CHECK(same_pcm(s_out, s_ref, ref_pairs, "the small-window chain"));
    CHECK(stages_untouched(&run));
    CHECK_EQ(run.c.drains, run.c.publishes);

    CHECK(run_once(ops, s_file, len, len, rate, ref_pairs, 2048u, 1, s_out,
                   &out_pairs, &run));
    CHECK_EQ(out_pairs, ref_pairs);
    CHECK(same_pcm(s_out, s_ref, ref_pairs, "the whole-file chain"));
    CHECK(stages_untouched(&run));
    CHECK_EQ(run.c.drains, run.c.publishes);

    /* A comparison that cannot fail is not evidence (§14.12). One sample is
     * altered and the comparison is required to see it. */
    s_out[17] = (int16_t)(s_out[17] ^ 1);
    CHECK(memcmp(s_out, s_ref, (size_t)ref_pairs * 4u) != 0);
    s_out[17] = (int16_t)(s_out[17] ^ 1);

    printf("  %s: %lu pairs, windows %u and %lu bytes, chain exact\n",
           ops->name, (unsigned long)ref_pairs, (unsigned)SMALL_WINDOW,
           (unsigned long)len);
    return 0;
}

static int test_flac(void)
{
    CHECK(check_format(&OPS_den_flac, "build/audio/flac_corpus",
                       "lpc_stereo.flac", DEN_AUDIO_EQ_RATE_44100) == 0);
    CHECK(check_format(&OPS_den_flac, "build/audio/flac_corpus",
                       "rate48k_stereo.flac", DEN_AUDIO_EQ_RATE_48000) == 0);
    return 0;
}

static int test_alac(void)
{
    CHECK(check_format(&OPS_den_alac, "build/audio/alac_corpus",
                       "long_stereo.m4a", DEN_AUDIO_EQ_RATE_44100) == 0);
    return 0;
}

static int test_wav(void)
{
    /* Mono, because the decoder duplicates its sample into both slots and the
     * chain must not care (§11.6: the DAC always sees interleaved pairs). */
    CHECK(check_format(&OPS_den_wav, "build/audio/wav_corpus",
                       "tone_mono.wav", DEN_AUDIO_EQ_RATE_44100) == 0);
    return 0;
}

static int test_aiff(void)
{
    CHECK(check_format(&OPS_den_aiff, "build/audio/aiff_corpus",
                       "tone_mono.aiff", DEN_AUDIO_EQ_RATE_44100) == 0);
    return 0;
}

static int test_mp3(void)
{
    CHECK(check_format(&OPS_den_mp3, "build/audio/mp3_corpus",
                       "cbr128_stereo.mp3", DEN_AUDIO_EQ_RATE_44100) == 0);
    /* The file with no LAME/Xing timing. §11.8 says the person then gets the
     * encoder's padding as the honest silence it is; the chain may neither
     * remove it nor add to it, so the drained ring must still equal the
     * decoder's own output sample for sample. */
    CHECK(check_format(&OPS_den_mp3, "build/audio/mp3_corpus",
                       "notiming_cbr.mp3", DEN_AUDIO_EQ_RATE_44100) == 0);
    return 0;
}

static int test_aac(void)
{
    CHECK(check_format(&OPS_den_aac, "build/audio/aac_corpus",
                       "m4a_stereo_44_128.m4a",
                       DEN_AUDIO_EQ_RATE_44100) == 0);
    return 0;
}

/* --- §11.8: the seam between three formats ----------------------------- */
typedef struct
{
    const decoder_ops *ops;
    const char        *dir;
    const char        *name;
} track_spec;

static int test_gapless_three_formats(void)
{
    static const track_spec tracks[3] = {
        { &OPS_den_flac, "build/audio/flac_corpus", "lpc_stereo.flac" },
        { &OPS_den_mp3, "build/audio/mp3_corpus", "cbr128_stereo.mp3" },
        { &OPS_den_aac, "build/audio/aac_corpus", "m4a_stereo_44_128.m4a" }
    };
    /* One size puts both seams exactly on chunk edges; the other puts both
     * inside a chunk. 630 pairs is 1,260 int16; 256 pairs is 512 int16. */
    static const uint32_t chunks[2] = { 1260u, 512u };
    uint32_t counts[3];
    uint32_t total = 0u;
    uint32_t i;
    uint32_t r;

    for (i = 0u; i < 3u; i++)
    {
        char path[512];
        uint32_t len = 0u;

        if (snprintf(path, sizeof(path), "%s/%s", tracks[i].dir,
                     tracks[i].name) >= (int)sizeof(path))
        {
            return 1;
        }
        if (read_file(path, s_file, MAX_FILE, &len) == 0)
        {
            fprintf(stderr, "  chain: missing corpus file %s\n", path);
            return 1;
        }
        if (decode_plain(tracks[i].ops, s_file, len, len,
                         s_expect + (2u * total), MAX_PAIRS - total,
                         &counts[i]) != tracks[i].ops->done)
        {
            return 1;
        }
        CHECK(counts[i] > 0u);
        total += counts[i];
        CHECK(total <= MAX_PAIRS);
    }

    for (r = 0u; r < 2u; r++)
    {
        chain_run run;
        uint32_t offset = 0u;

        memset(&run, 0, sizeof(run));
        CHECK(den_audio_eq_init(&run.eq, DEN_AUDIO_EQ_RATE_44100) == 1);
        CHECK(den_audio_eq_set_enabled(&run.eq, 0u) == 1);
        CHECK(chain_init(&run.c, chunks[r], s_out, MAX_SAMPLES) == 1);

        for (i = 0u; i < 3u; i++)
        {
            char path[512];
            uint32_t len = 0u;

            if (snprintf(path, sizeof(path), "%s/%s", tracks[i].dir,
                         tracks[i].name) >= (int)sizeof(path))
            {
                return 1;
            }
            if (read_file(path, s_file, MAX_FILE, &len) == 0)
            {
                return 1;
            }
            run.c.seam_at = 2u * offset;
            if (run_track(&run, tracks[i].ops, s_file, len, len, counts[i],
                          0) == 0)
            {
                return 1;
            }
            offset += counts[i];
        }
        CHECK(chain_finish(&run.c) == 1);

        CHECK_EQ(run.c.out_samples, 2u * total);
        CHECK(same_pcm(s_out, s_expect, total, "the three-track seam"));
        CHECK(stages_untouched(&run));
        CHECK_EQ(run.c.drains, run.c.publishes);

        /* The seam was handed to the ring unflushed: no drain between tracks,
         * so a chunk may contain the tail of one and the head of the next. */
        if (chunks[r] == 512u)
        {
            CHECK_EQ(run.c.seam_in_chunk, 1);
        }
        else
        {
            CHECK_EQ((2u * counts[0]) % chunks[r], 0u);
            CHECK_EQ((2u * (counts[0] + counts[1])) % chunks[r], 0u);
            CHECK_EQ(run.c.seam_in_chunk, 0);
        }

        /* The boundary itself, named rather than implied by the full compare:
         * the last sample of one track is its own last sample, and the next
         * output sample is the next track's first. No frame between them. */
        CHECK_EQ(run.c.out_samples, 2u * (counts[0] + counts[1] + counts[2]));
        {
            const uint32_t seam_a = 2u * counts[0];
            const uint32_t seam_b = 2u * (counts[0] + counts[1]);

            CHECK_EQ(s_out[seam_a - 1u], s_expect[seam_a - 1u]);
            CHECK_EQ(s_out[seam_a], s_expect[seam_a]);
            CHECK_EQ(s_out[seam_b - 1u], s_expect[seam_b - 1u]);
            CHECK_EQ(s_out[seam_b], s_expect[seam_b]);
        }

        CHECK(run.c.drains > 0u);
    }

    printf("  gapless: %lu pairs = %lu + %lu + %lu, no inserted frame\n",
           (unsigned long)total, (unsigned long)counts[0],
           (unsigned long)counts[1], (unsigned long)counts[2]);
    return 0;
}

/* --- §11.13: the slice, and the bound one feed call may not pass -------- */
static int test_slice_bound(void)
{
    static const track_spec tracks[6] = {
        { &OPS_den_flac, "build/audio/flac_corpus", "block_4608.flac" },
        { &OPS_den_alac, "build/audio/alac_corpus", "long_stereo.m4a" },
        { &OPS_den_wav, "build/audio/wav_corpus", "tone_mono.wav" },
        { &OPS_den_aiff, "build/audio/aiff_corpus", "tone_mono.aiff" },
        { &OPS_den_mp3, "build/audio/mp3_corpus", "cbr128_stereo.mp3" },
        { &OPS_den_aac, "build/audio/aac_corpus", "m4a_stereo_44_128.m4a" }
    };
    uint32_t counts[6];
    uint32_t observed[6];
    uint32_t cycle = 0u;
    uint32_t total;
    uint32_t i;
    uint32_t pass;
    chain_run run;

    for (i = 0u; i < 6u; i++)
    {
        char path[512];
        uint32_t len = 0u;

        observed[i] = 0u;
        if (snprintf(path, sizeof(path), "%s/%s", tracks[i].dir,
                     tracks[i].name) >= (int)sizeof(path))
        {
            return 1;
        }
        if (read_file(path, s_file, MAX_FILE, &len) == 0)
        {
            fprintf(stderr, "  chain: missing corpus file %s\n", path);
            return 1;
        }
        if (decode_plain(tracks[i].ops, s_file, len, len,
                         s_expect + (2u * cycle), MAX_PAIRS - cycle,
                         &counts[i]) != tracks[i].ops->done)
        {
            return 1;
        }
        CHECK(counts[i] > 0u);
        cycle += counts[i];
        CHECK(cycle <= MAX_PAIRS);
    }

    /* Eighteen tracks, three cycles, one chain. The reference is the cycle
     * twice more, and the chain must produce it with the ring drained every
     * slice. */
    CHECK((cycle * 3u) <= MAX_PAIRS);
    for (pass = 0u; pass < 2u; pass++)
    {
        memcpy(s_expect + (2u * cycle * (pass + 1u)), s_expect,
               (size_t)cycle * 4u);
    }
    total = cycle * 3u;

    memset(&run, 0, sizeof(run));
    CHECK(den_audio_eq_init(&run.eq, DEN_AUDIO_EQ_RATE_44100) == 1);
    CHECK(den_audio_eq_set_enabled(&run.eq, 0u) == 1);
    CHECK(chain_init(&run.c, 2048u, s_out, MAX_SAMPLES) == 1);

    for (pass = 0u; pass < 3u; pass++)
    {
        for (i = 0u; i < 6u; i++)
        {
            char path[512];
            uint32_t len = 0u;

            if (snprintf(path, sizeof(path), "%s/%s", tracks[i].dir,
                         tracks[i].name) >= (int)sizeof(path))
            {
                return 1;
            }
            if (read_file(path, s_file, MAX_FILE, &len) == 0)
            {
                return 1;
            }
            if (run_track(&run, tracks[i].ops, s_file, len, len, counts[i],
                          1) == 0)
            {
                return 1;
            }
            if (run.max_feed_pairs > observed[i])
            {
                observed[i] = run.max_feed_pairs;
            }
        }
    }
    CHECK(chain_finish(&run.c) == 1);

    CHECK_EQ(run.c.out_samples, 2u * total);
    CHECK(same_pcm(s_out, s_expect, total, "the eighteen-track slice run"));
    CHECK(stages_untouched(&run));
    CHECK_EQ(run.c.drains, run.c.publishes);

    for (i = 0u; i < 6u; i++)
    {
        CHECK(observed[i] <= tracks[i].ops->max_pairs);
    }
    /* block_4608 is the corpus's largest frame, so this one is a measured
     * equality and not an inequality that could hide a smaller decoder. */
    CHECK_EQ(observed[0], DEN_FLAC_MAX_BLOCK);

    /* Drained every slice, the producer never had to wait. A stall here would
     * mean the ring, not the decoder, was the limit on the slice's schedule. */
    CHECK_EQ(run.c.stalls, 0u);

    printf("  slice: %lu pairs, %lu feed calls, %lu drains, %lu stalls\n",
           (unsigned long)total, (unsigned long)run.feed_calls,
           (unsigned long)run.c.drains, (unsigned long)run.c.stalls);
    printf("  slice: bound per feed call: flac %lu, alac %lu, wav %lu, "
           "aiff %lu, mp3 %lu, aac %lu pairs\n",
           (unsigned long)observed[0], (unsigned long)observed[1],
           (unsigned long)observed[2], (unsigned long)observed[3],
           (unsigned long)observed[4], (unsigned long)observed[5]);
    return 0;
}

/* --- §11.13: one unit per feed, and the caller drains before feeding ----- */
/* A staged unit is the one piece of state a feed must never overwrite: the ring
 * has not taken it yet, so a second feed would either drop samples or stage a
 * second unit over the first. The contract is den_decode.h's: consume nothing
 * and return the base refusal. All six are checked, because the rule is one
 * sentence rather than six. */
static int test_staged_drain_first(void)
{
    static const track_spec tracks[6] = {
        { &OPS_den_flac, "build/audio/flac_corpus", "lpc_stereo.flac" },
        { &OPS_den_alac, "build/audio/alac_corpus", "tone_stereo.m4a" },
        { &OPS_den_wav, "build/audio/wav_corpus", "tone_mono.wav" },
        { &OPS_den_aiff, "build/audio/aiff_corpus", "tone_mono.aiff" },
        { &OPS_den_mp3, "build/audio/mp3_corpus", "cbr128_stereo.mp3" },
        { &OPS_den_aac, "build/audio/aac_corpus", "m4a_stereo_44_128.m4a" }
    };
    static decoder_storage probe;
    static int16_t block[2u * DEN_AUDIO_DRIVE_MAX_PAIRS];
    uint32_t i;

    for (i = 0u; i < 6u; i++)
    {
        const decoder_ops *ops = tracks[i].ops;
        char path[512];
        uint32_t len = 0u;
        uint32_t w_start = 0u;
        uint32_t w_len;
        uint32_t consumed = 0u;
        uint32_t called_finish = 0u;
        uint32_t guard = 0u;
        uint32_t pairs = 0u;
        int32_t st;

        if (snprintf(path, sizeof(path), "%s/%s", tracks[i].dir,
                     tracks[i].name) >= (int)sizeof(path))
        {
            return 1;
        }
        if (read_file(path, s_file, MAX_FILE, &len) == 0)
        {
            fprintf(stderr, "  chain: missing corpus file %s\n", path);
            return 1;
        }
        ops->init(&probe);
        w_len = len;

        for (;;)
        {
            if (guard++ > 200000u)
            {
                fprintf(stderr, "  chain: %s never staged a unit\n", ops->name);
                return 1;
            }
            st = ops->feed(&probe, s_file + w_start, w_len, &consumed);
            if (consumed > w_len)
            {
                return 1;
            }
            w_start += consumed;
            w_len -= consumed;
            if (ops->staged(&probe) != 0)
            {
                break;
            }
            if (st == DEN_DEC_MORE)
            {
                if (called_finish != 0u)
                {
                    fprintf(stderr, "  chain: %s asked for more after finish\n",
                            ops->name);
                    return 1;
                }
                if ((w_start + w_len) >= len)
                {
                    ops->finish(&probe);
                    called_finish = 1u;
                }
                w_len = len - w_start;
                continue;
            }
            if (st == DEN_DEC_OK)
            {
                if (consumed == 0u)
                {
                    fprintf(stderr, "  chain: %s spun without a unit\n",
                            ops->name);
                    return 1;
                }
                continue;
            }
            fprintf(stderr, "  chain: %s ended with status %d before a unit\n",
                    ops->name, (int)st);
            return 1;
        }

        st = ops->feed(&probe, s_file + w_start, w_len, &consumed);
        if (st != DEN_DEC_STAGED)
        {
            fprintf(stderr, "  chain: %s fed over a staged unit, status %d "
                            "(wanted DEN_DEC_STAGED %d)\n",
                    ops->name, (int)st, (int)DEN_DEC_STAGED);
            return 1;
        }
        CHECK_EQ(consumed, 0u);
        CHECK(ops->staged(&probe) != 0);

        CHECK_EQ(ops->pull(&probe, block, ops->max_pairs, &pairs), 1);
        CHECK(pairs > 0u);
        while (ops->staged(&probe) != 0)
        {
            CHECK_EQ(ops->pull(&probe, block, ops->max_pairs, &pairs), 1);
        }
    }

    printf("  staged: six feeds refused while a unit waited\n");
    return 0;
}

/* --- the driver's own bound --------------------------------------------- */
/* The driver's block buffer is DEN_AUDIO_DRIVE_MAX_PAIRS pairs. A row that
 * declares a larger unit is refused before the decoder is even started; if
 * this test ever returns something else, the buffer is smaller than the row
 * and the pull below would write past it. */
static int test_drive_refuses_an_oversized_row(void)
{
    decoder_ops row = OPS_den_flac;
    sink_ops sink;
    plain_sink plain;

    row.max_pairs = DEN_AUDIO_DRIVE_MAX_PAIRS + 1u;
    sink.frame = plain_frame;
    sink.slice = 0;
    plain.out = s_out;
    plain.pairs = 0u;
    plain.cap = MAX_PAIRS;
    CHECK_EQ(drive(&row, s_file, 1u, 1u, &sink, &plain, 0, 0), DRIVE_BOUND);
    CHECK_EQ(plain.pairs, 0u);
    return 0;
}

/* --- the case list ----------------------------------------------------- */
static const struct den_test_case s_cases[] = {
    { "flac bit-exact", test_flac },
    { "alac bit-exact", test_alac },
    { "wav bit-exact", test_wav },
    { "aiff bit-exact", test_aiff },
    { "mp3 bit-exact", test_mp3 },
    { "aac bit-exact", test_aac },
    { "gapless three formats", test_gapless_three_formats },
    { "slice bound", test_slice_bound },
    { "driver refuses an oversized row", test_drive_refuses_an_oversized_row },
    { "staged unit refuses the feed", test_staged_drain_first }
};

int main(void)
{
    return den_test_run("audio chain",
                        s_cases,
                        (int)(sizeof(s_cases) / sizeof(s_cases[0])));
}
