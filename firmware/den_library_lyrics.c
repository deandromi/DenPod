#include "den_library_lyrics.h"

void den_library_bridge_set_lrc_reader(den_library_bridge *bridge,
                                       den_library_lrc_read_fn fn,
                                       void *context)
{
    if (bridge == NULL)
        return;
    bridge->lrc_read = fn;
    bridge->lrc_context = context;
}

static int lb_parse_u32_digits(const char *s, size_t max_len, size_t *pos,
                               uint32_t *out, uint32_t *digits)
{
    uint32_t v = 0u;
    uint32_t n = 0u;

    while ((*pos < max_len) && (s[*pos] >= '0') && (s[*pos] <= '9'))
    {
        if (n < 6u)
        {
            v = (v * 10u) + (uint32_t)(s[*pos] - '0');
        }
        n++;
        (*pos)++;
    }
    if (n == 0u)
        return 0;
    *out = v;
    *digits = n;
    return 1;
}

static int lb_parse_lrc_tag(const char *s, size_t len, size_t *pos,
                            uint32_t *out_ms)
{
    size_t p = *pos;
    uint32_t mins = 0u;
    uint32_t secs = 0u;
    uint32_t frac = 0u;
    uint32_t nd = 0u;
    uint32_t frac_ms = 0u;

    if ((p >= len) || (s[p] != '['))
        return 0;
    p++;
    if (!lb_parse_u32_digits(s, len, &p, &mins, &nd))
        return 0;
    if ((p >= len) || (s[p] != ':'))
        return 0;
    p++;
    if (!lb_parse_u32_digits(s, len, &p, &secs, &nd))
        return 0;
    if ((p < len) && ((s[p] == '.') || (s[p] == ':')))
    {
        p++;
        if (!lb_parse_u32_digits(s, len, &p, &frac, &nd))
            return 0;
        if (nd == 1u)
            frac_ms = frac * 100u;
        else if (nd == 2u)
            frac_ms = frac * 10u;
        else
            frac_ms = (nd == 3u) ? frac : 0u;
    }
    if ((p >= len) || (s[p] != ']'))
        return 0;
    p++;
    *pos = p;
    *out_ms = ((mins * 60u) + secs) * 1000u + frac_ms;
    return 1;
}

static void lb_insert_lyric(den_library_bridge *b, uint32_t ms,
                            const char *text, size_t tlen)
{
    uint32_t pos;
    uint32_t i;

    if (b->lyric_count >= DEN_LIBRARY_LYRIC_LINES_MAX)
        return;
    pos = b->lyric_count;
    while ((pos > 0u) && (b->lyric_times_ms[pos - 1u] > ms))
    {
        pos--;
    }
    for (i = b->lyric_count; i > pos; --i)
    {
        b->lyric_times_ms[i] = b->lyric_times_ms[i - 1u];
        den_library_text_copy(b->lyric_lines[i], DEN_LIBRARY_LYRIC_LINE_BYTES,
                b->lyric_lines[i - 1u]);
    }
    b->lyric_times_ms[pos] = ms;
    {
        size_t n = (tlen < (size_t)(DEN_LIBRARY_LYRIC_LINE_BYTES - 1u))
                       ? tlen
                       : (size_t)(DEN_LIBRARY_LYRIC_LINE_BYTES - 1u);
        size_t k;

        for (k = 0u; k < n; ++k)
            b->lyric_lines[pos][k] = text[k];
        b->lyric_lines[pos][n] = '\0';
    }
    b->lyric_count++;
}

int den_library_bridge_parse_lrc(den_library_bridge *bridge, const char *data,
                                 size_t length)
{
    size_t pos = 0u;
    uint32_t i;

    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    bridge->lyric_count = 0u;
    if ((data == NULL) || (length == 0u))
        return DEN_OK;

    if ((length >= 3u) && ((uint8_t)data[0] == 0xEFu)
        && ((uint8_t)data[1] == 0xBBu) && ((uint8_t)data[2] == 0xBFu))
    {
        pos = 3u;
    }

    while (pos < length)
    {
        size_t line_end = pos;
        uint32_t tag_ms[4];
        uint32_t tag_count = 0u;
        size_t scan_p = pos;

        while ((line_end < length) && (data[line_end] != '\n')
               && (data[line_end] != '\r'))
        {
            line_end++;
        }

        while ((tag_count < 4u)
               && lb_parse_lrc_tag(data, line_end, &scan_p,
                                   &tag_ms[tag_count]))
        {
            tag_count++;
        }

        if (tag_count > 0u)
        {
            size_t tstart = scan_p;
            size_t tend = line_end;
            uint32_t t;

            while ((tstart < tend)
                   && ((data[tstart] == ' ') || (data[tstart] == '\t')))
                tstart++;
            while ((tend > tstart)
                   && ((data[tend - 1u] == ' ') || (data[tend - 1u] == '\t')))
                tend--;
            if (tend > tstart)
            {
                for (t = 0u; t < tag_count; ++t)
                {
                    lb_insert_lyric(bridge, tag_ms[t], &data[tstart],
                                    tend - tstart);
                }
            }
        }

        pos = line_end;
        while ((pos < length)
               && ((data[pos] == '\r') || (data[pos] == '\n')))
        {
            pos++;
        }
    }

    for (i = 0u; i < bridge->lyric_count; ++i)
    {
        bridge->lyric_ptrs[i] = bridge->lyric_lines[i];
    }
    return DEN_OK;
}

int den_library_bridge_load_lrc(den_library_bridge *bridge,
                                den_model_track track)
{
    /* The indexed path keeps its 512-byte strict limit; the extra five bytes
     * hold a replacement .lrc extension without a second path-sized array. */
    char lrc_path[517];
    uint32_t last_dot = 0u;
    uint32_t last_slash = 0u;
    uint32_t i = 0u;
    size_t got = 0u;

    if (bridge == NULL)
        return DEN_ERR_ARGUMENT;
    bridge->lyric_count = 0u;
    if ((bridge->open == 0u) || (track == DEN_MODEL_TRACK_NONE))
        return -1;
    if (den_model_library_path(&bridge->library, track, lrc_path, 512u)
        != DEN_MODEL_LIBRARY_OK)
        return -1;

    while (lrc_path[i] != '\0')
    {
        if (lrc_path[i] == '/')
            last_slash = i + 1u;
        if (lrc_path[i] == '.')
            last_dot = i;
        ++i;
    }
    if (last_dot > last_slash)
        i = last_dot;
    lrc_path[i] = '.';
    lrc_path[i + 1u] = 'l';
    lrc_path[i + 2u] = 'r';
    lrc_path[i + 3u] = 'c';
    lrc_path[i + 4u] = '\0';

    if (bridge->lrc_read != NULL)
    {
        if (bridge->lrc_read(bridge->lrc_context, lrc_path, bridge->lrc_scratch,
                             sizeof bridge->lrc_scratch, &got)
            != 0)
        {
            return -1;
        }
    }
    else if (bridge->has_filesystem != 0u)
    {
        if (den_library_bridge_hfs_path_open(bridge, lrc_path, &bridge->aux_file)
            != DEN_HFS_OK)
        {
            return -1;
        }
        {
            size_t want =
                (bridge->aux_file.size < (uint64_t)sizeof bridge->lrc_scratch)
                    ? (size_t)bridge->aux_file.size
                    : sizeof bridge->lrc_scratch;
            if (den_hfs_file_read(&bridge->aux_file, 0u, bridge->lrc_scratch,
                                  want, &got)
                != DEN_HFS_OK)
            {
                return -1;
            }
        }
    }
    else
    {
        return -1;
    }
    return den_library_bridge_parse_lrc(bridge, bridge->lrc_scratch, got);
}
