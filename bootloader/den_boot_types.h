/* den_boot_types.h — the boot chain's one error enumeration.
 *
 * §12.15: exactly one error enumeration, returned by value. No errno, no global, no
 * exception mechanism. Everything in the boot chain returns den_refusal.
 *
 * §13.7 says an enum that crosses an interface is given an explicit width, "because
 * the default width of an enum is a compiler choice". That is not a theoretical
 * warning here, and the first device build proved it:
 *
 *     arm-elf-eabi-gcc 9.5.0, enum { A, B }:  sizeof == 1   (ARM EABI default)
 *     clang on the Mac,        enum { A, B }:  sizeof == 4
 *
 * So `den_refusal` is not an enum type. It is a uint32_t with an enumerated vocabulary,
 * which is the same contract with the width stated rather than assumed, and it is
 * identical on both compilers without adding a flag to the fixed set of §13.8.
 *
 * The price is `-Wswitch`, which needs an enum type to warn about a missing case.
 * Where a value really is a closed set that gets switched on — the slot states — the
 * enumeration is kept as an enum and is converted explicitly at the boundary, so the
 * warning is still available where it earns its keep.
 */
#ifndef DEN_BOOT_TYPES_H
#define DEN_BOOT_TYPES_H

#include <stdint.h>

/* The vocabulary. Every value is its own name; the numbering is fixed because a
 * refusal is written to the state partition as a byte (§8.5, §12.14). */
enum den_refusal_code {
    DEN_REFUSE_NONE = 0,

    /* The caller was wrong, so nothing was read and nothing was written. */
    DEN_REFUSE_ARGUMENT = 1,

    /* The transport failed, or answered short. Never a reason to try again. */
    DEN_REFUSE_IO = 2,

    /* §10.3 — magic and format version. */
    DEN_REFUSE_MAGIC = 3,
    DEN_REFUSE_VERSION = 4,

    /* §10.3 — board id. A firmware for another board is refused, not attempted. */
    DEN_REFUSE_BOARD = 5,

    /* §10.3 — load address and length, against the memory map. */
    DEN_REFUSE_RANGE = 6,

    /* §10.3 — SHA-256 over the image. */
    DEN_REFUSE_DIGEST = 7,

    /* §10.3 — the ed25519 signature over the manifest. */
    DEN_REFUSE_SIGNATURE = 8,

    /* §10.4 — the compiled-in key is the only key; a manifest naming another is
     * refused before the arithmetic, so "wrong key" and "wrong signature" stay
     * distinguishable in the reason record. */
    DEN_REFUSE_KEY = 9,

    /* §10.5 — the boot state is not coherent, or could not be made coherent. */
    DEN_REFUSE_STATE = 10,

    /* §10.5 — no slot holds an image that may be tried. §8 takes over. */
    DEN_REFUSE_NO_IMAGE = 11,

    /* §10.9 — a step that waits on hardware reached its limit. A refusal, not a wait. */
    DEN_REFUSE_TIMEOUT = 12,

    /* A fixed record did not fit the space reserved for it. */
    DEN_REFUSE_SIZE = 13,

    /* §12.15 — the boot-info page the firmware was handed is not one we wrote. */
    DEN_REFUSE_BOOT_INFO = 14,

    /* A fixed record failed its CRC. Distinct from DEN_REFUSE_DIGEST on purpose: "the
     * image is corrupt" and "the record describing it is corrupt" are different
     * failures with different owners, and one code for both is the conflation the
     * reason record exists to avoid. */
    DEN_REFUSE_RECORD_CRC = 15
};

/* The returned type, with §13.7's width made explicit. */
typedef uint32_t den_refusal;

/* Still checked, because a typedef can be edited by someone who has not read this. */
typedef char den_refusal_must_be_four_bytes[(sizeof(den_refusal) == 4u) ? 1 : -1];

#endif /* DEN_BOOT_TYPES_H */
