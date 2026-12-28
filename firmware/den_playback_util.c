/* den_playback_util.c — the playback family's shared integer helpers.
 *
 * The shift/subtract divide the -nostdlib image needs (§1.2: no __aeabi_uidiv),
 * the chunk clock with its fractional carry, the wall clock in milliseconds,
 * and the bounded text formatters every playback module publishes through.
 * Kept free of den_playback_bridge.h so every sibling can include it. */

#include "den_playback_util.h"
#include <stddef.h>
#include "den_time.h"

/* --- the divide the image does not have ---------------------------------
 *
 * `/` on a runtime divisor is `__aeabi_uidiv` under `-nostdlib`, and §1.2
 * refuses it. Two ratios need one (chunk milliseconds and a progress byte), so
 * the division is written here as the shift/subtract the helper would be. The
 * remainder is 64-bit so a shift cannot wrap; there is no multiply helper and
 * no call into libgcc.
 */

uint32_t den_playback_udiv64(uint64_t numerator, uint32_t denominator)
{
    uint64_t quotient = 0u;
    uint64_t remainder = 0u;
    uint32_t i;

    if (denominator == 0u)
        return 0u;
    for (i = 0u; i < 64u; ++i)
    {
        remainder = (remainder << 1) | (numerator >> 63);
        numerator <<= 1;
        quotient <<= 1;
        if (remainder >= (uint64_t)denominator)
        {
            remainder -= (uint64_t)denominator;
            quotient |= 1u;
        }
    }
    return (quotient > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)quotient;
}

/* One chunk's milliseconds with the fractional carry kept: pairs * 1000 /
 * rate truncates, so the remainder (`ms_rem_acc`, always < rate) is added
 * to the next chunk instead of lost. The division is den_playback_udiv64, the same
 * shift/subtract helper the file already uses — a runtime `/` here would
 * be __aeabi_uidiv in the -nostdlib image (§1.2). */

uint32_t den_playback_chunk_ms(uint32_t *rem_acc, uint32_t pairs,
                               uint32_t rate)
{
    uint64_t total;
    uint32_t ms;

    if (rate == 0u)
        return 0u;
    total = (uint64_t)*rem_acc + ((uint64_t)pairs * 1000u);
    ms = den_playback_udiv64(total, rate);
    *rem_acc = (uint32_t)(total - ((uint64_t)ms * (uint64_t)rate));
    return ms;
}

/* Wall clock in milliseconds, through the file's own divide (a runtime `/`
 * would be __aeabi_uidiv in the -nostdlib image). */

uint32_t den_playback_now_ms(void)
{
    return den_playback_udiv64((uint64_t)(uint32_t)den_time_now(), 1000u);
}

void den_playback_text(char *out, uint32_t capacity, const char *text)
{
    uint32_t i = 0u;

    if ((out == NULL) || (capacity == 0u))
        return;
    if (text != NULL)
    {
        while ((i + 1u < capacity) && (text[i] != '\0'))
        {
            out[i] = text[i];
            ++i;
        }
    }
    out[i] = '\0';
}

/* Write `value` in decimal at `out`, most significant digit first, bounded by
 * `capacity` (the NUL always fits). Returns the digits written. The
 * reverse-digit loop this family repeated in four formatters lives here once. */
uint32_t den_playback_decimal(char *out, uint32_t capacity, uint32_t value)
{
    char digits[10];
    uint32_t count = 0u;
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return 0u;
    do
    {
        digits[count] = (char)('0' + (char)(value % 10u));
        ++count;
        value /= 10u;
    } while ((value != 0u) && (count < (uint32_t)sizeof digits));
    for (i = count; (i > 0u) && (at + 1u < capacity); ++at)
    {
        --i;
        out[at] = digits[i];
    }
    out[at] = '\0';
    return at;
}

/* "m:ss" from milliseconds. Constant divisors; no helper. */
void den_playback_time(char *out, uint32_t capacity, uint32_t ms)
{
    uint32_t minutes = ms / 60000u;
    uint32_t seconds = (ms / 1000u) % 60u;
    uint32_t at;

    if ((out == NULL) || (capacity == 0u))
        return;
    at = den_playback_decimal(out, capacity, minutes);
    if (at + 3u < capacity)
    {
        out[at] = ':';
        out[at + 1u] = (char)('0' + (char)(seconds / 10u));
        out[at + 2u] = (char)('0' + (char)(seconds % 10u));
        at += 3u;
    }
    out[at] = '\0';
}

/* "n of m" — two small decimals and the word between them. */
void den_playback_track_of(char *out, uint32_t capacity, uint32_t n, uint32_t m)
{
    uint32_t at;

    if ((out == NULL) || (capacity == 0u))
        return;
    at = den_playback_decimal(out, capacity, n);
    if (at + 4u < capacity)
    {
        out[at] = ' ';
        out[at + 1u] = 'o';
        out[at + 2u] = 'f';
        out[at + 3u] = ' ';
        at += 4u;
    }
    at += den_playback_decimal(out + at, capacity - at, m);
}
