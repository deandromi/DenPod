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

static void draw_clipped_text(den_ui_frame *frame, den_ui_style style,
                              uint16_t x, uint16_t y, uint16_t max_w,
                              const char *text, den_ui_role role)
{
    den_ui_rect saved;
    uint16_t right;
    uint16_t s_right;
    uint16_t nx;
    uint16_t nr;
    uint16_t nw;

    if ((text == NULL) || (max_w == 0u))
    {
        return;
    }
    saved = frame->clip;
    right = (uint16_t)(x + max_w);
    s_right = (uint16_t)(saved.x + saved.w);
    nx = (x > saved.x) ? x : saved.x;
    nr = (right < s_right) ? right : s_right;
    nw = (nr > nx) ? (uint16_t)(nr - nx) : 0u;
    den_ui_frame_set_clip(frame, nx, saved.y, nw, saved.h);
    (void)den_ui_type_draw(frame, style, x, (int16_t)y, text, role);
    den_ui_frame_set_clip(frame, saved.x, saved.y, saved.w, saved.h);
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
    if (detail->selected >= (detail->first + DEN_UI_AUDIOBOOK_DETAIL_ROWS))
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

    den_ui_podcast_detail_draw_cover_96(frame, BD_MARGIN, BD_COVER_Y,
                                        detail->meta.cover_96,
                                        detail->meta.cover_kind);
    draw_clipped_text(frame, DEN_UI_BODY, BD_MARGIN, 158u, BD_LEFT_MAX_W,
                      detail->meta.title, DEN_UI_INK);
    draw_clipped_text(frame, DEN_UI_META, BD_MARGIN, 174u, BD_LEFT_MAX_W,
                      detail->meta.author, DEN_UI_MUTED);
    draw_clipped_text(frame, DEN_UI_META, BD_MARGIN, 189u, BD_LEFT_MAX_W,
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
        bar.w = (fw > 0u) ? fw : 1u;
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
        const den_ui_audiobook_chapter *ch;
        den_ui_role title_role;

        if (idx >= detail->chapter_count)
        {
            break;
        }
        ch = &detail->chapters[idx];
        title_role = (idx == detail->selected) ? DEN_UI_ACCENT : DEN_UI_INK;

        if (idx == detail->selected)
        {
            den_ui_rect sel;

            sel.x = 126u;
            sel.y = (uint16_t)(y + 3u);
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
        draw_clipped_text(frame, DEN_UI_BODY, BD_TITLE_X, (uint16_t)(y + 15u),
                          BD_RIGHT_MAX_W, ch->title, title_role);
        draw_clipped_text(frame, DEN_UI_META, BD_TITLE_X, (uint16_t)(y + 28u),
                          BD_RIGHT_MAX_W, ch->meta, DEN_UI_MUTED);
    }

    return DEN_OK;
}
