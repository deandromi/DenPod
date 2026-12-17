#include "den_ui_chess.h"
#include "den_ui_albums.h"

enum
{
    PAWN = 1,
    KNIGHT,
    BISHOP,
    ROOK,
    QUEEN,
    KING,
    BLACK = 8,
    NONE = 64
};

static int mag(int x)
{
    return x < 0 ? -x : x;
}
static int signum(int x)
{
    return (x > 0) - (x < 0);
}

static int attacks(const den_chess_position *p, int a, int b)
{
    int dx = (b & 7) - (a & 7), dy = (b >> 3) - (a >> 3);
    int x = mag(dx), y = mag(dy), step;
    if (a == b)
        return 0;
    switch (p->board[a] & 7)
    {
    case PAWN:
        return x == 1 && dy == ((p->board[a] & BLACK) ? 1 : -1);
    case KNIGHT:
        return x * y == 2;
    case KING:
        return x <= 1 && y <= 1;
    case BISHOP:
        if (x != y)
            return 0;
        break;
    case ROOK:
        if (x && y)
            return 0;
        break;
    case QUEEN:
        if (x && y && x != y)
            return 0;
        break;
    default:
        return 0;
    }
    step = signum(dx) + 8 * signum(dy);
    for (a += step; a != b; a += step)
        if (p->board[a])
            return 0;
    return 1;
}

static int threatened(const den_chess_position *p, int sq, int side)
{
    int i;
    for (i = 0; i < 64; i++)
        if (p->board[i] && (p->board[i] & BLACK) != side && attacks(p, i, sq))
            return 1;
    return 0;
}

static int in_check(const den_chess_position *p, int side)
{
    int i;
    for (i = 0; i < 64; i++)
        if (p->board[i] == (side | KING))
            return threatened(p, i, side);
    return 1;
}

static uint8_t rights_at(int sq)
{
    switch (sq)
    {
    case 60:
        return 3u;
    case 56:
        return 2u;
    case 63:
        return 1u;
    case 4:
        return 12u;
    case 0:
        return 8u;
    case 7:
        return 4u;
    default:
        return 0u;
    }
}

static void apply(den_chess_position *p, int a, int b, int promote)
{
    int piece = p->board[a] & 7;
    p->quiet = (piece == PAWN || p->board[b]) ? 0u : (uint8_t)(p->quiet + 1u);
    p->rights &= (uint8_t)~(rights_at(a) | rights_at(b));
    if (piece == KING && mag(a - b) == 2)
    {
        int rook = b > a ? a + 3 : a - 4;
        p->board[(a + b) >> 1] = p->board[rook];
        p->board[rook] = 0u;
    }
    if (piece == PAWN && b == p->ep && !p->board[b])
        p->board[(a & 56) | (b & 7)] = 0u;
    p->ep = (piece == PAWN && mag(a - b) == 16) ? (uint8_t)((a + b) >> 1) : NONE;
    p->board[b] =
        (piece == PAWN && (b < 8 || b >= 56)) ? (uint8_t)(p->side | promote) : p->board[a];
    p->board[a] = 0u;
    p->side ^= BLACK;
}

int den_ui_chess_legal(const den_chess_position *p, int a, int b)
{
    den_chess_position copy;
    int piece;
    if (!p || a < 0 || b < 0 || a >= 64 || b >= 64 || a == b || !p->board[a] ||
        (p->board[a] & BLACK) != p->side || (p->board[b] & 7) == KING ||
        (p->board[b] && (p->board[b] & BLACK) == p->side))
        return 0;
    piece = p->board[a] & 7;
    if (piece == PAWN && !p->board[b])
    {
        int d = p->side ? 8 : -8;
        if (b == p->ep && attacks(p, a, b))
        {
            if (p->board[b - d] != ((p->side ^ BLACK) | PAWN))
                return 0;
        }
        else if (b != a + d &&
                 !(b == a + 2 * d && (a >> 3) == (p->side ? 1 : 6) && !p->board[a + d]))
            return 0;
    }
    else if (piece == KING && mag(b - a) == 2 && a == (p->side ? 4 : 60))
    {
        int d = signum(b - a);
        int rook = d > 0 ? a + 3 : a - 4;
        if (!(p->rights & rights_at(rook)) || p->board[rook] != (p->side | ROOK) ||
            p->board[a + d] || p->board[b] || (d < 0 && p->board[a - 3]) ||
            threatened(p, a, p->side) || threatened(p, a + d, p->side))
            return 0;
    }
    else if (!attacks(p, a, b))
        return 0;
    copy = *p;
    apply(&copy, a, b, QUEEN);
    return !in_check(&copy, p->side);
}

static void assess(den_ui_chess *g)
{
    int a, b, minor = 0, other = 0;
    den_chess_position *p = &g->pos;
    g->check = (uint8_t)in_check(p, p->side);
    g->result = g->check ? 1u : 2u;
    g->scan = 0u;
    g->best = -100000;
    g->from = NONE;
    g->promotion = 0u;
    for (a = 0; a < 64; a++)
    {
        int piece = p->board[a] & 7;
        if (piece == BISHOP || piece == KNIGHT)
            minor++;
        else if (piece && piece != KING)
            other++;
        if (g->result && piece && (p->board[a] & BLACK) == p->side)
            for (b = 0; b < 64; b++)
                if (den_ui_chess_legal(p, a, b))
                {
                    g->result = 0u;
                    break;
                }
    }
    if (!g->result && (p->quiet >= 100u || (!other && minor < 2)))
        g->result = 3u;
}

void den_ui_chess_reset(den_ui_chess *g)
{
    static const uint8_t back[8] = {ROOK, KNIGHT, BISHOP, QUEEN, KING, BISHOP, KNIGHT, ROOK};
    int i;
    for (i = 0; i < 64; i++)
        g->pos.board[i] = (uint8_t)(i < 8    ? back[i] | BLACK
                                    : i < 16 ? BLACK | PAWN
                                    : i < 48 ? 0
                                    : i < 56 ? PAWN
                                             : back[i - 56]);
    g->pos.side = 0u;
    g->pos.rights = 15u;
    g->pos.ep = NONE;
    g->pos.quiet = 0u;
    g->cursor = 52u;
    g->last_from = g->last_to = NONE;
    g->dirty = 1u;
    assess(g);
}

void den_ui_chess_init(den_ui_chess *g)
{
    g->pos.mode = 1u;
    g->hints = 1u;
    den_ui_game_rng_seed(&g->rng, 12345u);
    den_ui_chess_reset(g);
    g->dirty = 0u;
}

int den_ui_chess_restore(den_ui_chess *g, const den_chess_position *p)
{
    int i, w = 0, b = 0;
    if (!p || (p->side != 0u && p->side != BLACK) || p->rights > 15u || p->mode > 2u ||
        p->quiet > 100u || (p->ep != NONE && (p->ep >> 3) != (p->side ? 5 : 2)))
        return 0;
    for (i = 0; i < 64; i++)
    {
        int v = p->board[i];
        if (v > 14 || v == 7 || v == 8 || ((v & 7) == PAWN && (i < 8 || i >= 56)))
            return 0;
        w += v == KING;
        b += v == (KING | BLACK);
    }
    if (w != 1 || b != 1 || in_check(p, p->side ^ BLACK))
        return 0;
    g->pos = *p;
    g->last_from = g->last_to = NONE;
    assess(g);
    g->dirty = 0u;
    return 1;
}

static int cpu(const den_ui_chess *g)
{
    return g->pos.mode && g->pos.side && !g->result;
}

static void play(den_ui_chess *g, int a, int b, int promotion)
{
    g->capture_square = (uint8_t)(((g->pos.board[a]&7)==PAWN && b==g->pos.ep &&
        !g->pos.board[b]) ? (a&56)|(b&7) : b);
    g->mover = g->pos.board[a];
    g->captured = g->pos.board[g->capture_square];
    apply(&g->pos, a, b, promotion);
    g->last_from = (uint8_t)a;
    g->last_to = (uint8_t)b;
    g->dirty = 1u;
    assess(g);
}

void den_ui_chess_step(den_ui_chess *g, int dx, int dy)
{
    int file = (g->cursor & 7) + dx;
    int rank = (g->cursor >> 3) + dy;
    if (cpu(g) || g->result)
        return;
    if (g->promotion)
    {
        g->promotion = (uint8_t)(2 + ((g->promotion + 2 + dx + dy) & 3));
        return;
    }
    if (file >= 0 && file < 8 && rank >= 0 && rank < 8)
        g->cursor = (uint8_t)(rank * 8 + file);
}

void den_ui_chess_choose(den_ui_chess *g)
{
    int b = g->cursor;
    if (cpu(g) || g->result)
        return;
    if (g->promotion)
    {
        play(g, g->from, b, g->promotion);
    }
    else if (g->pos.board[b] && (g->pos.board[b] & BLACK) == g->pos.side)
    {
        g->from = (g->from == b) ? NONE : (uint8_t)b;
    }
    else if (den_ui_chess_legal(&g->pos, g->from, b))
    {
        if ((g->pos.board[g->from] & 7) == PAWN && (b < 8 || b >= 56))
            g->promotion = QUEEN;
        else
            play(g, g->from, b, QUEEN);
    }
}

/* Examine one origin per scheduler pass so thinking yields to playback. */
int den_ui_chess_tick(den_ui_chess *g)
{
    static const int value[7] = {0, 100, 310, 320, 500, 900, 0};
    int a, b;
    if (!cpu(g))
        return 0;
    a = g->scan++;
    if (g->pos.board[a] & BLACK)
    {
        for (b = 0; b < 64; b++)
        {
            int score;
            den_chess_position p;
            if (!den_ui_chess_legal(&g->pos, a, b))
                continue;
            p = g->pos;
            score = value[p.board[b] & 7];
            apply(&p, a, b, QUEEN);
            if (g->pos.mode == 2u)
            {
                if (threatened(&p, b, BLACK))
                    score -= value[p.board[b] & 7];
                if (in_check(&p, 0))
                    score += 35;
                if ((g->pos.board[a] & 7) == PAWN && b >= 56)
                    score += 800;
                score -= mag((b & 7) * 2 - 7) + mag((b >> 3) * 2 - 7);
            }
            score += (int)(den_ui_game_rng_next(&g->rng) & 31u);
            if (score > g->best)
            {
                g->best = score;
                g->best_from = (uint8_t)a;
                g->best_to = (uint8_t)b;
            }
        }
    }
    if (g->scan != 64u)
        return 0;
    play(g, g->best_from, g->best_to, QUEEN);
    return 1;
}

/* Each row is centred on a 20 pixel canvas. # is the outline, + the
 * body, . a cut or detail (light on Black, dark on White). No dilation:
 * preserve the bishop's slit, knight's muzzle and gaps in the crowns. */
// clang-format off
static const char *const pieces[6][20]={
{
"", "", "",
"####",
"#++++#",
"#++++++#",
"#++++++#",
"#++++++#",
"#++++#",
"##++##",
"##++++++##",
"##########",
"#++++#",
"#++++++#",
"##++++++##",
"##++++++++##",
"#++++++++++++#",
"################",
"#++++++++++++++#",
"################"
},{
"  ##      ##",
"  #+#   ##+#",
"  #++###+++#",
" ##+++++++++#",
"##++++++++++##",
" #++..+++++++##",
"##++++++++++++#",
"#+++++++++#++++#",
"#+++++##++#++++#",
"#.++## #++#++++#",
"####  #++#+++++#",
"     #++#++++++#",
"    #++#+++++++#",
"   #++#++++++++#",
"  #++++++++++++#",
" #+++++++++++++#",
"################",
"#++++++++++++++#",
"#++++++++++++++#",
"################"
},{
"##",
"#++#",
"##",
"#++#",
"#++++#",
"#++++..#",
"#++++..++#",
"#++++..++++#",
"#+++..+++++#",
"#++++++++++#",
"#++++++++#",
"############",
"#++++++++++#",
"############",
"#++++#",
"##++++++##",
"##++++++++++##",
"##################",
"#++++++++++++++++#",
"##################"
},{
"",
"####  ####  ####",
"#++#  #++#  #++#",
"#++####++####++#",
"#++++++++++++++#",
"#++++++++++++++#",
"################",
"#++++++++++#",
"############",
"#++++++++#",
"#++++++++#",
"#++++++++#",
"#++++++++#",
"#++++++++#",
"#++++++++#",
"##############",
"#++++++++++++#",
"##################",
"#++++++++++++++++#",
"##################"
},{
"##",
"##    #++#    ##",
"#++#    ##    #++#",
" ##     ##     ## ",
"##  ##   ##   ##  ##",
"##  ##  #++#  ##  ##",
"## #++# #++# #++# ##",
"#+##++###++###++##+#",
"#++++++++++++++++#",
"#++++++++++++++++#",
"#++++++++++++++#",
"#++++++++++++#",
"##############",
"#++++++++++++#",
"##############",
"#++++++++++#",
"##++++++++++##",
"##################",
"#++++++++++++++++#",
"##################"
},{
"##",
"##",
"########",
"########",
"##",
"##",
"#####  ##  #####",
"##+++++####+++++##",
"#+++++++##+++++++#",
"#+++++++..+++++++#",
"#+++++++..+++++++#",
"#++++++..++++++#",
"#+++++..+++++#",
"##############",
"#++++++++++++#",
"##############",
"#++++++++++#",
"################",
"#++++++++++++++#",
"################"
}};

// clang-format on
static void draw_piece(den_ui_frame *f, int x, int y, int v, int tilt)
{
    int j;
    for (j = 0; j < 20; j++)
    {
        const char *row = pieces[(v & 7) - 1][j];
        if (j < tilt) continue;
        int i = 0, n = 0;
        while (row[n])
            n++;
        while (i < n)
        {
            int start = i;
            char mark = row[i++];
            while (i < n && row[i] == mark)
                i++;
            if (mark != ' ')
            {
                int white = (mark == '+' && !(v & BLACK)) || (mark == '.' && (v & BLACK));
                den_ui_rect line = {(uint16_t)(x + ((20 - n) >> 1) + start + ((19-j)*tilt>>5)),
                                    (uint16_t)(y + j), (uint16_t)(i - start), 1u};
                (void)den_ui_fill(f, line, white ? DEN_UI_GROUND : DEN_UI_INK);
            }
        }
    }
}

static void chess_label(den_ui_frame *f, int x, int y, den_ui_style style, const char *label,
                        den_ui_role role)
{
    int width = (int)den_ui_type_width(style, label);
    (void)den_ui_type_draw(f, style, (uint16_t)(x - (width >> 1)), (int16_t)y, label, role);
}

static void chess_focus(den_ui_frame *f, uint16_t x, uint16_t y, uint16_t size)
{
    den_ui_rect edge = {x, y, size, 2};
    (void)den_ui_fill(f, edge, DEN_UI_ACCENT);
    edge.y = (uint16_t)(y + size - 2);
    (void)den_ui_fill(f, edge, DEN_UI_ACCENT);
    edge.y = y;
    edge.w = 2;
    edge.h = size;
    (void)den_ui_fill(f, edge, DEN_UI_ACCENT);
    edge.x = (uint16_t)(x + size - 2);
    (void)den_ui_fill(f, edge, DEN_UI_ACCENT);
}

den_err den_ui_chess_draw(den_ui_frame *f, const den_ui_chess *g)
{
    static const char *names[] = {"Empty", "Pawn",  "Knight", "Bishop",
                                  "Rook",  "Queen", "King"};
    int i;
    const char *status;
    int piece;
    char square[3], origin[] = "from e2";
    if (!f || !g)
        return DEN_ERR_ARGUMENT;
    piece = g->pos.board[g->cursor];
    if (g->from != NONE)
    {
        origin[5] = (char)('a' + (g->from & 7));
        origin[6] = (char)('8' - (g->from >> 3));
        if (!piece)
            piece = g->pos.board[g->from];
    }
    square[0] = (char)('a' + (g->cursor & 7));
    square[1] = (char)('8' - (g->cursor >> 3));
    square[2] = 0;
    status = g->result == 1   ? (g->pos.side ? "White wins" : "Black wins")
             : g->result == 2 ? "Stalemate"
             : g->result      ? "Draw"
             : cpu(g)         ? "Thinking"
             : g->check       ? (g->pos.side ? "Black in check" : "White in check")
             : g->pos.side    ? "Black to move"
                              : "White to move";
    (void)den_ui_frame_clear(f, DEN_UI_GROUND);
    den_ui_albums_draw_header(f, "Chess", status, DEN_UI_ROOM_QUIET);
    for (i = 0; i < 64; i++)
    {
        uint16_t x = (uint16_t)(64 + 24 * (i & 7)), y = (uint16_t)(40 + 24 * (i >> 3));
        den_rgb565 shade = (((i >> 3) ^ i) & 1) ? 0xCDB4u : 0xFFBDu;
        if (i == g->last_to || i == g->last_from)
            shade = 0xE64Eu;
        if (i == g->from)
            shade = 0xF5AEu;
        den_ui_frame_fill_clipped_rgb(f, x, y, 24, 24, shade);
        if (g->pos.board[i] && !(f->motion.moving && i == g->last_to))
        {
            int a=g->last_from, b=g->last_to;
            if (f->motion.moving && b<64 && (g->pos.board[b]&7)==KING &&
                mag(a-b)==2 && i==((a+b)>>1))
            {
                int rook = b>a ? a+3 : a-4;
                draw_piece(f,66+den_ui_between(24*(rook&7),24*(i&7),f->motion.progress),
                           y+2,g->pos.board[i],0);
            }
            else draw_piece(f, x + 2, y + 2, g->pos.board[i],0);
        }
        if (g->hints && g->from != NONE && den_ui_chess_legal(&g->pos, g->from, i))
        {
            if (g->pos.board[i])
            {
                den_ui_rect corner = {x, y, 5, 5};
                (void)den_ui_fill(f, corner, DEN_UI_ACCENT);
                corner.x = (uint16_t)(x + 19);
                corner.y = (uint16_t)(y + 19);
                (void)den_ui_fill(f, corner, DEN_UI_ACCENT);
            }
            else
            {
                den_ui_rect dot = {(uint16_t)(x + 9), (uint16_t)(y + 9), 6, 6};
                (void)den_ui_fill(f, dot, DEN_UI_ACCENT);
            }
        }
    }
    chess_focus(f,(uint16_t)(64+24*(g->cursor&7)+f->motion.dx),
                (uint16_t)(40+24*(g->cursor>>3)+f->motion.dy),24);
    if (f->motion.moving && g->last_to < 64 && g->last_from < 64)
    {
        int a = g->last_from, b = g->last_to;
        if (g->captured && (g->captured&7) && (g->captured&7)<=6 && g->capture_square<64)
        {
            int taken = g->capture_square;
            draw_piece(f,66+24*(taken&7),42+24*(taken>>3),g->captured,
                       den_ui_between(0,20,f->motion.progress));
        }
        if (g->pos.board[b]) draw_piece(f,66+den_ui_between(24*(a&7),24*(b&7),f->motion.progress),
                     42+den_ui_between(24*(a>>3),24*(b>>3),f->motion.progress),
                     f->motion.progress < 240u && g->mover ? g->mover : g->pos.board[b],0);
    }
    chess_label(f, 32, 115, DEN_UI_DISPLAY, square, DEN_UI_ACCENT);
    chess_label(f, 32, 137, DEN_UI_INFO,
                g->promotion ? names[g->promotion] : names[piece & 7], DEN_UI_INK);
    chess_label(f, 32, 153, DEN_UI_META,
                g->promotion      ? "Promote"
                : g->from != NONE ? origin
                : !piece          ? ""
                : piece & BLACK   ? "Black"
                                  : "White",
                DEN_UI_MUTED);
    chess_label(f, 288, 92, DEN_UI_META, "Centre", DEN_UI_MUTED);
    chess_label(f, 288, 109, DEN_UI_INFO,
                g->result              ? "Options"
                : g->promotion         ? "Confirm"
                : g->from == g->cursor ? "Cancel"
                : g->from != NONE      ? "Move"
                                       : "Pick",
                DEN_UI_INK);
    chess_label(f, 288, 133, DEN_UI_META, "Buttons", DEN_UI_MUTED);
    chess_label(f, 288, 150, DEN_UI_INFO, g->promotion ? "Choose" : "Cursor", DEN_UI_INK);
    chess_label(f, 288, 174, DEN_UI_META, "Hold Ctr", DEN_UI_MUTED);
    chess_label(f, 288, 191, DEN_UI_INFO, "Options", DEN_UI_INK);
    return DEN_OK;
}
