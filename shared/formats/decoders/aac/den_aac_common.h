#ifndef DEN_AAC_COMMON_H
#define DEN_AAC_COMMON_H

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_aac_common.h — the compile-time shape of the carried LC decoder.
 *
 * Upstream common.h carries every profile and platform switch at once. This
 * tree carries one: fixed point, AAC-LC, no SBR/PS/DRM/MAIN/SSR/LTP/LD and
 * no error resilience. The files that implemented those profiles are not in
 * this directory at all, and the guards that selected them are resolved
 * before the code reaches the compiler.
 *
 * `DIV_R` is the one division upstream performs in a carried sample path
 * (pns.c's noise scale). §1.2 and §11.4 refuse a divide helper, so it is
 * replaced by an exact shift-subtract quotient, defined in den_aac.c.
 */

#include <stdint.h>

#define INLINE inline
#define ALIGN
#define MEM_ALIGN_ATTR
#define ICONST_ATTR
#define IBSS_ATTR
#define ICODE_ATTR
#define ICODE_ATTR_FAAD_LARGE_IRAM
#define ICONST_ATTR_FAAD_LARGE_IRAM
#define IBSS_ATTR_FAAD_LARGE_IRAM
#define IBSS_ATTR_FAAD_XLR
#define FAAD_STATIC_ALLOC

#define FIXED_POINT
#define BIG_IQ_TABLE

#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif

#include "den_aac_fixed.h"

/* common.c */
uint8_t get_sr_index(const uint32_t samplerate);
uint8_t max_pred_sfb(const uint8_t sr_index);
uint8_t max_tns_sfb(const uint8_t sr_index, const uint8_t object_type,
                    const uint8_t is_short);
uint32_t get_sample_rate(const uint8_t sr_index);
int8_t can_decode_ot(const uint8_t object_type);
uint32_t random_int(void);
void den_aac_random_reset(void);
void den_aac_reset_elements(void);

#define BS_LOG2 0
#define BS_CLZ 1
#define BS_SHORT 2
#define BS_0_0 4
unsigned int den_aac_bs_generic(unsigned int v, int mode);
#define bs_generic den_aac_bs_generic
#define wl_min_lzc(x) bs_generic((x), BS_LOG2 | BS_0_0)

#ifdef FIXED_POINT
#define LOG2_MIN_INF REAL_CONST(-10000)
int32_t log2_int(uint32_t val);
int32_t log2_fix(uint32_t val);
uint32_t pow2_int(real_t val);
uint32_t pow2_fix(real_t val);
#define DIV_R(A, B) den_aac_div_r((A), (B))
real_t den_aac_div_r(real_t numerator, real_t denominator);
#endif

typedef real_t complex_t[2];
#define RE(A) A[0]
#define IM(A) A[1]

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_PI_2
#define M_PI_2 1.57079632679489661923
#endif

#endif /* DEN_AAC_COMMON_H */
