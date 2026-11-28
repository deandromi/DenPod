#ifndef DEN_AAC_MDCT_H
#define DEN_AAC_MDCT_H

/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * den_aac_mdct.h — the fixed-point IMDCT/FFT seam, generic C path.
 *
 * Upstream mdct.h selects ARM smull or ColdFire MAC bodies. Only the
 * portable body is carried (§13.4's list is closed); the arithmetic is the
 * same 64-bit product shifted right by 31.
 */

#include "den_aac_fft.h"

void ff_imdct_calc(unsigned int nbits, fixed32 *output, const fixed32 *input);
void ff_imdct_half(unsigned int nbits, fixed32 *output, const fixed32 *input);

static inline fixed32 fixmul32b(fixed32 x, fixed32 y)
{
    fixed64 temp;

    temp = x;
    temp *= y;
    temp >>= 31; /* 16+31-16 = 31 bits */

    return (fixed32)temp;
}

static inline void CMUL(fixed32 *pre, fixed32 *pim,
                        fixed32 are, fixed32 aim,
                        fixed32 bre, fixed32 bim)
{
    fixed32 _aref = are;
    fixed32 _aimf = aim;
    fixed32 _bref = bre;
    fixed32 _bimf = bim;
    fixed32 _r1 = fixmul32b(_bref, _aref);
    fixed32 _r2 = fixmul32b(_bimf, _aimf);
    fixed32 _r3 = fixmul32b(_bref, _aimf);
    fixed32 _r4 = fixmul32b(_bimf, _aref);

    *pre = _r1 - _r2;
    *pim = _r3 + _r4;
}

#endif /* DEN_AAC_MDCT_H */
