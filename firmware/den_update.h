/* den_update.h — on-device A/B self-update from a .denpod package.
 *
 * The package is tools/image/den_fw_pack.py's --out-update artefact: sector
 * 0 is the DENPUPD1 envelope, sectors 1 and 2 are the signed DENPMANI
 * manifests for slot 0 and slot 1, and the payload follows at byte 1536.
 * This module stages that payload into the inactive slot, verifies it back
 * from the medium, and only then commits the boot state that tries it
 * (§10.5). No disk write happens before the package has authenticated and
 * its payload has hashed to the signed digest.
 */
#ifndef DEN_UPDATE_H_INCLUDED
#define DEN_UPDATE_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_err.h"
#include "den_hfs_filesystem.h"
#include "den_records.h"
#include "den_sector_io.h"
#include "den_storage.h"

#define DEN_UPDATE_DEFAULT_PATH "/.denpod/update.denpod"
#define DEN_UPDATE_MAGIC "DENPUPD1"
#define DEN_UPDATE_FORMAT_VERSION 1u
#define DEN_UPDATE_HEADER_BYTES 1536u
#define DEN_UPDATE_CHUNK_SECTORS 8u

/* Explicit width (§13.7): the vocabulary crosses an interface. */
typedef uint32_t den_update_result;
enum {
    DEN_UPDATE_NONE = 0,
    DEN_UPDATE_ALREADY_INSTALLED = 1,
    DEN_UPDATE_PREVIOUSLY_FAILED = 2,
    DEN_UPDATE_STAGED_REBOOT = 3,
    DEN_UPDATE_REFUSED_FORMAT = 4,
    DEN_UPDATE_REFUSED_AUTH = 5,
    DEN_UPDATE_REFUSED_STATE = 6,
    DEN_UPDATE_REFUSED_OVERLAP = 7,
    DEN_UPDATE_REFUSED_IO = 8
};

/* Failure-record codes 16..31 belong to update refusals, disjoint from
 * den_promote.h's 10..15. The result is already in 4..8 at the logging call;
 * keep that precondition explicit rather than sharing promotion's old code. */
#define DEN_UPDATE_FAILURE_CODE_MIN 16u
#define DEN_UPDATE_FAILURE_CODE_MAX 31u
#define DEN_UPDATE_FAILURE_CODE(result) \
    ((uint16_t)(DEN_UPDATE_FAILURE_CODE_MIN \
                + ((uint32_t)(result) - (uint32_t)DEN_UPDATE_REFUSED_FORMAT)))

/* Caller-owned workspace, held in .bss by the caller (main.c): the payload
 * chunk and the three package/record sectors it works through. Never put
 * this on the stack. */
typedef struct den_update_work {
    uint8_t chunk[DEN_UPDATE_CHUNK_SECTORS * DEN_SECTOR_BYTES];
    uint8_t header_sec[DEN_SECTOR_BYTES];
    uint8_t manifest_sec[DEN_SECTOR_BYTES];
    uint8_t signing_sec[DEN_SECTOR_BYTES];
} den_update_work;

/* The staging seam. `read_pkg` answers exact byte ranges of the package
 * (0 on success, non-zero on refusal); `flush`, when not NULL, puts writes
 * on the medium. `records_base_sector` plus a manifest's image_sector is
 * the absolute target sector; `disk_sectors` bounds both, and the music /
 * state windows (byte ranges, when present) must not overlap the target
 * image range or the fixed records. */
typedef struct den_update_io {
    const den_sector_io *records_io;
    den_err (*flush)(void *flush_ctx);
    void *flush_ctx;
    int (*read_pkg)(void *pkg_ctx, uint64_t offset, uint8_t *dst, size_t len);
    void *pkg_ctx;
    uint64_t pkg_size;
    uint64_t disk_sectors;
    uint64_t records_base_sector;
    uint8_t have_music;
    uint64_t music_base_bytes;
    uint64_t music_length_bytes;
    uint8_t have_state;
    uint64_t state_base_bytes;
    uint64_t state_length_bytes;
    uint32_t board_id;
    uint32_t expected_load_address;
} den_update_io;

/* Stage the package behind `io` into the inactive slot. The checks run in
 * the order the §10.5 contract needs: envelope, boot header and state,
 * already-installed / previously-failed loop-breakers, the target
 * manifest's signature, the payload digest, capacity and non-overlap, the
 * payload write, a read-back digest, the manifest write with its own
 * read-back, and only then the state commit that marks the slot trying. */
den_update_result den_update_stage_io(const den_update_io *io,
                                      den_update_work *work);

/* Map an HFS open result without collapsing corruption or IO into absence.
 * Only NOT_FOUND is DEN_UPDATE_NONE; IO and every format/argument failure are
 * explicit refusals the caller can log. */
den_update_result den_update_hfs_open_result(int open_error);

/* Stage the package at `path` (DEN_UPDATE_DEFAULT_PATH when NULL) on an
 * HFS+ volume. A dirty journal is refused before anything is read; only an
 * absent file is DEN_UPDATE_NONE, not a refusal. */
den_update_result den_update_apply_from_hfs(den_storage *storage,
                                            struct den_hfs_filesystem *fs,
                                            const char *path,
                                            uint32_t board_id,
                                            den_update_work *work);

#endif /* DEN_UPDATE_H_INCLUDED */
