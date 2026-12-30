#include "ui.h"

/* PAIRS.BIN, a sample program of SYStore (/Store/PAIRS): turn two cards at a time and find
   the pairs. Cards show shapes in colors; 4 x 4 or 6 x 6 cards, moves and time are counted
   and the fewest moves of each size are kept in PAIRS.CFG in the home folder. */

#define MARGIN 14
#define BOARD 420
#define TOP 72
#define SHOW_MS 800u
#define CARD_LIMIT 36

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Pairs",
    .keys = "bwrgyk",
    .colors = {0x6E40C9u, 0xFFFFFFu, 0xF85149u, 0x3FB950u, 0xF2CC60u, 0x3B2A7Au},
    .pixels = {
        "                                ",
        "                                ",
        "   kkkkkkkkkkkkk                ",
        "  kbbbbbbbbbbbbbk               ",
        "  kbbbbbbbbbbbbbk               ",
        "  kbbbbbwwwbbbbbk               ",
        "  kbbbbwwwwwbbbbk               ",
        "  kbbbwwwwwwwbbbk               ",
        "  kbbbwwwwwwwbbbk  kkkkkkkkkkkkk",
        "  kbbbwwwwwwwbbbk kbbbbbbbbbbbbk",
        "  kbbbbwwwwwbbbbk kbbbbbbbbbbbbk",
        "  kbbbbbwwwbbbbbk kbbbbbbbbbbbbk",
        "  kbbbbbbbbbbbbbk kbbbbbbbbbbbbk",
        "  kbbbbbbbbbbbbbk kbbbrrbrrbbbbk",
        "  kbbbbbbbbbbbbbk kbbrrrrrrrbbbk",
        "  kbbbbbbbbbbbbbk kbbrrrrrrrbbbk",
        "  kbbbbbbbbbbbbbk kbbbrrrrrbbbbk",
        "  kbbbbbbbbbbbbbk kbbbbrrrbbbbbk",
        "   kkkkkkkkkkkkk  kbbbbbrbbbbbbk",
        "                  kbbbbbbbbbbbbk",
        "                  kbbbbbbbbbbbbk",
        "                  kbbbbbbbbbbbbk",
        "                  kbbbbbbbbbbbbk",
        "                  kbbbbbbbbbbbbk",
        "                   kkkkkkkkkkkk ",
        "                                ",
        "    gg   yy                     ",
        "   gggg yyyy                    ",
        "   gggg yyyy                    ",
        "    gg   yy                     ",
        "                                ",
        "                                ",
    },
};

enum
{
    SHAPE_CIRCLE,
    SHAPE_SQUARE,
    SHAPE_DIAMOND,
    SHAPE_TRIANGLE,
    SHAPE_RING,
    SHAPE_CROSS,
    SHAPES
};

static const uint32_t symbol_colors[3] = {0xE5534Bu, 0x2F81F7u, 0x2DA44Eu};

typedef struct
{
    uint8_t symbol; /* shape * 3 + color */
    bool open;
    bool found;
} card_t;

static ui_widget_t widgets[16];
static ui_widget_t *board;
static ui_widget_t *header;
static ui_widget_t *size_choice;
static card_t cards[CARD_LIMIT];
static int side = 4;
static int first = -1, second = -1;
static uint32_t shown_at;
static int moves, found;
static uint32_t started_at, finished_ms;
static bool playing, finished;
static int cursor;
static bool cursor_shown;
static uint32_t best_moves[2];
static uint32_t seed;
static char best_path[PATH_CAPACITY];

static const char *const sizes[] = {"4 x 4 (8 pairs)", "6 x 6 (18 pairs)"};

static uint32_t random_next(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static void load_best(void)
{
    const char *home = app_api->env_get("HOME");
    text_append(text_append(best_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/PAIRS.CFG");
    uint8_t data[32];
    uint32_t size = 0;
    if (app_api->read_file(best_path, data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *cursor_text = (char *)data;
    for (unsigned i = 0; i < 2; ++i)
    {
        char *word = text_word(&cursor_text);
        if (!word)
            break;
        (void)text_parse_number(word, &best_moves[i]);
    }
}

static void save_best(void)
{
    char text[32];
    char *end = text_append_number(text, best_moves[0]);
    *end++ = ' ';
    end = text_append_number(end, best_moves[1]);
    *end++ = '\n';
    (void)app_api->write_file(best_path, (const uint8_t *)text, (uint32_t)(end - text));
}

static void new_game(void)
{
    int count = side * side;
    int pairs = count / 2;
    for (int i = 0; i < count; ++i)
        cards[i] = (card_t){.symbol = (uint8_t)(i / 2 % (SHAPES * 3))};
    /* Fisher-Yates; the symbols of the small board are spread over all shapes */
    if (side == 4)
        for (int i = 0; i < pairs; ++i)
            cards[2 * i].symbol = cards[2 * i + 1].symbol = (uint8_t)((i * 7) % (SHAPES * 3));
    for (int i = count - 1; i > 0; --i)
    {
        int j = (int)(random_next() % (uint32_t)(i + 1));
        card_t swap = cards[i];
        cards[i] = cards[j];
        cards[j] = swap;
    }
    first = second = -1;
    moves = found = 0;
    playing = finished = false;
    finished_ms = 0;
    cursor = 0;
    ui_refresh(0);
}

static void fill_circle(int cx, int cy, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; ++dy)
    {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r)
            ++dx;
        gfx_fill(cx - dx, cy + dy, 2 * dx + 1, 1, color);
    }
}

static void draw_symbol(int cx, int cy, int size, uint8_t symbol, uint32_t back)
{
    uint32_t color = symbol_colors[symbol % 3];
    int r = size / 2;
    switch (symbol / 3)
    {
    case SHAPE_CIRCLE:
        fill_circle(cx, cy, r, color);
        break;
    case SHAPE_SQUARE:
        gfx_fill(cx - r * 4 / 5, cy - r * 4 / 5, r * 8 / 5, r * 8 / 5, color);
        break;
    case SHAPE_DIAMOND:
        for (int dy = -r; dy <= r; ++dy)
        {
            int w = r - (dy < 0 ? -dy : dy);
            gfx_fill(cx - w, cy + dy, 2 * w + 1, 1, color);
        }
        break;
    case SHAPE_TRIANGLE:
        for (int dy = 0; dy <= 2 * r * 9 / 10; ++dy)
        {
            int w = dy * 10 / 18;
            gfx_fill(cx - w, cy - r * 9 / 10 + dy, 2 * w + 1, 1, color);
        }
        break;
    case SHAPE_RING:
        fill_circle(cx, cy, r, color);
        fill_circle(cx, cy, r / 2, back);
        break;
    default:
    {
        int t = r / 3;
        gfx_fill(cx - r, cy - t, 2 * r + 1, 2 * t + 1, color);
        gfx_fill(cx - t, cy - r, 2 * t + 1, 2 * r + 1, color);
        break;
    }
    }
}

static void card_place(int index, rect_t *place)
{
    int gap = side == 4 ? 12 : 8;
    int cell = (BOARD - gap * (side + 1)) / side;
    place->x = board->area.x + gap + index % side * (cell + gap);
    place->y = board->area.y + gap + index / side * (cell + gap);
    place->w = place->h = cell;
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_round_box(a.x, a.y, a.w, a.h, 10, 0x2B2440u, 0x2B2440u);
    for (int i = 0; i < side * side; ++i)
    {
        rect_t c;
        card_place(i, &c);
        const card_t *card = &cards[i];
        bool face = card->open || card->found;
        uint32_t fill = face ? (card->found ? 0xE8F5E9u : 0xFFFFFFu) : 0x6E40C9u;
        gfx_round_box(c.x, c.y, c.w, c.h, 8, fill, face ? 0xC8C8D0u : 0x8B6BE0u);
        if (face)
            draw_symbol(c.x + c.w / 2, c.y + c.h / 2, c.w / 2, card->symbol, fill);
        else
        {
            /* the back: a small pattern */
            int s = c.w / 6;
            gfx_round_box(c.x + c.w / 2 - s, c.y + c.h / 2 - s, 2 * s, 2 * s, s / 2, 0x8B6BE0u, 0x8B6BE0u);
        }
        if (cursor_shown && i == cursor)
            gfx_frame(c.x - 3, c.y - 3, c.w + 6, c.h + 6, 0xF2CC60u);
    }
    if (finished)
    {
        int w = 300, h = 80;
        int x = a.x + (a.w - w) / 2, y = a.y + (a.h - h) / 2;
        gfx_round_box(x, y, w, h, 10, 0xFFFFFFu, 0x6E40C9u);
        const char *title = "All pairs found!";
        gfx_text_scaled(x + (w - gfx_text_width(title) * 2) / 2, y + 12, title, 2, 0x3B2A7Au);
        char line[64];
        char *end = text_append(text_append_number(text_append(line, "In "), (uint32_t)moves), " moves, ");
        end = text_append_number(end, finished_ms / 60000u);
        *end++ = ':';
        end = text_append_two_digits(end, finished_ms / 1000u % 60u);
        text_append(end, ". F2 plays again.");
        gfx_text(x + (w - gfx_text_width(line)) / 2, y + 52, line, 0x57606Au);
    }
}

static void paint_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, COLOR_WINDOW);
    uint32_t ms = finished ? finished_ms : playing ? app_api->milliseconds() - started_at : 0;
    char text[96];
    char *end = text_append_number(text_append(text, "Moves "), (uint32_t)moves);
    end = text_append_number(text_append(end, "    Pairs "), (uint32_t)found);
    end = text_append_number(text_append(end, "/"), (uint32_t)(side * side / 2));
    end = text_append_number(text_append(end, "    Time "), ms / 60000u);
    *end++ = ':';
    end = text_append_two_digits(end, ms / 1000u % 60u);
    uint32_t best = best_moves[side == 4 ? 0 : 1];
    if (best)
        text_append_number(text_append(end, "    Best "), best);
    gfx_text(a.x, a.y + 4, text, COLOR_TEXT);
}

static void close_pair(void)
{
    if (first >= 0 && second >= 0 && !cards[first].found)
    {
        cards[first].open = cards[second].open = false;
        first = second = -1;
        ui_refresh(board);
    }
}

static void turn(int index)
{
    if (finished || index < 0 || index >= side * side || cards[index].found || cards[index].open)
        return;
    if (second >= 0)
        close_pair();
    if (!playing)
    {
        playing = true;
        started_at = app_api->milliseconds();
    }
    cards[index].open = true;
    if (first < 0)
        first = index;
    else
    {
        second = index;
        ++moves;
        if (cards[first].symbol == cards[second].symbol)
        {
            cards[first].found = cards[second].found = true;
            cards[first].open = cards[second].open = false;
            first = second = -1;
            if (++found == side * side / 2)
            {
                finished = true;
                finished_ms = app_api->milliseconds() - started_at;
                uint32_t *best = &best_moves[side == 4 ? 0 : 1];
                if (!*best || (uint32_t)moves < *best)
                {
                    *best = (uint32_t)moves;
                    save_best();
                }
            }
        }
        else
            shown_at = app_api->milliseconds();
    }
    ui_refresh(0);
}

static void board_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    for (int i = 0; i < side * side; ++i)
    {
        rect_t c;
        card_place(i, &c);
        c.x -= board->area.x;
        c.y -= board->area.y;
        if (rect_contains(&c, x, y))
        {
            cursor_shown = false;
            cursor = i;
            turn(i);
            return;
        }
    }
}

static void size_changed(ui_widget_t *widget)
{
    side = widget->value ? 6 : 4;
    new_game();
}

static void new_clicked(ui_widget_t *widget)
{
    (void)widget;
    new_game();
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    int x = cursor % side, y = cursor / side;
    switch (key)
    {
    case KEY_LEFT: x = (x + side - 1) % side; break;
    case KEY_RIGHT: x = (x + 1) % side; break;
    case KEY_UP: y = (y + side - 1) % side; break;
    case KEY_DOWN: y = (y + 1) % side; break;
    case ' ':
    case '\n':
        cursor_shown = true;
        turn(cursor);
        return;
    case KEY_F2:
        new_game();
        return;
    case 27:
        gui_quit();
        return;
    default:
        return;
    }
    cursor = y * side + x;
    cursor_shown = true;
    ui_refresh(board);
}

static void tick(uint32_t now)
{
    if (second >= 0 && now - shown_at >= SHOW_MS)
        close_pair();
    if (playing && !finished)
        ui_refresh(header);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    rtc_time_t t;
    seed = app_api->milliseconds();
    if (app_api->rtc_read(&t))
        seed ^= (uint32_t)t.second << 16 | (uint32_t)t.minute << 8 | t.hour;
    (void)app_api->random(&seed, sizeof(seed));
    load_best();
    gui_spec_t spec = {.title = "Pairs", .width = BOARD + 2 * MARGIN, .height = TOP + BOARD + MARGIN,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_button(MARGIN, 10, 100, "New game", new_clicked)->flags |= UI_NO_FOCUS;
    size_choice = ui_dropdown(MARGIN + 110, 10, 170, sizes, 2, 0, size_changed);
    size_choice->flags |= UI_NO_FOCUS;
    ui_label(MARGIN + 290, 15, -MARGIN, "F2: new game")->flags |= UI_MUTED | UI_ALIGN_RIGHT;
    header = ui_canvas(MARGIN, 44, BOARD, 22, paint_header, 0);
    board = ui_canvas(MARGIN, TOP, BOARD, BOARD, paint_board, board_mouse);
    new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 200});
    return 0;
}
