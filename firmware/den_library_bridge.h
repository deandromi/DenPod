/* den_library_bridge.h — the index, as the lists the screens draw.
 *
 * §12.13 makes the device's browse path a page cache over §9.9's index file,
 * and §12.2 makes the screens layer-5 clients: they do not read a file, they
 * ask the library. This header is the firmware's composition of the three
 * layers into one object §4.3's screens can be pointed at:
 *
 *     HFS+ file (/denpod-index)  →  den_index + den_index_cache
 *                                →  den_model_library
 *                                →  den_ui_albums / den_ui_artists / …
 *
 * Two entry points, because the two callers are different:
 *
 *   open_hfs   the device: a mounted music volume and the index file on it.
 *   open_index a host suite (or a future in-memory volume): the same reader
 *              over a byte-range callback, with no filesystem at all.
 *
 * The index cache is a static arena here — eight 4 KiB pages, §12.13's slot
 * count, which is 32 KiB exactly — and so are the item tables. There is no
 * heap on the device (§12.10); the caps below are the arena's size and are
 * labelled as chosen, not derived, because the index does not carry an upper
 * bound the firmware can read.
 *
 * The drill-down is dynamic. The router pushes Album Info or Artist Detail
 * without saying which row was chosen, so `service` compares the screen in
 * front and that screen's selection against what it last loaded and rebuilds
 * the detail table when they differ. That is one place to look for "the album
 * screen shows the selected album", and it needs no second copy of a selection
 * in this module.
 *
 * No floating point, no divide, no allocation: the only arithmetic is a count
 * and a millisecond-to-"m:ss" conversion whose divisors are constants.
 */
#ifndef DEN_LIBRARY_BRIDGE_H_INCLUDED
#define DEN_LIBRARY_BRIDGE_H_INCLUDED

#include <stddef.h>
#include <stdint.h>

#include "den_app.h"
#include "den_disk.h"
#include "den_err.h"
#include "den_hfs_filesystem.h"
#include "den_index.h"
#include "den_index_cache.h"
#include "den_model_library.h"
#include "den_model_track.h"
#include "den_storage.h"

/* §12.13: eight direct-mapped slots over 4 KiB pages = 32 KiB of cache. */
#define DEN_LIBRARY_CACHE_SLOTS 8u
#define DEN_LIBRARY_CACHE_BYTES \
    (DEN_LIBRARY_CACHE_SLOTS * DEN_INDEX_PAGE_BYTES)

/* The item tables. Chosen (§14.2): a screen can draw 3x2 at a time and the
 * index's text table is read through a cache, so a bounded window is the honest
 * cost of never allocating. A collection larger than these keeps the first
 * entries; the count_text says how many the index really holds. */
#define DEN_LIBRARY_ALBUMS_MAX 128u
#define DEN_LIBRARY_ARTISTS_MAX 128u
#define DEN_LIBRARY_TRACKS_MAX 96u
#define DEN_LIBRARY_RECENT_MAX 16u

/* Per-field text buffers. A name longer than its buffer is refused by the
 * library (its BUFFER refusal), and this bridge keeps an empty string: a
 * truncated path is a different track (§9.9's own words), so no string is
 * silently shortened. */
#define DEN_LIBRARY_ALBUM_TITLE_BYTES 48u
#define DEN_LIBRARY_ALBUM_ARTIST_BYTES 48u
#define DEN_LIBRARY_ARTIST_NAME_BYTES 40u
#define DEN_LIBRARY_ARTIST_META_BYTES 16u
#define DEN_LIBRARY_TRACK_NUMBER_BYTES 4u
#define DEN_LIBRARY_TRACK_TITLE_BYTES 56u
#define DEN_LIBRARY_TRACK_DURATION_BYTES 8u
#define DEN_LIBRARY_ALBUM_TRACK_META_BYTES 32u
#define DEN_LIBRARY_META_BYTES 48u

/* den_hfs_read_fn's shape, which is also what a bound audio file answers. */
typedef int (*den_library_read_fn)(void *context, uint64_t offset, void *buffer,
                                   size_t length);

typedef struct den_library_bridge
{
    /* Layer 4: the reader, its cache, and the file it is bound to. The HFS+
     * filesystem and the index file are only used by open_hfs; a host suite
     * leaves them zero. */
    struct den_index index;
    struct den_index_cache cache;
    struct den_hfs_filesystem filesystem;
    struct den_hfs_file index_file;
    struct den_hfs_file track_file;
    struct den_disk disk;

    /* Layer 5: the browse questions, borrowed from the two objects above. */
    struct den_model_library library;

    /* The program whose screens are bound, borrowed. */
    den_app *app;

    /* The caller's reader, kept because a reopen rebuilds the index with it. */
    den_index_read_fn read;
    void *read_context;
    uint64_t read_length;

    /* The index's own order, kept so a drill-down is a scan of this table and
     * not a second walk of the index. */
    struct den_model_library_entry album_entries[DEN_LIBRARY_ALBUMS_MAX];
    struct den_model_library_entry artist_entries[DEN_LIBRARY_ARTISTS_MAX];
    den_model_track album_refs[DEN_LIBRARY_TRACKS_MAX];
    uint32_t artist_album_global[DEN_LIBRARY_TRACKS_MAX];

    /* The screens' tables. The strings are the buffers below; a row's
     * `const char *` points into this struct and lives as long as it does. */
    den_ui_album_item albums[DEN_LIBRARY_ALBUMS_MAX];
    den_ui_artist_item artists[DEN_LIBRARY_ARTISTS_MAX];
    den_ui_album_track album_tracks[DEN_LIBRARY_TRACKS_MAX];
    den_ui_artist_album artist_albums[DEN_LIBRARY_TRACKS_MAX];
    den_ui_recent_item recent[DEN_LIBRARY_RECENT_MAX];

    char album_titles[DEN_LIBRARY_ALBUMS_MAX][DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char album_artists[DEN_LIBRARY_ALBUMS_MAX][DEN_LIBRARY_ALBUM_ARTIST_BYTES];
    char artist_names[DEN_LIBRARY_ARTISTS_MAX][DEN_LIBRARY_ARTIST_NAME_BYTES];
    char artist_metas[DEN_LIBRARY_ARTISTS_MAX][DEN_LIBRARY_ARTIST_META_BYTES];
    char track_numbers[DEN_LIBRARY_TRACKS_MAX][DEN_LIBRARY_TRACK_NUMBER_BYTES];
    char track_titles[DEN_LIBRARY_TRACKS_MAX][DEN_LIBRARY_TRACK_TITLE_BYTES];
    char track_durations[DEN_LIBRARY_TRACKS_MAX][DEN_LIBRARY_TRACK_DURATION_BYTES];
    char artist_album_titles[DEN_LIBRARY_TRACKS_MAX]
                            [DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char artist_album_metas[DEN_LIBRARY_TRACKS_MAX]
                           [DEN_LIBRARY_ALBUM_TRACK_META_BYTES];
    char recent_titles[DEN_LIBRARY_RECENT_MAX][DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char recent_metas[DEN_LIBRARY_RECENT_MAX][DEN_LIBRARY_ALBUM_ARTIST_BYTES];

    char album_count_text[16];
    char artist_count_text[16];
    char recent_count_text[16];
    char album_meta_title[DEN_LIBRARY_META_BYTES];
    char album_meta_artist[DEN_LIBRARY_META_BYTES];
    char album_meta_line1[DEN_LIBRARY_META_BYTES];
    char album_meta_line2[DEN_LIBRARY_META_BYTES];
    char artist_meta_name[DEN_LIBRARY_META_BYTES];
    char artist_meta_line1[DEN_LIBRARY_META_BYTES];
    char artist_meta_line2[DEN_LIBRARY_META_BYTES];

    den_ui_album_meta album_meta;
    den_ui_artist_meta artist_meta;

    uint32_t album_count;
    uint32_t artist_count;
    uint32_t recent_count;
    uint32_t album_track_count;

    uint32_t album_loaded_index;
    uint32_t artist_loaded_index;

    /* The cache's storage, §12.13's 32 KiB and its tags. Aligned because a tag
     * is compared as a word. */
    uint8_t cache_pages[DEN_LIBRARY_CACHE_BYTES] __attribute__((aligned(4)));
    uint32_t cache_tags[DEN_LIBRARY_CACHE_SLOTS];

    /* Two B-tree node buffers, the filesystem's own scratch (§9.9's reader
     * contract), plus the volume's index file. */
    uint8_t hfs_scratch[DEN_HFS_SCRATCH_SIZE] __attribute__((aligned(4)));

    uint8_t open;
    uint8_t has_filesystem;
    uint8_t album_loaded;
    uint8_t artist_loaded;
    uint8_t last_screen; /* den_ui_screen of the previous service pass */
} den_library_bridge;

/* Bind the program whose screens this bridge fills. Does not read anything; a
 * NULL bridge or app is a no-op and open refuses it. */
void den_library_bridge_init(den_library_bridge *bridge, den_app *app);

/* Open the device path: the music volume's HFS+ filesystem, then
 * `/denpod-index`, then the reader, cache and library. A volume that does not
 * mount, or a file that is absent or not an index, is a refusal and leaves the
 * bridge closed — the program then boots with the library screens at zero, not
 * with a guess (§9.4). */
den_err den_library_bridge_open_hfs(den_library_bridge *bridge,
                                    den_storage *storage);

/* Open the same composition over a byte-range callback. The host suite's door,
 * and the shape a card-backed volume would use. */
den_err den_library_bridge_open_index(den_library_bridge *bridge,
                                      den_index_read_fn read, void *context,
                                      uint64_t length);

/* Forget the index and unbind the screen tables. The storage's windows are
 * untouched; this is about the reader, not the drive. */
void den_library_bridge_close(den_library_bridge *bridge);

/* The one place a drill-down happens. Returns 1 when it rebuilt Album Info or
 * Artist Detail (the caller then repaints), 0 when the screen in front already
 * matches what is loaded. */
int den_library_bridge_service(den_library_bridge *bridge);

/* The track references behind the currently loaded Album Info, in the album
 * order §4.9 gave the writer. `count` is the number of rows; NULL before an
 * album is loaded. The playback bridge takes the queue from here, so the screen
 * and the queue cannot disagree about which track row 3 is. */
const den_model_track *den_library_bridge_album_tracks(
    const den_library_bridge *bridge, uint32_t *count);

/* One track's metadata, through the library. The playback bridge's format and
 * duration question. */
int den_library_bridge_track_info(den_library_bridge *bridge,
                                  den_model_track track,
                                  struct den_model_library_track_info *info);

/* Bind the file behind one track for the device path: a path lookup and a
 * den_hfs_file. Returns 0 and fills the reader/length, or -1 when this bridge
 * has no filesystem (a host suite) or the path does not resolve. The file is
 * borrowed until the next call. */
int den_library_bridge_track_source(den_library_bridge *bridge,
                                    den_model_track track,
                                    den_library_read_fn *read, void **context,
                                    uint64_t *length);

#endif /* DEN_LIBRARY_BRIDGE_H_INCLUDED */
