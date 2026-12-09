/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * §11.3, on the table rather than on a volume: the comparison is the one the
 * filesystem uses, so the cases are the ones that differ in the library people
 * actually have — case, composed versus decomposed accents, ignorable
 * characters.
 */
#include "den_hfs_unicode.h"

#include "test_support.h"

#include <string.h>

static void units_of(const char *utf8, uint8_t *units, size_t *count)
{
    size_t length = strlen(utf8);
    CHECK_EQ(den_hfs_utf8_to_utf16be(utf8, length, units, 512, count),
             DEN_HFS_OK);
}

static int compare_text(const char *a, const char *b)
{
    uint8_t left[512];
    uint8_t right[512];
    uint8_t left_normal[512];
    uint8_t right_normal[512];
    size_t left_units = 0;
    size_t right_units = 0;
    size_t left_normal_units = 0;
    size_t right_normal_units = 0;

    units_of(a, left, &left_units);
    units_of(b, right, &right_units);
    CHECK_EQ(den_hfs_unicode_normalize_name(left, left_units, left_normal,
                                            sizeof(left_normal),
                                            &left_normal_units),
             DEN_HFS_OK);
    CHECK_EQ(den_hfs_unicode_normalize_name(right, right_units, right_normal,
                                            sizeof(right_normal),
                                            &right_normal_units),
             DEN_HFS_OK);
    return den_hfs_fast_unicode_compare(left_normal, left_normal_units,
                                        right_normal, right_normal_units);
}

int main(void)
{
    /* Case folding, which is the whole reason a byte compare is not enough. */
    CHECK_EQ(compare_text("abc", "ABC"), 0);
    CHECK_EQ(compare_text("Café.flac", "CAFÉ.FLAC"), 0);

    /* Composed and decomposed are the same name after normalization. */
    CHECK_EQ(compare_text("Caf\u00e9", "Cafe\u0301"), 0);
    CHECK_EQ(compare_text("\u00c5ngstr\u00f6m", "A\u030angstro\u0308m"), 0);

    /* Order: lower sorts first, and the order is stable across case. */
    CHECK(compare_text("a", "b") < 0);
    CHECK(compare_text("b", "a") > 0);
    CHECK(compare_text("Album 01", "Album 02") < 0);

    /* An ignorable format control changes nothing. */
    CHECK_EQ(compare_text("song", "so\u200eng"), 0);

    /* Length is the tie-break a binary search needs; equal text, not equal
     * lengths cannot happen after normalization, so the shorter prefix sorts
     * first. */
    CHECK(compare_text("ab", "abc") < 0);

    /* UTF-8 to UTF-16 and back is the identity for text HFS+ accepts. */
    {
        const char *names[] = { "plain.mp3", "Caf\u00e9 del Mar.flac",
                                "\u00c5ngstr\u00f6m.flac", "\u65e5\u672c\u8a9e" };
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
            uint8_t units[512];
            size_t count = 0;
            char back[1024];
            units_of(names[i], units, &count);
            CHECK_EQ(den_hfs_utf16be_to_utf8(units, count, back, sizeof(back)),
                     DEN_HFS_OK);
            CHECK(strcmp(back, names[i]) == 0);
        }
    }

    /* What has to be refused: NUL, a bare surrogate, overlong UTF-8. */
    {
        uint8_t units[16];
        size_t count = 0;
        const char nul[] = { 'a', (char)0xc0, (char)0x80, '\0' };
        CHECK(den_hfs_utf8_to_utf16be(nul, 3, units, sizeof(units), &count) !=
              DEN_HFS_OK);
        const char *bad = "\xed\xa0\x80";
        CHECK(den_hfs_utf8_to_utf16be(bad, 3, units, sizeof(units), &count) !=
              DEN_HFS_OK);
        const char *truncated = "\xc3";
        CHECK(den_hfs_utf8_to_utf16be(truncated, 1, units, sizeof(units),
                                      &count) != DEN_HFS_OK);
    }

    /* The generated table: 256 high-byte blocks, so 2816 entries, and U+0041
     * folds to 'a' rather than to itself. */
    CHECK_EQ(den_hfs_unicode_fold_table[0] != 0, 1);
    {
        uint32_t high = 'A' >> 8;
        uint16_t offset = den_hfs_unicode_fold_table[high];
        CHECK(offset != 0);
        CHECK_EQ(den_hfs_unicode_fold_table[offset + ('A' & 0xff)], 'a');
    }

    /* Unicode 3.2 decompositions, TN1150 composed exclusions and CCC=220. */
    CHECK_EQ(compare_text("\xc7\xb8", "N\xcc\x80"), 0);       /* U+01F8 */
    CHECK_EQ(compare_text("\xc8\x98", "S\xcc\xa6"), 0);       /* U+0218 */
    CHECK_EQ(compare_text("\xd0\x80", "\xd0\x95\xcc\x80"), 0); /* U+0400 */
    CHECK_EQ(compare_text("\xcc\x81\xcd\x87", "\xcd\x87\xcc\x81"), 0); /* U+0347 CCC 220 */
    {
        uint8_t units[16], norm[16];
        size_t u = 0, n = 0;
        units_of("\xe0\xa6\xb0", units, &u); /* U+09B0 stays composed */
        CHECK_EQ(den_hfs_unicode_normalize_name(units, u, norm, sizeof(norm), &n), DEN_HFS_OK);
        CHECK_EQ(n, 1u);
        units_of("\xe0\xb8\xb3", units, &u); /* U+0E33 stays composed */
        CHECK_EQ(den_hfs_unicode_normalize_name(units, u, norm, sizeof(norm), &n), DEN_HFS_OK);
        CHECK_EQ(n, 1u);

        /* Single-pass escaped decode & clean/escaped flag. */
        const uint8_t clean_be[] = { 0x00, 'o', 0x00, 'k' };
        const uint8_t nul_be[] = { 0x00, 'a', 0x00, 0x00, 0x00, 'b' };
        char utf8[32];
        uint8_t escaped = 1;
        CHECK_EQ(den_hfs_utf16be_to_utf8_check(clean_be, 2, utf8, sizeof(utf8), &escaped), DEN_HFS_OK);
        CHECK_EQ(escaped, 0);
        CHECK(strcmp(utf8, "ok") == 0);
        CHECK_EQ(den_hfs_utf16be_to_utf8_check(nul_be, 3, utf8, sizeof(utf8), &escaped), DEN_HFS_OK);
        CHECK_EQ(escaped, 1);
        CHECK(strcmp(utf8, "a\xe2\x90\x80" "b") == 0);
    }

    return test_finish("hfsplus/unicode");
}
