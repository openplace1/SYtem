#include "ui.h"

/* /GUI/Apps/2048.bin: slide the numbered tiles with the arrow keys, WASD or a drag across the
   board; two equal tiles that meet join into their sum. Reaching 2048 wins, and the game goes
   on while moves remain. Boards from 3x3 to 6x6, one step of undo and the best score of each
   size, kept in /GUI/2048.CFG. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "2048",
    .keys = "abcdefghi",
    .colors = {0xBBADA0u, 0xEEE4DAu, 0xEDE0C8u, 0xF2B179u, 0xF59563u, 0xF67C5Fu, 0xEDCF72u, 0xEDC850u, 0xCDC1B4u},
    .pixels = {
        "                                ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aabbbbbbbbaccccccccaddddddddaa ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaeeeeeeeeaffffffffaggggggggaa ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        " aahhhhhhhhabbbbbbbbaiiiiiiiiaa ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "                                ",
    },
};

#define CONFIG "/GUI/2048.CFG"
#define MAX_SIZE 6
#define SIDE 340 /* the board in pixels */
#define GAP 10
#define MARGIN 16
#define BOARD_Y (UI_MENUBAR_HEIGHT + 104)
#define ANIMATION_MS 140u

static ui_widget_t widgets[8];
static ui_widget_t *header;
static ui_widget_t *board;
static ui_widget_t *undo_button;
static int size = 4;
static uint32_t cells[MAX_SIZE][MAX_SIZE];
static uint32_t undo_cells[MAX_SIZE][MAX_SIZE];
static uint8_t joined[MAX_SIZE][MAX_SIZE]; /* tiles the last move made, which pop */
static uint32_t score;
static uint32_t undo_score;
static uint32_t best[MAX_SIZE + 1];
static bool can_undo;
static bool won;      /* 2048 is on the board */
static bool going_on; /* the player went on after winning */
static bool over;
static int fresh_x = -1;
static int fresh_y = -1;
static uint32_t moved_at;
static bool animating;
static int press_x;
static int press_y;
static bool pressing;
static uint32_t seed;

static uint32_t random_next(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static void save_settings(void)
{
    char text[160];
    char *end = text_append_number(text_append(text, "SIZE="), (uint32_t)size);
    for (int i = 3; i <= MAX_SIZE; ++i)
    {
        char key[8] = "\nBEST0=";
        key[5] = (char)('0' + i);
        end = text_append_number(text_append(end, key), best[i]);
    }
    end = text_append(end, "\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)text, (uint32_t)(end - text));
}

static void load_settings(void)
{
    static char text[200];
    uint32_t count = 0;
    if (app_api->read_file(CONFIG, (uint8_t *)text, sizeof(text) - 1, &count) != FAT32_OK)
        return;
    text[count] = '\0';
    const char *line = text;
    while (*line)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        uint32_t n = 0;
        if (text_starts_with(line, "SIZE=") && text_parse_number(line + 5, &n) && n >= 3 && n <= MAX_SIZE)
            size = (int)n;
        else if (text_starts_with(line, "BEST") && line[4] >= '3' && line[4] <= '0' + MAX_SIZE && line[5] == '=' &&
                 text_parse_number(line + 6, &n))
            best[line[4] - '0'] = n;
        line = *end ? end + 1 : end;
    }
}

static int tile_size(void)
{
    return (SIDE - (size + 1) * GAP) / size;
}

static void add_tile(void)
{
    int empty = 0;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            empty += cells[y][x] == 0;
    if (!empty)
        return;
    int pick = (int)(random_next() % (uint32_t)empty);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            if (cells[y][x] == 0 && pick-- == 0)
            {
                cells[y][x] = random_next() % 10 == 0 ? 4 : 2;
                fresh_x = x;
                fresh_y = y;
            }
}

static bool moves_left(void)
{
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            if (!cells[y][x] || (x + 1 < size && cells[y][x] == cells[y][x + 1]) ||
                (y + 1 < size && cells[y][x] == cells[y + 1][x]))
                return true;
    return false;
}

static void refresh_all(void)
{
    ui_enable(undo_button, can_undo);
    ui_refresh(header);
    ui_refresh(board);
}

static void new_game(void)
{
    for (int y = 0; y < MAX_SIZE; ++y)
        for (int x = 0; x < MAX_SIZE; ++x)
            cells[y][x] = 0, joined[y][x] = 0;
    score = 0;
    can_undo = won = going_on = over = false;
    add_tile();
    add_tile();
    fresh_x = fresh_y = -1;
    animating = false;
    refresh_all();
}

/* Slides one row or column toward line[0] and joins equal neighbors once. */
static bool slide(uint32_t *line[], uint8_t *made[], uint32_t *gained)
{
    uint32_t out[MAX_SIZE] = {0};
    uint8_t join[MAX_SIZE] = {0};
    int count = 0;
    for (int i = 0; i < size; ++i)
    {
        uint32_t value = *line[i];
        if (!value)
            continue;
        if (count && out[count - 1] == value && !join[count - 1])
        {
            out[count - 1] = value * 2;
            join[count - 1] = 1;
            *gained += value * 2;
        }
        else
            out[count++] = value;
    }
    bool moved = false;
    for (int i = 0; i < size; ++i)
    {
        moved |= *line[i] != out[i];
        *line[i] = out[i];
        *made[i] = join[i];
    }
    return moved;
}

static void move(int dx, int dy)
{
    if (over || (won && !going_on))
        return;
    uint32_t before[MAX_SIZE][MAX_SIZE];
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            before[y][x] = cells[y][x];
    uint32_t gained = 0;
    bool moved = false;
    for (int k = 0; k < size; ++k)
    {
        uint32_t *line[MAX_SIZE];
        uint8_t *made[MAX_SIZE];
        for (int i = 0; i < size; ++i)
        {
            int x = dx ? (dx > 0 ? size - 1 - i : i) : k;
            int y = dx ? k : (dy > 0 ? size - 1 - i : i);
            line[i] = &cells[y][x];
            made[i] = &joined[y][x];
        }
        moved |= slide(line, made, &gained);
    }
    if (!moved)
        return;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            undo_cells[y][x] = before[y][x];
    undo_score = score;
    can_undo = true;
    score += gained;
    if (score > best[size])
    {
        best[size] = score;
        save_settings();
    }
    add_tile();
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            won |= cells[y][x] >= 2048;
    over = !moves_left();
    moved_at = app_api->milliseconds();
    animating = true;
    refresh_all();
}

static void undo(void)
{
    if (!can_undo)
        return;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            cells[y][x] = undo_cells[y][x];
            joined[y][x] = 0;
        }
    score = undo_score;
    can_undo = false;
    over = false;
    won = false;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
            won |= cells[y][x] >= 2048;
    fresh_x = fresh_y = -1;
    animating = false;
    refresh_all();
}

/* Drawing */

static void round_rect(int x, int y, int w, int h, int r, uint32_t color)
{
    for (int i = 0; i < r; ++i)
    {
        int dy = r - i;
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r + r)
            ++dx;
        int inset = r - dx;
        gfx_fill(x + inset, y + i, w - 2 * inset, 1, color);
        gfx_fill(x + inset, y + h - 1 - i, w - 2 * inset, 1, color);
    }
    gfx_fill(x, y + r, w, h - 2 * r, color);
}

static void tile_colors(uint32_t value, uint32_t *back, uint32_t *text)
{
    static const uint32_t colors[] = {0xEEE4DAu, 0xEDE0C8u, 0xF2B179u, 0xF59563u, 0xF67C5Fu, 0xF65E3Bu,
                                      0xEDCF72u, 0xEDCC61u, 0xEDC850u, 0xEDC53Fu, 0xEDC22Eu};
    int power = 0;
    while (power < 20 && (1u << (power + 1)) < value)
        ++power;
    *back = power < 11 ? colors[power] : 0x3C3A32u;
    *text = value <= 4 ? 0x776E65u : 0xF9F6F2u;
}

static void draw_tile(int x, int y, int side, uint32_t value)
{
    uint32_t back;
    uint32_t text;
    tile_colors(value, &back, &text);
    round_rect(x, y, side, side, side >= 40 ? 6 : 3, back);
    char digits[12];
    text_append_number(digits, value);
    int length = (int)text_length(digits);
    int scale = 3;
    while (scale > 1 && (length * FONT_WIDTH * scale > side - 12 || FONT_HEIGHT * scale > side - 12))
        --scale;
    int width = length * FONT_WIDTH * scale;
    gfx_text_scaled(x + (side - width) / 2, y + (side - FONT_HEIGHT * scale) / 2, digits, scale, text);
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    round_rect(a.x, a.y, a.w, a.h, 8, 0xBBADA0u);
    int side = tile_size();
    int used = size * side + (size + 1) * GAP;
    int left = a.x + (a.w - used) / 2 + GAP;
    int top = a.y + (a.h - used) / 2 + GAP;
    uint32_t passed = app_api->milliseconds() - moved_at;
    int step = animating && passed < ANIMATION_MS ? (int)(passed * 100u / ANIMATION_MS) : 100;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            int px = left + x * (side + GAP);
            int py = top + y * (side + GAP);
            round_rect(px, py, side, side, side >= 40 ? 6 : 3, 0xCDC1B4u);
            uint32_t value = cells[y][x];
            if (!value)
                continue;
            int grow = 0;
            if (step < 100 && x == fresh_x && y == fresh_y)
                grow = -(side / 2) * (100 - step) / 100; /* a new tile grows out of the cell */
            else if (step < 100 && joined[y][x])
                grow = (step < 50 ? step : 100 - step) * 6 / 50; /* a joined tile pops */
            draw_tile(px - grow, py - grow, side + 2 * grow, value);
        }
    const char *title = over ? "Game over" : won && !going_on ? "You win!" : 0;
    if (title)
    {
        gfx_blend(a.x, a.y, a.w, a.h, over ? 0xEEE4DAu : 0xEDC22Eu, 150);
        int width = (int)text_length(title) * FONT_WIDTH * 3;
        gfx_text_scaled(a.x + (a.w - width) / 2, a.y + a.h / 2 - 56, title, 3, over ? 0x776E65u : 0xF9F6F2u);
        const char *hint = over ? "F2: new game.  Ctrl+Z: undo." : "Enter: go on.  F2: new game.";
        gfx_text(a.x + (a.w - gfx_text_width(hint)) / 2, a.y + a.h / 2 + 8, hint, over ? 0x776E65u : 0xF9F6F2u);
    }
}

static void score_box(int x, int y, const char *label, uint32_t value)
{
    round_rect(x, y, 96, 48, 5, 0xBBADA0u);
    gfx_text(x + (96 - gfx_text_width(label)) / 2, y + 6, label, 0xEEE4DAu);
    char digits[12];
    text_append_number(digits, value);
    gfx_text(x + (96 - gfx_text_width(digits)) / 2, y + 26, digits, 0xFFFFFFu);
}

static void paint_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_text_scaled(a.x, a.y + 2, "2048", 3, theme->text);
    score_box(a.x + a.w - 2 * 96 - 8, a.y, "SCORE", score);
    score_box(a.x + a.w - 96, a.y, "BEST", best[size]);
}

/* Input */

static void board_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_PRESS)
    {
        pressing = true;
        press_x = x;
        press_y = y;
    }
    else if (event == UI_MOUSE_RELEASE && pressing)
    {
        pressing = false;
        int dx = x - press_x;
        int dy = y - press_y;
        int far_x = dx < 0 ? -dx : dx;
        int far_y = dy < 0 ? -dy : dy;
        if (far_x < 24 && far_y < 24)
            return;
        if (far_x > far_y)
            move(dx > 0 ? 1 : -1, 0);
        else
            move(0, dy > 0 ? 1 : -1);
    }
}

static gui_menu_item_t game_items[] = {{"New game\tF2", 0}, {"Undo\tCtrl+Z", 0}, {"3 x 3", MENU_SEPARATOR},
                                       {"4 x 4", 0},        {"5 x 5", 0},        {"6 x 6", 0},
                                       {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t help_items[] = {{"How to play", 0}};
static const ui_menu_t menus[] = {{"Game", game_items, 7}, {"Help", help_items, 1}};

static void choose_size(int value)
{
    if (value == size)
        return;
    if (score && !over && !gui_confirm("2048", "A new board size starts a new game. Go on?"))
        return;
    size = value;
    save_settings();
    new_game();
}

static void menu_chosen(ui_widget_t *widget)
{
    switch (widget->value * 100 + widget->id)
    {
    case 0: new_game(); break;
    case 1: undo(); break;
    case 2:
    case 3:
    case 4:
    case 5: choose_size(widget->id + 1); break;
    case 6: gui_quit(); break;
    case 100:
        gui_alert("How to play", "The arrow keys, W A S D or a drag across the board slide all tiles to one side. "
                                 "Two tiles with the same number that meet join into one with their sum, which adds "
                                 "to the score. After each move a new 2 or 4 appears. Make a 2048 tile to win.");
        break;
    default:
        break;
    }
    for (int i = 0; i < 4; ++i)
        game_items[2 + i].flags = (i == 0 ? MENU_SEPARATOR : 0) | (size == i + 3 ? MENU_CHECKED : 0);
}

static void new_clicked(ui_widget_t *widget)
{
    (void)widget;
    new_game();
}

static void undo_clicked(ui_widget_t *widget)
{
    (void)widget;
    undo();
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & KEY_MOD_ALT)
        return;
    if ((mods & KEY_MOD_CTRL) && (key == 'z' || key == 'Z' || key == 26))
    {
        undo();
        return;
    }
    if (mods & KEY_MOD_CTRL)
        return;
    switch (key)
    {
    case KEY_LEFT: case 'a': case 'A': move(-1, 0); break;
    case KEY_RIGHT: case 'd': case 'D': move(1, 0); break;
    case KEY_UP: case 'w': case 'W': move(0, -1); break;
    case KEY_DOWN: case 's': case 'S': move(0, 1); break;
    case KEY_F2: new_game(); break;
    case '\b': undo(); break;
    case '\n':
        if (won && !going_on)
        {
            going_on = true;
            ui_refresh(board);
        }
        break;
    default:
        break;
    }
}

static void tick(uint32_t now)
{
    if (!animating)
        return;
    if (now - moved_at >= ANIMATION_MS)
        animating = false;
    ui_refresh(board);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_settings();
    rtc_time_t t;
    seed = app_api->milliseconds();
    if (app_api->rtc_read(&t))
        seed ^= (uint32_t)t.second << 16 | (uint32_t)t.minute << 8 | t.hour;
    gui_spec_t spec = {.title = "2048", .width = SIDE + 2 * MARGIN, .height = BOARD_Y + SIDE + MARGIN,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 2, menu_chosen);
    header = ui_canvas(MARGIN, UI_MENUBAR_HEIGHT + 12, SIDE, 48, paint_header, 0);
    ui_button(MARGIN, UI_MENUBAR_HEIGHT + 68, 100, "New game", new_clicked)->flags |= UI_NO_FOCUS;
    undo_button = ui_button(MARGIN + 108, UI_MENUBAR_HEIGHT + 68, 80, "Undo", undo_clicked);
    undo_button->flags |= UI_NO_FOCUS;
    ui_label(MARGIN + 200, UI_MENUBAR_HEIGHT + 73, -MARGIN, "Join the tiles!")->flags |= UI_MUTED | UI_ALIGN_RIGHT;
    board = ui_canvas(MARGIN, BOARD_Y, SIDE, SIDE, paint_board, board_mouse);
    menu_chosen(&(ui_widget_t){.value = -1});
    new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 30});
    return 0;
}
