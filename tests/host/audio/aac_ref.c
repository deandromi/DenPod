/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * aac_ref.c — the host oracle for den_aac's corpus, built from the pinned
 * Rockbox libfaad (lib/rbcodec/codecs/libfaad/ at the commit named in
 * aac_corpus.py).
 *
 * The oracle is the rule the port is held to: a port proves itself against
 * its own upstream. This harness reads a packet file written by
 * aac_corpus.py — an AudioSpecificConfig and a list of raw_data_blocks, the
 * same packets den_m4a or the ADTS walk hands to den_aac — decodes each one,
 * and writes interleaved 16-bit stereo PCM with exactly the conversion
 * den_aac_pull performs. It also writes a map of frame status, so the corpus
 * can say which packets the upstream refused and where the surviving output
 * reconverges.
 *
 * Host-only tooling: it may use stdio, malloc and the host libc. None of that
 * is device code.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "common.h"
#include "structs.h"
#include "decoder.h"

static uint32_t rd32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16(FILE *f, int16_t v)
{
    unsigned char b[2];

    b[0] = (unsigned char)((uint16_t)v & 0xffu);
    b[1] = (unsigned char)(((uint16_t)v >> 8) & 0xffu);
    fwrite(b, 1, 2, f);
}

static int16_t to_pcm(real_t value)
{
    int32_t tmp = value;

    if (tmp >= 0)
    {
        tmp += (1 << (REAL_BITS - 1));
        if (tmp >= REAL_CONST(32767))
        {
            tmp = REAL_CONST(32767);
        }
    }
    else
    {
        tmp += -(1 << (REAL_BITS - 1));
        if (tmp <= REAL_CONST(-32768))
        {
            tmp = REAL_CONST(-32768);
        }
    }
    return (int16_t)(tmp >> REAL_BITS);
}

int main(int argc, char **argv)
{
    FILE *in;
    FILE *out;
    FILE *map;
    unsigned char *all;
    long len;
    uint32_t pos;
    uint32_t config_len;
    uint32_t packets;
    uint32_t i;
    unsigned char *config;
    NeAACDecHandle dec;
    NeAACDecConfigurationPtr conf;
    NeAACDecFrameInfo info;
    uint32_t rate = 0;
    unsigned char channels = 0;

    if (argc != 4)
    {
        fprintf(stderr, "usage: %s in.pkt out.pcm out.map\n", argv[0]);
        return 2;
    }
    in = fopen(argv[1], "rb");
    if (in == 0)
    {
        perror(argv[1]);
        return 1;
    }
    fseek(in, 0, SEEK_END);
    len = ftell(in);
    fseek(in, 0, SEEK_SET);
    all = (unsigned char *)malloc((size_t)len);
    if (all == 0)
    {
        return 1;
    }
    if (fread(all, 1, (size_t)len, in) != (size_t)len)
    {
        return 1;
    }
    fclose(in);
    if ((len < 20) || (memcmp(all, "DENAAC1\0", 8) != 0))
    {
        fprintf(stderr, "bad packet file\n");
        return 1;
    }
    pos = 8;
    config_len = rd32(all + pos);
    pos += 4;
    if ((config_len > 64u) || ((pos + config_len) > (uint32_t)len))
    {
        return 1;
    }
    config = all + pos;
    pos += config_len;
    packets = rd32(all + pos);
    pos += 4;

    dec = NeAACDecOpen();
    if (dec == 0)
    {
        return 1;
    }
    conf = NeAACDecGetCurrentConfiguration(dec);
    conf->defObjectType = 2u;
    conf->outputFormat = FAAD_FMT_16BIT;
    NeAACDecSetConfiguration(dec, conf);
    if (NeAACDecInit2(dec, config, config_len, &rate, &channels) != 0)
    {
        fprintf(stderr, "init failed\n");
        return 1;
    }

    out = fopen(argv[2], "wb");
    map = fopen(argv[3], "w");
    if ((out == 0) || (map == 0))
    {
        return 1;
    }
    fprintf(map, "rate %u channels %u frames %u\n", rate, channels, packets);

    for (i = 0; i < packets; i++)
    {
        uint32_t size;
        void *ret;
        uint32_t ch;
        uint32_t s;
        uint32_t frame_len;

        if ((pos + 4u) > (uint32_t)len)
        {
            return 1;
        }
        size = rd32(all + pos);
        pos += 4;
        if ((pos + size) > (uint32_t)len)
        {
            return 1;
        }
        memset(&info, 0, sizeof(info));
        ret = NeAACDecDecode(dec, &info, all + pos, size);
        pos += size;
        frame_len = dec->frameLength;
        if ((ret == 0) || (info.error > 0u))
        {
            fprintf(map, "frame %u size %u status bad error %u\n",
                    i, size, info.error);
            continue;
        }
        fprintf(map, "frame %u size %u status ok samples %u channels %u "
                     "rate %u\n",
                i, size, frame_len * info.channels, info.channels,
                info.samplerate);
        for (s = 0; s < frame_len; s++)
        {
            for (ch = 0; ch < 2u; ch++)
            {
                uint32_t src = (ch < info.channels) ? ch : 0u;

                wr16(out, to_pcm(dec->time_out[src][s]));
            }
        }
    }
    fclose(out);
    fclose(map);
    free(all);
    return 0;
}
