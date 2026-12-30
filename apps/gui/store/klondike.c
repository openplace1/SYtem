#include "ui.h"

/* KLONDIKE.BIN, a program of SYStore (/Store/KLONDIKE): Solitaire, the patience of seven
   columns. Cards are dragged with the mouse, a double click sends one to where it fits best,
   the stock deals one or three cards, everything can be undone, and when every card lies face
   up the rest goes home by itself. Each deal has a number (an argument of 1 to 999999 deals
   that one; Ctrl+R deals the same again). The suits are drawn here (anti-aliased from their shapes),
   so the program needs no pictures. Its choices (one or three, the table's colour) and the
   best time of each go to KLONDIKE.CFG in the home folder. */

#define CARD_W 70
#define CARD_H 96
#define GAP 14
#define BOARD_W (7 * CARD_W + 8 * GAP)
#define BOARD_H 404
#define TOP 44
#define ROW_Y 12                         /* the stock, the waste and the foundations */
#define TABLEAU_Y (ROW_Y + CARD_H + 18)
#define DOWN_STEP 8                      /* a face-down card of a column shows this much */
#define UP_STEP 24                       /* a face-up one */
#define WASTE_STEP 16
#define UNDO_LIMIT 200
#define HOME_MS 70u                      /* one card home when the rest goes by itself */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Solitaire",
    .keys = "gwkrbd",
    .colors = {0x1F7A4Du, 0xFFFFFFu, 0x24292Fu, 0xD1242Fu, 0x3B6FD4u, 0x145A38u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "  dddddddddddddddddddddddddddd  ",
        "  dggggggggggggggggggggggggggd  ",
        "  dggggggggggggggggggggggggggd  ",
        "  dggggggggggggkkkkkkkkkkkgggd  ",
        "  dggggggggggggkbwbbwbbwbkgggd  ",
        "  dggggggggggggkwbbwbbwbbkgggd  ",
        "  dggggggggggggkbbwbbwbbwkgggd  ",
        "  dgggkkkkkkkkkkkkbbwbbwbkgggd  ",
        "  dgggkwwwwwwwwwwkbwbbwbbkgggd  ",
        "  dgggkwwwwwwwwwwkwbbwbbwkgggd  ",
        "  dgggkwwwwwwwwwwkbbwbbwbkgggd  ",
        "  dgggkwwwwwwwwwwkbwbbwbbkgggd  ",
        "  dgggkwwrrwwrrwwkwbbwbbwkgggd  ",
        "  dgggkwwrrrrrrwwkbbwbbwbkgggd  ",
        "  dgggkwwrrrrrrwwkbwbbwbbkgggd  ",
        "  dgggkwwwrrrrwwwkwbbwbbwkgggd  ",
        "  dgggkwwwwrrwwwwkbbwbbwbkgggd  ",
        "  dgggkwwwwwwwwwwkbwbbwbbkgggd  ",
        "  dgggkwwwwwwwwwwkkkkkkkkkgggd  ",
        "  dgggkwwwwwwwwwwkgggggggggggd  ",
        "  dgggkwwwwwwwwwwkgggggggggggd  ",
        "  dgggkwwwwwwwwwwkgggggggggggd  ",
        "  dgggkkkkkkkkkkkkgggggggggggd  ",
        "  dggggggggggggggggggggggggggd  ",
        "  dggggggggggggggggggggggggggd  ",
        "  dddddddddddddddddddddddddddd  ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#include "klondike_rules.h"

static klondike_t game;
static klondike_t undo[UNDO_LIMIT];
static int undo_count;

static ui_widget_t widgets[16];
static ui_widget_t *board, *header, *draw_choice, *table_choice;
static int draw_three;     /* 0: one card, 1: three */
static int table;          /* the table's colour */
static uint32_t game_number; /* the deal: the same number deals the same cards */
static uint32_t started_at, finished_ms;
static bool playing, won, going_home;
static uint32_t home_at;
static uint32_t best_ms[2];
static uint32_t wins;
static char config_path[PATH_CAPACITY];

/* dragging: cards from index of a pile, held at the pointer by grab */
static bool dragging, drag_moved;
static int drag_pile, drag_index;
static int drag_x, drag_y, grab_x, grab_y, press_x, press_y;

static const char *const draws[] = {"Draw one", "Draw three"};
static const char *const tables[] = {"Green table", "Blue table", "Graphite table"};
static const uint32_t table_colors[3][2] = {{0x1F7A4Du, 0x145A38u}, {0x24578Fu, 0x1A3F6Bu}, {0x3A3F46u, 0x2A2E33u}};

/* ------------------------------------------------------------------ settings */

static void load_settings(void)
{
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/KLONDIKE.CFG");
    char data[96];
    uint32_t size = 0;
    if (app_api->read_file(config_path, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *cursor = data;
    uint32_t values[5] = {0, 0, 0, 0, 0};
    for (unsigned i = 0; i < 5; ++i)
    {
        char *word = text_word(&cursor);
        if (!word)
            break;
        (void)text_parse_number(word, &values[i]);
    }
    draw_three = values[0] ? 1 : 0;
    table = values[1] < 3u ? (int)values[1] : 0;
    best_ms[0] = values[2];
    best_ms[1] = values[3];
    wins = values[4];
}

static void save_settings(void)
{
    char text[96], *end = text;
    const uint32_t values[5] = {(uint32_t)draw_three, (uint32_t)table, best_ms[0], best_ms[1], wins};
    for (unsigned i = 0; i < 5; ++i)
    {
        end = text_append_number(end, values[i]);
        *end++ = i < 4 ? ' ' : '\n';
    }
    (void)app_api->write_file(config_path, (const uint8_t *)text, (uint32_t)(end - text));
}

/* ------------------------------------------------------------------ the rules */

static void remember(void)
{
    if (undo_count == UNDO_LIMIT)
    {
        for (int i = 1; i < UNDO_LIMIT; ++i)
            undo[i - 1] = undo[i];
        --undo_count;
    }
    undo[undo_count++] = game;
}

static void finish_check(void)
{
    if (!won && kl_won(&game))
    {
        won = true;
        going_home = false;
        finished_ms = app_api->milliseconds() - started_at;
        uint32_t *best = &best_ms[draw_three];
        if (!*best || finished_ms < *best)
            *best = finished_ms;
        ++wins;
        save_settings();
    }
    else if (!won && !going_home && kl_all_open(&game))
    {
        going_home = true; /* the rest goes home by itself */
        home_at = app_api->milliseconds();
    }
}

static void start_clock(void)
{
    if (!playing)
    {
        playing = true;
        started_at = app_api->milliseconds();
    }
}

static void move_cards(int pile, int index, int target)
{
    remember();
    start_clock();
    kl_move(&game, pile, index, target);
    finish_check();
}

static void deal_stock(void)
{
    if (won || (!game.count[KL_STOCK] && !game.count[KL_WASTE]))
        return;
    remember();
    start_clock();
    kl_draw(&game, draw_three != 0);
    finish_check();
    ui_refresh(0);
}

static void deal(void)
{
    kl_deal(&game, game_number);
    undo_count = 0;
    playing = won = going_home = dragging = false;
    finished_ms = 0;
    ui_refresh(0);
}

static uint32_t number_source = 0x2545F491u;

/* A new deal, numbered 1 to KL_GAMES */
static void new_game(void)
{
    number_source ^= number_source << 13;
    number_source ^= number_source >> 17;
    number_source ^= number_source << 5;
    game_number = number_source % KL_GAMES + 1u;
    deal();
}

/* ------------------------------------------------------------------ places */

static int column_x(int column)
{
    return GAP + column * (CARD_W + GAP);
}

/* How far apart the face-up cards of a column lie so that it fits the board */
static int up_step(int pile)
{
    int downs = 0, ups = 0;
    for (int i = 0; i < game.count[pile]; ++i)
    {
        if (game.cards[pile][i] & KL_UP)
            ++ups;
        else
            ++downs;
    }
    int room = BOARD_H - TABLEAU_Y - CARD_H - 6 - downs * DOWN_STEP;
    if (ups <= 1 || (ups - 1) * UP_STEP <= room)
        return UP_STEP;
    int step = room / (ups - 1);
    return step < 10 ? 10 : step;
}

/* The place of card index of a pile on the board */
static void card_place(int pile, int index, int *x, int *y)
{
    if (pile == KL_STOCK)
    {
        *x = column_x(0), *y = ROW_Y;
        return;
    }
    if (pile == KL_WASTE)
    {
        /* with three, the last three lie fanned */
        int shown = draw_three ? 3 : 1, first = game.count[KL_WASTE] - shown;
        int k = index - (first > 0 ? first : 0);
        *x = column_x(1) + (k > 0 ? k * WASTE_STEP : 0), *y = ROW_Y;
        return;
    }
    if (pile < KL_COLUMN)
    {
        *x = column_x(3 + pile - KL_HOME), *y = ROW_Y;
        return;
    }
    int step = up_step(pile), y0 = TABLEAU_Y;
    for (int i = 0; i < index; ++i)
        y0 += (game.cards[pile][i] & KL_UP) ? step : DOWN_STEP;
    *x = column_x(pile - KL_COLUMN), *y = y0;
}

/* The pile and card under (x, y) of the board; index -1 on an empty pile's place */
static bool hit(int x, int y, int *pile, int *index)
{
    for (int p = 0; p < KL_PILES; ++p)
    {
        int count = game.count[p];
        for (int i = count - 1; i >= 0; --i)
        {
            if (p == KL_WASTE && i != count - 1)
                break; /* only the top card of the waste is taken */
            if ((p == KL_STOCK || (p >= KL_HOME && p < KL_COLUMN)) && i != count - 1)
                break;
            int cx, cy;
            card_place(p, i, &cx, &cy);
            if (x >= cx && x < cx + CARD_W && y >= cy && y < cy + CARD_H)
            {
                *pile = p, *index = i;
                return true;
            }
        }
        if (!count && p != KL_WASTE)
        {
            int cx, cy;
            card_place(p, 0, &cx, &cy);
            if (x >= cx && x < cx + CARD_W && y >= cy && y < cy + CARD_H)
            {
                *pile = p, *index = -1;
                return true;
            }
        }
    }
    return false;
}

/* The pile the held cards are dropped on: the one their middle is over most */
static int drop_target(void)
{
    int cx = drag_x - grab_x + CARD_W / 2, cy = drag_y - grab_y + CARD_H / 2;
    int best = -1, best_d = 1 << 30;
    for (int p = KL_HOME; p < KL_PILES; ++p)
    {
        int x, y;
        card_place(p, game.count[p] ? game.count[p] - 1 : 0, &x, &y);
        if (p >= KL_COLUMN && !game.count[p])
            y = TABLEAU_Y;
        int dx = cx - (x + CARD_W / 2), dy = cy - (y + CARD_H / 2);
        if (dx < -CARD_W || dx > CARD_W || dy < -CARD_H || dy > CARD_H)
            continue;
        int d = dx * dx + dy * dy;
        if (d < best_d && kl_fits(&game, drag_pile, drag_index, p))
            best = p, best_d = d;
    }
    return best;
}

/* ------------------------------------------------------------------ drawing */

/* A suit's shape at (u, v), both -0.5 .. 0.5 across its box: inside or not */
static bool in_circle(float u, float v, float cu, float cv, float r)
{
    return (u - cu) * (u - cu) + (v - cv) * (v - cv) <= r * r;
}

static bool in_triangle(float u, float v, float ax, float ay, float bx, float by, float cx, float cy)
{
    float d1 = (u - bx) * (ay - by) - (ax - bx) * (v - by);
    float d2 = (u - cx) * (by - cy) - (bx - cx) * (v - cy);
    float d3 = (u - ax) * (cy - ay) - (cx - ax) * (v - ay);
    bool negative = d1 < 0 || d2 < 0 || d3 < 0, positive = d1 > 0 || d2 > 0 || d3 > 0;
    return !(negative && positive);
}

static bool in_suit(unsigned suit, float u, float v)
{
    switch (suit)
    {
    case 0: /* hearts */
        return in_circle(u, v, -0.21f, -0.14f, 0.235f) || in_circle(u, v, 0.21f, -0.14f, 0.235f) ||
               in_triangle(u, v, -0.43f, -0.04f, 0.43f, -0.04f, 0.0f, 0.44f);
    case 1: /* diamonds */
        return (u < 0 ? -u : u) / 0.36f + (v < 0 ? -v : v) / 0.47f <= 1.0f;
    case 2: /* clubs */
        return in_circle(u, v, 0.0f, -0.2f, 0.19f) || in_circle(u, v, -0.2f, 0.07f, 0.19f) ||
               in_circle(u, v, 0.2f, 0.07f, 0.19f) || in_triangle(u, v, 0.0f, 0.0f, -0.14f, 0.46f, 0.14f, 0.46f);
    default: /* spades */
        return in_circle(u, v, -0.2f, 0.1f, 0.22f) || in_circle(u, v, 0.2f, 0.1f, 0.22f) ||
               in_triangle(u, v, -0.41f, 0.02f, 0.41f, 0.02f, 0.0f, -0.46f) ||
               in_triangle(u, v, 0.0f, 0.05f, -0.13f, 0.46f, 0.13f, 0.46f);
    }
}

#define SUIT_BIG 30
#define SUIT_SMALL 12
static uint32_t suit_big[4][SUIT_BIG * SUIT_BIG], suit_small[4][SUIT_SMALL * SUIT_SMALL];

/* The suits as pictures with their coverage in alpha, 4 x 4 samples a pixel */
static void make_suits(void)
{
    for (unsigned suit = 0; suit < 4; ++suit)
    {
        uint32_t color = suit < 2 ? 0xD1242Fu : 0x24292Fu;
        for (int size_kind = 0; size_kind < 2; ++size_kind)
        {
            int size = size_kind ? SUIT_SMALL : SUIT_BIG;
            uint32_t *out = size_kind ? suit_small[suit] : suit_big[suit];
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x)
                {
                    int inside = 0;
                    for (int sy = 0; sy < 4; ++sy)
                        for (int sx = 0; sx < 4; ++sx)
                        {
                            float u = ((float)x + ((float)sx + 0.5f) / 4.0f) / (float)size - 0.5f;
                            float v = ((float)y + ((float)sy + 0.5f) / 4.0f) / (float)size - 0.5f;
                            inside += in_suit(suit, u, v);
                        }
                    out[y * size + x] = (uint32_t)(inside * 255 / 16) << 24 | color;
                }
        }
    }
}

static const char *rank_text(unsigned rank)
{
    static const char *const names[13] = {"A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
    return names[rank % 13u];
}

static void draw_back(int x, int y)
{
    gfx_soft_round(x, y, CARD_W, CARD_H, 7, 0xFFFFFFu, 255);
    gfx_soft_round(x + 4, y + 4, CARD_W - 8, CARD_H - 8, 5, 0x3B6FD4u, 255);
    /* a quiet lattice */
    for (int k = 10; k < CARD_W - 8 + CARD_H - 8; k += 10)
        for (int i = 0; i < CARD_W - 8; ++i)
        {
            int j = k - i;
            if (j >= 0 && j < CARD_H - 8)
                gfx_fill(x + 4 + i, y + 4 + j, 1, 1, 0x5A88E6u);
        }
    gfx_soft_edge(x, y, CARD_W, CARD_H, 7, 0xB8C0CCu, 255);
}

static void draw_face(int x, int y, uint8_t card)
{
    unsigned suit = KL_SUIT(card), rank = KL_RANK(card);
    uint32_t ink = KL_RED(card) ? 0xD1242Fu : 0x24292Fu;
    gfx_soft_round(x, y, CARD_W, CARD_H, 7, 0xFFFFFFu, 255);
    gfx_soft_edge(x, y, CARD_W, CARD_H, 7, 0xB8C0CCu, 255);
    int old = gfx_font(GFX_FONT_BOLD);
    gfx_text(x + 6, y + 4, rank_text(rank), ink);
    gfx_font(old);
    gfx_argb(x + 6, y + 22, suit_small[suit], SUIT_SMALL, SUIT_SMALL, 255);
    gfx_argb(x + CARD_W - 8 - SUIT_SMALL, y + 6, suit_small[suit], SUIT_SMALL, SUIT_SMALL, 255);
    if (rank >= 10)
    {
        /* jack, queen, king: the letter large over a band of the suit's colour */
        gfx_soft_round(x + 14, y + 38, CARD_W - 28, CARD_H - 48, 6, KL_RED(card) ? 0xFBE3E4u : 0xE6E9EEu, 255);
        gfx_text_scaled(x + CARD_W / 2 - gfx_text_width(rank_text(rank)), y + 44, rank_text(rank), 2, ink);
        gfx_argb(x + (CARD_W - SUIT_SMALL) / 2, y + 72, suit_small[suit], SUIT_SMALL, SUIT_SMALL, 255);
    }
    else
        gfx_argb(x + (CARD_W - SUIT_BIG) / 2, y + 46, suit_big[suit], SUIT_BIG, SUIT_BIG, 255);
}

static void draw_card(int x, int y, uint8_t card)
{
    if (card & KL_UP)
        draw_face(x, y, card);
    else
        draw_back(x, y);
}

/* An empty place: a faint outline, with a letter or a ring (the stock turns over) */
static void draw_place(int x, int y, const char *mark, bool ring)
{
    gfx_soft_edge(x, y, CARD_W, CARD_H, 7, 0xFFFFFFu, 90);
    if (mark)
        gfx_text(x + (CARD_W - gfx_text_width(mark)) / 2, y + CARD_H / 2 - 8, mark, 0xFFFFFFu);
    if (ring)
    {
        gfx_soft_edge(x + CARD_W / 2 - 15, y + CARD_H / 2 - 15, 30, 30, 15, 0xFFFFFFu, 170);
        gfx_soft_edge(x + CARD_W / 2 - 14, y + CARD_H / 2 - 14, 28, 28, 14, 0xFFFFFFu, 170);
    }
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    uint32_t felt = table_colors[table][0], dark = table_colors[table][1];
    gfx_round_box(a.x, a.y, a.w, a.h, 10, felt, dark);
    gfx_gradient(a.x + 1, a.y + a.h - 60, a.w - 2, 58, felt, dark);
    int ox = a.x, oy = a.y;
    /* the empty places */
    draw_place(ox + column_x(0), oy + ROW_Y, 0, game.count[KL_WASTE] != 0);
    for (int f = 0; f < 4; ++f)
        draw_place(ox + column_x(3 + f), oy + ROW_Y, "A", false);
    for (int c = 0; c < 7; ++c)
        draw_place(ox + column_x(c), oy + TABLEAU_Y, 0, false);
    for (int p = 0; p < KL_PILES; ++p)
    {
        int first = 0;
        if (p == KL_STOCK || (p >= KL_HOME && p < KL_COLUMN))
            first = game.count[p] > 1 ? game.count[p] - 2 : 0; /* the one below shows while dragging */
        if (p == KL_WASTE)
        {
            int shown = draw_three ? 3 : 1;
            first = game.count[p] > shown ? game.count[p] - shown : 0;
            if (first > 0)
                --first;
        }
        for (int i = first; i < game.count[p]; ++i)
        {
            if (dragging && drag_moved && p == drag_pile && i >= drag_index)
                break;
            int x, y;
            card_place(p, i, &x, &y);
            if (p == KL_WASTE && i < game.count[p] - (draw_three ? 3 : 1))
                card_place(p, game.count[p] - (draw_three ? 3 : 1), &x, &y);
            if (p == KL_STOCK && game.count[p] > 1 && i == game.count[p] - 1)
                x += 2, y -= 2; /* a little depth */
            draw_card(ox + x, oy + y, game.cards[p][i]);
        }
    }
    if (dragging && drag_moved)
    {
        int x = ox + drag_x - grab_x, y = oy + drag_y - grab_y;
        int step = drag_pile >= KL_COLUMN ? up_step(drag_pile) : 0;
        int n = game.count[drag_pile] - drag_index;
        gfx_soft_shadow(x, y + 4, CARD_W, CARD_H + (n - 1) * step, 7, 8, 70);
        for (int i = 0; i < n; ++i)
            draw_card(x, y + i * step, game.cards[drag_pile][drag_index + i]);
    }
    if (won)
    {
        int w = 320, h = 86;
        int x = a.x + (a.w - w) / 2, y = a.y + (a.h - h) / 2;
        gfx_soft_shadow(x, y + 4, w, h, 12, 10, 80);
        gfx_soft_round(x, y, w, h, 12, 0xFFFFFFu, 245);
        const char *title = "Solved!";
        gfx_text_scaled(x + (w - gfx_text_width(title) * 2) / 2, y + 12, title, 2, 0x145A38u);
        char line[96];
        char *end = text_append(text_append_number(text_append(line, "In "), game.moves), " moves and ");
        end = text_append_number(end, finished_ms / 60000u);
        *end++ = ':';
        end = text_append_two_digits(end, finished_ms / 1000u % 60u);
        text_append(end, ". F2 deals again.");
        gfx_text(x + (w - gfx_text_width(line)) / 2, y + 56, line, 0x57606Au);
    }
}

static void paint_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, COLOR_WINDOW);
    uint32_t ms = won ? finished_ms : playing ? app_api->milliseconds() - started_at : 0;
    char text[96];
    char *end = text_append_number(text_append(text, "Moves "), game.moves);
    end = text_append_number(text_append(end, "    Time "), ms / 60000u);
    *end++ = ':';
    end = text_append_two_digits(end, ms / 1000u % 60u);
    uint32_t best = best_ms[draw_three];
    if (best)
    {
        end = text_append_number(text_append(end, "    Best "), best / 60000u);
        *end++ = ':';
        end = text_append_two_digits(end, best / 1000u % 60u);
    }
    *end = '\0';
    gfx_text(a.x, a.y + 4, text, COLOR_TEXT);
    char number[32];
    text_append_number(text_append(number, "Game "), game_number);
    gfx_text(a.x + a.w - gfx_text_width(number), a.y + 4, number, COLOR_MUTED);
}

/* ------------------------------------------------------------------ input */

static void go_home_once(void)
{
    klondike_t before = game;
    if (!kl_home_once(&game))
    {
        going_home = false;
        return;
    }
    /* each card goes home as its own move, so undo takes them back one by one */
    if (undo_count == UNDO_LIMIT)
    {
        for (int i = 1; i < UNDO_LIMIT; ++i)
            undo[i - 1] = undo[i];
        --undo_count;
    }
    undo[undo_count++] = before;
    finish_check();
}

static void board_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (won || going_home)
        return;
    if (event == UI_MOUSE_PRESS || event == UI_MOUSE_DOUBLE)
    {
        int pile, index;
        dragging = false;
        if (!hit(x, y, &pile, &index))
            return;
        if (pile == KL_STOCK)
        {
            deal_stock();
            return;
        }
        if (index < 0)
            return;
        uint8_t card = game.cards[pile][index];
        if (!(card & KL_UP))
        {
            if (pile >= KL_COLUMN && index == game.count[pile] - 1)
            {
                remember();
                game.cards[pile][index] |= KL_UP;
                ui_refresh(board);
            }
            return;
        }
        if (event == UI_MOUSE_DOUBLE)
        {
            int target = kl_best_target(&game, pile, index);
            if (target >= 0)
            {
                move_cards(pile, index, target);
                ui_refresh(0);
            }
            return;
        }
        int cx, cy;
        card_place(pile, index, &cx, &cy);
        dragging = true;
        drag_moved = false;
        drag_pile = pile, drag_index = index;
        grab_x = x - cx, grab_y = y - cy;
        drag_x = press_x = x, drag_y = press_y = y;
        return;
    }
    if (event == UI_MOUSE_DRAG && dragging)
    {
        drag_x = x, drag_y = y;
        if (!drag_moved && (x - press_x) * (x - press_x) + (y - press_y) * (y - press_y) > 9)
            drag_moved = true;
        if (drag_moved)
            ui_refresh(board);
        return;
    }
    if (event == UI_MOUSE_RELEASE && dragging)
    {
        dragging = false;
        if (drag_moved)
        {
            drag_x = x, drag_y = y;
            int target = drop_target();
            if (target >= 0)
                move_cards(drag_pile, drag_index, target);
        }
        ui_refresh(0);
    }
}

static void undo_last(void)
{
    if (!undo_count || won)
        return;
    game = undo[--undo_count];
    going_home = false;
    dragging = false;
    ui_refresh(0);
}

static void new_clicked(ui_widget_t *widget)
{
    (void)widget;
    new_game();
}

static void undo_clicked(ui_widget_t *widget)
{
    (void)widget;
    undo_last();
}

static void draw_changed(ui_widget_t *widget)
{
    draw_three = widget->value ? 1 : 0;
    save_settings();
    new_game();
}

static void table_changed(ui_widget_t *widget)
{
    table = widget->value >= 0 && widget->value < 3 ? widget->value : 0;
    save_settings();
    ui_refresh(board);
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'z' || key == 'Z'))
    {
        undo_last();
        return;
    }
    if ((mods & KEY_MOD_CTRL) && (key == 'r' || key == 'R'))
    {
        deal(); /* the same game from the start */
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    switch (key)
    {
    case KEY_F2:
        new_game();
        break;
    case '\b':
        undo_last();
        break;
    case ' ':
        if (!going_home)
            deal_stock();
        break;
    case 27:
        gui_quit();
        break;
    default:
        break;
    }
}

static void tick(uint32_t now)
{
    if (going_home && !won && now - home_at >= HOME_MS)
    {
        home_at = now;
        go_home_once();
        ui_refresh(0);
    }
    if (playing && !won)
        ui_refresh(header);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    number_source = app_api->milliseconds() * 2654435761u + 1u;
    (void)app_api->random(&number_source, sizeof(number_source));
    if (!number_source)
        number_source = 0x9E3779B9u;
    load_settings();
    make_suits();
    gui_spec_t spec = {.title = "Solitaire", .width = BOARD_W + 2 * GAP, .height = TOP + BOARD_H + GAP + 28,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_button(GAP, 10, 96, "New game", new_clicked)->flags |= UI_NO_FOCUS;
    ui_button(GAP + 104, 10, 70, "Undo", undo_clicked)->flags |= UI_NO_FOCUS;
    draw_choice = ui_dropdown(GAP + 184, 10, 130, draws, 2, draw_three, draw_changed);
    draw_choice->flags |= UI_NO_FOCUS;
    table_choice = ui_dropdown(GAP + 322, 10, 150, tables, 3, table, table_changed);
    table_choice->flags |= UI_NO_FOCUS;
    board = ui_canvas(GAP, TOP, BOARD_W, BOARD_H, paint_board, board_mouse);
    header = ui_canvas(GAP, TOP + BOARD_H + 6, BOARD_W, 22, paint_header, 0);
    /* a number as the argument deals that game */
    uint32_t chosen = 0;
    const char *argument = text_arguments();
    if (argument && text_parse_number(argument, &chosen) && chosen >= 1u && chosen <= 999999u)
    {
        game_number = chosen;
        deal();
    }
    else
        new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 50});
    return 0;
}
