/* den_records.h — the boot partition's fixed records, and the two masters on it.
 *
 * §9.6 gives the boot partition fixed records and no filesystem: a header, a
 * manifest, two image slots and a boot state. §10.2 adds the part that gets
 * discovered with a dead device in your hand: **the bootloader itself does not live
 * in these records.** It lives in Apple's image slot, in Apple's format, because
 * that is where Apple's first stage looks. So the partition has two layouts with
 * two masters, and the header below is the only place that knows about both:
 *
 *   written by    read by            layout
 *   companion     Apple's stage      Apple's        (reached over DFU)
 *   companion     this bootloader    ours           (reached over USB)
 *
 * Everything is little-endian, field by field, at fixed offsets. Nothing here is
 * read by casting a struct at a buffer: §13.6 refuses type punning, and a packed
 * struct on a 32-bit ARM is the other way to get a byte you did not expect.
 *
 * Checksums. Two, with two jobs:
 *
 *   - `crc32c` catches a torn or corrupt record. It is not a security check.
 *   - `signature` is the ed25519 signature over the whole manifest block with the
 *     crc field and the signature field zeroed.
 *
 * Each check is "zero your own field and hash the rest", so neither is circular.
 */
#ifndef DEN_RECORDS_H
#define DEN_RECORDS_H

#include <stdint.h>

#include "den_boot_types.h"
#include "den_sector_io.h"

#define DEN_SECTOR_BYTES 512u

/* Where the record area starts, in sectors from the beginning of the boot partition.
 * PROVISIONAL. §1.5 says what Apple's first stage requires of the image it loads is
 * unknown, so nothing can be *derived* here; 8 MiB is chosen because §1.4 measured
 * every reference image at or below 110,920 bytes, which leaves the whole of
 * Apple's slot clear by two orders of magnitude. The first device experiment that
 * settles §1.5 replaces this number. */
#define DEN_RECORDS_SECTOR 0x00004000u

/* Sector offsets inside the record area. */
#define DEN_SEC_HEADER 0u
#define DEN_SEC_MANIFEST0 1u
#define DEN_SEC_MANIFEST1 2u
#define DEN_SEC_STATE0 3u
#define DEN_SEC_STATE1 4u
#define DEN_SEC_IMAGE0 256u
#define DEN_SEC_IMAGE1 16640u   /* 256 + 16384 */

/* PROVISIONAL: §12.8 calls the code region "the image the loader accepts" and marks
 * it bounded rather than measured. 8 MiB per slot is what that bound is taken to be
 * until the map's real numbers exist; the check that enforces it is den_verify_slot,
 * so replacing the number is a one-line change in one place. */
#define DEN_IMAGE_MAX_BYTES 0x00800000u
#define DEN_IMAGE_MAX_SECTORS (DEN_IMAGE_MAX_BYTES / DEN_SECTOR_BYTES)

#define DEN_MANIFEST_MAGIC "DENPMANI"
#define DEN_HEADER_MAGIC "DENPBOOT"
#define DEN_STATE_MAGIC "DENPSTAT"
#define DEN_RECORD_FORMAT_VERSION 1u

/* Slot states, §10.5. Stored as uint16_t, checked against this enumeration by the
 * record layer so a value that is not one of the four is a refusal and not a guess. */
typedef enum den_slot_state {
    DEN_SLOT_EMPTY = 0,
    DEN_SLOT_TRYING = 1,
    DEN_SLOT_GOOD = 2,
    DEN_SLOT_FAILED = 3
} den_slot_state;

/* The boot partition header: magic, format version, board, checksum rules. */
typedef struct den_boot_header {
    uint16_t format_version;
    uint32_t board_id;
    uint32_t flags;
    uint32_t apple_checksum;     /* §10.2 — computed either way */
    uint64_t apple_sector;       /* where Apple's image slot begins, from the partition */
    uint32_t apple_bytes;        /* how long the bootloader image in it is */
    uint32_t image_capacity;     /* bytes per slot, must equal DEN_IMAGE_MAX_BYTES */
} den_boot_header;

/* The manifest: the signed description of the installed image. */
typedef struct den_manifest {
    uint16_t format_version;
    uint16_t slot;
    uint32_t board_id;
    uint32_t load_address;
    uint32_t image_length;
    uint64_t image_sector;       /* absolute, from the start of the boot partition */
    uint16_t key_id;             /* a label, never a selector: §10.4 has one key */
    uint8_t  image_sha256[32];
    uint8_t  signature[64];
    uint32_t crc32c;
} den_manifest;

/* The most starts an unproven image may record before §10.5 marks it failed. This
 * is the range of `attempts[]`: state_is_coherent refuses a larger value, because
 * a fourth start means the counter was not written by this code. */
#define DEN_BOOT_ATTEMPTS_MAX 3u

/* The boot state, one copy of it. §14.8 case 2 is why there are two copies.
 *
 * This is the *persisted* value and nothing else. Which sector it came from, and
 * whether one was found at all, are properties of a read rather than of the state,
 * and they live in den_boot_state_cache below. Mixing the two is how a failed
 * write leaves memory claiming a state the disk does not hold. */
typedef struct den_boot_state {
    uint32_t generation;         /* monotonic; the newest valid copy wins */
    uint32_t active_slot;
    uint16_t slot_state[2];
    uint16_t attempts[2];        /* starts since the last promotion, <= DEN_BOOT_ATTEMPTS_MAX */
    uint32_t last_reason;        /* den_refusal of the last refusal, 0 when none */
} den_boot_state;

/* Where the in-memory copy of the state lives, and whether there is one. The writer
 * commits this only after a write has landed and read back, so it can never point
 * at a sector that does not hold the state it names. */
typedef struct den_boot_state_cache {
    uint8_t copy;                /* the sector the state came from or was written to */
    uint8_t loaded;              /* 0 when nothing valid was found */
} den_boot_state_cache;

/* --- the wire layout ----------------------------------------------------
 *
 * Every record is one 512-byte sector, little-endian field by field. The offsets
 * below are the format: the companion writes these records too (§9.1, §7.3), and
 * it must read them here rather than re-derive them from den_records.c. Nothing
 * in this tree reads a record by casting a struct at a buffer (§13.6).
 *
 *   offset  width  header          manifest         boot state
 *   0       8      magic           magic            magic
 *   8       2      format version  format version   format version
 *   10      2      —               slot             —
 *   12      4      board id        board id         generation
 *   16      4      flags           load address     active slot
 *   20      4      apple checksum  image length     slot states (2 x u16)
 *   24      8      apple sector    image sector     attempts (2 x u16)
 *   32      4      apple bytes     key id (2)       last reason
 *   36      4      image capacity  —                —
 *   36      32     —               image SHA-256    —
 *   68      64     —               signature        —
 *   508     4      CRC-32C         CRC-32C          CRC-32C
 *
 * The signed manifest is the block with the signature and CRC fields zero; its CRC
 * is the block with only its own field zero. Both are "zero your own field and
 * hash the rest", so neither is circular.
 */
#define DEN_RECORD_MAGIC_AT 0u
#define DEN_RECORD_VERSION_AT 8u
#define DEN_RECORD_CRC_AT 508u

#define DEN_HEADER_BOARD_AT 12u
#define DEN_HEADER_FLAGS_AT 16u
#define DEN_HEADER_APPLE_CHECKSUM_AT 20u
#define DEN_HEADER_APPLE_SECTOR_AT 24u
#define DEN_HEADER_APPLE_BYTES_AT 32u
#define DEN_HEADER_CAPACITY_AT 36u

#define DEN_MANIFEST_SLOT_AT 10u
#define DEN_MANIFEST_BOARD_AT 12u
#define DEN_MANIFEST_LOAD_AT 16u
#define DEN_MANIFEST_LENGTH_AT 20u
#define DEN_MANIFEST_IMAGE_SECTOR_AT 24u
#define DEN_MANIFEST_KEY_ID_AT 32u
#define DEN_MANIFEST_SHA256_AT 36u
#define DEN_MANIFEST_SIGNATURE_AT 68u

#define DEN_STATE_GENERATION_AT 12u
#define DEN_STATE_ACTIVE_AT 16u
#define DEN_STATE_SLOT_STATE_AT 20u
#define DEN_STATE_ATTEMPTS_AT 24u
#define DEN_STATE_REASON_AT 28u

/* --- header ------------------------------------------------------------- */

den_refusal den_header_read(const struct den_sector_io *io, den_boot_header *out);
den_refusal den_header_write(const struct den_sector_io *io, const den_boot_header *header);

/* --- manifest ----------------------------------------------------------- */

/* Reads the manifest of `slot` and checks its magic, version, slot and CRC. It does
 * not check the signature; that is den_verify_slot's job, and keeping them apart is
 * what lets the suites assert *which* refusal happened. */
den_refusal den_manifest_read(const struct den_sector_io *io, uint32_t slot, den_manifest *out);
den_refusal den_manifest_write(const struct den_sector_io *io, const den_manifest *manifest);

/* The bytes the signature covers: the manifest block with crc and signature zeroed.
 * Exposed because the companion signs exactly this and the suite has to build it. */
void den_manifest_signing_bytes(const den_manifest *manifest, uint8_t out[DEN_SECTOR_BYTES]);

/* --- boot state copies -------------------------------------------------- */

/* Reads the newest valid copy into `out` and names it in `cache`. Two copies
 * that both fail MAGIC validation describe an unprovisioned device: `out` is
 * empty, `cache->loaded` is 0 and the return is NONE. Transport, VERSION and
 * RECORD_CRC failures remain refusals with `cache->loaded` 0; an incoherent
 * copy is DEN_REFUSE_STATE. */
den_refusal den_state_read(const struct den_sector_io *io, den_boot_state *out,
                           den_boot_state_cache *cache);

/* Writes `next` as the new state, alternating the copy so a cut cannot destroy the
 * newest good record. Only after the write lands and reads back does the writer
 * commit: `*state` becomes `next` with the generation advanced, and `*cache` names
 * the sector that now holds it. On any refusal neither changes, so a transient
 * failure leaves memory describing exactly what the disk holds.
 *
 * `next->generation` is ignored: the writer owns the counter and advances
 * `state->generation` by one, which is why `state` and `cache` travel together and
 * come from one den_state_read. */
den_refusal den_state_write(const struct den_sector_io *io,
                            const den_boot_state *next,
                            den_boot_state *state,
                            den_boot_state_cache *cache);

/* --- helpers ------------------------------------------------------------ */

/* A slot's manifest sector, its first image sector and its capacity in bytes. */
uint64_t den_slot_manifest_sector(uint32_t slot);
uint64_t den_slot_image_sector(uint32_t slot);
uint32_t den_slot_capacity_bytes(void);

/* On-disk error values, so a record written by one build is read the same way by
 * the next. */
uint8_t den_refusal_to_disk(den_refusal error);
den_refusal den_refusal_from_disk(uint8_t raw);

#endif /* DEN_RECORDS_H */
