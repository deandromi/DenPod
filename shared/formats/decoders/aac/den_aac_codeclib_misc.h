#ifndef DEN_AAC_CODECLIB_MISC_H
#define DEN_AAC_CODECLIB_MISC_H

/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * den_aac_codeclib_misc.h — Tremor's fixed-point multiply helpers, with the
 * type-punning unions replaced by arithmetic. §13.6 refuses unions for type
 * punning; the results are bit-identical:
 *
 *   MULT32(x,y)          bits 32..63 of the 64-bit product
 *   MULT31(x,y)          bits 31..62
 *   MULT31_SHIFT15(x,y)  bits 15..46
 *   MULT31_SHIFT16(x,y)  bits 16..47
 */

#include <stdint.h>

static inline int32_t MULT32(int32_t x, int32_t y)
{
    return (int32_t)((uint64_t)((int64_t)x * (int64_t)y) >> 32);
}

static inline int32_t MULT31(int32_t x, int32_t y)
{
    /* Bits 31..62 of the product. MULT32 can be negative, and a signed left
     * shift of a negative value is undefined in C99; the unsigned shift is
     * defined modulo 2^32 and the cast returns the same two's-complement
     * bits, i.e. MULT32(x, y) * 2. */
    return (int32_t)((uint32_t)MULT32(x, y) << 1);
}

static inline int32_t MULT31_SHIFT15(int32_t x, int32_t y)
{
    return (int32_t)((uint64_t)((int64_t)x * (int64_t)y) >> 15);
}

static inline int32_t MULT31_SHIFT16(int32_t x, int32_t y)
{
    return (int32_t)((uint64_t)((int64_t)x * (int64_t)y) >> 16);
}

#define XPROD32(_a, _b, _t, _v, _x, _y)     \
    { (_x) = MULT32(_a, _t) + MULT32(_b, _v); \
      (_y) = MULT32(_b, _t) - MULT32(_a, _v); }

static inline void XPROD31(int32_t a, int32_t b, int32_t t, int32_t v,
                           int32_t *x, int32_t *y)
{
    *x = MULT31(a, t) + MULT31(b, v);
    *y = MULT31(b, t) - MULT31(a, v);
}

static inline void XNPROD31(int32_t a, int32_t b, int32_t t, int32_t v,
                            int32_t *x, int32_t *y)
{
    *x = MULT31(a, t) - MULT31(b, v);
    *y = MULT31(b, t) + MULT31(a, v);
}

#define XPROD31_R(_a, _b, _t, _v, _x, _y) \
    { _x = MULT31(_a, _t) + MULT31(_b, _v); \
      _y = MULT31(_b, _t) - MULT31(_a, _v); }

#define XNPROD31_R(_a, _b, _t, _v, _x, _y) \
    { _x = MULT31(_a, _t) - MULT31(_b, _v); \
      _y = MULT31(_b, _t) + MULT31(_a, _v); }

static inline void vect_add(int32_t *x, const int32_t *y, int n)
{
    while (n > 0)
    {
        *x++ += *y++;
        n--;
    }
}

static inline void vect_copy(int32_t *x, const int32_t *y, int n)
{
    while (n > 0)
    {
        *x++ = *y++;
        n--;
    }
}

static inline void vect_mult_fw(int32_t *data, const int32_t *window, int n)
{
    while (n > 0)
    {
        *data = MULT31(*data, *window);
        data++;
        window++;
        n--;
    }
}

static inline void vect_mult_bw(int32_t *data, const int32_t *window, int n)
{
    while (n > 0)
    {
        *data = MULT31(*data, *window);
        data++;
        window--;
        n--;
    }
}

static inline int32_t VFLOAT_MULT(int32_t a, int32_t ap,
                                  int32_t b, int32_t bp, int32_t *p)
{
    if (a && b)
    {
        *p = ap + bp + 32;
        return MULT32(a, b);
    }
    return 0;
}

static inline int32_t VFLOAT_ADD(int32_t a, int32_t ap,
                                 int32_t b, int32_t bp, int32_t *p)
{
    if (!a)
    {
        *p = bp;
        return b;
    }
    if (!b)
    {
        *p = ap;
        return a;
    }

    if (ap > bp)
    {
        int shift = ap - bp + 1;
        *p = ap + 1;
        a >>= 1;
        if (shift < 32)
        {
            b = (b + (1 << (shift - 1))) >> shift;
        }
        else
        {
            b = 0;
        }
    }
    else
    {
        int shift = bp - ap + 1;
        *p = bp + 1;
        b >>= 1;
        if (shift < 32)
        {
            a = (a + (1 << (shift - 1))) >> shift;
        }
        else
        {
            a = 0;
        }
    }

    a += b;
    if ((((uint32_t)a & 0xc0000000u) == 0xc0000000u) ||
        (((uint32_t)a & 0xc0000000u) == 0u))
    {
        a <<= 1;
        (*p)--;
    }
    return a;
}

#endif /* DEN_AAC_CODECLIB_MISC_H */
