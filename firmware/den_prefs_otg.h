/* den_prefs_otg.h — the persistent On-the-Go playlist. */
#ifndef DEN_PREFS_OTG_H_INCLUDED
#define DEN_PREFS_OTG_H_INCLUDED

#include "den_prefs.h"

#define DEN_PREFS_KEY_OTG 1u
#define DEN_PREFS_OTG_MAX_TRACKS 120u
#define DEN_PREFS_OTG_HEADER_BYTES 8u
#define DEN_PREFS_OTG_VERSION 1u

typedef struct den_prefs_otg
{
    uint64_t hashes[DEN_PREFS_OTG_MAX_TRACKS];
    uint16_t count;
} den_prefs_otg;

/* Type 10, key 1. At offsets 0, 4 and 6 are a u32 version, u16 count
 * and u16 reserved zero. The following count u64 hashes are in play order.
 * All fields are little-endian. A missing record is an empty list. */
den_err den_prefs_load_otg(den_prefs *prefs, den_prefs_otg *out);
den_err den_prefs_save_otg(den_prefs *prefs, const den_prefs_otg *list);

#endif /* DEN_PREFS_OTG_H_INCLUDED */
