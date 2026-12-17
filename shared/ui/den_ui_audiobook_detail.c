/* den_ui_audiobook_detail.c — DenPod Audiobook Detail screen (BD2). */
#include "den_ui_audiobook_detail.h"

#define BD_MARGIN 12u
#define BD_COVER_Y 44u
#define BD_LEFT_MAX_W 98u
#define BD_SPLIT_X 120u
#define BD_NUM_X 136u
#define BD_TITLE_X 154u
#define BD_LIST_Y0 42u
#define BD_ROW_STEP 37u
#define BD_RIGHT_MAX_W 154u

/* Windowed lookup: chapters[k] holds logical index (chapters_base + k). A
 * logical index outside [chapters_base, chapters_base + chapters_window)
 * has no entry here; chapters_window == 0 with chapters_base == 0 is the
 * legacy full array, so chapters_at(idx) == &chapters[idx] in that case. */
static const den_ui_audiobook_chapter *audiobook_detail_chapter_at(
    const den_ui_audiobook_detail *detail, uint32_t idx)
{
    uint32_t local;

    if ((detail == NULL) || (detail->chapters == NULL) ||
        (idx < detail->chapters_base))
    {
        return NULL;
    }
    local = idx - detail->chapters_base;
    if ((detail->chapters_window != 0u) &&
        (local >= detail->chapters_window))
    {
        return NULL;
    }
    return &detail->chapters[local];
}

static void sync_first(den_ui_audiobook_detail *detail)
{
    if (detail->chapter_count == 0u)
    {
        detail->first = 0u;
        return;
    }
    if (detail->selected < detail->first)
    {
        detail->first = detail->selected;
    }
    if ((detail->selected - detail->first) >= DEN_UI_AUDIOBOOK_DETAIL_ROWS)
    {
        detail->first = detail->selected - DEN_UI_AUDIOBOOK_DETAIL_ROWS + 1u;
    }
}

void den_ui_audiobook_detail_init(den_ui_audiobook_detail *detail,
                                  const den_ui_audiobook_meta *meta,
                                  const den_ui_audiobook_chapter *chapters,
                                  uint32_t chapter_count)
{
    if (detail == NULL)
    {
        return;
    }
    if (meta != NULL)
    {
        detail->meta = *meta;
    }
    else
    {
        detail->meta.title = NULL;
        detail->meta.author = NULL;
        detail->meta.remaining = NULL;
        detail->meta.cover_96 = NULL;
        detail->meta.cover_kind = 0u;
        detail->meta.progress_255 = 0u;
    }
    detail->chapters = chapters;
    detail->chapter_count = chapter_count;
    detail->selected = 0u;
    detail->first = 0u;
    detail->count_text = NULL;
    detail->room_state = DEN_UI_ROOM_QUIET;
    detail->chapters_base = 0u;
    detail->chapters_window = 0u;
}

void den_ui_audiobook_detail_move(den_ui_audiobook_detail *detail,
                                  int32_t delta)
{
    int64_t next;

    if ((detail == NULL) || (detail->chapter_count == 0u))
    {
        return;
    }
    next = (int64_t)detail->selected + (int64_t)delta;
    if (next < 0)
    {
        next = 0;
    }
    else if ((uint64_t)next >= (uint64_t)detail->chapter_count)
    {
        next = (int64_t)(detail->chapter_count - 1u);
    }
    detail->selected = (uint32_t)next;
    sync_first(detail);
}

void den_ui_audiobook_detail_select(den_ui_audiobook_detail *detail,
                                    uint32_t index)
{
    if ((detail == NULL) || (detail->chapter_count == 0u))
    {
        return;
    }
    if (index >= detail->chapter_count)
    {
        index = detail->chapter_count - 1u;
    }
    detail->selected = index;
    sync_first(detail);
}

uint8_t den_ui_audiobook_detail_press_center(
    const den_ui_audiobook_detail *detail, uint32_t *out_chapter)
{
    if ((detail == NULL) || (detail->chapter_count == 0u) ||
        (detail->selected >= detail->chapter_count))
    {
        return 0u;
    }
    if (out_chapter != NULL)
    {
        *out_chapter = detail->selected;
    }
    return 1u;
}

den_err den_ui_audiobook_detail_draw(den_ui_frame *frame,
                                     const den_ui_audiobook_detail *detail)
{
    den_ui_rect full;
    den_ui_rect split;
    den_ui_rect bar;
    uint32_t row;

    if (frame == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if (frame->fb == NULL)
    {
        return DEN_ERR_STATE;
    }
    if (detail == NULL)
    {
        return DEN_ERR_ARGUMENT;
    }
    if ((detail->chapter_count > 0u) && (detail->chapters == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    full.x = 0u;
    full.y = 0u;
    full.w = DEN_FB_W;
    full.h = DEN_FB_H;
    den_ui_frame_set_clip(frame, 0u, 0u, DEN_FB_W, DEN_FB_H);
    (void)den_ui_fill(frame, full, DEN_UI_GROUND);

    den_ui_albums_draw_header(frame, "Audiobook", detail->count_text,
                              detail->room_state);

    den_ui_podcast_detail_draw_cover_96(frame, BD_MARGIN, (uint16_t)((int)BD_COVER_Y+den_ui_arrival_y(&frame->motion,0)),
                                        detail->meta.cover_96,
                                        detail->meta.cover_kind);
    den_ui_type_draw_clipped(frame, DEN_UI_INFO, BD_MARGIN, 159, BD_LEFT_MAX_W,
                             detail->meta.title, DEN_UI_INK);
    den_ui_type_draw_clipped(frame, DEN_UI_META, BD_MARGIN, 177, BD_LEFT_MAX_W,
                             detail->meta.author, DEN_UI_MUTED);
    den_ui_type_draw_clipped(frame, DEN_UI_META, BD_MARGIN, 193, BD_LEFT_MAX_W,
                             detail->meta.remaining, DEN_UI_MUTED);

    bar.x = BD_MARGIN;
    bar.y = 200u;
    bar.w = DEN_UI_PODCAST_COVER_96;
    bar.h = 2u;
    (void)den_ui_fill(frame, bar, DEN_UI_HAIRLINE_ROLE);
    if (detail->meta.progress_255 > 0u)
    {
        uint16_t fw = (detail->meta.progress_255 == 255u)
                          ? DEN_UI_PODCAST_COVER_96
                          : (uint16_t)(((uint32_t)DEN_UI_PODCAST_COVER_96 *
                                        (uint32_t)detail->meta.progress_255) >>
                                       8);
        bar.w = (uint16_t)den_ui_between(1,fw ? fw : 1,den_ui_arrival(&frame->motion,4));
        (void)den_ui_fill(frame, bar, DEN_UI_ACCENT);
    }

    split.x = BD_SPLIT_X;
    split.y = 40u;
    split.w = 1u;
    split.h = 188u;
    (void)den_ui_fill(frame, split, DEN_UI_HAIRLINE_ROLE);

    if (detail->chapter_count == 0u)
    {
        (void)den_ui_type_draw(frame, DEN_UI_META, BD_NUM_X, 56,
                               "No chapters", DEN_UI_MUTED);
        return DEN_OK;
    }

    for (row = 0u; row < DEN_UI_AUDIOBOOK_DETAIL_ROWS; row++)
    {
        uint32_t idx = detail->first + row;
        uint16_t y = (uint16_t)(BD_LIST_Y0 + row * BD_ROW_STEP);
        y = (uint16_t)(y+den_ui_arrival_y(&frame->motion,row));
        const den_ui_audiobook_chapter *ch;
        den_ui_role title_role;

        if (idx >= detail->chapter_count)
        {
            break;
        }
        ch = audiobook_detail_chapter_at(detail, idx);
        if (ch == NULL)
        {
            continue;
        }
        title_role = (idx == detail->selected) ? DEN_UI_ACCENT : DEN_UI_INK;

        if (idx == detail->selected)
        {
            den_ui_rect sel;

            sel.x = 126u;
            sel.y = (uint16_t)(y + 3 + frame->motion.dy);
            sel.w = 3u;
            sel.h = 24u;
            (void)den_ui_fill(frame, sel, DEN_UI_ACCENT);
        }

        if (ch->number != NULL)
        {
            (void)den_ui_type_draw(frame, DEN_UI_META, BD_NUM_X,
                                   (int16_t)(y + 15u), ch->number,
                                   DEN_UI_MUTED);
        }
        den_ui_type_draw_clipped(frame, DEN_UI_INFO, BD_TITLE_X,
                                 (int16_t)(y + 15u), BD_RIGHT_MAX_W, ch->title,
                                 title_role);
        den_ui_type_draw_clipped(frame, DEN_UI_META, BD_TITLE_X,
                                 (int16_t)(y + 28u), BD_RIGHT_MAX_W, ch->meta,
                                 DEN_UI_MUTED);
    }

    return DEN_OK;
}
