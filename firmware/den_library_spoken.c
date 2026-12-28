#include "den_library_spoken.h"

#include "den_library_paths.h"
#include "den_prefs.h"

/* --- podcasts and audiobooks --------------------------------------------- */

/* 1 for `Podcasts/`, 2 for `Audiobooks/`, 0 for anything else. The leading
 * slash is optional because an index path and an m3u line need not agree about
 * it, and the prefix is folded to lower case because a Mac volume preserves
 * the case a person typed. */
uint8_t den_library_spoken_kind(const char *path)
{
    if (path == NULL)
        return 0u;
    if (path[0] == '/')
        ++path;
    if (den_library_text_prefix(path, "podcasts/"))
        return 1u;
    if (den_library_text_prefix(path, "audiobooks/"))
        return 2u;
    return 0u;
}

static den_library_spoken_group *lb_group_at(den_library_bridge *b,
                                             uint8_t kind, uint32_t index)
{
    return (kind == 1u) ? &b->podcast_groups[index]
                        : &b->audiobook_groups[index];
}

static uint32_t *lb_group_count_ptr(den_library_bridge *b, uint8_t kind)
{
    return (kind == 1u) ? &b->podcast_count : &b->audiobook_count;
}

static void lb_spoken_key_meta(const char *text, uint32_t *out_len,
                               uint32_t *out_hash)
{
    uint32_t len = 0u;
    uint32_t hash = 0x811C9DC5u;

    if (text != NULL)
    {
        while (text[len] != '\0')
        {
            hash ^= (uint32_t)(uint8_t)text[len];
            hash *= 0x01000193u;
            ++len;
        }
    }
    *out_len = len;
    *out_hash = hash;
}

static uint8_t lb_spoken_key_matches(const den_library_spoken_group *group,
                                     const char *text, uint32_t len,
                                     uint32_t hash)
{
    uint32_t i;

    if ((group->key_len != len) || (group->key_hash != hash))
        return 0u;
    for (i = 0u; (i + 1u < DEN_LIBRARY_SPOKEN_KEY_BYTES) && (text[i] != '\0');
         ++i)
    {
        if (group->key[i] != text[i])
            return 0u;
    }
    return (i == len) ? ((group->key[i] == '\0') ? 1u : 0u) : 1u;
}

/* Keep every group's refs contiguous when a track is inserted before another
 * group's run. The pool is shared by podcasts and audiobooks, so both kinds
 * must have their offsets and pointers moved together. */
static void lb_spoken_refs_after_insert(den_library_bridge *b,
                                        den_library_spoken_group *inserted,
                                        uint32_t insert_at)
{
    uint8_t kind;

    for (kind = 1u; kind <= 2u; ++kind)
    {
        uint32_t *count = lb_group_count_ptr(b, kind);
        uint32_t i;

        for (i = 0u; i < *count; ++i)
        {
            den_library_spoken_group *other = lb_group_at(b, kind, i);

            if ((other != inserted) && (other->count != 0u)
                && (other->pool_offset >= insert_at))
            {
                other->pool_offset++;
                other->refs = &b->spoken_track_pool[other->pool_offset];
            }
        }
    }
}

static den_err lb_add_spoken_group(den_library_bridge *b, uint8_t kind,
                                   const den_library_spoken_source *source)
{
    den_library_spoken_group *group;
    uint32_t *count;
    uint32_t i;
    uint32_t insert_at;
    uint32_t move;
    uint32_t key_len = 0u;
    uint32_t key_hash = 0u;
    uint32_t limit = (kind == 1u) ? DEN_LIBRARY_PODCASTS_MAX
                                  : DEN_LIBRARY_AUDIOBOOKS_MAX;

    lb_spoken_key_meta(source->album, &key_len, &key_hash);
    count = lb_group_count_ptr(b, kind);
    for (i = 0u; i < *count; ++i)
    {
        if (lb_spoken_key_matches(lb_group_at(b, kind, i), source->album,
                                  key_len, key_hash)
            != 0u)
            break;
    }

    if (i >= *count)
    {
        if (*count >= limit)
            return DEN_ERR_FULL;
        group = lb_group_at(b, kind, *count);
        group->refs = NULL;
        group->count = 0u;
        group->total = 0u;
        group->pool_offset = 0u;
        group->unplayed = 0u;
        group->cover_hash = source->content_hash;
        den_library_text_copy(group->key, DEN_LIBRARY_SPOKEN_KEY_BYTES, source->album);
        group->key_len = key_len;
        group->key_hash = key_hash;
        if (kind == 1u)
        {
            den_library_text_copy(b->podcast_titles[*count], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    source->album);
            b->podcasts[*count].title = b->podcast_titles[*count];
            b->podcasts[*count].meta = b->podcast_metas[*count];
            b->podcasts[*count].cover_68 = NULL;
            b->podcasts[*count].cover_kind = (uint8_t)(*count % 6u);
            b->podcasts[*count].has_unplayed = 0u;
        }
        else
        {
            den_library_text_copy(b->audiobook_titles[*count], DEN_LIBRARY_ALBUM_TITLE_BYTES,
                    source->album);
            b->audiobooks[*count].title = b->audiobook_titles[*count];
            b->audiobooks[*count].author = b->audiobook_authors[*count];
            b->audiobooks[*count].cover_68 = NULL;
            b->audiobooks[*count].cover_kind = (uint8_t)(*count % 6u);
            b->audiobooks[*count].progress_255 = 0u;
            b->audiobook_authors[*count][0] = '\0';
            (void)den_library_bridge_display_artist_name(b, source->track,
                                                b->audiobook_authors[*count],
                                                DEN_LIBRARY_ARTIST_META_BYTES);
        }
        (*count)++;
    }

    group = lb_group_at(b, kind, i);
    group->total++;
    if (b->spoken_pool_used < DEN_LIBRARY_SPOKEN_TRACK_POOL)
    {
        if (group->count == 0u)
        {
            group->pool_offset = b->spoken_pool_used;
        }
        insert_at = group->pool_offset + group->count;
        for (move = b->spoken_pool_used; move > insert_at; --move)
        {
            b->spoken_track_pool[move] = b->spoken_track_pool[move - 1u];
        }
        b->spoken_track_pool[insert_at] = source->track;
        b->spoken_pool_used++;
        group->count++;
        group->refs = &b->spoken_track_pool[group->pool_offset];
        lb_spoken_refs_after_insert(b, group, insert_at);
    }
    return DEN_OK;
}

/* A show or book was added, so the screen's table is longer than it was; the
 * screen is rebound the way the playlists' is. During the index walk this is
 * the same bind the end of den_library_windows_build does again, and it costs one table init. */
static void lb_spoken_rebind(den_library_bridge *b, uint8_t kind)
{
    if (kind == 1u)
    {
        den_library_text_count(b->podcast_count_text,
                      (uint32_t)sizeof b->podcast_count_text, b->podcast_count,
                      NULL);
        if (b->app != NULL)
        {
            den_ui_podcasts_init(&b->app->podcasts, b->podcasts,
                                 b->podcast_count);
            b->app->podcasts.count_text = b->podcast_count_text;
        }
    }
    else
    {
        den_library_text_count(b->audiobook_count_text,
                      (uint32_t)sizeof b->audiobook_count_text,
                      b->audiobook_count, NULL);
        if (b->app != NULL)
        {
            den_ui_audiobooks_init(&b->app->audiobooks, b->audiobooks,
                                   b->audiobook_count);
            b->app->audiobooks.count_text = b->audiobook_count_text;
        }
    }
}

den_err den_library_bridge_add_spoken(den_library_bridge *bridge,
                                      const den_library_spoken_source *source)
{
    uint8_t kind;
    den_err err;

    if ((bridge == NULL) || (source == NULL) || (source->album == NULL)
        || (source->album[0] == '\0') || (source->track == DEN_MODEL_TRACK_NONE))
    {
        return DEN_ERR_ARGUMENT;
    }
    kind = den_library_spoken_kind(source->path);
    if (kind == 0u)
        return DEN_ERR_UNSUPPORTED;

    err = lb_add_spoken_group(bridge, kind, source);
    if (err != DEN_OK)
        return err;

    lb_spoken_rebind(bridge, kind);
    return DEN_OK;
}

/* First position in ORDER_PATH where `DEN_INDEX_FLAG_UNSORTED` is set, or
 * `total` if every track is sorted. Both segments are internally sorted by
 * pathSort. Returns 0 on success and -1 on a read refusal. */
int den_library_spoken_find_unsorted_start(den_library_bridge *b, uint32_t total,
                                  uint32_t *out_sorted_end)
{
    uint32_t lo = 0u;
    uint32_t hi = total;

    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        den_model_track track = DEN_MODEL_TRACK_NONE;
        struct den_model_library_track_info info;

        if (den_model_library_order_track(&b->library,
                                          DEN_MODEL_LIBRARY_ORDER_PATH, mid,
                                          &track)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        if (den_model_library_track(&b->library, track, &info)
            != DEN_MODEL_LIBRARY_OK)
            return -1;
        if ((info.flags & DEN_INDEX_FLAG_UNSORTED) != 0u)
            hi = mid;
        else
            lo = mid + 1u;
    }
    *out_sorted_end = lo;
    return 0;
}

/* Compare the path at `position` in ORDER_PATH against lowercase `prefix`.
 * Returns 0 with a real comparison in `*out_cmp`, 1 when an over-long path
 * must be skipped, or -1 on any other read refusal. A skipped comparison has
 * no ordering information and must never be turned into a binary-search
 * direction. */
static int lb_path_cmp_prefix_at(den_library_bridge *b, uint32_t position,
                                 const char *prefix, int *out_cmp)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;

    if (den_model_library_order_track(&b->library, DEN_MODEL_LIBRARY_ORDER_PATH,
                                      position, &track)
        != DEN_MODEL_LIBRARY_OK)
        return -1;
    return den_library_paths_prefix(b, track, prefix, out_cmp);
}

/* Try to register ORDER_PATH[`position`] as a spoken track. When `prefix` is
 * non-NULL, `*out_prefix_matches` receives 0 when the run has ended; when NULL,
 * `den_library_spoken_kind` filters the path. Returns 0 on read stop, 1 otherwise. */
static int lb_try_add_spoken_at(den_library_bridge *b, uint32_t position,
                                const char *prefix, uint8_t *out_prefix_matches)
{
    den_model_track track = DEN_MODEL_TRACK_NONE;
    struct den_model_library_track_info info;
    den_library_spoken_source source;
    char album[DEN_LIBRARY_SPOKEN_KEY_BYTES];
    char path[sizeof "/audiobooks/"];
    int cmp = 0;
    int rc;

    if (out_prefix_matches != NULL)
        *out_prefix_matches = 1u;

    if (den_model_library_order_track(&b->library, DEN_MODEL_LIBRARY_ORDER_PATH,
                                      position, &track)
        != DEN_MODEL_LIBRARY_OK)
        return 0;
    if (prefix != NULL)
    {
        rc = den_library_paths_prefix(b, track, prefix, &cmp);
        if (rc != 0)
            return 1;
        if (cmp != 0)
        {
            if (out_prefix_matches != NULL)
                *out_prefix_matches = 0u;
            return 0;
        }
        source.path = prefix;
    }
    else
    {
        /* Longest spoken prefix plus its NUL; classification never needs the
         * remainder of the indexed path. */
        rc = den_library_paths_snapshot(b, track, path, (uint32_t)sizeof path);
        if (rc != 0 || den_library_spoken_kind(path) == 0u)
            return 1;
        source.path = path;
    }
    if (den_model_library_track(&b->library, track, &info)
        != DEN_MODEL_LIBRARY_OK)
        return 1;

    album[0] = '\0';
    (void)den_library_bridge_display_album_name(b, track, album, sizeof album);
    if (album[0] == '\0')
        den_library_text_copy(album, sizeof album, "Unknown show");

    /* add_spoken classifies path but does not retain it. The matched prefix
     * or short snapshot therefore carries the same kind without a full path
     * stack buffer. */
    source.track = track;
    source.content_hash = info.content_hash;
    source.album = album;
    (void)den_library_bridge_add_spoken(b, &source);
    return 1;
}

/* Binary-search [seg_lo, seg_hi) in ORDER_PATH for `prefix`, then walk only
 * the matching contiguous run and register every spoken track in it. */
static void lb_scan_spoken_prefix(den_library_bridge *b, uint32_t seg_lo,
                                  uint32_t seg_hi, const char *prefix)
{
    uint32_t lo = seg_lo;
    uint32_t hi = seg_hi;
    uint32_t pos;
    uint8_t linear = 0u;

    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        int cmp = 0;
        int rc = lb_path_cmp_prefix_at(b, mid, prefix, &cmp);

        if (rc < 0)
            return;
        if (rc > 0)
        {
            /* The documented policy skips an over-long path, but its ordering
             * is unknown. Walk the segment instead of guessing a direction;
             * lb_try_add_spoken_at applies the same strict-path refusal. */
            linear = 1u;
            lo = seg_lo;
            break;
        }
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }

    for (pos = lo; pos < seg_hi; ++pos)
    {
        uint8_t matches = 0u;
        int rc = lb_try_add_spoken_at(b, pos, prefix, &matches);

        if (rc == 0)
        {
            /* In the fallback a non-match is not the end of the run: matches
             * can occur anywhere in the segment. A read stop still ends it. */
            if ((linear != 0u) && (matches == 0u))
                continue;
            break;
        }
        if ((linear == 0u) && (matches == 0u))
            break;
    }
}

/* Discover spoken tracks (`Podcasts/` and `Audiobooks/`) without scanning the
 * full library on large collections: binary-search the sorted and unsorted
 * halves of ORDER_PATH for each spoken prefix. Small libraries (<= 64) keep a
 * direct linear walk so tiny synthetic fixtures of any order still work. */
void den_library_spoken_build(den_library_bridge *b)
{
    uint32_t total = b->library.counts.tracks;

    b->podcast_count = 0u;
    b->audiobook_count = 0u;
    b->spoken_pool_used = 0u;

    if (total <= 64u)
    {
        uint32_t position;

        for (position = 0u; position < total; ++position)
        {
            if (lb_try_add_spoken_at(b, position, NULL, NULL) == 0)
                break;
        }
    }
    else
    {
        uint32_t sorted_end = b->sorted_end;
        static const char *const prefixes[4] = {
            "/audiobooks/", "/podcasts/", "audiobooks/", "podcasts/"
        };
        uint32_t p;

        if (b->sorted_end_valid != 0u)
        {
            for (p = 0u; p < 4u; ++p)
                lb_scan_spoken_prefix(b, 0u, sorted_end, prefixes[p]);
            if (sorted_end < total)
            {
                for (p = 0u; p < 4u; ++p)
                    lb_scan_spoken_prefix(b, sorted_end, total, prefixes[p]);
            }
        }
    }

    den_library_text_count(b->podcast_count_text,
                  (uint32_t)sizeof b->podcast_count_text, b->podcast_count,
                  NULL);
    den_library_text_count(b->audiobook_count_text,
                  (uint32_t)sizeof b->audiobook_count_text, b->audiobook_count,
                  NULL);
}

/* The progress of one show or book: the sum of its chapters' durations and the
 * sum of the positions the store remembers for them. Both are milliseconds, so
 * the bar is the one divide the image has (lb_udiv). A store that is absent or
 * has no record for a chapter counts as position 0, which is "unplayed". */
/* One chunked scan of a group's stored tracks: 64-bit duration and resumed-
 * position totals (one bulk resume load per DEN_LIBRARY_WINDOW chunk), and
 * the unplayed count over the stored rows. A store absence or a stale track
 * counts as position 0, which is "unplayed" — the have_info gate is FW-03's,
 * kept. */
void den_library_spoken_scan(den_library_bridge *b, uint8_t kind, uint32_t index,
                           uint64_t *out_duration, uint64_t *out_elapsed)
{
    den_library_spoken_group *group = lb_group_at(b, kind, index);
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;
    uint32_t base = 0u;

    group->unplayed = 0u;
    while (base < group->count)
    {
        uint64_t hashes[DEN_LIBRARY_WINDOW];
        uint32_t resumed[DEN_LIBRARY_WINDOW];
        uint8_t found[DEN_LIBRARY_WINDOW];
        uint8_t have_info[DEN_LIBRARY_WINDOW];
        uint32_t n = den_library_text_min_u32(DEN_LIBRARY_WINDOW, group->count - base);
        uint32_t i;

        for (i = 0u; i < n; ++i)
        {
            struct den_model_library_track_info info;

            hashes[i] = 0u;
            resumed[i] = 0u;
            found[i] = 0u;
            have_info[i] = 0u;
            if (den_library_bridge_track_info(b, group->refs[base + i], &info)
                != 0)
                continue;
            duration_total = den_library_text_spoken_total_add(duration_total,
                                                 info.duration_ms);
            hashes[i] = info.content_hash;
            have_info[i] = 1u;
        }
        if ((b->app != NULL) && (b->app->prefs != NULL) && (n > 0u))
        {
            (void)den_prefs_load_resumes(b->app->prefs, hashes, n, resumed,
                                         found);
        }
        for (i = 0u; i < n; ++i)
        {
            uint32_t elapsed =
                ((have_info[i] != 0u) && (found[i] != 0u)) ? resumed[i] : 0u;

            elapsed_total = den_library_text_spoken_total_add(elapsed_total, elapsed);
            if (elapsed == 0u)
                ++group->unplayed;
        }
        base += n;
    }
    *out_duration = duration_total;
    *out_elapsed = elapsed_total;
}

void den_library_spoken_progress(den_library_bridge *b, uint8_t kind,
                               uint32_t index)
{
    den_library_spoken_group *group = lb_group_at(b, kind, index);
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;

    den_library_spoken_scan(b, kind, index, &duration_total, &elapsed_total);
    if (kind == 1u)
    {
        b->podcasts[index].has_unplayed = (group->unplayed != 0u) ? 1u : 0u;
        den_library_text_count(b->podcast_metas[index],
                      (uint32_t)sizeof b->podcast_metas[index], group->total,
                      " episodes");
        b->podcasts[index].meta = b->podcast_metas[index];
    }
    else
    {
        b->audiobooks[index].progress_255 =
            den_library_text_progress_255(elapsed_total, duration_total);
    }
}

/* Fill the loaded podcast's episode window at `base`: one bulk resume load
 * for the window (not one state-log walk per episode), titles and durations
 * through the library. Rows past the stored pool keep an Untitled title. */
void den_library_spoken_fill_podcast_window(den_library_bridge *b, uint32_t base)
{
    den_library_spoken_group *group;
    uint32_t total;
    uint32_t len;
    uint32_t i;
    uint64_t hashes[DEN_LIBRARY_WINDOW];
    uint32_t durations[DEN_LIBRARY_WINDOW];
    uint32_t resumed[DEN_LIBRARY_WINDOW];
    uint8_t found[DEN_LIBRARY_WINDOW];
    uint8_t have_info[DEN_LIBRARY_WINDOW];

    if (b->podcast_loaded_index >= b->podcast_count)
        return;
    group = &b->podcast_groups[b->podcast_loaded_index];
    total = group->total;
    if (total == 0u)
    {
        b->podcast_episodes_base = 0u;
        b->podcast_episodes_len = 0u;
        if (b->app != NULL)
        {
            b->app->podcast_detail.episodes_base = 0u;
            b->app->podcast_detail.episodes_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_track_info info;

        hashes[i] = 0u;
        durations[i] = 0u;
        resumed[i] = 0u;
        found[i] = 0u;
        have_info[i] = 0u;
        if ((base + i < group->count)
            && (den_model_library_track(&b->library, group->refs[base + i],
                                        &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            hashes[i] = info.content_hash;
            durations[i] = info.duration_ms;
            have_info[i] = 1u;
        }
    }
    if ((b->app != NULL) && (b->app->prefs != NULL) && (len > 0u))
        (void)den_prefs_load_resumes(b->app->prefs, hashes, len, resumed,
                                     found);
    for (i = 0u; i < len; ++i)
    {
        den_library_text_copy(b->podcast_episode_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        if (base + i < group->count)
            (void)den_library_bridge_display_title(
                b, group->refs[base + i], b->podcast_episode_titles[i],
                DEN_LIBRARY_TRACK_TITLE_BYTES);
        b->podcast_episodes[i].title = b->podcast_episode_titles[i];
        b->podcast_episodes[i].meta = b->podcast_episode_metas[i];
        b->podcast_episode_metas[i][0] = '\0';
        b->podcast_episodes[i].unplayed = 1u;
        if (have_info[i] != 0u)
        {
            den_library_text_duration(b->podcast_episode_metas[i],
                             (uint32_t)sizeof b->podcast_episode_metas[i],
                             durations[i]);
        }
        if ((have_info[i] != 0u) && (found[i] != 0u) && (resumed[i] > 0u))
            b->podcast_episodes[i].unplayed = 0u;
    }
    b->podcast_episodes_base = base;
    b->podcast_episodes_len = len;
    if (b->app != NULL)
    {
        b->app->podcast_detail.episodes = b->podcast_episodes;
        b->app->podcast_detail.episode_count = total;
        b->app->podcast_detail.episodes_base = base;
        b->app->podcast_detail.episodes_window = len;
    }
}

void den_library_spoken_load_podcast(den_library_bridge *b, uint32_t index)
{
    den_library_spoken_group *group;

    if (b->podcast_count == 0u)
    {
        b->podcast_episode_count = 0u;
        b->podcast_episodes_base = 0u;
        b->podcast_episodes_len = 0u;
        b->podcast_loaded = 0u;
        if (b->app != NULL)
            den_ui_podcast_detail_init(&b->app->podcast_detail, NULL, NULL, 0u);
        return;
    }
    if (index >= b->podcast_count)
        index = 0u;
    group = &b->podcast_groups[index];
    den_library_spoken_progress(b, 1u, index);

    den_library_text_copy(b->podcast_meta_title, DEN_LIBRARY_META_BYTES,
            b->podcast_titles[index]);
    b->podcast_meta_line1[0] = '\0';
    if (group->count > 0u)
    {
        (void)den_library_bridge_display_artist_name(b, group->refs[0],
                                            b->podcast_meta_line1,
                                            DEN_LIBRARY_META_BYTES);
    }
    den_library_text_count(b->podcast_meta_line2, DEN_LIBRARY_META_BYTES,
                  group->unplayed, " unplayed");
    b->podcast_meta.title = b->podcast_meta_title;
    b->podcast_meta.line1 = b->podcast_meta_line1;
    b->podcast_meta.line2 = b->podcast_meta_line2;
    b->podcast_meta.cover_96 = NULL;
    b->podcast_meta.cover_kind = b->podcasts[index].cover_kind;

    b->podcast_episode_count = group->total;
    b->podcast_loaded_index = index;
    if (b->app != NULL)
    {
        den_ui_podcast_detail_init(&b->app->podcast_detail, &b->podcast_meta,
                                   b->podcast_episodes,
                                   b->podcast_episode_count);
    }
    den_library_spoken_fill_podcast_window(b, 0u);
    b->podcast_loaded = 1u;
}

/* Fill the loaded audiobook's chapter window at `base`, one bulk resume load
 * for the window. */
void den_library_spoken_fill_audiobook_window(den_library_bridge *b, uint32_t base)
{
    den_library_spoken_group *group;
    uint32_t total;
    uint32_t len;
    uint32_t i;
    uint64_t hashes[DEN_LIBRARY_WINDOW];
    uint32_t durations[DEN_LIBRARY_WINDOW];
    uint16_t numbers[DEN_LIBRARY_WINDOW];
    uint32_t resumed[DEN_LIBRARY_WINDOW];
    uint8_t found[DEN_LIBRARY_WINDOW];
    uint8_t have_info[DEN_LIBRARY_WINDOW];

    if (b->audiobook_loaded_index >= b->audiobook_count)
        return;
    group = &b->audiobook_groups[b->audiobook_loaded_index];
    total = group->total;
    if (total == 0u)
    {
        b->audiobook_chapters_base = 0u;
        b->audiobook_chapters_len = 0u;
        if (b->app != NULL)
        {
            b->app->audiobook_detail.chapters_base = 0u;
            b->app->audiobook_detail.chapters_window = 0u;
        }
        return;
    }
    if (base >= total)
        base = total - 1u;
    len = den_library_text_min_u32(DEN_LIBRARY_WINDOW, total - base);
    for (i = 0u; i < len; ++i)
    {
        struct den_model_library_track_info info;

        hashes[i] = 0u;
        durations[i] = 0u;
        numbers[i] = 0u;
        resumed[i] = 0u;
        found[i] = 0u;
        have_info[i] = 0u;
        if ((base + i < group->count)
            && (den_model_library_track(&b->library, group->refs[base + i],
                                        &info)
                == DEN_MODEL_LIBRARY_OK))
        {
            hashes[i] = info.content_hash;
            durations[i] = info.duration_ms;
            numbers[i] = info.number;
            have_info[i] = 1u;
        }
    }
    if ((b->app != NULL) && (b->app->prefs != NULL) && (len > 0u))
        (void)den_prefs_load_resumes(b->app->prefs, hashes, len, resumed,
                                     found);
    for (i = 0u; i < len; ++i)
    {
        char number[DEN_LIBRARY_TRACK_NUMBER_BYTES];

        den_library_text_copy(b->audiobook_chapter_titles[i], DEN_LIBRARY_TRACK_TITLE_BYTES,
                "Untitled");
        if (base + i < group->count)
            (void)den_library_bridge_display_title(
                b, group->refs[base + i], b->audiobook_chapter_titles[i],
                DEN_LIBRARY_TRACK_TITLE_BYTES);
        b->audiobook_chapters[i].title = b->audiobook_chapter_titles[i];
        b->audiobook_chapters[i].meta = b->audiobook_chapter_metas[i];
        b->audiobook_chapter_metas[i][0] = '\0';
        number[0] = '\0';
        if (have_info[i] != 0u)
        {
            den_library_text_count(number, (uint32_t)sizeof number, numbers[i] ? numbers[i] : base+i+1u, NULL);
            den_library_text_duration(b->audiobook_chapter_metas[i],
                             (uint32_t)sizeof b->audiobook_chapter_metas[i],
                             durations[i]);
        }
        den_library_text_copy(b->audiobook_chapter_numbers[i],
                (uint32_t)sizeof b->audiobook_chapter_numbers[i], number);
        b->audiobook_chapters[i].number = b->audiobook_chapter_numbers[i];
    }
    b->audiobook_chapters_base = base;
    b->audiobook_chapters_len = len;
    if (b->app != NULL)
    {
        b->app->audiobook_detail.chapters = b->audiobook_chapters;
        b->app->audiobook_detail.chapter_count = total;
        b->app->audiobook_detail.chapters_base = base;
        b->app->audiobook_detail.chapters_window = len;
    }
}

void den_library_spoken_load_audiobook(den_library_bridge *b, uint32_t index)
{
    den_library_spoken_group *group;
    uint64_t duration_total = 0u;
    uint64_t elapsed_total = 0u;
    uint64_t remaining;

    if (b->audiobook_count == 0u)
    {
        b->audiobook_chapter_count = 0u;
        b->audiobook_chapters_base = 0u;
        b->audiobook_chapters_len = 0u;
        b->audiobook_loaded = 0u;
        if (b->app != NULL)
            den_ui_audiobook_detail_init(&b->app->audiobook_detail, NULL, NULL,
                                         0u);
        return;
    }
    if (index >= b->audiobook_count)
        index = 0u;
    group = &b->audiobook_groups[index];
    den_library_spoken_progress(b, 2u, index);
    den_library_spoken_scan(b, 2u, index, &duration_total, &elapsed_total);

    den_library_text_copy(b->audiobook_meta_title, DEN_LIBRARY_META_BYTES,
            b->audiobook_titles[index]);
    b->audiobook_meta_author[0] = '\0';
    if (group->count > 0u)
    {
        (void)den_library_bridge_display_artist_name(b, group->refs[0],
                                            b->audiobook_meta_author,
                                            DEN_LIBRARY_META_BYTES);
    }
    remaining = (duration_total > elapsed_total)
                    ? (duration_total - elapsed_total)
                    : 0u;
    /* The established text formatter takes uint32_t milliseconds. Saturation
     * at that display boundary is explicit; the 64-bit subtraction above can
     * no longer wrap a long book's remaining time to zero. */
    den_library_text_duration(b->audiobook_meta_remaining, DEN_LIBRARY_META_BYTES,
                     (remaining > (uint64_t)UINT32_MAX)
                         ? UINT32_MAX
                         : (uint32_t)remaining);
    b->audiobook_meta.title = b->audiobook_meta_title;
    b->audiobook_meta.author = b->audiobook_meta_author;
    b->audiobook_meta.remaining = b->audiobook_meta_remaining;
    b->audiobook_meta.cover_96 = NULL;
    b->audiobook_meta.cover_kind = b->audiobooks[index].cover_kind;
    b->audiobook_meta.progress_255 = b->audiobooks[index].progress_255;

    b->audiobook_chapter_count = group->total;
    b->audiobook_loaded_index = index;
    if (b->app != NULL)
    {
        den_ui_audiobook_detail_init(&b->app->audiobook_detail,
                                     &b->audiobook_meta,
                                     b->audiobook_chapters,
                                     b->audiobook_chapter_count);
    }
    den_library_spoken_fill_audiobook_window(b, 0u);
    b->audiobook_loaded = 1u;
}
