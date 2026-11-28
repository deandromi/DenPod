/* den_boot_info.h — what the bootloader hands the firmware, and from whom.
 *
 * §12.15's ABI is four rules about how a call is shaped; this is the one call that
 * crosses between the two programs. The firmware is started with a pointer to this
 * and nothing else, which is §12.15's "no hidden context pointer except where it is
 * the only argument" taken literally.
 *
 * Why a page and not four arguments: the firmware needs to know not only where it
 * was loaded but **whether it was verified, by which key, and which slot it came
 * from**. A firmware that cannot tell whether it was verified is a firmware that
 * will one day be started by something else and behave as though it had been.
 *
 * The page is a fixed 128-byte block with explicit little-endian fields, not a
 * struct laid over a buffer: the two programs are compiled from one source today
 * (§12.14) and this way they do not have to be.
 */
#ifndef DEN_BOOT_INFO_H
#define DEN_BOOT_INFO_H

#include <stdint.h>

#include "den_boot_types.h"

#define DEN_BOOT_INFO_BYTES 128u
#define DEN_BOOT_INFO_MAGIC "DENPINFO"
#define DEN_BOOT_INFO_VERSION 1u

typedef struct den_boot_info {
    uint32_t board_id;          /* whose hardware this is */
    uint32_t slot;              /* which of the two slots it came from */
    uint32_t load_address;
    uint32_t image_length;
    uint16_t key_id;            /* which key verified it — §10.4 has exactly one */
    uint8_t  verified;          /* 1 only when every check of §10.3 passed */
    uint8_t  reserved0;
    uint8_t  image_sha256[32];  /* the digest that was checked, not one recomputed */
    uint32_t state_generation;  /* which boot state record authorised the start */
    uint32_t last_reason;       /* the last refusal, as den_refusal, 0 when none */
} den_boot_info;

/* Fills a page for a start that is about to happen. `verified` is set from the
 * argument, so a caller cannot accidentally hand over a page that claims more. */
void den_boot_info_build(den_boot_info *info, uint32_t board_id, uint32_t slot,
                         uint32_t load_address, uint32_t image_length,
                         const uint8_t image_sha256[32], uint16_t key_id,
                         uint8_t verified, uint32_t state_generation, uint32_t last_reason);

/* Writes the wire form: 128 bytes of little-endian fields with their CRC. Returns
 * DEN_REFUSE_ARGUMENT only when a pointer is missing; the block's size is the type,
 * so there is no size for the caller to get wrong. */
den_refusal den_boot_info_encode(const den_boot_info *info, uint8_t block[DEN_BOOT_INFO_BYTES]);

/* Reads the wire form and refuses a page this build did not write: wrong magic,
 * wrong version, wrong length, a failed CRC, or `verified` not being 0 or 1. */
den_refusal den_boot_info_decode(const uint8_t block[DEN_BOOT_INFO_BYTES], den_boot_info *info);

#endif /* DEN_BOOT_INFO_H */
