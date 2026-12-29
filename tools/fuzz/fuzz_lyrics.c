/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * fuzz_lyrics.c — the timed LRC lyrics parser
 * (den_library_bridge_parse_lrc in firmware/den_library_lyrics.c) and the
 * UTF-8 text measurement functions (den_ui_type_width, den_ui_type_width_n,
 * den_ui_type_fit, den_ui_type_ink, den_ui_type_width_tracked in
 * shared/ui/den_ui_type.c) behind LLVMFuzzerTestOneInput.
 *
 * The LRC parser walks the input line by line, parses up to four [mm:ss.xx]
 * tags per line, trims surrounding whitespace and inserts each timed line
 * into the bridge's sorted lyric table (96 lines x 96 bytes). Hostile input
 * includes malformed timestamps, embedded NULs, CRLF/LF/CR line endings, a
 * UTF-8 BOM, over-long lines and more tags than the parser accepts.
 *
 * The same bytes are then fed to the UTF-8 text layer as a NUL-terminated
 * string: width measurement, pixel-width truncation (den_ui_type_fit) and
 * ink bounding box (den_ui_type_ink) all decode UTF-8 through ui_utf8 and
 * ui_resolve_glyph, which handle overlong forms, surrogate halves, truncated
 * tails, combining marks and Latin-1 composition.
 *
 * The bridge is a static zeroed instance — the parser only touches the
 * lyric fields. The six font atlases are stubbed with one minimal const
 * font (space, '?', 'A', 'a', '~', U+FFFD): the UTF-8 decoder and the
 * missing-glyph fallback are the code under test, not the glyph shapes.
 * den_library_text_copy is stubbed with a bounded copy; every other external
 * in den_library_lyrics.c and den_ui_type.c is dead-stripped at link time
 * because the harness never calls the functions that reference them.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_fuzz_common.h"
#include "den_library_lyrics.h"
#include "den_ui_type.h"

#define FUZZ_TEXT_CAP 4096u

/* --- stub: the bridge's bounded text copy --------------------------------- */

void den_library_text_copy(char *out, uint32_t capacity, const char *text)
{
    uint32_t i = 0u;

    if (capacity == 0u)
    {
        return;
    }
    while ((i + 1u < capacity) && (text[i] != '\0'))
    {
        out[i] = text[i];
        ++i;
    }
    out[i] = '\0';
}

/* --- stub font atlases -----------------------------------------------------
 * One minimal font shared by all six styles. Glyphs are sorted by code
 * point for the binary search; any code point not listed falls back to '?'.
 * The bitmap is zero — ink measurement reports empty, which is fine: the
 * UTF-8 decode, compose and fallback paths are what this harness exercises.
 */

#define FUZZ_GLYPH_W 6u
#define FUZZ_GLYPH_H 8u
#define FUZZ_GLYPH_STRIDE ((FUZZ_GLYPH_W + 1u) >> 1)
#define FUZZ_GLYPH_BYTES (FUZZ_GLYPH_STRIDE * FUZZ_GLYPH_H)

static const den_ui_glyph s_glyphs[] = {
    { 0x20u, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 4u, 0u * FUZZ_GLYPH_BYTES },
    { 0x3Fu, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 6u, 1u * FUZZ_GLYPH_BYTES },
    { 0x41u, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 6u, 2u * FUZZ_GLYPH_BYTES },
    { 0x61u, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 6u, 3u * FUZZ_GLYPH_BYTES },
    { 0x7Eu, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 6u, 4u * FUZZ_GLYPH_BYTES },
    { 0xFFFDu, FUZZ_GLYPH_W, FUZZ_GLYPH_H, 0, 0, 6u, 5u * FUZZ_GLYPH_BYTES },
};

static const uint8_t s_bits[6u * FUZZ_GLYPH_BYTES] = { 0 };

#define FUZZ_FONT_INIT { 12u, 14u, 10u, 8u, 6u, \
    (uint16_t)(sizeof s_glyphs / sizeof s_glyphs[0]), s_glyphs, s_bits }

const den_ui_font den_ui_font_display = FUZZ_FONT_INIT;
const den_ui_font den_ui_font_name = FUZZ_FONT_INIT;
const den_ui_font den_ui_font_info = FUZZ_FONT_INIT;
const den_ui_font den_ui_font_body = FUZZ_FONT_INIT;
const den_ui_font den_ui_font_meta = FUZZ_FONT_INIT;
const den_ui_font den_ui_font_track = FUZZ_FONT_INIT;

/* --- the harness ---------------------------------------------------------- */

static den_library_bridge s_bridge;
static char s_text[FUZZ_TEXT_CAP];
static int s_bridge_ready;

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    size_t n;
    int32_t bearing = 0;

    /* The bridge is 4.76 MB; clear it once. den_library_bridge_parse_lrc
     * resets lyric_count itself at entry and only reads lyric slots below
     * lyric_count, so stale bytes in the arrays are never observed. */
    if (!s_bridge_ready)
    {
        memset(&s_bridge, 0, sizeof s_bridge);
        s_bridge_ready = 1;
    }

    /* Pass 1: the LRC parser over the raw bytes. */
    (void)den_library_bridge_parse_lrc(&s_bridge, (const char *)data, size);

    /* Pass 2: the UTF-8 text layer over the same bytes as a C string. */
    if (size == 0u)
    {
        return 0;
    }
    n = (size < sizeof s_text - 1u) ? size : sizeof s_text - 1u;
    memcpy(s_text, data, n);
    s_text[n] = '\0';

    (void)den_ui_type_width_n(DEN_UI_BODY, s_text, n);
    (void)den_ui_type_width(DEN_UI_BODY, s_text);
    (void)den_ui_type_fit(DEN_UI_BODY, s_text, 320u);
    (void)den_ui_type_fit(DEN_UI_BODY, s_text, 0u);
    (void)den_ui_type_ink(DEN_UI_BODY, s_text, &bearing);
    (void)den_ui_type_width_tracked(DEN_UI_META, s_text, 2u);
    return 0;
}
