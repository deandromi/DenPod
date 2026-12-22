/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_library.c — §12.2's library over the index of §9.9.
 *
 * What this file adds to the index reader is one decision and the walks and
 * questions around it:
 *  - the reference encoding (record file offset + 1, so 0 stays "no track"),
 *  - the counts, built at open by jumping the runs of the artist and album
 *    orders and reading the records once in file order for the format tally,
 *    because the format carries no artist, album or format count,
 *  - the grouped lists, which collapse a run of equal ids in an order into
 *    one entry. The library never compares two names and never sorts: §9.9
 *    says the companion has already done that, and the order array is the
 *    answer,
 *  - the ladder's letter-to-entry mapping, resolved during the artist walk the
 *    counts already make, and the Artist screen's album filter, which walks
 *    the album order and reads one record per entry.
 *
 * No floating point, no divide, no allocation, no recursion, no state outside
 * the caller's struct (§12.10, §13). The only arithmetic that could become a
 * divide is the reference decode, and DEN_INDEX_RECORD_BYTES is fixed at 64 by
 * the assertion below, so it is a shift.
 */
#include "den_model_library.h"

#include "den_index_cache.h"

/*
 * The reference decode shifts the delta by 6 and masks with 63. Both are only
 * the record size while the format's record is 64 bytes; if that ever changes,
 * this line refuses to compile and the mapping is reconsidered instead of
 * silently decoding another index's records.
 */
typedef char den_model_library_record_bytes_must_be_64[
    (DEN_INDEX_RECORD_BYTES == 64u) ? 1 : -1];

/*
 * The ladder array is indexed by letter and the index's first 26 anchors are
 * A-Z; the 27th is the non-letter bucket. If the alphabet or the format's
 * anchor count ever changes, this refuses to compile rather than answering one
 * bucket off.
 */
typedef char den_model_library_ladder_must_be_a_to_z[
    (DEN_MODEL_LIBRARY_LADDER_LETTERS == (unsigned int)('Z' - 'A' + 1) &&
     DEN_INDEX_ANCHOR_COUNT == DEN_MODEL_LIBRARY_LADDER_LETTERS + 1u) ? 1 : -1];

/*
 * The counts array is indexed by the format byte and the model's header states
 * the bound without including den_index.h; this refuses to compile if the
 * index's vocabulary grows a kind the model would not count. The two constants
 * are one contract, and this line is where the seam is checked.
 */
typedef char den_model_library_format_count_must_match_index[
    (DEN_MODEL_LIBRARY_FORMAT_COUNT == (DEN_INDEX_FORMAT_AAC + 1u)) ? 1 : -1];

/* Which text field a text accessor wants. Internal: the four public functions
 * differ only here. */
enum den_model_library_text
{
    DEN_MODEL_LIBRARY_TEXT_PATH = 0,
    DEN_MODEL_LIBRARY_TEXT_TITLE = 1,
    DEN_MODEL_LIBRARY_TEXT_ARTIST = 2,
    DEN_MODEL_LIBRARY_TEXT_ALBUM = 3
};

/*
 * Translate one index refusal into the library's class name, keeping the raw
 * code for den_model_library_index_error(). A caller that asked a question of
 * the reader gets the reader's why; a caller that asked a question of this
 * module gets one of the library's own names.
 */
static int library_error(struct den_model_library *library, int error)
{
    library->index_error = error;

    switch (error)
    {
    case DEN_INDEX_ERR_ARGUMENT:
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    case DEN_INDEX_ERR_IO:
        return DEN_MODEL_LIBRARY_ERR_INDEX_READ;
    case DEN_INDEX_ERR_BUFFER:
        /* Only the text path can see an index BUFFER, and it has already checked
         * the string's length against the caller's capacity (text_for). So this
         * cannot mean the caller's buffer: it means the text disagreed with
         * itself between the counting read and the decoding one, which is the
         * index's format. This module's own BUFFER is returned by text_for, and
         * only there. */
        return DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT;
    default:
        return DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT;
    }
}

/*
 * The same translation for the v1.1 directory readers, which name a miss
 * DEN_INDEX_ERR_RANGE — an answer this module also spells RANGE. Keeping the
 * mapping separate leaves library_error's answers for the order/record reads
 * exactly as they were.
 */
static int library_error_for_dir(struct den_model_library *library, int error)
{
    library->index_error = error;

    switch (error)
    {
    case DEN_INDEX_ERR_ARGUMENT:
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    case DEN_INDEX_ERR_IO:
        return DEN_MODEL_LIBRARY_ERR_INDEX_READ;
    case DEN_INDEX_ERR_RANGE:
        return DEN_MODEL_LIBRARY_ERR_RANGE;
    default:
        return DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT;
    }
}

/*
 * The run one entry owns in `kind`'s order begins with `record`. Artists group
 * by artist_id, albums by album_id; §9.9's writer keeps a group contiguous.
 */
static uint32_t entry_id(const struct den_index_record *record,
                         den_model_library_kind kind)
{
    if (kind == DEN_MODEL_LIBRARY_ARTISTS)
        return record->artist_id;
    return record->album_id;
}

static unsigned int kind_order(den_model_library_kind kind)
{
    if (kind == DEN_MODEL_LIBRARY_ARTISTS)
        return DEN_INDEX_ORDER_ARTIST;
    return DEN_INDEX_ORDER_ALBUM;
}

static unsigned int index_order(den_model_library_order order)
{
    switch (order)
    {
    case DEN_MODEL_LIBRARY_ORDER_ARTIST:
        return DEN_INDEX_ORDER_ARTIST;
    case DEN_MODEL_LIBRARY_ORDER_ALBUM:
        return DEN_INDEX_ORDER_ALBUM;
    case DEN_MODEL_LIBRARY_ORDER_TITLE:
        return DEN_INDEX_ORDER_TITLE;
    default:
        return DEN_INDEX_ORDER_PATH;
    }
}

/*
 * Reference `number` of this index. The caller has already checked `number`
 * against the header's record count; the + 1 is what keeps 0 free. The offset
 * cannot wrap: den_index_open checked that the records region is inside the
 * file, so the last record's offset is at least 64 bytes below the top of a
 * uint64_t.
 */
static den_model_track reference_for(const struct den_model_library *library,
                                     uint32_t number)
{
    return (den_model_track)(library->index->header.records_offset +
                             (uint64_t)number * DEN_INDEX_RECORD_BYTES + 1u);
}

/*
 * The record number behind a reference, or NO_TRACK. The checks are the
 * encoding read backwards: not 0, inside the records region, 64-byte aligned,
 * and before the end of the records. A stale reference from another index can
 * pass all four and name a different track; the number carries no identity, and
 * that is the caller's state to discard when the index changes.
 */
static int number_for_ref(const struct den_model_library *library,
                          den_model_track track, uint32_t *number)
{
    uint64_t offset;
    uint64_t delta;
    uint64_t base;

    if (track == DEN_MODEL_TRACK_NONE)
        return DEN_MODEL_LIBRARY_ERR_NO_TRACK;

    offset = (uint64_t)track - 1u;
    base = library->index->header.records_offset;
    if (offset < base)
        return DEN_MODEL_LIBRARY_ERR_NO_TRACK;

    delta = offset - base;
    if ((delta & (uint64_t)(DEN_INDEX_RECORD_BYTES - 1u)) != 0u)
        return DEN_MODEL_LIBRARY_ERR_NO_TRACK;
    delta >>= 6; /* the assertion at the top pins the record to 2^6 bytes */

    if (delta >= (uint64_t)library->index->header.records)
        return DEN_MODEL_LIBRARY_ERR_NO_TRACK;

    *number = (uint32_t)delta;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The record at `position` of `order`, with its file-order number when the
 * caller wants it. One place for the two reader calls, so every walk below has
 * the same error mapping.
 */
static int read_position(struct den_model_library *library, unsigned int order,
                         uint32_t position, uint32_t *number,
                         struct den_index_record *record)
{
    uint32_t found = 0;
    int rc;

    rc = den_index_order_position(library->index, library->cache, order,
                                  position, &found);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

    rc = den_index_record(library->index, library->cache, found, record);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

    if (number != NULL)
        *number = found;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * One past the last record of the run that starts at `start` in `order`: the
 * first position whose entry_id is not `target_id`, or `records` when the run
 * reaches the end of the order. The caller has just read the record at `start`
 * and knows its id, so `start` is a member and never a guess, and `start` is
 * below the record count.
 *
 * Gallop, then bisect: probes at start + 1, + 2, + 4 ... find a bound in
 * O(log run) reads, and the bisection between the last member and the first
 * non-member costs the same again. A linear scan is O(run), which the artist
 * walk paid once per record of the file. The predicate is monotone because
 * §9.9's writer keeps a run contiguous; that is what makes the skipped
 * positions safe to assume members.
 */
static int run_end(struct den_model_library *library, unsigned int order,
                   den_model_library_kind kind, uint32_t start,
                   uint32_t target_id, uint32_t *end)
{
    struct den_index_record record;
    uint32_t records = library->index->header.records;
    uint32_t lo = start;             /* last position known to be a member */
    uint32_t span = records - start; /* positions from lo to the end */
    uint32_t step = 1u;
    uint32_t hi;
    int rc;

    /*
     * The step is clamped to the span before it is added, so no probe can wrap,
     * and the doubling below never leaves the span, so `step` cannot wrap
     * either: a run longer than 2^31 would otherwise double to zero.
     */
    for (;;)
    {
        uint32_t probe;

        if (step >= span)
        {
            hi = records;
            break;
        }
        probe = lo + step;
        rc = read_position(library, order, probe, NULL, &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
        if (entry_id(&record, kind) != target_id)
        {
            hi = probe;
            break;
        }
        lo = probe;
        span -= step;
        if (step >= span || step > span - step)
            step = span; /* the next probe lands on the end and is clamped */
        else
            step <<= 1;
    }

    /*
     * Bisect (lo, hi): lo is a member, hi is the end or a non-member. Every
     * midpoint is strictly between them, so it is a position that exists.
     */
    while (hi - lo > 1u)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);

        rc = read_position(library, order, mid, NULL, &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
        if (entry_id(&record, kind) == target_id)
            lo = mid;
        else
            hi = mid;
    }

    *end = hi;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * One grouped entry: the run of equal ids that begins at `position` of `order`,
 * read as den_model_library_entry, plus two facts the walks' callers need:
 *
 *   - `next`, where the following entry starts (past the run's last record);
 *   - `artist_id`, the run's first record's artist, which is the album filter's
 *     key. §9.9's writer files an album under one artist, so the album's first
 *     record speaks for it — and because this read belongs to the grouping
 *     anyway, the filter does not read that record a second time.
 *
 * Reads only: the caller's entry and cursor are written by the callers, after
 * this returns OK. A refused read therefore cannot leave a walk past a record
 * it never returned. Both callers check `position < records` before they call.
 */
static int entry_step(struct den_model_library *library, unsigned int order,
                      den_model_library_kind kind, uint32_t position,
                      struct den_model_library_entry *entry, uint32_t *next,
                      uint32_t *artist_id)
{
    struct den_index_record record;
    uint32_t following = 0;
    uint32_t number = 0;
    uint32_t id;
    den_model_track first;
    int rc;

    rc = read_position(library, order, position, &number, &record);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    id = entry_id(&record, kind);
    first = reference_for(library, number);
    if (artist_id != NULL)
        *artist_id = record.artist_id;

    rc = run_end(library, order, kind, position, id, &following);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    entry->id = id;
    entry->tracks = following - position;
    entry->first = position;
    entry->track = first;
    *next = following;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The grouped entry at `wanted` of `kind`'s list by walking the order with
 * run jumps — the v1 fallback behind the direct accessors below. Counts were
 * built at open, so an index past them is RANGE before a read is made. When
 * `artist_id` is non-null it receives the run's first record's artist, the
 * album filter's key. `entry` is written only on success.
 */
static int grouped_entry_at(struct den_model_library *library,
                            den_model_library_kind kind, uint32_t wanted,
                            struct den_model_library_entry *entry,
                            uint32_t *artist_id)
{
    struct den_model_library_entry candidate;
    uint32_t total = kind == DEN_MODEL_LIBRARY_ARTISTS
                         ? library->counts.artists
                         : library->counts.albums;
    uint32_t records = library->index->header.records;
    uint32_t position = 0;
    uint32_t current = 0;
    uint32_t next = 0;
    uint32_t found_artist = 0;
    int rc;

    if (wanted >= total)
        return DEN_MODEL_LIBRARY_ERR_RANGE;

    while (position < records)
    {
        rc = entry_step(library, kind_order(kind), kind, position, &candidate,
                        &next, &found_artist);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
        if (current == wanted)
        {
            *entry = candidate;
            if (artist_id != NULL)
                *artist_id = found_artist;
            return DEN_MODEL_LIBRARY_OK;
        }
        ++current;
        position = next;
    }
    return DEN_MODEL_LIBRARY_ERR_RANGE;
}

/*
 * A directory entry as a grouped entry. The directory's `first_record` is a
 * record number in file order, so the run's first track is its reference —
 * the same value entry_step builds from the order walk. A first_record past
 * the records disagrees with the header that counted them: INDEX_FORMAT,
 * recorded as the header refusal it is. Writes `entry` only on success.
 *
 * The run itself is checked the same way: [first, first + tracks) must lie
 * inside the order the header counted, and the sum is taken in 64 bits so a
 * malformed row cannot wrap uint32. A wrapped first + tracks looks like a
 * small position, and a caller walking the run — the album screen reads
 * first + 0 .. first + tracks - 1 of the order — would land on another
 * track instead of being refused.
 */
static int entry_from_dir(struct den_model_library *library, uint32_t id,
                          uint32_t tracks, uint32_t first, uint32_t first_record,
                          struct den_model_library_entry *entry)
{
    struct den_model_library_entry candidate;

    if ((uint64_t)first + (uint64_t)tracks >
        (uint64_t)library->index->header.records)
    {
        library->index_error = DEN_INDEX_ERR_HEADER;
        return DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT;
    }
    if (first_record >= library->index->header.records)
    {
        library->index_error = DEN_INDEX_ERR_HEADER;
        return DEN_MODEL_LIBRARY_ERR_INDEX_FORMAT;
    }

    candidate.id = id;
    candidate.tracks = tracks;
    candidate.first = first;
    candidate.track = reference_for(library, first_record);
    *entry = candidate;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The counts: the header's record count, the runs of each grouping id in its
 * order, and one tally per format byte. A run costs one read at its start and
 * then run_end's jump, so the two grouped walks are O(runs log run) reads; the
 * format tally is the one pass that reads every record, and it reads them in
 * file order, where 64-byte records share a 4 KiB page instead of one random
 * page per track.
 *
 * The ladder rides the artist walk. Anchors are record positions, and the
 * screen scrolls to entry indices of the grouped artist list, so when a new
 * artist entry starts at `position` it answers every letter whose anchor run
 * starts at or before that position and has not been answered. That check ran
 * at every run start before and runs at every run start now -- `groups` changes
 * nowhere else -- so the answers are the same ones, bit for bit. An empty
 * bucket's first position is the next run's start, so a letter with no artist
 * gets the first artist after it; a letter whose anchor is past the last record
 * stays unanswered here and is clamped to the last entry below.
 */
static int count_kinds(struct den_model_library *library,
                       struct den_model_library_counts *counts,
                       uint32_t *ladder)
{
    struct den_index_record record;
    struct den_index_anchor anchor;
    uint32_t records = library->index->header.records;
    uint32_t position;
    uint32_t groups = 0;
    uint32_t letter;
    uint32_t number;
    unsigned int format;
    int rc;

    counts->tracks = records;
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
        counts->formats[format] = 0;
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
        ladder[letter] = 0;
    letter = 0; /* the loop ends at the bound; the walk below starts at A */

    for (position = 0; position < records; )
    {
        rc = read_position(library, DEN_INDEX_ORDER_ARTIST, position, NULL,
                           &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;

        /* The ladder's anchors are the writer's; ask the index for each
         * pending letter rather than reading its table, so the model keeps no
         * second path into layer 4's state. */
        while (letter < DEN_MODEL_LIBRARY_LADDER_LETTERS)
        {
            rc = den_index_anchor(library->index, (unsigned int)letter,
                                  &anchor);
            if (rc != DEN_INDEX_OK)
                return library_error(library, rc);
            if (anchor.first > position)
                break;
            ladder[letter] = groups;
            ++letter;
        }
        ++groups;

        rc = run_end(library, DEN_INDEX_ORDER_ARTIST,
                     DEN_MODEL_LIBRARY_ARTISTS, position, record.artist_id,
                     &position);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
    }
    counts->artists = groups;

    /* A letter with no artist at or after it answers with the last entry, so
     * the ladder never names a position past the list. The value is unused for
     * an empty list, which letter_entry refuses before reading it. */
    while (letter < DEN_MODEL_LIBRARY_LADDER_LETTERS)
    {
        ladder[letter] = groups == 0u ? 0u : groups - 1u;
        ++letter;
    }

    /* The format tally, in file order: one strictly increasing record number
     * per iteration, so consecutive reads are consecutive 64-byte records. */
    for (number = 0; number < records; ++number)
    {
        rc = den_index_record(library->index, library->cache, number, &record);
        if (rc != DEN_INDEX_OK)
            return library_error(library, rc);
        if (record.format < DEN_MODEL_LIBRARY_FORMAT_COUNT)
            ++counts->formats[record.format];
    }

    groups = 0;
    for (position = 0; position < records; )
    {
        rc = read_position(library, DEN_INDEX_ORDER_ALBUM, position, NULL,
                           &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;

        ++groups;
        rc = run_end(library, DEN_INDEX_ORDER_ALBUM, DEN_MODEL_LIBRARY_ALBUMS,
                     position, record.album_id, &position);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
    }
    counts->albums = groups;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The v1.1 counts and ladder, from the header den_index_open already decoded.
 * No cache page is filled: the counts are header fields, the anchors are the
 * in-memory table den_index_anchor reads, and the ladder's binary search
 * reads artist-directory entries through the file callback. The ladder
 * answer for a letter is the first artist entry whose run starts at or after
 * the letter's anchor — the same answer count_kinds gives: an anchor inside
 * a run answers the next entry, an empty bucket's anchor starts the next run,
 * and a letter past the last artist clamps to the last entry.
 */
static int count_kinds_v11(struct den_model_library *library,
                           struct den_model_library_counts *counts,
                           uint32_t *ladder)
{
    unsigned int format;
    uint32_t letter;

    counts->tracks = library->index->header.records;
    counts->artists = library->index->header.artist_count;
    counts->albums = library->index->header.album_count;
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
        counts->formats[format] = library->index->header.format_counts[format];

    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
    {
        struct den_index_anchor anchor;
        uint32_t lo = 0;
        uint32_t hi = counts->artists;
        int rc;

        rc = den_index_anchor(library->index, (unsigned int)letter, &anchor);
        if (rc != DEN_INDEX_OK)
            return library_error(library, rc);

        while (lo < hi)
        {
            struct den_index_artist_dir dir;
            uint32_t mid = lo + ((hi - lo) >> 1);

            rc = den_index_artist_dir_read(library->index, mid, &dir);
            if (rc != DEN_INDEX_OK)
                return library_error_for_dir(library, rc);
            if (dir.first < anchor.first)
                lo = mid + 1u;
            else
                hi = mid;
        }
        ladder[letter] = lo >= counts->artists
                             ? (counts->artists == 0u ? 0u
                                                      : counts->artists - 1u)
                             : lo;
    }
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The cache is ready when den_index_cache_init() accepted it: both buffers are
 * present and there is a slot. The query belongs in den_index_cache.h, and the
 * storage lane owns it; until it exists this is its one copy in the model,
 * kept here rather than inline in open so a second copy cannot appear. It
 * reads the three fields init wrote and nothing else.
 */
static int cache_ready(const struct den_index_cache *cache)
{
    return (cache->pages != NULL) && (cache->tags != NULL) &&
           (cache->slots != 0u);
}

int den_model_library_open(struct den_model_library *library,
                           struct den_index *index,
                           struct den_index_cache *cache)
{
    struct den_model_library_counts counts;
    uint32_t ladder[DEN_MODEL_LIBRARY_LADDER_LETTERS];
    uint32_t letter;
    int rc;

    if (library == NULL || index == NULL || cache == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (!cache_ready(cache))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (index->read == NULL ||
        index->header.anchors_bytes != (uint64_t)DEN_INDEX_ANCHOR_COUNT * 8u)
    {
        /* Not an opened index: den_index_open is the caller's, and a struct
         * with no read seam or no decoded anchor table has no header to count.
         * parse_header pins anchors_bytes at 27 * 8, so a failed open is
         * refused here instead of being counted as an empty library; the
         * caller still owns the reason, which its den_index_open return
         * carried. */
        library->index_error = DEN_INDEX_ERR_ARGUMENT;
        return DEN_MODEL_LIBRARY_ERR_INDEX_OPEN;
    }

    library->index = index;
    library->cache = cache;
    library->index_error = DEN_INDEX_OK;

    rc = den_index_has_dirs(index) != 0
             ? count_kinds_v11(library, &counts, ladder)
             : count_kinds(library, &counts, ladder);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    library->counts = counts;
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
        library->ladder[letter] = ladder[letter];
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_counts(const struct den_model_library *library,
                             struct den_model_library_counts *counts)
{
    if (library == NULL || counts == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    *counts = library->counts;
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_index_error(const struct den_model_library *library)
{
    if (library == NULL)
        return DEN_INDEX_ERR_ARGUMENT;
    return library->index_error;
}

static int record_for_ref(struct den_model_library *library,
                          den_model_track track,
                          struct den_index_record *record)
{
    uint32_t number = 0;
    int rc;

    rc = number_for_ref(library, track, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    rc = den_index_record(library->index, library->cache, number, record);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_track(struct den_model_library *library,
                            den_model_track track,
                            struct den_model_library_track_info *info)
{
    struct den_index_record record;
    int rc;

    if (library == NULL || info == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    rc = record_for_ref(library, track, &record);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    info->content_hash = record.content_hash;
    info->length_bytes = record.length_bytes;
    info->duration_ms = record.duration_ms;
    info->number = record.track;
    info->disc = record.disc;
    info->year = record.year;
    info->format = record.format;
    info->bitrate = record.bitrate;
    info->flags = record.flags;
    info->album_id = record.album_id;
    info->artist_id = record.artist_id;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * Whether `[offset, offset + length)` lies inside the index's text region.
 * One bounds check for both text readers below: text_length asks for one byte
 * (its NUL), the display accessor for the caller's whole length. The sum is
 * 64-bit, so a wrapped 32-bit offset-plus-length cannot pass as a small range
 * inside the pool.
 */
static int text_range_ok(const struct den_index *index, uint32_t offset,
                         uint32_t length)
{
    return (uint64_t)offset + (uint64_t)length <= index->header.text_bytes;
}

/*
 * The length of the string at `offset`, without writing one: the same byte walk
 * den_index_text does, but counting. A text accessor uses it to refuse a buffer
 * that is too small before the caller's bytes are touched; it is not a second
 * text reader, because den_index_text still does the decoding afterwards.
 */
static int text_length(struct den_index *index, struct den_index_cache *cache,
                       uint32_t offset, size_t *length)
{
    uint64_t limit;
    uint64_t base;
    size_t used = 0;

    if (!text_range_ok(index, offset, 1u))
        return DEN_INDEX_ERR_RANGE;

    base = index->header.text_offset + offset;
    limit = index->header.text_bytes - offset;

    while ((uint64_t)used < limit)
    {
        uint8_t byte = 0;
        int rc = den_index_cache_read(cache, index, base + used, &byte, 1);
        if (rc != DEN_INDEX_OK)
            return rc;
        if (byte == 0)
        {
            *length = used;
            return DEN_INDEX_OK;
        }
        ++used;
    }
    return DEN_INDEX_ERR_HEADER;
}

static int text_for(struct den_model_library *library, den_model_track track,
                    unsigned int which, char *buffer, size_t capacity)
{
    struct den_index_record record;
    uint32_t offset;
    size_t length = 0;
    int rc;

    if (library == NULL || buffer == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (capacity == 0u)
    {
        /* The header's promise: a zero-byte buffer is a bad argument, not a
         * string that did not fit. BUFFER is this module's answer for a real
         * capacity the string is longer than, and only that. */
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    }

    rc = record_for_ref(library, track, &record);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    switch (which)
    {
    case DEN_MODEL_LIBRARY_TEXT_PATH:
        offset = record.path_offset;
        break;
    case DEN_MODEL_LIBRARY_TEXT_TITLE:
        offset = record.title_offset;
        break;
    case DEN_MODEL_LIBRARY_TEXT_ARTIST:
        offset = record.artist_offset;
        break;
    default:
        offset = record.album_offset;
        break;
    }

    rc = text_length(library->index, library->cache, offset, &length);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);
    if ((uint64_t)length + 1u > (uint64_t)capacity)
        return DEN_MODEL_LIBRARY_ERR_BUFFER;

    /* The length was just checked against `capacity`, so an index BUFFER here
     * cannot mean the caller's buffer; library_error maps it as the format
     * disagreement it is. */
    rc = den_index_text(library->index, library->cache, offset, buffer,
                        capacity);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_path(struct den_model_library *library,
                           den_model_track track, char *buffer,
                           size_t capacity)
{
    return text_for(library, track, DEN_MODEL_LIBRARY_TEXT_PATH, buffer,
                    capacity);
}

int den_model_library_title(struct den_model_library *library,
                            den_model_track track, char *buffer,
                            size_t capacity)
{
    return text_for(library, track, DEN_MODEL_LIBRARY_TEXT_TITLE, buffer,
                    capacity);
}

int den_model_library_artist_name(struct den_model_library *library,
                                  den_model_track track, char *buffer,
                                  size_t capacity)
{
    return text_for(library, track, DEN_MODEL_LIBRARY_TEXT_ARTIST, buffer,
                    capacity);
}

int den_model_library_album_name(struct den_model_library *library,
                                 den_model_track track, char *buffer,
                                 size_t capacity)
{
    return text_for(library, track, DEN_MODEL_LIBRARY_TEXT_ALBUM, buffer,
                    capacity);
}

/*
 * The truncating display counterpart of text_for above, which is left exactly
 * as strict as it was: a path that does not fit is BUFFER there, never a
 * prefix. Here a prefix is the contract, so the only refusals are a bad
 * argument, a range outside the text pool, or a failed read. See the header.
 */
int den_model_library_text_display(struct den_model_library *library,
                                   uint32_t offset, uint32_t length,
                                   char *out, uint32_t capacity)
{
    uint64_t base;
    uint32_t count;
    uint32_t end;
    int rc;

    if (library == NULL || out == NULL || library->index == NULL ||
        library->cache == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (capacity == 0u)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (!text_range_ok(library->index, offset, length))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (capacity == 1u)
    {
        out[0] = '\0';
        return DEN_MODEL_LIBRARY_OK;
    }

    /* A full fit reads `length` bytes; a truncation reads capacity - 1 and
     * leaves the last byte for the terminator. The branches converge on
     * `count`, and only the truncation branch needs the UTF-8 trim below. */
    count = length < capacity ? length : capacity - 1u;
    base = library->index->header.text_offset + (uint64_t)offset;
    rc = den_index_cache_read(library->cache, library->index, base, out,
                              (size_t)count);
    if (rc != DEN_INDEX_OK)
    {
        /* The cache copies page by page, so a failed later page may already
         * have left a partial prefix in `out`. `out` is non-null and
         * `capacity` > 1 here (checked above), so empty it before refusing:
         * a caller that ignores the error must not display half a string. */
        out[0] = '\0';
        return library_error(library, rc);
    }

    end = count;
    if (length >= capacity && end != 0u)
    {
        /* The cut may fall inside a codepoint. Find the lead byte of the
         * codepoint the cut lands in by stepping back over at most three
         * continuation bytes (10xxxxxx), then compare how many bytes that
         * lead promises with how many the buffer actually holds:
         *
         *   - fewer present than promised: the sequence is incomplete, so
         *     drop back to the lead byte;
         *   - exactly as many present: the codepoint ends right at the cut
         *     and is kept whole -- counting continuations alone would
         *     wrongly drop it;
         *   - no continuation at all and the last byte is a bare lead: a
         *     multi-byte sequence whose continuations are past the cut, so
         *     the lead goes too. An ASCII last byte promises one byte and
         *     is complete as it stands.
         *
         * A buffer of nothing but continuation bytes has no lead in reach;
         * it is all incomplete sequence, and goes whole. */
        uint32_t pos = end;
        uint32_t scanned = 0u;

        while (pos != 0u && scanned < 3u &&
               (((uint8_t)out[pos - 1u] & 0xC0u) == 0x80u))
        {
            --pos;
            ++scanned;
        }
        if (pos < end)
        {
            if (pos == 0u)
            {
                end = 0u;
            }
            else
            {
                uint8_t lead = (uint8_t)out[pos - 1u];
                uint32_t expected;

                if ((lead & 0xF8u) == 0xF0u)
                    expected = 4u;
                else if ((lead & 0xF0u) == 0xE0u)
                    expected = 3u;
                else if ((lead & 0xE0u) == 0xC0u)
                    expected = 2u;
                else
                    expected = 1u;
                if ((end - (pos - 1u)) < expected)
                    end = pos - 1u;
            }
        }
        else
        {
            uint8_t last = (uint8_t)out[end - 1u];

            if (((last & 0xF8u) == 0xF0u) || ((last & 0xF0u) == 0xE0u) ||
                ((last & 0xE0u) == 0xC0u))
                --end;
        }
    }

    out[end] = '\0';
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_reference(const struct den_model_library *library,
                                uint32_t number, den_model_track *track)
{
    if (library == NULL || track == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (number >= library->index->header.records)
        return DEN_MODEL_LIBRARY_ERR_RANGE;

    *track = reference_for(library, number);
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_number(const struct den_model_library *library,
                             den_model_track track, uint32_t *number)
{
    uint32_t found = 0;
    int rc;

    if (library == NULL || number == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    rc = number_for_ref(library, track, &found);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    *number = found;
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_order_track(struct den_model_library *library,
                                  den_model_library_order order,
                                  uint32_t position, den_model_track *track)
{
    uint32_t number = 0;
    int rc;

    if (library == NULL || track == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (order > DEN_MODEL_LIBRARY_ORDER_PATH)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (position >= library->index->header.records)
        return DEN_MODEL_LIBRARY_ERR_RANGE;

    rc = den_index_order_position(library->index, library->cache,
                                  index_order(order), position, &number);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

    *track = reference_for(library, number);
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_begin(struct den_model_library *library,
                            den_model_library_kind kind,
                            struct den_model_library_view *view)
{
    if (library == NULL || view == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (kind != DEN_MODEL_LIBRARY_ARTISTS && kind != DEN_MODEL_LIBRARY_ALBUMS)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    view->kind = kind;
    view->order = (uint32_t)kind_order(kind);
    view->position = 0;
    view->index = 0;
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_next(struct den_model_library *library,
                           struct den_model_library_view *view,
                           struct den_model_library_entry *entry)
{
    struct den_model_library_entry candidate;
    uint32_t next = 0;
    uint32_t records;
    int rc;

    if (library == NULL || view == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (view->kind != DEN_MODEL_LIBRARY_ARTISTS &&
        view->kind != DEN_MODEL_LIBRARY_ALBUMS)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (view->order != (uint32_t)kind_order(view->kind))
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    records = library->index->header.records;
    if (view->position > records)
        return DEN_MODEL_LIBRARY_ERR_RANGE;
    if (view->position == records)
        return 0;

    rc = entry_step(library, view->order, view->kind, view->position,
                    &candidate, &next, NULL);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    /* The cursor moves only now: a refused step above left it on the entry it
     * had returned, so the same call can be retried. */
    *entry = candidate;
    view->position = next;
    ++view->index;
    return 1;
}

int den_model_library_letter_entry(const struct den_model_library *library,
                                   char letter, uint32_t *entry)
{
    if (library == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (letter < 'A' || letter > 'Z')
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (library->counts.artists == 0u)
        return DEN_MODEL_LIBRARY_ERR_RANGE;

    *entry = library->ladder[(uint32_t)(letter - 'A')];
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_artist_albums_begin(
    struct den_model_library *library, den_model_track artist,
    struct den_model_library_artist_albums *cursor)
{
    struct den_index_record record;
    int rc;

    if (library == NULL || cursor == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    rc = record_for_ref(library, artist, &record);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    cursor->order = (uint32_t)DEN_INDEX_ORDER_ALBUM;
    cursor->artist_id = record.artist_id;
    cursor->position = 0;
    cursor->index = 0;
    return DEN_MODEL_LIBRARY_OK;
}

int den_model_library_artist_albums_next(
    struct den_model_library *library,
    struct den_model_library_artist_albums *cursor,
    struct den_model_library_entry *entry)
{
    struct den_model_library_entry candidate;
    uint32_t position;
    uint32_t next = 0;
    uint32_t artist_id = 0;
    uint32_t records;
    int rc;

    if (library == NULL || cursor == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;
    if (cursor->order != (uint32_t)DEN_INDEX_ORDER_ALBUM)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    records = library->index->header.records;
    if (cursor->position > records)
        return DEN_MODEL_LIBRARY_ERR_RANGE;

    position = cursor->position;
    while (position < records)
    {
        /* One album entry of the ordinary walk; the filter only decides which
         * ones the caller sees. The grouping stays in one place (§3.1.2), and
         * the entry's own first record supplies the artist — one read of the
         * album, not two. */
        rc = entry_step(library, DEN_INDEX_ORDER_ALBUM,
                        DEN_MODEL_LIBRARY_ALBUMS, position, &candidate, &next,
                        &artist_id);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;

        position = next;
        if (artist_id == cursor->artist_id)
        {
            /* The cursor moves only now, for the same reason next does: a
             * refused step above left it on the last album it returned. */
            *entry = candidate;
            cursor->position = position;
            ++cursor->index;
            return 1;
        }
    }

    /* The end of the walk is an answer, not a refusal: settle the cursor at the
     * end so repeating the call is the same answer without walking again. */
    cursor->position = position;
    return 0;
}

int den_model_library_artist_at(struct den_model_library *library,
                                uint32_t artist_idx,
                                struct den_model_library_entry *entry)
{
    if (library == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (den_index_has_dirs(library->index) != 0)
    {
        struct den_index_artist_dir dir;
        int rc;

        if (artist_idx >= library->counts.artists)
            return DEN_MODEL_LIBRARY_ERR_RANGE;
        rc = den_index_artist_dir_read(library->index, artist_idx, &dir);
        if (rc != DEN_INDEX_OK)
            return library_error_for_dir(library, rc);
        return entry_from_dir(library, dir.artist_id, dir.tracks, dir.first,
                              dir.first_record, entry);
    }

    return grouped_entry_at(library, DEN_MODEL_LIBRARY_ARTISTS, artist_idx,
                            entry, NULL);
}

int den_model_library_album_at(struct den_model_library *library,
                               uint32_t album_idx,
                               struct den_model_library_entry *entry)
{
    if (library == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (den_index_has_dirs(library->index) != 0)
    {
        struct den_index_album_dir dir;
        int rc;

        if (album_idx >= library->counts.albums)
            return DEN_MODEL_LIBRARY_ERR_RANGE;
        rc = den_index_album_dir_read(library->index, album_idx, &dir);
        if (rc != DEN_INDEX_OK)
            return library_error_for_dir(library, rc);
        return entry_from_dir(library, dir.album_id, dir.tracks, dir.first,
                              dir.first_record, entry);
    }

    return grouped_entry_at(library, DEN_MODEL_LIBRARY_ALBUMS, album_idx,
                            entry, NULL);
}

int den_model_library_artist_album_count(struct den_model_library *library,
                                         uint32_t artist_id,
                                         uint32_t *out_first,
                                         uint32_t *out_count)
{
    if (library == NULL || out_first == NULL || out_count == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (den_index_has_dirs(library->index) != 0)
    {
        uint32_t first = 0;
        uint32_t count = 0;
        int rc = den_index_artist_albums_find(library->index, artist_id, &first,
                                              &count);

        if (rc == DEN_INDEX_OK)
        {
            *out_first = first;
            *out_count = count;
            return DEN_MODEL_LIBRARY_OK;
        }
        if (rc == DEN_INDEX_ERR_RANGE)
        {
            /* The documented miss: the outputs carry the empty result. */
            *out_first = first;
            *out_count = count;
            library->index_error = rc;
            return DEN_MODEL_LIBRARY_ERR_RANGE;
        }
        return library_error_for_dir(library, rc);
    }

    {
        struct den_model_library_entry candidate;
        uint32_t records = library->index->header.records;
        uint32_t position = 0;
        uint32_t first = 0;
        uint32_t count = 0;
        uint32_t next = 0;
        uint32_t album_artist = 0;

        while (position < records)
        {
            int rc = entry_step(library, DEN_INDEX_ORDER_ALBUM,
                                DEN_MODEL_LIBRARY_ALBUMS, position, &candidate,
                                &next, &album_artist);

            if (rc != DEN_MODEL_LIBRARY_OK)
                return rc;
            if (album_artist < artist_id)
                ++first;
            else if (album_artist == artist_id)
                ++count;
            position = next;
        }

        *out_first = first;
        *out_count = count;
        return count != 0u ? DEN_MODEL_LIBRARY_OK
                           : DEN_MODEL_LIBRARY_ERR_RANGE;
    }
}

int den_model_library_artist_album_at(struct den_model_library *library,
                                      uint32_t aa_pos,
                                      uint32_t *out_album_index,
                                      struct den_model_library_entry *entry)
{
    if (library == NULL || out_album_index == NULL || entry == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (den_index_has_dirs(library->index) != 0)
    {
        struct den_index_artist_album link;
        struct den_index_album_dir dir;
        int rc;

        rc = den_index_artist_album_at(library->index, aa_pos, &link);
        if (rc != DEN_INDEX_OK)
            return library_error_for_dir(library, rc);

        rc = den_index_album_dir_read(library->index, link.album_index, &dir);
        if (rc != DEN_INDEX_OK)
            return library_error_for_dir(library, rc);

        /* entry_from_dir writes `entry` only on success, and the album index
         * is committed here for the same reason entry_step commits at the
         * end: a refusal above left both outputs untouched. */
        rc = entry_from_dir(library, dir.album_id, dir.tracks, dir.first,
                            dir.first_record, entry);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
        *out_album_index = link.album_index;
        return DEN_MODEL_LIBRARY_OK;
    }

    {
        struct den_model_library_entry candidate;
        uint32_t records = library->index->header.records;
        uint32_t position;
        uint32_t next = 0;
        uint32_t album_artist = 0;
        uint32_t remaining = aa_pos;
        uint32_t target = 0;
        uint32_t within = 0;
        uint32_t previous = 0;
        uint32_t seen = 0;
        uint32_t album_index = 0;
        int have_previous = 0;
        int rc;

        if (aa_pos >= library->counts.albums)
            return DEN_MODEL_LIBRARY_ERR_RANGE;

        /*
         * The sorted array groups albums by artist, so walk its distinct
         * artists in ascending order — each step the smallest album artist
         * past the previous group, found by one scan of the album walk —
         * subtracting group lengths until `remaining` lands inside one. No
         * storage is held between scans; the walk is re-read, in cache.
         */
        for (;;)
        {
            uint32_t best = 0;
            uint32_t group = 0;
            int have_best = 0;

            position = 0;
            while (position < records)
            {
                rc = entry_step(library, DEN_INDEX_ORDER_ALBUM,
                                DEN_MODEL_LIBRARY_ALBUMS, position, &candidate,
                                &next, &album_artist);
                if (rc != DEN_MODEL_LIBRARY_OK)
                    return rc;
                if (have_previous && album_artist <= previous)
                {
                    position = next;
                    continue;
                }
                if (!have_best || album_artist < best)
                {
                    best = album_artist;
                    have_best = 1;
                }
                position = next;
            }
            if (!have_best)
                return DEN_MODEL_LIBRARY_ERR_RANGE;

            position = 0;
            while (position < records)
            {
                rc = entry_step(library, DEN_INDEX_ORDER_ALBUM,
                                DEN_MODEL_LIBRARY_ALBUMS, position, &candidate,
                                &next, &album_artist);
                if (rc != DEN_MODEL_LIBRARY_OK)
                    return rc;
                if (album_artist == best)
                    ++group;
                position = next;
            }

            if (remaining < group)
            {
                target = best;
                within = remaining;
                break;
            }
            remaining -= group;
            previous = best;
            have_previous = 1;
        }

        position = 0;
        while (position < records)
        {
            rc = entry_step(library, DEN_INDEX_ORDER_ALBUM,
                            DEN_MODEL_LIBRARY_ALBUMS, position, &candidate,
                            &next, &album_artist);
            if (rc != DEN_MODEL_LIBRARY_OK)
                return rc;
            if (album_artist == target)
            {
                if (seen == within)
                {
                    *out_album_index = album_index;
                    *entry = candidate;
                    return DEN_MODEL_LIBRARY_OK;
                }
                ++seen;
            }
            ++album_index;
            position = next;
        }
        return DEN_MODEL_LIBRARY_ERR_RANGE;
    }
}

int den_model_library_find_by_hash(struct den_model_library *library,
                                   uint64_t content_hash,
                                   den_model_track *out_track)
{
    if (library == NULL || out_track == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    if (den_index_has_dirs(library->index) != 0)
    {
        uint32_t record = 0;
        int rc = den_index_hash_find(library->index, content_hash, &record);

        if (rc == DEN_INDEX_OK)
        {
            *out_track = reference_for(library, record);
            return DEN_MODEL_LIBRARY_OK;
        }
        if (rc == DEN_INDEX_ERR_RANGE)
        {
            library->index_error = rc;
            return DEN_MODEL_LIBRARY_ERR_RANGE;
        }
        return library_error_for_dir(library, rc);
    }

    {
        struct den_index_record record;
        uint32_t records = library->index->header.records;
        uint32_t number;

        for (number = 0; number < records; ++number)
        {
            int rc = den_index_record(library->index, library->cache, number,
                                      &record);

            if (rc != DEN_INDEX_OK)
                return library_error(library, rc);
            if (record.content_hash == content_hash)
            {
                *out_track = reference_for(library, number);
                return DEN_MODEL_LIBRARY_OK;
            }
        }
        return DEN_MODEL_LIBRARY_ERR_RANGE;
    }
}
