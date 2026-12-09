#ifndef DEN_AAC_FIXED_H
#define DEN_AAC_FIXED_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_aac_fixed.h — FAAD2's fixed-point real arithmetic, generic C path.
 *
 * Upstream fixed.h selects one of three bodies: ColdFire MAC assembly, ARM
 * smull assembly, or the portable 64-bit expressions. §13.4's list is closed
 * and the MP3 landing already paid for carrying dead platform blocks, so
 * only the portable body is here. The pinned ARM compiler turns each 64-bit
 * product into SMULL; the result is the same integer that the assembly
 * returned, which is what the oracle (built with the same portable body)
 * compares against.
 */

#define COEF_BITS 28
#define COEF_PRECISION (1 << COEF_BITS)
#define REAL_BITS 14 /* the fixed-point SBR ceiling; LC uses 14 */
#define REAL_PRECISION (1 << REAL_BITS)

/* FRAC is the fractional only part of the fixed-point number [0.0..1.0) */
#define FRAC_SIZE 32
#define FRAC_BITS 31
#define FRAC_PRECISION ((uint32_t)(1 << FRAC_BITS))
#define FRAC_MAX 0x7FFFFFFF

typedef int32_t real_t;

#define FIX_CONST(A, PRECISION) \
    (((A) >= 0) ? ((real_t)((A) * (PRECISION) + 0.5)) \
                : ((real_t)((A) * (PRECISION) - 0.5)))
#define REAL_CONST(A) FIX_CONST((A), (REAL_PRECISION))
#define COEF_CONST(A) FIX_CONST((A), (COEF_PRECISION))
#define FRAC_CONST(A) \
    (((A) == 1.00) ? ((real_t)FRAC_MAX) : FIX_CONST((A), (FRAC_PRECISION)))

#define Q2_BITS 22
#define Q2_PRECISION (1 << Q2_BITS)
#define Q2_CONST(A) FIX_CONST((A), (Q2_PRECISION))

/* multiply with real shift */
#define MUL_R(A, B) \
    (real_t)(((int64_t)(A) * (int64_t)(B) + (1 << (REAL_BITS - 1))) >> REAL_BITS)
/* multiply with coef shift */
#define MUL_C(A, B) \
    (real_t)(((int64_t)(A) * (int64_t)(B) + (1 << (COEF_BITS - 1))) >> COEF_BITS)
/* multiply with fractional shift */
#define _MulHigh(A, B) \
    (real_t)(((int64_t)(A) * (int64_t)(B) + (1 << (FRAC_SIZE - 1))) >> FRAC_SIZE)
#define MUL_F(A, B) \
    (real_t)(((int64_t)(A) * (int64_t)(B) + (1 << (FRAC_BITS - 1))) >> FRAC_BITS)
#define MUL_Q2(A, B) \
    (real_t)(((int64_t)(A) * (int64_t)(B) + (1 << (Q2_BITS - 1))) >> Q2_BITS)
#define MUL_C_RS(A, B) MUL_C(A, B)

/* Complex multiplication */
static INLINE void ComplexMult(real_t *y1, real_t *y2,
                               real_t x1, real_t x2,
                               real_t c1, real_t c2)
{
    uint32_t re = (uint32_t)(_MulHigh(x1, c1) + _MulHigh(x2, c2));
    uint32_t im = (uint32_t)(_MulHigh(x2, c1) - _MulHigh(x1, c2));
    *y1 = (real_t)(re << (FRAC_SIZE - FRAC_BITS));
    *y2 = (real_t)(im << (FRAC_SIZE - FRAC_BITS));
}

#endif /* DEN_AAC_FIXED_H */
