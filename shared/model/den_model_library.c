/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * den_model_library.c — §12.2's library over the index of §9.9.
 *
 * What this file adds to the index reader is one decision and the walks and
 * questions around it:
 *  - the reference encoding (record file offset + 1, so 0 stays "no track"),
 *  - the counts, built at open by walking the artist order and the album order
 *    once each, because the format carries no artist, album or format count,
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
    uint32_t records = library->index->header.records;
    uint32_t following;
    uint32_t number = 0;
    uint32_t id;
    uint32_t count = 1;
    den_model_track first;
    int rc;

    rc = read_position(library, order, position, &number, &record);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    id = entry_id(&record, kind);
    first = reference_for(library, number);
    *artist_id = record.artist_id;
    following = position + 1u;

    while (following < records)
    {
        rc = read_position(library, order, following, NULL, &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;
        if (entry_id(&record, kind) != id)
            break;
        ++count;
        ++following;
    }

    entry->id = id;
    entry->tracks = count;
    entry->first = position;
    entry->track = first;
    *next = following;
    return DEN_MODEL_LIBRARY_OK;
}

/*
 * The counts: the header's record count, the runs of each grouping id in its
 * order, and one tally per format byte. Both walks read every record, which is
 * the open cost the header documents. The format tally rides the artist walk
 * because that walk already sees every record and §9.9 guarantees its order is
 * a permutation of them.
 *
 * The ladder rides that same walk. Anchors are record positions, and the screen
 * scrolls to entry indices of the grouped artist list, so when a new artist
 * entry starts at `position` it answers every letter whose anchor run starts at
 * or before that position and has not been answered. An empty bucket's first
 * position is the next run's start, so a letter with no artist gets the first
 * artist after it; a letter whose anchor is past the last record stays
 * unanswered here and is clamped to the last entry below.
 */
static int count_kinds(struct den_model_library *library,
                       struct den_model_library_counts *counts,
                       uint32_t *ladder)
{
    struct den_index_record record;
    struct den_index_anchor anchor;
    uint32_t records = library->index->header.records;
    uint32_t position;
    uint32_t previous = 0;
    uint32_t groups = 0;
    uint32_t letter;
    unsigned int format;
    int have = 0;
    int rc;

    counts->tracks = records;
    for (format = 0; format < DEN_MODEL_LIBRARY_FORMAT_COUNT; ++format)
        counts->formats[format] = 0;
    for (letter = 0; letter < DEN_MODEL_LIBRARY_LADDER_LETTERS; ++letter)
        ladder[letter] = 0;
    letter = 0; /* the loop ends at the bound; the walk below starts at A */

    for (position = 0; position < records; ++position)
    {
        rc = read_position(library, DEN_INDEX_ORDER_ARTIST, position, NULL,
                           &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;

        if (!have || record.artist_id != previous)
        {
            /* The ladder's anchors are the writer's; ask the index for each
             * pending letter rather than reading its table, so the model keeps
             * no second path into layer 4's state. */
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
            previous = record.artist_id;
            have = 1;
        }
        if (record.format < DEN_MODEL_LIBRARY_FORMAT_COUNT)
            ++counts->formats[record.format];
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

    groups = 0;
    previous = 0;
    have = 0;
    for (position = 0; position < records; ++position)
    {
        rc = read_position(library, DEN_INDEX_ORDER_ALBUM, position, NULL,
                           &record);
        if (rc != DEN_MODEL_LIBRARY_OK)
            return rc;

        if (!have || record.album_id != previous)
        {
            ++groups;
            previous = record.album_id;
            have = 1;
        }
    }
    counts->albums = groups;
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

    rc = count_kinds(library, &counts, ladder);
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

int den_model_library_track(struct den_model_library *library,
                            den_model_track track,
                            struct den_model_library_track_info *info)
{
    struct den_index_record record;
    uint32_t number = 0;
    int rc;

    if (library == NULL || info == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    rc = number_for_ref(library, track, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    rc = den_index_record(library->index, library->cache, number, &record);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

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

    if ((uint64_t)offset >= index->header.text_bytes)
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
    uint32_t number = 0;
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

    rc = number_for_ref(library, track, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    rc = den_index_record(library->index, library->cache, number, &record);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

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
    uint32_t artist_id = 0;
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
                    &candidate, &next, &artist_id);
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
    uint32_t number = 0;
    int rc;

    if (library == NULL || cursor == NULL)
        return DEN_MODEL_LIBRARY_ERR_ARGUMENT;

    rc = number_for_ref(library, artist, &number);
    if (rc != DEN_MODEL_LIBRARY_OK)
        return rc;

    rc = den_index_record(library->index, library->cache, number, &record);
    if (rc != DEN_INDEX_OK)
        return library_error(library, rc);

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
