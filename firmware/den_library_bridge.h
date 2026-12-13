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
 * The index cache is a static arena here — sixty-four 4 KiB pages (§12.13's
 * page cache, 256 KiB in NOLOAD .bss) — and so are the item tables. There is no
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
 * No floating point, no divide helper, no allocation: the one runtime ratio (a
 * spoken track's progress byte) is the shift/subtract loop in the .c, and every
 * other divisor is a constant the compiler folds.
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

/* §12.13: sixty-four direct-mapped slots over 4 KiB pages = 256 KiB in .bss. */
#define DEN_LIBRARY_CACHE_SLOTS 64u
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

/* §4.3's three drill-downs that are not an album: a playlist is a file
 * (§9.10's `.m3u`), a podcast is a show directory, and an audiobook is a book
 * directory. The caps are chosen (§14.2): the index carries no count for any of
 * them, and a bounded window is the honest cost of never allocating. */
#define DEN_LIBRARY_PLAYLISTS_MAX 32u
#define DEN_LIBRARY_PLAYLIST_TRACKS_MAX 96u
#define DEN_LIBRARY_PLAYLIST_BYTES 16384u
#define DEN_LIBRARY_PODCASTS_MAX 32u
#define DEN_LIBRARY_PODCAST_EPISODES_MAX 64u
#define DEN_LIBRARY_AUDIOBOOKS_MAX 32u
#define DEN_LIBRARY_AUDIOBOOK_CHAPTERS_MAX 64u

/* §9.10's covers: six 68x68 tiles for the grids (3x2, §4.3) and one 112x112 for
 * §4.4's Now Playing. The exact lengths are the companion's
 * (DenPodCoverWriter.swift): 68 * 68 * 2 = 9,248 and 112 * 112 * 2 = 25,088,
 * little-endian uint16_t RGB565, so the bytes are the panel's own. */
#define DEN_LIBRARY_COVERS_MAX 6u
#define DEN_LIBRARY_COVER_68_SIZE 68u
#define DEN_LIBRARY_COVER_68_BYTES \
    (DEN_LIBRARY_COVER_68_SIZE * DEN_LIBRARY_COVER_68_SIZE * 2u)
#define DEN_LIBRARY_COVER_112_SIZE 112u
#define DEN_LIBRARY_COVER_112_BYTES \
    (DEN_LIBRARY_COVER_112_SIZE * DEN_LIBRARY_COVER_112_SIZE * 2u)

/* Per-field text buffers. A name longer than its buffer is refused by the
 * library (its BUFFER refusal), and this bridge keeps an empty string: a
 * truncated path is a different track (§9.9's own words), so no string is
 * silently shortened. */
#define DEN_LIBRARY_ALBUM_TITLE_BYTES 48u
#define DEN_LIBRARY_SPOKEN_KEY_BYTES 256u
#define DEN_LIBRARY_ALBUM_ARTIST_BYTES 48u
#define DEN_LIBRARY_ARTIST_NAME_BYTES 40u
#define DEN_LIBRARY_ARTIST_META_BYTES 16u
#define DEN_LIBRARY_TRACK_NUMBER_BYTES 4u
#define DEN_LIBRARY_TRACK_TITLE_BYTES 56u
#define DEN_LIBRARY_TRACK_DURATION_BYTES 8u
#define DEN_LIBRARY_ALBUM_TRACK_META_BYTES 32u
#define DEN_LIBRARY_META_BYTES 48u

#define DEN_LIBRARY_LYRIC_LINES_MAX 32u
#define DEN_LIBRARY_LYRIC_LINE_BYTES 64u
#define DEN_LIBRARY_LRC_SCRATCH_BYTES 2048u

typedef int (*den_library_lrc_read_fn)(void *context, const char *path,
                                       void *buffer, size_t capacity,
                                       size_t *out_size);
typedef int (*den_library_settings_read_fn)(void *context, uint8_t *buffer,
                                            size_t capacity, size_t *out_size);

/* den_hfs_read_fn's shape, which is also what a bound audio file answers. */
typedef int (*den_library_read_fn)(void *context, uint64_t offset, void *buffer,
                                   size_t length);

/* §9.10's cover reader, injectable so a host suite can answer without a volume.
 * `path` is the one the bridge built ("/Covers/<16 hex>.rgb68"), `capacity` the
 * slot's exact length, and `out_size` the bytes the file actually had. Returns
 * 0 on success and negative on any refusal; the bridge also refuses a length
 * that is not exactly the size the tile needs, because a short file is not a
 * cover of that size (DenPodCoverWriter.swift writes the length, not a header). */
typedef int (*den_library_cover_read_fn)(void *context, const char *path,
                                         void *buffer, size_t capacity,
                                         size_t *out_size);

/* One playlist file, parsed: the track references it resolved, and the first
 * track's hash for the tile's cover. */
typedef struct den_library_playlist
{
    den_model_track refs[DEN_LIBRARY_PLAYLIST_TRACKS_MAX];
    uint32_t count;
    uint64_t cover_hash;
} den_library_playlist;

/* One show or one book: the run of tracks that share its album name. `total` is
 * what the walk found, `count` what the arena holds. */
typedef struct den_library_spoken_group
{
    den_model_track refs[DEN_LIBRARY_PODCAST_EPISODES_MAX];
    uint32_t count;
    uint32_t total;
    uint32_t unplayed;
    uint64_t cover_hash;
    char key[DEN_LIBRARY_SPOKEN_KEY_BYTES];
    uint32_t key_len;
    uint32_t key_hash;
} den_library_spoken_group;

/* One row for den_library_bridge_add_spoken: the shape both the index walk and
 * a host suite produce. `album` is the show or book that groups the row, and
 * `content_hash` is the cover's identity (§9.10). The bridge classifies the
 * path and refuses one that is neither a podcast nor an audiobook, so the
 * prefix rule is tested through the same door the index uses. */
typedef struct den_library_spoken_source
{
    den_model_track track;
    uint64_t content_hash;
    const char *path;
    const char *album;
} den_library_spoken_source;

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
    struct den_hfs_file aux_file;
    struct den_disk disk;

    /* Layer 5: the browse questions, borrowed from the two objects above. */
    struct den_model_library library;

    /* The program whose screens are bound, borrowed. */
    den_app *app;

    /* The index's own order, kept so a drill-down is a scan of this table and
     * not a second walk of the index. */
    struct den_model_library_entry album_entries[DEN_LIBRARY_ALBUMS_MAX];
    struct den_model_library_entry artist_entries[DEN_LIBRARY_ARTISTS_MAX];
    den_model_track album_refs[DEN_LIBRARY_TRACKS_MAX];
    uint32_t artist_album_global[DEN_LIBRARY_TRACKS_MAX];
    uint64_t album_cover_hash[DEN_LIBRARY_ALBUMS_MAX];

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
    char playlist_count_text[16];
    char podcast_count_text[16];
    char audiobook_count_text[16];
    char album_meta_title[DEN_LIBRARY_META_BYTES];
    char album_meta_artist[DEN_LIBRARY_META_BYTES];
    char album_meta_line1[DEN_LIBRARY_META_BYTES];
    char album_meta_line2[DEN_LIBRARY_META_BYTES];
    char artist_meta_name[DEN_LIBRARY_META_BYTES];
    char artist_meta_line1[DEN_LIBRARY_META_BYTES];
    char artist_meta_line2[DEN_LIBRARY_META_BYTES];

    den_ui_album_meta album_meta;
    den_ui_artist_meta artist_meta;

    /* --- §4.3's playlists, podcasts and audiobooks ----------------------- */
    den_ui_playlist_item playlist_items[DEN_LIBRARY_PLAYLISTS_MAX];
    den_library_playlist playlist_data[DEN_LIBRARY_PLAYLISTS_MAX];
    char playlist_titles[DEN_LIBRARY_PLAYLISTS_MAX][DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char playlist_metas[DEN_LIBRARY_PLAYLISTS_MAX][DEN_LIBRARY_ARTIST_META_BYTES];

    den_ui_playlist_meta playlist_meta;
    den_ui_playlist_track playlist_tracks[DEN_LIBRARY_PLAYLIST_TRACKS_MAX];
    char playlist_meta_title[DEN_LIBRARY_META_BYTES];
    char playlist_meta_line1[DEN_LIBRARY_META_BYTES];
    char playlist_meta_line2[DEN_LIBRARY_META_BYTES];
    char playlist_track_numbers[DEN_LIBRARY_PLAYLIST_TRACKS_MAX]
                               [DEN_LIBRARY_TRACK_NUMBER_BYTES];
    char playlist_track_titles[DEN_LIBRARY_PLAYLIST_TRACKS_MAX]
                              [DEN_LIBRARY_TRACK_TITLE_BYTES];
    char playlist_track_metas[DEN_LIBRARY_PLAYLIST_TRACKS_MAX]
                             [DEN_LIBRARY_ALBUM_TRACK_META_BYTES];

    den_ui_podcast_item podcasts[DEN_LIBRARY_PODCASTS_MAX];
    den_library_spoken_group podcast_groups[DEN_LIBRARY_PODCASTS_MAX];
    char podcast_titles[DEN_LIBRARY_PODCASTS_MAX][DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char podcast_metas[DEN_LIBRARY_PODCASTS_MAX][DEN_LIBRARY_ARTIST_META_BYTES];
    den_ui_podcast_meta podcast_meta;
    den_ui_podcast_episode podcast_episodes[DEN_LIBRARY_PODCAST_EPISODES_MAX];
    char podcast_meta_title[DEN_LIBRARY_META_BYTES];
    char podcast_meta_line1[DEN_LIBRARY_META_BYTES];
    char podcast_meta_line2[DEN_LIBRARY_META_BYTES];
    char podcast_episode_titles[DEN_LIBRARY_PODCAST_EPISODES_MAX]
                               [DEN_LIBRARY_TRACK_TITLE_BYTES];
    char podcast_episode_metas[DEN_LIBRARY_PODCAST_EPISODES_MAX]
                              [DEN_LIBRARY_ALBUM_TRACK_META_BYTES];

    den_ui_audiobook_item audiobooks[DEN_LIBRARY_AUDIOBOOKS_MAX];
    den_library_spoken_group audiobook_groups[DEN_LIBRARY_AUDIOBOOKS_MAX];
    char audiobook_titles[DEN_LIBRARY_AUDIOBOOKS_MAX][DEN_LIBRARY_ALBUM_TITLE_BYTES];
    char audiobook_authors[DEN_LIBRARY_AUDIOBOOKS_MAX][DEN_LIBRARY_ARTIST_META_BYTES];
    den_ui_audiobook_meta audiobook_meta;
    den_ui_audiobook_chapter audiobook_chapters[DEN_LIBRARY_AUDIOBOOK_CHAPTERS_MAX];
    char audiobook_meta_title[DEN_LIBRARY_META_BYTES];
    char audiobook_meta_author[DEN_LIBRARY_META_BYTES];
    char audiobook_meta_remaining[DEN_LIBRARY_META_BYTES];
    char audiobook_chapter_numbers[DEN_LIBRARY_AUDIOBOOK_CHAPTERS_MAX]
                                  [DEN_LIBRARY_TRACK_NUMBER_BYTES];
    char audiobook_chapter_titles[DEN_LIBRARY_AUDIOBOOK_CHAPTERS_MAX]
                                 [DEN_LIBRARY_TRACK_TITLE_BYTES];
    char audiobook_chapter_metas[DEN_LIBRARY_AUDIOBOOK_CHAPTERS_MAX]
                                [DEN_LIBRARY_ALBUM_TRACK_META_BYTES];

    /* §9.10's covers: six 68x68 tiles and one 112x112, with the hash each slot
     * holds and a counter for the least recently used. A slot whose hash
     * matches but whose `valid` is 0 is a cached refusal, so a missing cover
     * costs one failed open and not one per pass. */
    den_rgb565 cover68[DEN_LIBRARY_COVERS_MAX]
                      [DEN_LIBRARY_COVER_68_SIZE * DEN_LIBRARY_COVER_68_SIZE];
    uint64_t cover68_hash[DEN_LIBRARY_COVERS_MAX];
    uint8_t cover68_valid[DEN_LIBRARY_COVERS_MAX];
    uint32_t cover68_age[DEN_LIBRARY_COVERS_MAX];
    uint32_t cover_age_counter;
    den_rgb565 cover112[DEN_LIBRARY_COVER_112_SIZE * DEN_LIBRARY_COVER_112_SIZE];
    uint64_t cover112_hash;
    uint8_t cover112_valid;
    uint8_t cover112_used;
    den_library_cover_read_fn cover_read;
    void *cover_context;
    struct den_hfs_file cover_file;

    /* The playlist file's scratch: §9.10's m3u is read once into this and never
     * grows (§12.10). */
    char playlist_scratch[DEN_LIBRARY_PLAYLIST_BYTES];
    char lrc_scratch[DEN_LIBRARY_LRC_SCRATCH_BYTES];

    uint32_t lyric_times_ms[DEN_LIBRARY_LYRIC_LINES_MAX];
    char lyric_lines[DEN_LIBRARY_LYRIC_LINES_MAX][DEN_LIBRARY_LYRIC_LINE_BYTES];
    const char *lyric_ptrs[DEN_LIBRARY_LYRIC_LINES_MAX];
    uint32_t lyric_count;
    den_library_lrc_read_fn lrc_read;
    void *lrc_context;
    den_library_settings_read_fn settings_read;
    void *settings_context;

    char error_code[12];
    char error_title[48];
    char error_detail[64];
    uint8_t degraded;

    uint32_t album_count;
    uint32_t artist_count;
    uint32_t recent_count;
    uint32_t album_track_count;
    uint32_t playlist_count;
    uint32_t podcast_count;
    uint32_t audiobook_count;
    uint32_t playlist_track_count;
    uint32_t podcast_episode_count;
    uint32_t audiobook_chapter_count;

    uint32_t album_loaded_index;
    uint32_t artist_loaded_index;
    uint32_t playlist_loaded_index;
    uint32_t podcast_loaded_index;
    uint32_t audiobook_loaded_index;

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
    uint8_t playlist_loaded;
    uint8_t podcast_loaded;
    uint8_t audiobook_loaded;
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

/* Display text for one track, truncated to the caller's buffer through
 * den_model_library_text_display: a long title, artist or album shows its
 * prefix (complete UTF-8 codepoints only) instead of the strict accessor's
 * BUFFER refusal. Paths stay on the strict accessor: a truncated path
 * would open a different file. Returns a DEN_MODEL_LIBRARY_* code; the
 * buffer is NUL-terminated (empty on refusal when capacity allows). */
int den_library_bridge_display_title(den_library_bridge *bridge,
                                     den_model_track track, char *out,
                                     uint32_t capacity);
int den_library_bridge_display_artist_name(den_library_bridge *bridge,
                                           den_model_track track, char *out,
                                           uint32_t capacity);
int den_library_bridge_display_album_name(den_library_bridge *bridge,
                                          den_model_track track, char *out,
                                          uint32_t capacity);

/* Bind the file behind one track for the device path: a path lookup and a
 * den_hfs_file. Returns 0 and fills the reader/length, or -1 when this bridge
 * has no filesystem (a host suite) or the path does not resolve. The file is
 * borrowed until the next call. */
int den_library_bridge_track_source(den_library_bridge *bridge,
                                    den_model_track track,
                                    den_library_read_fn *read, void **context,
                                    uint64_t *length);

/* The track reference behind the loaded Playlist Detail, Podcast Detail or
 * Audiobook Detail, in the screen's order. `count` is the number of rows; NULL
 * before that screen is loaded. These are the playback bridge's queue sources,
 * shaped exactly like den_library_bridge_album_tracks so the queue cannot
 * disagree with the screen about which row is which. */
const den_model_track *den_library_bridge_playlist_tracks(
    const den_library_bridge *bridge, uint32_t *count);
const den_model_track *den_library_bridge_podcast_tracks(
    const den_library_bridge *bridge, uint32_t *count);
const den_model_track *den_library_bridge_audiobook_tracks(
    const den_library_bridge *bridge, uint32_t *count);

/* The index's whole track count, for §4.7 row 7's second half. Zero when the
 * bridge is not open. */
uint32_t den_library_bridge_track_count(const den_library_bridge *bridge);

/* §9.10's cover reader for a host suite (or a future in-memory volume). NULL
 * restores the default: the mounted volume's `/Covers` directory. */
void den_library_bridge_set_cover_reader(den_library_bridge *bridge,
                                         den_library_cover_read_fn fn,
                                         void *context);

/* The 112x112 tile for one content hash, or NULL when no cover of that size
 * exists. The pointer is the cache slot's and lives until another hash evicts
 * it; the playback bridge copies nothing and points Now Playing at it. */
const den_rgb565 *den_library_bridge_cover_112(den_library_bridge *bridge,
                                               uint64_t content_hash);

/* Parse one `.m3u`/`.m3u8` playlist and add it to the Playlists screen. The
 * data is the caller's (a host suite injects the bytes; open_hfs reads the file
 * into playlist_scratch first), so no filesystem is needed to test the parser.
 *
 * Lines are `\r\n` or `\n`; empty lines, `#` comments (`#EXTM3U`, `#EXTINF`)
 * and a UTF-8 BOM are skipped; backslashes become `/`; a path resolves against
 * the index's track paths with or without a leading `/`. A line that names no
 * track in the index is skipped, because a playlist that will not resolve is a
 * playlist with a missing file and not a refusal of the whole list. `name` is
 * the title the tile shows (the file's name, extension stripped).
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL bridge, name or data, or a zero name), and
 * DEN_ERR_FULL when the screen already holds DEN_LIBRARY_PLAYLISTS_MAX lists
 * (the list is kept, not replaced, because the index's order is the companion's
 * and a silent replacement would hide a name collision). */
den_err den_library_bridge_add_playlist_m3u(den_library_bridge *bridge,
                                            const char *name, const char *data,
                                            size_t length);

/* One podcast episode or audiobook chapter, from the index walk or a suite. The
 * path decides the kind: `Podcasts/…` and `Audiobooks/…`, with or without the
 * leading `/`, case-insensitive in the prefix. The group is the album name, so
 * one show's episodes or one book's chapters are one tile.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL source, an empty album, or a track of 0),
 * DEN_ERR_UNSUPPORTED (a path that is neither prefix), DEN_ERR_FULL (the
 * screen's group cap is reached). A group that already holds the episode cap
 * keeps counting `total` and keeps its first rows, so a chapter beyond the cap
 * is a screen with less to scroll, not a refused list. */
den_err den_library_bridge_add_spoken(den_library_bridge *bridge,
                                      const den_library_spoken_source *source);

/* Lookup track reference by 64-bit content hash, or DEN_MODEL_TRACK_NONE. */
den_model_track den_library_bridge_find_by_hash(den_library_bridge *bridge,
                                                uint64_t content_hash);

/* Resolve up to `count` 64-bit content hashes to track references in a single
 * sequential walk of the index; unresolved slots receive DEN_MODEL_TRACK_NONE. */
void den_library_bridge_resolve_hashes(den_library_bridge *bridge,
                                       const uint64_t *hashes,
                                       uint16_t count,
                                       den_model_track *out_tracks);

/* Look up sparse seek anchor 0..11 via den_index_seek_anchor. */
int den_library_bridge_seek_anchor(den_library_bridge *bridge,
                                   den_model_track track, unsigned int anchor,
                                   uint64_t *out_offset);

/* Compute §6.5 Dynamic Letter Ladder glyph ('A'..'Z' or '#', 0 when empty)
 * from the active browse screen's currently highlighted item. */
uint8_t den_library_bridge_active_ladder_letter(
    const den_library_bridge *bridge);

/* Sidecar .lrc lyrics reader and parser. */
void den_library_bridge_set_lrc_reader(den_library_bridge *bridge,
                                       den_library_lrc_read_fn fn,
                                       void *context);
int den_library_bridge_parse_lrc(den_library_bridge *bridge, const char *data,
                                 size_t length);
int den_library_bridge_load_lrc(den_library_bridge *bridge,
                                den_model_track track);

/* Reader for /.denpod/settings.bin (Companion -> device settings sync). */
void den_library_bridge_set_settings_reader(den_library_bridge *bridge,
                                            den_library_settings_read_fn fn,
                                            void *context);
int den_library_bridge_read_settings_bin(den_library_bridge *bridge,
                                         uint8_t out[64], size_t *out_len);

#endif /* DEN_LIBRARY_BRIDGE_H_INCLUDED */
