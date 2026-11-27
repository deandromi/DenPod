/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * mp3_ref.c — the oracle for the MP3 port, not a second decoder in the tree.
 *
 * mp3_corpus.py downloads Rockbox's libmad at the pinned commit, applies the
 * one documented build-setting patch to global.h, and compiles this harness
 * against it. The harness drives libmad exactly the way Rockbox's mpa.c does:
 * a whole-file buffer with the eight guard bytes, mad_frame_decode in a loop,
 * and mad_synth_frame for every frame that decoded. The int16 handoff is the
 * one Rockbox's DSP performs (sample_output: round at bit 12, clip to 16
 * bits), because that is the sample the device's decoder path produces.
 *
 * Its output is therefore "what this upstream says", and test_mp3.c compares
 * den_mp3's output against it sample for sample. Nothing here is linked into
 * the firmware.
 *
 * usage: mp3_ref <in.mp3> <out.pcm>
 *   out.pcm is interleaved int16 L,R (mono duplicated in both slots).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codeclib.h"
#include "mad.h"

static int16_t clip16(int32_t sample)
{
    if (sample > 32767)
    {
        return 32767;
    }
    if (sample < -32768)
    {
        return -32768;
    }
    return (int16_t)sample;
}

int main(int argc, char **argv)
{
    FILE *in;
    FILE *out;
    unsigned char *buffer;
    long length;
    size_t i;
    unsigned long frames = 0;
    unsigned long errors = 0;
    static struct mad_stream stream;
    static struct mad_frame frame;
    static struct mad_synth synth;
    static unsigned char main_data[MAD_BUFFER_MDLEN];
    static mad_fixed_t sbsample[2][36][32];
    static mad_fixed_t overlap[2][32][18];

    if (argc != 3)
    {
        fprintf(stderr, "usage: %s in.mp3 out.pcm\n", argv[0]);
        return 2;
    }

    in = fopen(argv[1], "rb");
    if (in == 0)
    {
        perror(argv[1]);
        return 2;
    }
    if (fseek(in, 0, SEEK_END) != 0)
    {
        return 2;
    }
    length = ftell(in);
    if (length < 0)
    {
        return 2;
    }
    if (fseek(in, 0, SEEK_SET) != 0)
    {
        return 2;
    }
    buffer = (unsigned char *)malloc((size_t)length + 16u);
    if (buffer == 0)
    {
        return 2;
    }
    if (fread(buffer, 1, (size_t)length, in) != (size_t)length)
    {
        return 2;
    }
    fclose(in);
    memset(buffer + length, 0, 16);

    out = fopen(argv[2], "wb");
    if (out == 0)
    {
        perror(argv[2]);
        return 2;
    }

    /* Rockbox's single-core shape: one subband buffer for both pointers. */
    memset(&stream, 0, sizeof(stream));
    memset(&frame, 0, sizeof(frame));
    memset(&synth, 0, sizeof(synth));
    memset(main_data, 0, sizeof(main_data));
    memset(sbsample, 0, sizeof(sbsample));
    memset(overlap, 0, sizeof(overlap));
    frame.sbsample = &sbsample;
    frame.sbsample_prev = &sbsample;
    frame.overlap = &overlap;
    stream.main_data = &main_data;
    mad_stream_init(&stream);
    mad_frame_init(&frame);
    mad_synth_init(&synth);

    mad_stream_buffer(&stream, buffer, (unsigned long)length + MAD_BUFFER_GUARD);

    for (;;)
    {
        if (mad_frame_decode(&frame, &stream) != 0)
        {
            if (stream.error == MAD_ERROR_BUFLEN)
            {
                break;
            }
            if (MAD_RECOVERABLE(stream.error))
            {
                errors++;
                if (stream.this_frame != 0 &&
                    stream.this_frame >= buffer + length)
                {
                    break; /* the scan past the last frame, not damage */
                }
                continue;
            }
            fprintf(stderr, "mp3_ref: unrecoverable: %s\n",
                    mad_stream_errorstr(&stream));
            break;
        }
        frames++;
        mad_synth_frame(&synth, &frame);
        for (i = 0; i < synth.pcm.length; ++i)
        {
            int16_t pair[2];

            pair[0] = clip16((synth.pcm.samples[0][i] + (1L << 12)) >> 13);
            pair[1] = (synth.pcm.channels == 1)
                          ? pair[0]
                          : clip16((synth.pcm.samples[1][i] + (1L << 12)) >> 13);
            if (fwrite(pair, sizeof(pair), 1u, out) != 1u)
            {
                return 2;
            }
        }
    }

    fclose(out);
    fprintf(stderr, "mp3_ref: %lu frames, %lu recoverable, %ld bytes\n",
            frames, errors, length);
    return 0;
}
