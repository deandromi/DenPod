#include "den_library_playlists.h"

#include "den_hfs_catalog.h"
#include "den_library_paths.h"
#include "den_library_sidecar.h"

/* --- playlists ------------------------------------------------------------ */

/* A `.m3u` or `.m3u8`, case-insensitively: a Mac writes the extension the
 * person typed. */
static uint8_t lb_ends_with(const char *text, const char *suffix)
{
    size_t length = 0u;
    size_t tail = 0u;
    size_t i;

    if ((text == NULL) || (suffix == NULL))
        return 0u;
    while (text[length] != '\0')
        ++length;
    while (suffix[tail] != '\0')
        ++tail;
    if (tail > length)
        return 0u;
    for (i = 0u; i < tail; ++i)
    {
        if (den_library_text_lower(text[length - tail + i]) != den_library_text_lower(suffix[i]))
            return 0u;
    }
    return 1u;
}

static uint8_t lb_is_m3u_name(const char *name)
{
    return (lb_ends_with(name, ".m3u") || lb_ends_with(name, ".m3u8")) ? 1u
                                                                      : 0u;
}

/* A file's name without its extension: the playlist's title, as §4.3's tile
 * shows it. The last dot wins, and a name with no dot is the whole name. */
static void lb_strip_extension(char *out, uint32_t capacity, const char *name)
{
    uint32_t end = 0u;
    uint32_t dot = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    if (name != NULL)
    {
        while (name[end] != '\0')
        {
            if (name[end] == '.')
                dot = end;
            ++end;
        }
    }
    if ((dot == 0u) && (name != NULL))
        dot = end;
    for (i = 0u; (i < dot) && (i + 1u < capacity); ++i)
        out[i] = name[i];
    out[i] = '\0';
}

/* `left` then `right`, with one terminator. */
static void lb_join(char *out, uint32_t capacity, const char *left,
                    const char *right)
{
    uint32_t at = 0u;
    uint32_t i;

    if ((out == NULL) || (capacity == 0u))
        return;
    for (i = 0u; (left[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = left[i];
        ++at;
    }
    for (i = 0u; (right[i] != '\0') && (at + 1u < capacity); ++i)
    {
        out[at] = right[i];
        ++at;
    }
    out[at] = '\0';
}

/* Binary-search `[low, high)` in ORDER_PATH for `wanted`. */
static int lb_find_track_range(den_library_bridge *b, uint32_t low,
                               uint32_t high, const char *wanted,
                               den_model_track *out)
{
    while (low < high)
    {
        uint32_t mid = low + ((high - low) >> 1);
        den_model_track track = DEN_MODEL_TRACK_NONE;
        int order = 0;
        int rc;

        if (den_model_library_order_track(&b->library,
                                          DEN_MODEL_LIBRARY_ORDER_PATH, mid,
                                          &track)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        rc = den_library_paths_compare(b, track, wanted, &order);
        if (rc != 0)
            return -1;
        if (order == 0)
        {
            *out = track;
            return 1;
        }
        if (order < 0)
            low = mid + 1u;
        else
            high = mid;
    }
    return 0;
}

/* The index's path order stores tagged tracks sorted before the
 * DEN_INDEX_FLAG_UNSORTED tail (each segment sorted by pathSort). Search both
 * segments so an unsorted track sorting earlier cannot hide a tagged one. */
static int lb_find_track(den_library_bridge *b, const char *wanted,
                         den_model_track *out)
{
    uint32_t total = b->library.counts.tracks;
    uint32_t sorted_end = b->sorted_end;
    int found;

    if (total == 0u)
        return 0;
    if (b->sorted_end_valid == 0u)
        return -1;
    found = lb_find_track_range(b, 0u, sorted_end, wanted, out);
    if (found != 0)
        return found;
    return lb_find_track_range(b, sorted_end, total, wanted, out);
}

/* One m3u line, trimmed, resolved against the index. DEN_MODEL_TRACK_NONE
 * when the line is empty, a comment, over-long, or names no track (a missing
 * file in a playlist is skipped, not a refusal of the whole list). */
static den_model_track lb_m3u_line_track(den_library_bridge *b, char *line,
                                         uint32_t length, uint8_t overflow)
{
    uint32_t start = 0u;
    uint32_t end = length;
    uint32_t k;
    den_model_track track = DEN_MODEL_TRACK_NONE;

    if (overflow != 0u)
        return DEN_MODEL_TRACK_NONE;
    while ((start < end) && ((line[start] == ' ') || (line[start] == '\t')))
        ++start;
    while ((end > start)
           && ((line[end - 1u] == ' ') || (line[end - 1u] == '\t')
               || (line[end - 1u] == '\r')))
        --end;
    if ((start == end) || (line[start] == '#'))
        return DEN_MODEL_TRACK_NONE;
    for (k = 0u; k + start < end; ++k)
        line[k] = line[start + k];
    line[end - start] = '\0';
    if (lb_find_track(b, line, &track) == 1)
        return track;
    return DEN_MODEL_TRACK_NONE;
}

/* Find the slot for `name`, creating it (and copying its title) when new.
 * Returns 0 only when the screen already holds DEN_LIBRARY_PLAYLISTS_MAX. */
static uint8_t lb_playlist_slot(den_library_bridge *b, const char *name,
                                uint32_t *out_slot)
{
    uint32_t i;

    for (i = 0u; i < b->playlist_count; ++i)
    {
        if (den_library_text_same(b->playlist_titles[i], name) != 0u)
        {
            *out_slot = i;
            return 1u;
        }
    }
    if (b->playlist_count >= DEN_LIBRARY_PLAYLISTS_MAX)
        return 0u;
    *out_slot = b->playlist_count;
    b->playlist_count++;
    den_library_text_copy(b->playlist_titles[*out_slot],
            (uint32_t)sizeof b->playlist_titles[*out_slot], name);
    return 1u;
}

static void lb_playlist_meta_fill(den_library_bridge *b, uint32_t slot,
                                  uint32_t total)
{
    den_library_text_count(b->playlist_metas[slot],
                  (uint32_t)sizeof b->playlist_metas[slot], total, " tracks");
    b->playlist_items[slot].title = b->playlist_titles[slot];
    b->playlist_items[slot].meta = b->playlist_metas[slot];
    b->playlist_items[slot].cover_68 = NULL;
    b->playlist_items[slot].mosaic_kinds[0] = (uint8_t)(slot % 6u);
    b->playlist_items[slot].mosaic_kinds[1] = (uint8_t)((slot + 1u) % 6u);
    b->playlist_items[slot].mosaic_kinds[2] = (uint8_t)((slot + 2u) % 6u);
    b->playlist_items[slot].mosaic_kinds[3] = (uint8_t)((slot + 3u) % 6u);
}

typedef struct lb_playlist_scan
{
    den_model_track *out;
    uint64_t next;
    uint64_t cover;
    uint32_t start;
    uint32_t capacity;
    uint32_t copied;
    uint32_t resolved;
    uint8_t discover;
} lb_playlist_scan;

static void lb_hfs_finish_line(den_library_bridge *b, lb_playlist_scan *scan,
                               char *line, uint32_t length, uint8_t overflow,
                               uint64_t next)
{
    den_model_track track = lb_m3u_line_track(b, line, length, overflow);
    if (track == DEN_MODEL_TRACK_NONE)
        return;
    if (scan->discover != 0u && scan->cover == 0u)
    {
        struct den_model_library_track_info info;
        if (den_library_bridge_track_info(b, track, &info) == 0)
            scan->cover = info.content_hash;
    }
    if (scan->resolved++ >= scan->start && scan->copied < scan->capacity)
    {
        scan->out[scan->copied++] = track;
        scan->next = next;
    }
}

/* Discovery counts resolved tracks and records sparse line boundaries.
 * Later reads resume at one of those boundaries or the end of the cached
 * window. Missing files and comments never consume a logical position. */
static int lb_hfs_playlist_range(den_library_bridge *b,
                                 den_library_playlist *desc,
                                 lb_playlist_scan *scan)
{
    struct den_hfs_file file;
    uint64_t offset = scan->next;
    char line[512];
    uint32_t line_len = 0u;
    uint8_t overflow = 0u;

    if (den_hfs_filesystem_open_file(&b->filesystem, desc->hfs_path, &file)
        != DEN_HFS_OK)
        return 0;

    uint64_t seek_step = (file.size / DEN_LIBRARY_PLAYLIST_SEEKS) + 1u;
    uint64_t seek_at = seek_step;
    while (offset < file.size)
    {
        uint64_t remaining = file.size - offset;
        size_t bytes = remaining < sizeof b->playlist_scratch ?
                       (size_t)remaining : sizeof b->playlist_scratch;
        if (den_hfs_file_read(&file, offset, b->playlist_scratch, bytes, NULL)
            != DEN_HFS_OK)
            return 0;

        size_t first = 0u;
        if (offset == 0u && bytes >= 3u &&
            (uint8_t)b->playlist_scratch[0] == 0xEFu &&
            (uint8_t)b->playlist_scratch[1] == 0xBBu &&
            (uint8_t)b->playlist_scratch[2] == 0xBFu)
            first = 3u;
        for (size_t i = first; i < bytes; ++i)
        {
            char c = b->playlist_scratch[i];
            if (c == '\n')
            {
                uint64_t next = offset + i + 1u;
                lb_hfs_finish_line(b, scan, line, line_len, overflow, next);
                line_len = 0u;
                overflow = 0u;
                if (scan->discover == 0u && scan->copied == scan->capacity)
                    return 1;
                if (scan->discover != 0u && next >= seek_at &&
                    desc->seek_count < DEN_LIBRARY_PLAYLIST_SEEKS)
                {
                    den_library_playlist_seek *seek = &desc->seeks[desc->seek_count++];
                    seek->position = scan->resolved;
                    seek->offset = next;
                    seek_at = next + seek_step;
                }
            }
            else if (c != '\r')
            {
                if (line_len + 1u < sizeof line)
                    line[line_len++] = c;
                else
                    overflow = 1u;
            }
        }
        offset += bytes;
    }
    if (line_len != 0u || overflow != 0u)
        lb_hfs_finish_line(b, scan, line, line_len, overflow, offset);
    return 1;
}

/* Both queue playback and the screen use this window reader. When extending
 * the shared window in place, the overlapping prefix moves toward slot zero. */
uint32_t den_library_playlists_copy_range(den_library_bridge *b, uint32_t slot,
                                       uint32_t start, den_model_track *out,
                                       uint32_t max_count, uint64_t *next)
{
    if (b == NULL || out == NULL || max_count == 0u || slot >= b->playlist_count)
        return 0u;
    den_library_playlist *desc = &b->playlist_data[slot];
    if (desc->is_memory != 0u)
    {
        if (start >= desc->mem_len)
            return 0u;
        uint32_t n = den_library_text_min_u32(max_count, desc->mem_len - start);
        for (uint32_t i = 0u; i < n; ++i)
            out[i] = desc->refs[start + i];
        return n;
    }
    if (start >= desc->track_count)
        return 0u;
    lb_playlist_scan scan = {0};
    scan.out = out;
    scan.start = start;
    scan.capacity = den_library_text_min_u32(max_count, desc->track_count - start);
    if (slot == b->playlist_cache_slot && start >= desc->first_cached_pos)
    {
        uint32_t local = start - desc->first_cached_pos;
        if (local < desc->cached_len)
        {
            scan.copied = den_library_text_min_u32(scan.capacity, desc->cached_len - local);
            for (uint32_t i = 0u; i < scan.copied; ++i)
                out[i] = b->playlist_cache_refs[local + i];
        }
        scan.resolved = desc->first_cached_pos + desc->cached_len;
        scan.next = b->playlist_cache_next;
    }
    if (scan.copied < scan.capacity)
    {
        uint32_t wanted = start + scan.copied;
        for (uint32_t i = 0u; i < desc->seek_count; ++i)
        {
            const den_library_playlist_seek *seek = &desc->seeks[i];
            if (seek->position > wanted)
                break;
            if (seek->offset > scan.next)
            {
                scan.resolved = seek->position;
                scan.next = seek->offset;
            }
        }
        /* The stream appends after any rows copied from the cache. */
        (void)lb_hfs_playlist_range(b, desc, &scan);
    }
    if (next != NULL)
        *next = scan.next;
    return scan.copied;
}

static void lb_playlist_rebind(den_library_bridge *b)
{
    den_library_text_count(b->playlist_count_text,
                  (uint32_t)sizeof b->playlist_count_text, b->playlist_count,
                  NULL);
    if (b->app != NULL)
    {
        den_ui_playlists_init(&b->app->playlists, b->playlist_items,
                              b->playlist_count);
        b->app->playlists.count_text = b->playlist_count_text;
    }
}

den_err den_library_bridge_add_playlist_m3u(den_library_bridge *bridge,
                                            const char *name, const char *data,
                                            size_t length)
{
    den_library_playlist *list;
    uint32_t slot = 0u;
    uint32_t at = 0u;
    uint32_t resolved = 0u;
    size_t pos = 0u;
    char line[512];

    if ((bridge == NULL) || (name == NULL) || (name[0] == '\0')
        || (data == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    if (lb_playlist_slot(bridge, name, &slot) == 0u)
        return DEN_ERR_FULL;

    list = &bridge->playlist_data[slot];
    /* Replacing the playlist that owns the pool tail rewinds its segment. */
    if ((list->is_memory != 0u)
        && (list->mem_offset + list->mem_len == bridge->playlist_pool_used))
        bridge->playlist_pool_used = list->mem_offset;
    list->refs = NULL;
    list->count = 0u;
    list->track_count = 0u;
    list->cover_hash = 0u;
    list->mem_offset = bridge->playlist_pool_used;
    list->mem_len = 0u;
    list->first_cached_pos = 0u;
    list->cached_len = 0u;
    list->is_memory = 1u;
    if (bridge->playlist_cache_slot == slot)
        bridge->playlist_cache_slot = DEN_LIBRARY_PLAYLISTS_MAX;
    list->hfs_path[0] = '\0';

    /* A UTF-8 BOM is not a path and not a comment. */
    if ((length >= 3u)
        && ((unsigned char)data[0] == 0xEFu)
        && ((unsigned char)data[1] == 0xBBu)
        && ((unsigned char)data[2] == 0xBFu))
    {
        pos = 3u;
    }

    while (pos <= length)
    {
        char c = (char)0;

        at = 0u;
        while (pos < length)
        {
            c = data[pos];
            ++pos;
            if (c == '\n')
                break;
            if ((at + 1u < (uint32_t)sizeof line))
            {
                line[at] = (c == '\r') ? '\0' : c;
                if (c != '\r')
                    ++at;
            }
        }
        line[at] = '\0';
        if ((pos >= length) && (at == 0u))
            break;

        {
            den_model_track track = lb_m3u_line_track(bridge, line, at, 0u);

            if (track != DEN_MODEL_TRACK_NONE)
            {
                if (resolved == 0u)
                {
                    struct den_model_library_track_info info;

                    if (den_library_bridge_track_info(bridge, track, &info)
                        == 0)
                        list->cover_hash = info.content_hash;
                }
                ++resolved;
                if (bridge->playlist_pool_used
                    < DEN_LIBRARY_PLAYLIST_TRACK_POOL)
                {
                    if (list->refs == NULL)
                        list->refs = &bridge->playlist_track_pool
                                              [bridge->playlist_pool_used];
                    bridge->playlist_track_pool[bridge->playlist_pool_used] =
                        track;
                    bridge->playlist_pool_used++;
                    list->mem_len++;
                }
            }
        }
        if (pos >= length)
            break;
    }

    list->count = list->mem_len;
    list->track_count = resolved;
    lb_playlist_meta_fill(bridge, slot, resolved);
    bridge->playlist_loaded = 0u;
    lb_playlist_rebind(bridge);
    return DEN_OK;
}

/* The device's playlist directory: every `.m3u` and `.m3u8` in `/Playlists`,
 * registered by path and streamed on demand (one scan here for its total and
 * first cover). A directory that does not exist is not an error — a volume
 * with no playlists shows an empty screen — and one file that fails to read
 * is skipped for the same reason a line is. */
void den_library_playlists_open_dir(den_library_bridge *b)
{
    struct den_hfs_entry directory;
    struct den_hfs_entry entry;
    struct den_hfs_catalog_iter iter;
    char path[600];

    if (den_hfs_catalog_lookup_path(&b->filesystem.catalog, "/Playlists",
                                    &directory)
        != DEN_HFS_OK)
        return;
    if (directory.is_directory == 0u)
        return;

    if (den_hfs_catalog_iterate(&b->filesystem.catalog, directory.id, &iter,
                                &entry)
        <= 0)
        return;

    do
    {
        uint32_t slot = 0u;
        char title[DEN_LIBRARY_ALBUM_TITLE_BYTES];
        den_library_playlist *list;

        if ((entry.is_directory != 0u) || (entry.name[0] == '.')
            || (lb_is_m3u_name(entry.name) == 0u))
            continue;

        lb_join(path, (uint32_t)sizeof path, "/Playlists/", entry.name);
        lb_strip_extension(title, (uint32_t)sizeof title, entry.name);

        den_library_playlist found = {0};
        den_library_text_copy(found.hfs_path, (uint32_t)sizeof found.hfs_path, path);
        lb_playlist_scan scan = {
            .out = b->playlist_cache_refs,
            .capacity = DEN_LIBRARY_WINDOW,
            .discover = 1u
        };
        b->playlist_cache_slot = UINT32_MAX;
        if (!lb_hfs_playlist_range(b, &found, &scan) ||
            lb_playlist_slot(b, title, &slot) == 0u)
            continue;

        list = &b->playlist_data[slot];
        /* Replacing a memory playlist of the same name rewinds its segment. */
        if (list->is_memory != 0u &&
            list->mem_offset + list->mem_len == b->playlist_pool_used)
            b->playlist_pool_used = list->mem_offset;
        found.refs = b->playlist_cache_refs;
        found.cached_len = scan.copied;
        found.count = found.track_count = scan.resolved;
        found.cover_hash = scan.cover;
        *list = found;
        b->playlist_cache_slot = slot;
        b->playlist_cache_next = scan.next;
        lb_playlist_meta_fill(b, slot, scan.resolved);
        b->playlist_loaded = 0u;
        lb_playlist_rebind(b);
    } while (den_hfs_catalog_next(&b->filesystem.catalog, &iter, &entry) > 0);
}

/* Fill the loaded playlist's track window at `base`: from the pool for a
 * memory playlist, by streaming the disk file for an HFS one (which also
 * refreshes the descriptor's cached window). The UI count stays the whole
 * resolved total. */
void den_library_playlists_fill_window(den_library_bridge *b, uint32_t base)
{
    uint32_t total = b->playlist_track_count;
    uint32_t len;
    uint32_t i;
    den_library_playlist *list;

    if ((b->playlist_loaded_index >= b->playlist_count) || (total == 0u))
    {
        b->playlist_tracks_base = 0u;
        b->playlist_tracks_len = 0u;
        if (b->app != NULL)
        {
            b->app->playlist_detail.tracks_base = 0u;
            b->app->playlist_detail.tracks_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    list = &b->playlist_data[b->playlist_loaded_index];
    if (list->is_memory != 0u)
    {
        len = den_library_text_min_u32(DEN_LIBRARY_WINDOW,
                         (base < list->mem_len) ? (list->mem_len - base) : 0u);
    }
    else
    {
        len = den_library_playlists_copy_range(b, b->playlist_loaded_index, base,
                                     b->playlist_cache_refs, DEN_LIBRARY_WINDOW,
                                     &b->playlist_cache_next);
        b->playlist_cache_slot = b->playlist_loaded_index;
        list->first_cached_pos = base;
        list->cached_len = len;
        list->refs = b->playlist_cache_refs;
    }
    for (i = 0u; i < len; ++i)
    {
        den_model_track track;
        struct den_model_library_track_info info;
        char artist[DEN_LIBRARY_ARTIST_NAME_BYTES];

        track = (list->is_memory != 0u)
                    ? b->playlist_track_pool[list->mem_offset + base + i]
                    : b->playlist_cache_refs[i];
        den_library_text_count(b->playlist_track_numbers[i],
                      (uint32_t)sizeof b->playlist_track_numbers[i],
                      base + i + 1u, NULL);
        den_library_text_copy(b->playlist_track_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        (void)den_library_bridge_display_title(b, track,
                                       b->playlist_track_titles[i],
                                       DEN_LIBRARY_TRACK_TITLE_BYTES);
        artist[0] = '\0';
        (void)den_library_bridge_display_artist_name(b, track, artist,
                                             sizeof artist);
        if (den_model_library_track(&b->library, track, &info)
            == DEN_MODEL_LIBRARY_OK)
        {
            char duration[DEN_LIBRARY_TRACK_DURATION_BYTES];

            den_library_text_duration(duration, (uint32_t)sizeof duration,
                             info.duration_ms);
            den_library_text_copy(b->playlist_track_metas[i],
                    (uint32_t)sizeof b->playlist_track_metas[i], artist);
            {
                uint32_t at = 0u;
                uint32_t k;

                while ((at + 1u < (uint32_t)sizeof b->playlist_track_metas[i])
                       && (b->playlist_track_metas[i][at] != '\0'))
                    ++at;
                if ((at > 0u)
                    && (at + 3u < (uint32_t)sizeof b->playlist_track_metas[i]))
                {
                    b->playlist_track_metas[i][at] = ' ';
                    b->playlist_track_metas[i][at + 1u] = '-';
                    b->playlist_track_metas[i][at + 2u] = ' ';
                    at += 3u;
                }
                for (k = 0u; (duration[k] != '\0')
                            && (at + 1u
                                < (uint32_t)sizeof b->playlist_track_metas[i]);
                     ++k)
                {
                    b->playlist_track_metas[i][at] = duration[k];
                    ++at;
                }
                b->playlist_track_metas[i][at] = '\0';
            }
        }
        else
        {
            b->playlist_track_metas[i][0] = '\0';
        }

        b->playlist_tracks[i].number = b->playlist_track_numbers[i];
        b->playlist_tracks[i].title = b->playlist_track_titles[i];
        b->playlist_tracks[i].meta = b->playlist_track_metas[i];
    }
    b->playlist_tracks_base = base;
    b->playlist_tracks_len = len;
    if (b->app != NULL)
    {
        b->app->playlist_detail.tracks = b->playlist_tracks;
        b->app->playlist_detail.track_count = total;
        b->app->playlist_detail.tracks_base = base;
        b->app->playlist_detail.tracks_window = len;
    }
}

void den_library_playlists_load(den_library_bridge *b, uint32_t index)
{
    const den_library_playlist *list;

    if (b->playlist_count == 0u)
    {
        b->playlist_track_count = 0u;
        b->playlist_tracks_base = 0u;
        b->playlist_tracks_len = 0u;
        b->playlist_loaded = 0u;
        if (b->app != NULL)
            den_ui_playlist_detail_init(&b->app->playlist_detail, NULL, NULL, 0u);
        return;
    }
    if (index >= b->playlist_count)
        index = 0u;
    list = &b->playlist_data[index];

    den_library_text_copy(b->playlist_meta_title, DEN_LIBRARY_META_BYTES,
            b->playlist_titles[index]);
    den_library_text_count(b->playlist_meta_line1, DEN_LIBRARY_META_BYTES,
                  list->track_count, " tracks");
    b->playlist_meta_line2[0] = '\0';
    b->playlist_meta.title = b->playlist_meta_title;
    b->playlist_meta.line1 = b->playlist_meta_line1;
    b->playlist_meta.line2 = b->playlist_meta_line2;
    b->playlist_meta.cover_68 = den_library_sidecar_cover68(b, list->cover_hash);
    b->playlist_meta.mosaic_kinds[0] = b->playlist_items[index].mosaic_kinds[0];
    b->playlist_meta.mosaic_kinds[1] = b->playlist_items[index].mosaic_kinds[1];
    b->playlist_meta.mosaic_kinds[2] = b->playlist_items[index].mosaic_kinds[2];
    b->playlist_meta.mosaic_kinds[3] = b->playlist_items[index].mosaic_kinds[3];

    b->playlist_track_count = list->track_count;
    b->playlist_loaded_index = index;

    if (b->app != NULL)
    {
        den_ui_playlist_detail_init(&b->app->playlist_detail, &b->playlist_meta,
                                    b->playlist_tracks,
                                    b->playlist_track_count);
    }
    den_library_playlists_fill_window(b, 0u);

    b->playlist_loaded = 1u;
}
