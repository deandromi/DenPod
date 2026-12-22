/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DEN_MODEL_LIBRARY_H
#define DEN_MODEL_LIBRARY_H
/*
 * den_model_library.h — §12.2's layer 5 library: the index of §9.9, as the
 * browse questions, answered as data and not as a screen.
 *
 * The module exists because of §12.2's "no layer is skipped": a screen may use
 * layer 5 and layer 3 and nothing else, so it cannot include the index reader
 * itself. Everything a screen needs to know about the collection — how many
 * tracks, artists, albums and formats it holds; the artists and albums in the
 * order §4.9 settled; one track's metadata; and the string tables — is asked
 * here, and the library does the layer-4 reads.
 *
 * §4.4's now playing takes its title, artist, album, format and bitrate
 * readout from here, its duration (and so its remaining time) from
 * duration_ms, and its cover's content_hash; what is playing is the queue's
 * and the elapsed clock is den_model_playback.h's. The three modules own three
 * different parts of one screen, and no fact is stored in two of them.
 *
 * THE REFERENCE. §9.9 addresses a track by its record's byte offset in the
 * index file ("the device's job is to find an offset and draw"), while the
 * model speaks den_model_track.h's 64-bit opaque reference. The mapping is this
 * module's, and it is one addition:
 *
 *     reference = record file offset + 1
 *
 * so a real reference is never zero and DEN_MODEL_TRACK_NONE keeps meaning "no
 * track" (den_model_track.h's contract). Decoding checks the offset lies inside
 * the records region, is 64 bytes aligned and names a record that exists; a
 * reference from another index cannot be recognised, because the number carries
 * no identity — when the index is replaced, the queue and the playing track are
 * stale state and the caller discards them, not the library.
 *
 * THE LISTS. The library does not sort and does not compare names; §9.9 says
 * the device must not, and the companion precomputes the orders. Which §4.9
 * rule each list therefore rests on is named at each entry point:
 *
 *   - artists: DEN_INDEX_ORDER_ARTIST, whose companion-side rule is §4.9's
 *     "Artists are sorted by their display name, not by surname", with leading
 *     articles ignored for sorting. The library collapses equal artist ids into
 *     one entry; the writer's order keeps one artist's tracks contiguous.
 *   - albums: DEN_INDEX_ORDER_ALBUM, whose companion-side rule is §4.9's
 *     "Albums by artist, then by release year", with multi-disc albums one
 *     album and compilations under Various Artists. Both foldings are the
 *     writer's: one album id is one album, so collapsing equal album ids is the
 *     multi-disc rule, and the artist/year order is the array being walked.
 *   - tracks at an order position: all four precomputed orders are exposed,
 *     because the album screen's tracks are a run of the album order; the
 *     title and path orders are the other two the writer built, and a caller
 *     that needs a track list at that grain should not have to reach past
 *     layer 5 for it.
 *
 * The album entry's artist, for the filter below, is its first record's
 * artist_id. The format carries one artist id per record, so a writer that
 * files an album under one artist (§4.9) gives the album's records that id, and
 * the first record then speaks for the album. The filter reads no other track.
 *
 * COUNTS. A v1 index's header carries the track count and nothing about
 * artists, albums or formats, so opening the library counts artists and albums
 * by galloping run boundaries in artist and album order (`run_end`), and tallies
 * format counts in one sequential pass over the records. A v1.1 index
 * (DEN_INDEX_HEADER_FLAG_DIRS) carries the artist count, the album count and
 * the seven format counts in its header, so opening takes them from there
 * directly and fills no cache page at all: den_index_open still reads only the
 * header and the anchors through the bypass (§12.13), and the ladder's binary
 * search over the artist directory reads through the file callback, never the
 * cache. Either way that is the library's open cost, not the index's. The
 * library is opened when browsing starts, not at boot. On a v1 file the
 * ladder's 26 entry indices ride the same artist walk, so they add no read to
 * that cost.
 *
 * THE LADDER. §6.2's A-Z anchors are the writer's, precomputed into the index
 * (§9.9), and each is a record position in the artist order. A screen scrolls
 * to an entry of the grouped walk, not to a record position, so the library
 * resolves every letter to that entry index once, during the artist walk the
 * counts already need; den_model_library_letter_entry then answers with no read
 * at all. The A anchor is not necessarily entry 0 — §6.2 sorts the digit bucket
 * above the A — and the mapping is the anchor's, not "letter minus A": the
 * device trusts the companion's table, as §9.9 asks it to.
 *
 * THE ARTIST'S ALBUMS. §4.3's Artist screen holds "that artist's albums". On
 * a v1 file the format has no per-artist album index to ask, and the grouped
 * cursor below is a documented filter over the album walk — O(albums) entry
 * steps, one record read per album, the §4.9 order unchanged — named a filter
 * so nobody mistakes it for an index. A v1.1 file carries a sorted
 * artist-to-albums region instead, and den_model_library_artist_album_count /
 * den_model_library_artist_album_at answer from it in O(log albums) / O(1);
 * on a v1 file they fall back to scanning the album walk with no allocation.
 * The cursor's filter semantics are unchanged on both.
 *
 * MEMORY AND OWNERSHIP. None is allocated (§12.10). The caller owns the
 * library struct, the struct den_index beside it, and the page cache's pages
 * and tags; the library borrows the index and the cache for the life of the
 * struct. The index is opened by the caller with den_index_open and the cache
 * initialised with den_index_cache_init, so this module never opens storage
 * and this header needs no layer-4 type: struct den_index and struct
 * den_index_cache are forward-declared below. Nothing here is global, and
 * nothing persists (§6.8's state log is not this module's).
 *
 * Every refused read leaves its output untouched. A text accessor checks the
 * string's length through the cache before it writes a byte, so a buffer that
 * is too small is refused rather than half filled; a zero-byte buffer is
 * ARGUMENT, because no string fits it and the header promises that name for it.
 * A walk commits its cursor only when it returns an entry, so a refused `next`
 * leaves the view on the last entry it returned and the call can be retried;
 * the end of a list is an answer, and settles the cursor at the end.
 *
 * Every claim against this module is *tested*, never *run* (§14.5).
 */

#include <stddef.h>
#include <stdint.h>

#include "den_model_track.h"

/*
 * Layer 4's reader and cache are the caller's objects; this header names them
 * and nothing of their internals, so a layer-5 caller — a screen includes this
 * header — does not inherit the index format's definitions. The .c includes
 * den_index_cache.h (which includes den_index.h) to read through them.
 */
struct den_index;
struct den_index_cache;

/* The format vocabulary of den_index.h, as an array bound: 0..6. The value is
 * stated here rather than included, because this header is layer 5's contract
 * and not a copy of layer 4's; the .c refuses to compile if the index's
 * vocabulary moves. A format byte outside it is not counted anywhere, so the
 * format counts can sum to less than the track count; the field is the
 * writer's, and this module does not pretend a byte is a kind it knows. */
#define DEN_MODEL_LIBRARY_FORMAT_COUNT 7u

/* §6.2's ladder alphabet: the 26 anchored letters, A-Z. The index's 27th
 * anchor bucket is "everything that is not a letter", which §6.2 sorts above
 * the A and gives no ladder letter; the ladder never asks about it. */
#define DEN_MODEL_LIBRARY_LADDER_LETTERS 26u

/* The kinds the library holds. TRACKS has no grouped list — an album's tracks
 * are a run of the album order — so begin accepts ARTISTS and ALBUMS only. */
typedef uint8_t den_model_library_kind;
enum
{
    DEN_MODEL_LIBRARY_TRACKS = 0,
    DEN_MODEL_LIBRARY_ARTISTS = 1,
    DEN_MODEL_LIBRARY_ALBUMS = 2
};

/* The four precomputed orders of §9.9, named as the model's vocabulary. The
 * values are the model's own; the .c maps them to DEN_INDEX_ORDER_*. */
typedef uint8_t den_model_library_order;
enum
{
    DEN_MODEL_LIBRARY_ORDER_ARTIST = 0,
    DEN_MODEL_LIBRARY_ORDER_ALBUM = 1,
    DEN_MODEL_LIBRARY_ORDER_TITLE = 2,
    DEN_MODEL_LIBRARY_ORDER_PATH = 3
};

/*
 * The library's refusals. The index's own DEN_INDEX_ERR_* are translated to the
 * three INDEX_* names below so a caller can act on the class; the exact index
 * error is kept by den_model_library_index_error() for the reason screen
 * (§8.5: the reason is recorded).
 */
enum den_model_library_error
{
    DEN_MODEL_LIBRARY_OK = 0,
    DEN_MODEL_LIBRARY_ERR_ARGUMENT = -1,      /* null, or a bad kind/order */
    DEN_MODEL_LIBRARY_ERR_INDEX_OPEN = -2,    /* the index was not opened */
    DEN_MODEL_LIBRARY_ERR_INDEX_READ = -3,    /* a read after open failed */
    DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT = -4,  /* a record/order disagreed */
    DEN_MODEL_LIBRARY_ERR_NO_TRACK = -5,      /* 0, or not this index's record */
    DEN_MODEL_LIBRARY_ERR_RANGE = -6,         /* a position past the list */
    DEN_MODEL_LIBRARY_ERR_BUFFER = -7         /* the text does not fit */
};

/* How much of each kind the index holds. `tracks` is the header's record count;
 * `artists` and `albums` are the runs of equal artist_id / album_id in their
 * precomputed orders; `formats[i]` is the number of records whose format byte
 * is i. */
struct den_model_library_counts
{
    uint32_t tracks;
    uint32_t artists;
    uint32_t albums;
    uint32_t formats[DEN_MODEL_LIBRARY_FORMAT_COUNT];
};

/* One track's metadata, as the model names it. `number` is the track tag from
 * the file, not the opaque reference; `album_id` and `artist_id` are the
 * grouping keys the lists above are built from. */
struct den_model_library_track_info
{
    uint64_t content_hash;
    uint32_t length_bytes;
    uint32_t duration_ms;
    uint16_t number;
    uint16_t disc;
    uint16_t year;
    uint8_t format;
    uint8_t bitrate;
    uint8_t flags;
    uint32_t album_id;
    uint32_t artist_id;
};

/* One entry of a grouped list: one artist or one album, the run of records it
 * owns in its order, and the run's first track as a reference. `first` is the
 * run's first position in that order, so the album screen can walk exactly
 * `tracks` positions of DEN_MODEL_LIBRARY_ORDER_ALBUM from it. */
struct den_model_library_entry
{
    uint32_t id;           /* artist_id or album_id */
    uint32_t tracks;       /* records in the run */
    uint32_t first;        /* the run's first order position */
    den_model_track track; /* the run's first record, by reference */
};

/*
 * A caller-owned cursor over one grouped list. Treat it as opaque: begin fills
 * it, next advances it, and editing it is how a caller asks for a refusal.
 */
struct den_model_library_view
{
    uint32_t order;   /* DEN_INDEX_ORDER_ARTIST or _ALBUM */
    uint32_t position;/* next order position to read */
    uint32_t index;   /* entries handed out so far */
    uint8_t kind;     /* ARTISTS or ALBUMS; 0 while unset */
};

/*
 * A caller-owned cursor over one artist's albums (§4.3). Treat it as opaque:
 * begin fills it, next advances it, and editing it is how a caller asks for a
 * refusal. `order` is DEN_INDEX_ORDER_ALBUM while the cursor is live, so a
 * zeroed cursor — or one from somewhere else — is refused instead of walking.
 */
struct den_model_library_artist_albums
{
    uint32_t order;     /* DEN_INDEX_ORDER_ALBUM while the cursor is live */
    uint32_t artist_id; /* the filter's key, from the artist reference */
    uint32_t position;  /* next album-order position to read */
    uint32_t index;     /* albums handed out so far */
};

/*
 * The library. The index and the cache are the caller's, opened and
 * initialised before this call and borrowed for the life of the struct; the
 * caller declares one den_index beside the cache, so a second reader can share
 * it or discard it and this struct never holds a copy that could disagree. A
 * struct whose open was refused must not be queried — call open again.
 */
struct den_model_library
{
    struct den_index *index;
    struct den_index_cache *cache;
    struct den_model_library_counts counts;
    /* §6.2's ladder, resolved at open: the artist-entry index for 'A' + i.
     * The index's 27th anchor bucket is not a letter and has no entry here. */
    uint32_t ladder[DEN_MODEL_LIBRARY_LADDER_LETTERS];
    int index_error;
};

/*
 * Open the library over `index`, which the caller opened with den_index_open,
 * and `cache`, which the caller initialised with den_index_cache_init. Both
 * are borrowed, not copied; `index` must be opened successfully before this
 * call, because this module reads no header or anchor table of its own. The
 * cache must be ready — its init accepted the two buffers and the slot count —
 * and this call refuses a null or unready one before it reads.
 *
 * The header and the anchors are already decoded by den_index_open. On a v1.1
 * index this call takes the counts from that header and resolves the ladder
 * by binary search over the artist directory, filling no cache page; on a v1
 * index it computes the counts and ladder through the cache, as the note
 * above says. Returns
 * DEN_MODEL_LIBRARY_OK, or
 * DEN_MODEL_LIBRARY_ERR_ARGUMENT for a null pointer or an unready cache, or
 * DEN_MODEL_LIBRARY_ERR_INDEX_OPEN when `index` was never opened or its
 * den_index_open refused, or _READ / _FORMAT when a read through it refuses. A
 * file that den_index_open refused is the caller's refusal to handle: this call
 * cannot make an unopened index open, and it refuses the failed index rather
 * than counting it as empty. The counts and the ladder are written only on
 * success, so a refused open leaves them as they were.
 */
int den_model_library_open(struct den_model_library *library,
                           struct den_index *index,
                           struct den_index_cache *cache);

/* The counts built at open. Refused with ARGUMENT when either pointer is null;
 * `counts` is untouched then. */
int den_model_library_counts(const struct den_model_library *library,
                             struct den_model_library_counts *counts);

/* The DEN_INDEX_ERR_* behind the last INDEX_* refusal, or DEN_INDEX_OK when
 * there has been none. Lets the error screen tell "not a DenPod index" from an
 * I/O failure without the library inventing a second vocabulary. */
int den_model_library_index_error(const struct den_model_library *library);

/*
 * One track's metadata by reference. Refused with ARGUMENT, NO_TRACK (the
 * reference is 0 or does not decode to a record of this index), INDEX_READ or
 * INDEX_FORMAT; `info` is untouched on every refusal.
 */
int den_model_library_track(struct den_model_library *library,
                            den_model_track track,
                            struct den_model_library_track_info *info);

/*
 * The four text fields of one track, by reference. `capacity` includes the
 * terminator, and a capacity of zero is ARGUMENT: there is no string that fits
 * a buffer of no bytes, and that is a bad argument rather than a buffer too
 * small. Refused with ARGUMENT (null, or zero capacity), NO_TRACK, BUFFER when
 * the string is longer than a nonzero buffer, or INDEX_READ / INDEX_FORMAT; the
 * buffer is untouched on every refusal, because the length is checked before
 * the text is written. BUFFER is always this module's own length check, never
 * the index reading a buffer it was given.
 */
int den_model_library_path(struct den_model_library *library,
                           den_model_track track, char *buffer,
                           size_t capacity);
int den_model_library_title(struct den_model_library *library,
                            den_model_track track, char *buffer,
                            size_t capacity);
int den_model_library_artist_name(struct den_model_library *library,
                                  den_model_track track, char *buffer,
                                  size_t capacity);
int den_model_library_album_name(struct den_model_library *library,
                                 den_model_track track, char *buffer,
                                 size_t capacity);

/*
 * Display text from the text region, by offset and byte length. This is the
 * truncating counterpart of the strict accessors above, and the difference is
 * the point of the pair: the strict functions refuse a buffer that is too
 * small with BUFFER, because a truncated path is a different file (§9.9) and
 * den_index_text says so in as many words. A screen drawing a name has no such
 * excuse and no such option — it must show a prefix — so this accessor reads
 * at most `capacity - 1` bytes, NUL-terminates, and returns OK instead of
 * refusing. `capacity` includes the terminator; `length` is the byte length
 * of the string at `offset` in the text region, as the caller measured it, and
 * no NUL is searched for.
 *
 * Truncation never leaves part of a codepoint: when the cut falls inside a
 * multi-byte UTF-8 sequence the incomplete sequence is dropped whole, and a
 * codepoint that ends exactly at `capacity - 1` is kept intact. That is the
 * whole of the trimming; the bytes before the cut are the pool's, valid UTF-8
 * as the writer wrote them.
 *
 * Refused with ARGUMENT — leaving `out` untouched, because every check here
 * runs before a byte is written — for a null library, index, cache or `out`,
 * a zero capacity, or an `[offset, offset + length)` range outside the text
 * region. A capacity of one is not a refusal: it yields "" and OK, after the
 * same validation, without reading. A failed read through the cache is
 * INDEX_READ / INDEX_FORMAT, as library_error maps it, with the raw index
 * error kept for den_model_library_index_error(). Non-const, like the other
 * reading accessors: the cache is mutated by a read, and the index error is
 * recorded on failure.
 *
 * On such a read failure, when `capacity` >= 1, `out` is NUL-terminated
 * (`""`) before the error is returned, even if the cache had already copied
 * a partial prefix into it. `out` is left untouched only on an ARGUMENT
 * refusal — a null library, index, cache or `out`, a zero capacity, or a
 * range outside the text region — each checked before a byte is written.
 */
int den_model_library_text_display(struct den_model_library *library,
                                   uint32_t offset, uint32_t length,
                                   char *out, uint32_t capacity);

/*
 * The mapping in both directions. `number` is the record's position in file
 * order (the index reader's `number`), not a position in any sort order.
 * reference refuses ARGUMENT on a null pointer and RANGE when `number` is past
 * the record count. number refuses ARGUMENT on a null pointer and NO_TRACK when
 * the reference is 0 or does not decode to a record of this index. Both leave
 * the output untouched when they refuse.
 */
int den_model_library_reference(const struct den_model_library *library,
                                uint32_t number, den_model_track *track);
int den_model_library_number(const struct den_model_library *library,
                             den_model_track track, uint32_t *number);

/*
 * The track at `position` of one precomputed order, as a reference. This is the
 * granularity behind the grouped lists: the album screen's tracks are
 * `entry.first` + 0 .. `entry.tracks` - 1 of the album order. Refused with
 * ARGUMENT for an order outside the four, RANGE for a position past the
 * records, or INDEX_READ / INDEX_FORMAT; `track` is untouched then.
 */
int den_model_library_order_track(struct den_model_library *library,
                                  den_model_library_order order,
                                  uint32_t position, den_model_track *track);

/*
 * Begin one grouped list: ARTISTS (the display-name order) or ALBUMS (the
 * artist-then-release-year order). Refused with ARGUMENT for any other kind or
 * a null pointer; `view` is untouched then.
 */
int den_model_library_begin(struct den_model_library *library,
                            den_model_library_kind kind,
                            struct den_model_library_view *view);

/*
 * The next entry of the list begun in `view`. Returns 1 and fills `entry`, 0 at
 * the end of the list, or a negative refusal: ARGUMENT for a null pointer or a
 * view that did not come from begin, RANGE for a view whose position is past
 * the records, or INDEX_READ / INDEX_FORMAT. `entry` is untouched on 0 and on
 * every refusal, and so is `view`: the cursor is committed only when an entry
 * is returned, so a refused call can be retried and returns the entry the
 * failure interrupted.
 */
int den_model_library_next(struct den_model_library *library,
                           struct den_model_library_view *view,
                           struct den_model_library_entry *entry);

/*
 * §6.2's letter ladder: the entry index of the first artist-list entry whose
 * display name is at or after `letter`, for `letter` in 'A'..'Z'.
 *
 * The edge semantics are §6.2's own. "Anything starting with a digit sorts
 * above the A", so the A answer is the first artist filed under A, not
 * necessarily entry 0. A letter whose run is empty answers with the first
 * artist after it — an empty bucket's anchor starts the next run — so a letter
 * before the first artist answers entry 0. A letter past the last artist
 * answers with the last entry: the ladder is an indicator over a moving list
 * (§6.2), and every turn lands on an entry that exists. "Only A-Z get anchors",
 * so any other byte, lower case included, is not a ladder question and is
 * refused with ARGUMENT. An empty artist list has no entry to answer with and
 * is refused with RANGE.
 *
 * `entry` is untouched on every refusal. No read happens here: the mapping was
 * resolved at open, during the artist walk the counts already make.
 */
int den_model_library_letter_entry(const struct den_model_library *library,
                                   char letter, uint32_t *entry);

/*
 * Begin an artist's album list. `artist` is any track reference of the artist
 * — an Artists list entry carries its run's first track — and the record's
 * artist_id becomes the filter's key. Refused with ARGUMENT for a null pointer,
 * NO_TRACK for a reference that is 0, outside this index's records, or not
 * 64-byte aligned (the same decode as every other reference), or INDEX_READ /
 * INDEX_FORMAT when the record cannot be read; the cursor is untouched then.
 */
int den_model_library_artist_albums_begin(
    struct den_model_library *library, den_model_track artist,
    struct den_model_library_artist_albums *cursor);

/*
 * The next album of the artist begun in `cursor`, in the album order §4.9 gave
 * the writer: an album entry whose first record carries the cursor's artist_id.
 * Returns 1 and fills `entry`, 0 at the end of the album walk, or a negative
 * refusal: ARGUMENT for a null pointer or a cursor that did not come from
 * begin, RANGE for a cursor whose position is past the records, or INDEX_READ /
 * INDEX_FORMAT. `entry` is untouched on 0 and on every refusal, and so is the
 * cursor: it is committed only when an album is returned, so a refused call can
 * be retried and returns the album the failure interrupted.
 *
 * This is a filter, not an index: every call reads album entries, so walking
 * one artist's list to its end costs O(albums) entry steps and one record read
 * per album — the entry's own first record, which is also where its artist
 * comes from, so an album is read once. The format carries no per-artist album
 * index (§9.9), and inventing one here would be a second truth to keep in sync.
 */
int den_model_library_artist_albums_next(
    struct den_model_library *library,
    struct den_model_library_artist_albums *cursor,
    struct den_model_library_entry *entry);

/*
 * Direct entry access by index — the random-access counterparts of the
 * grouped walks above. On a v1.1 index DEN_INDEX_HEADER_FLAG_DIRS is set and
 * each answer is one directory read through the file callback (O(1)), or a
 * binary search over a sorted directory region (O(log n)); no cache page is
 * filled. `entry.track` is reference_for(first_record): the run's first
 * record by reference, exactly as the walks above produce it. On a v1 index
 * each falls back to galloping the corresponding order walk (or, for
 * find_by_hash, one sequential pass over the records), with identical
 * answers. Refused with ARGUMENT for a null pointer, RANGE for an index past
 * the list, or INDEX_READ / INDEX_FORMAT; `entry` (and every other output)
 * is untouched on every refusal except the documented miss of
 * artist_album_count, which writes its insertion point. On a v1.1 index a
 * directory row whose run [first, first + tracks) or first record lies
 * outside the header's record count is INDEX_FORMAT, so a malformed row
 * cannot wrap a caller's position arithmetic onto another track.
 */
int den_model_library_artist_at(struct den_model_library *library,
                                uint32_t artist_idx,
                                struct den_model_library_entry *entry);
int den_model_library_album_at(struct den_model_library *library,
                               uint32_t album_idx,
                               struct den_model_library_entry *entry);

/*
 * One artist's albums in the artist-to-albums order: the albums whose first
 * record carries `artist_id`, ordered by album index within the artist.
 * `*out_first` is the first position of that artist's run in the sorted
 * artist-to-albums array and `*out_count` its length, so the run is positions
 * *out_first .. *out_first + *out_count - 1 of den_model_library_artist_album_at.
 * An artist with no albums answers DEN_MODEL_LIBRARY_ERR_RANGE with
 * *out_first at the insertion point and *out_count 0 — the one refusal that
 * writes its outputs, mirroring den_index_artist_albums_find. On a v1 index
 * the same pair is computed by one scan of the album walk, an album's artist
 * being its first record's artist_id, as the filter above reads it.
 */
int den_model_library_artist_album_count(struct den_model_library *library,
                                         uint32_t artist_id,
                                         uint32_t *out_first,
                                         uint32_t *out_count);

/*
 * The album at absolute position `aa_pos` of the artist-to-albums array: on
 * a v1.1 index one read of that entry plus one album-directory read; on a v1
 * index the same album found by scanning the album walk (no allocation, no
 * sort storage). `*out_album_index` is that album's index in the album list
 * — the argument den_model_library_album_at takes — and `*entry` its entry,
 * written only on success. Refused with RANGE for a position past the array.
 */
int den_model_library_artist_album_at(struct den_model_library *library,
                                      uint32_t aa_pos,
                                      uint32_t *out_album_index,
                                      struct den_model_library_entry *entry);

/*
 * The track carrying `content_hash`, by reference: reference_for(record) for
 * the record den_index_hash_find names on a v1.1 index (O(log tracks)), or
 * the first record in file order carrying it on a v1 index (one sequential
 * pass). Refused with RANGE when no record carries it; `*out_track` is
 * untouched then and on every other refusal.
 */
int den_model_library_find_by_hash(struct den_model_library *library,
                                   uint64_t content_hash,
                                   den_model_track *out_track);

#endif /* DEN_MODEL_LIBRARY_H */
