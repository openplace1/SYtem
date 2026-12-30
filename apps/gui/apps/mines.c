#include "ui.h"

/* /GUI/Apps/Mines.bin: Minesweeper. Beginner (9x9, 10 mines), Intermediate (16x16, 40),
   Expert (30x16, 99) or a custom field; the first click never hits a mine. Left button opens,
   right button flags (and marks with ? when marks are on), a click on an opened number whose
   flags are all placed opens its neighbors. The keyboard plays too: the arrows move a cursor
   (shown from the first key until the mouse is used), Space or Enter opens (or opens around a
   number), F flags. Best times are kept in /GUI/MINES.CFG. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Minesweeper",
    .keys = "abcdef",
    .colors = {0x5A6A82u, 0xD8DDE6u, 0x8FA6C8u, 0x1E242Eu, 0xFFFFFFu, 0xE53935u},
    .pixels = {
        "                                ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        " abbbbbbaaccccccaaccccccaabbbbbb",
        " abbbbbbaaccccccaaccccccaabbbbbb",
        " abbbbbbaaccccccaaccccccaabbbbbb",
        " abbbbbbaaccccccaaccccccaabbbbbb",
        " abbbbbbaaccccccaaccccccaabbbbbb",
        " abbbbbbaacccccdaaccccccaabbbbbb",
        " aaaaaaaaaaaaaadaaaaaaaaaaaaaaaa",
        " aaaaaaaaaaaaaadaaaaaaaaaaaaaaaa",
        " accccccaabbbbddddbbbbbbaacccccc",
        " accccccaabbddddddddbbbbaacccccc",
        " accccccaabddddddddddbbbaacccccc",
        " accccccaabddeeddddddbbbaacccccc",
        " accccccaaddddddddddddbbaacccccc",
        " acccccddddddddddddddddddacccccc",
        " aaaaaaaaaddddddddddddaaaaaaaaaa",
        " aaaaaaaaaddddddddddddaaaaaaaaaa",
        " accccccaabddddddddddcccaacccccc",
        " accccccaabddddddddddcccaacccccc",
        " accccccaabbddddddddccccaacccccc",
        " accccccaabbbbddddccccccaacccccc",
        " accccccaabbbbbdaaccccccaacccccc",
        " accccccaabbbbbdaaccccccaacccccc",
        " aaaaaaaaaaaaaadaaaaaaaaaaaaaaaa",
        " aaaaaaaaaaaaaaaaaaaaaaaadaaaaaa",
        " abbbbbbaaccccccaaccccccadffbbbb",
        " abbbbbbaaccccccaaccccccadfffffb",
        " abbbbbbaaccccccaaccccccadffbbbb",
        " abbbbbbaaccccccaaccccccadbbbbbb",
        " abbbbbbaaccccccaaccccccadbbbbbb",
        " abbbbbbaaccccccaaccccccadbbbbbb",
    },
};

#define CONFIG "/GUI/MINES.CFG"
#define MAX_W 30
#define MAX_H 24
#define CELL 20
#define BORDER 10
#define BAR_H 44

enum
{
    HIDDEN,
    OPENED,
    FLAGGED,
    MARKED
};

enum
{
    PLAYING,
    WON,
    LOST
};

typedef struct
{
    const char *name;
    int w;
    int h;
    int mines;
} level_t;

static const level_t levels[3] = {{"Beginner", 9, 9, 10}, {"Intermediate", 16, 16, 40}, {"Expert", 30, 16, 99}};

static int level = 0; /* 3: custom */
static int field_w = 9;
static int field_h = 9;
static int mines = 10;
static int custom_w = 20;
static int custom_h = 12;
static int custom_mines = 30;
static bool marks = true;
static int best[3] = {999, 999, 999};

static bool mine[MAX_H][MAX_W];
static uint8_t state[MAX_H][MAX_W];
static uint8_t near[MAX_H][MAX_W];
static int game = PLAYING;
static bool placed;
static int flags_placed;
static int opened_count;
static int seconds;
static uint32_t started_at;
static int boom_x = -1;
static int boom_y = -1;
static int press_x = -1;
static int press_y = -1;
static bool pressing;
static int cursor_x, cursor_y; /* the keyboard's cell */
static bool cursor_shown;
static uint32_t seed;

static ui_widget_t widgets[8];
static ui_widget_t *bar;
static ui_widget_t *board;

static uint32_t random_next(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static int window_w(void)
{
    int w = field_w * CELL + 2 * BORDER;
    return w < 220 ? 220 : w;
}

static int window_h(void)
{
    return UI_MENUBAR_HEIGHT + BAR_H + field_h * CELL + 3 * BORDER;
}

static int board_x(void)
{
    return (window_w() - field_w * CELL) / 2;
}

/* Settings */

static void save_settings(void)
{
    char text[200];
    char *end = text_append_number(text_append(text, "LEVEL="), (uint32_t)level);
    end = text_append(text_append(end, "\nMARKS="), marks ? "1" : "0");
    end = text_append_number(text_append(end, "\nBEST0="), (uint32_t)best[0]);
    end = text_append_number(text_append(end, "\nBEST1="), (uint32_t)best[1]);
    end = text_append_number(text_append(end, "\nBEST2="), (uint32_t)best[2]);
    end = text_append_number(text_append(end, "\nWIDTH="), (uint32_t)custom_w);
    end = text_append_number(text_append(end, "\nHEIGHT="), (uint32_t)custom_h);
    end = text_append_number(text_append(end, "\nMINES="), (uint32_t)custom_mines);
    end = text_append(end, "\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)text, (uint32_t)(end - text));
}

static void load_settings(void)
{
    static char text[256];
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
        const char *equals = line;
        while (equals < end && *equals != '=')
            ++equals;
        bool number = equals < end && text_parse_number(equals + 1, &n);
        if (text_starts_with(line, "LEVEL=") && number && n <= 3)
            level = (int)n;
        else if (text_starts_with(line, "MARKS="))
            marks = line[6] == '1';
        else if (text_starts_with(line, "BEST") && number && line[4] >= '0' && line[4] <= '2' && n <= 999)
            best[line[4] - '0'] = (int)n;
        else if (text_starts_with(line, "WIDTH=") && number && n >= 9 && n <= MAX_W)
            custom_w = (int)n;
        else if (text_starts_with(line, "HEIGHT=") && number && n >= 9 && n <= MAX_H)
            custom_h = (int)n;
        else if (text_starts_with(line, "MINES=") && number && n >= 10)
            custom_mines = (int)n;
        line = *end ? end + 1 : end;
    }
    int most = (custom_w - 1) * (custom_h - 1);
    custom_mines = custom_mines > most ? most : custom_mines;
}

/* The game */

static void new_game(void)
{
    if (level < 3)
    {
        field_w = levels[level].w;
        field_h = levels[level].h;
        mines = levels[level].mines;
    }
    else
    {
        field_w = custom_w;
        field_h = custom_h;
        mines = custom_mines;
    }
    memset(mine, 0, sizeof(mine));
    memset(state, 0, sizeof(state));
    memset(near, 0, sizeof(near));
    game = PLAYING;
    placed = false;
    flags_placed = opened_count = seconds = 0;
    boom_x = boom_y = -1;
    pressing = false;
    if (gui_width() != window_w() || gui_height() != window_h())
        gui_geometry(GUI_PLACE, GUI_PLACE, window_w(), window_h());
    if (board)
    {
        board->x = (int16_t)board_x();
        board->w = (int16_t)(field_w * CELL);
        board->h = (int16_t)(field_h * CELL);
        ui_layout();
    }
    ui_refresh(0);
}

static void place_mines(int safe_x, int safe_y)
{
    seed ^= app_api->milliseconds();
    int left = mines;
    while (left > 0)
    {
        int x = (int)(random_next() % (uint32_t)field_w);
        int y = (int)(random_next() % (uint32_t)field_h);
        bool near_start = x >= safe_x - 1 && x <= safe_x + 1 && y >= safe_y - 1 && y <= safe_y + 1;
        /* Small fields with many mines only keep the first cell itself free. */
        if (field_w * field_h - mines < 9)
            near_start = x == safe_x && y == safe_y;
        if (mine[y][x] || near_start)
            continue;
        mine[y][x] = true;
        --left;
    }
    for (int y = 0; y < field_h; ++y)
        for (int x = 0; x < field_w; ++x)
        {
            int count = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                {
                    int nx = x + dx;
                    int ny = y + dy;
                    if (nx >= 0 && ny >= 0 && nx < field_w && ny < field_h && mine[ny][nx])
                        ++count;
                }
            near[y][x] = (uint8_t)count;
        }
    placed = true;
    started_at = app_api->milliseconds();
    seconds = 1;
}

static void lose(int x, int y)
{
    game = LOST;
    boom_x = x;
    boom_y = y;
}

static void check_win(void)
{
    if (game != PLAYING || opened_count != field_w * field_h - mines)
        return;
    game = WON;
    for (int y = 0; y < field_h; ++y)
        for (int x = 0; x < field_w; ++x)
            if (mine[y][x])
                state[y][x] = FLAGGED;
    flags_placed = mines;
    ui_refresh(0);
    if (level < 3 && seconds < best[level])
    {
        best[level] = seconds;
        save_settings();
        char text[96];
        char *end = text_append(text, "A new best time for ");
        end = text_append(end, levels[level].name);
        end = text_append_number(text_append(end, ": "), (uint32_t)seconds);
        text_append(end, seconds == 1 ? " second." : " seconds.");
        gui_alert("Minesweeper", text);
    }
}

static int stack_x[MAX_W * MAX_H];
static int stack_y[MAX_W * MAX_H];

static void open_cell(int x, int y)
{
    if (state[y][x] != HIDDEN && state[y][x] != MARKED)
        return;
    if (mine[y][x])
    {
        state[y][x] = OPENED;
        lose(x, y);
        return;
    }
    int top = 0;
    stack_x[top] = x;
    stack_y[top++] = y;
    state[y][x] = OPENED;
    ++opened_count;
    while (top > 0)
    {
        --top;
        int cx = stack_x[top];
        int cy = stack_y[top];
        if (near[cy][cx])
            continue;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                int nx = cx + dx;
                int ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= field_w || ny >= field_h)
                    continue;
                if ((state[ny][nx] != HIDDEN && state[ny][nx] != MARKED) || mine[ny][nx])
                    continue;
                state[ny][nx] = OPENED;
                ++opened_count;
                stack_x[top] = nx;
                stack_y[top++] = ny;
            }
    }
}

static void open_around(int x, int y)
{
    int flagged = 0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            int nx = x + dx;
            int ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < field_w && ny < field_h && state[ny][nx] == FLAGGED)
                ++flagged;
        }
    if (flagged != near[y][x])
        return;
    for (int dy = -1; dy <= 1 && game == PLAYING; ++dy)
        for (int dx = -1; dx <= 1 && game == PLAYING; ++dx)
        {
            int nx = x + dx;
            int ny = y + dy;
            if (nx >= 0 && ny >= 0 && nx < field_w && ny < field_h)
                open_cell(nx, ny);
        }
}

static void click(int x, int y)
{
    if (game != PLAYING)
        return;
    if (state[y][x] == OPENED)
    {
        if (near[y][x])
            open_around(x, y);
    }
    else if (state[y][x] != FLAGGED)
    {
        if (!placed)
            place_mines(x, y);
        open_cell(x, y);
    }
    check_win();
    ui_refresh(0);
}

static void flag(int x, int y)
{
    if (game != PLAYING || state[y][x] == OPENED)
        return;
    if (state[y][x] == HIDDEN)
    {
        state[y][x] = FLAGGED;
        ++flags_placed;
    }
    else if (state[y][x] == FLAGGED)
    {
        state[y][x] = marks ? MARKED : HIDDEN;
        --flags_placed;
    }
    else
        state[y][x] = HIDDEN;
    ui_refresh(0);
}

/* Drawing */

static void raised(int x, int y, int w, int h)
{
    gfx_fill(x, y, w, h, 0xC8CED8);
    gfx_fill(x, y, w, 2, 0xF4F6FA);
    gfx_fill(x, y, 2, h, 0xF4F6FA);
    gfx_fill(x, y + h - 2, w, 2, 0x8C94A2);
    gfx_fill(x + w - 2, y, 2, h, 0x8C94A2);
}

static void disc(int cx, int cy, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; ++dy)
    {
        int span = 0;
        while ((span + 1) * (span + 1) + dy * dy <= r * r)
            ++span;
        gfx_fill(cx - span, cy + dy, 2 * span + 1, 1, color);
    }
}

static void draw_mine(int x, int y)
{
    int cx = x + CELL / 2;
    int cy = y + CELL / 2;
    gfx_fill(cx - 7, cy, 15, 1, 0x101010);
    gfx_fill(cx, cy - 7, 1, 15, 0x101010);
    for (int i = -5; i <= 5; i += 10)
    {
        gfx_fill(cx + i, cy + i, 1, 1, 0x101010);
        gfx_fill(cx + i, cy - i, 1, 1, 0x101010);
    }
    disc(cx, cy, 5, 0x101010);
    gfx_fill(cx - 2, cy - 2, 2, 2, 0xFFFFFF);
}

static void draw_flag(int x, int y)
{
    gfx_fill(x + 10, y + 3, 2, 12, 0x202020);
    gfx_fill(x + 6, y + 14, 10, 2, 0x202020);
    for (int row = 0; row <= 6; ++row)
    {
        int width = 2 + 2 * (row <= 3 ? row : 6 - row);
        gfx_fill(x + 10 - width, y + 3 + row, width, 1, 0xE02020);
    }
}

static const uint32_t number_colors[9] = {0, 0x1E50E0, 0x208020, 0xE02020, 0x101E80,
                                          0x801010, 0x108080, 0x101010, 0x707070};

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    for (int y = 0; y < field_h; ++y)
        for (int x = 0; x < field_w; ++x)
        {
            int px = a.x + x * CELL;
            int py = a.y + y * CELL;
            uint8_t s = state[y][x];
            bool shown_mine = game == LOST && mine[y][x] && s != FLAGGED;
            bool pushed = pressing && game == PLAYING && (s == HIDDEN || s == MARKED) &&
                          ((x == press_x && y == press_y) ||
                           (state[press_y][press_x] == OPENED && x >= press_x - 1 && x <= press_x + 1 &&
                            y >= press_y - 1 && y <= press_y + 1));
            if (s == OPENED || shown_mine || pushed)
            {
                gfx_fill(px, py, CELL, CELL, x == boom_x && y == boom_y ? 0xF04040 : 0xDDE2EA);
                gfx_fill(px, py, CELL, 1, 0xA8B0BC);
                gfx_fill(px, py, 1, CELL, 0xA8B0BC);
                if (mine[y][x] && (s == OPENED || shown_mine))
                    draw_mine(px, py);
                else if (s == OPENED && near[y][x])
                {
                    char digit[2] = {(char)('0' + near[y][x]), '\0'};
                    int font = gfx_font(GFX_FONT_BOLD);
                    gfx_text(px + (CELL - gfx_text_width(digit)) / 2, py + (CELL - FONT_HEIGHT) / 2, digit,
                             number_colors[near[y][x]]);
                    (void)gfx_font(font);
                }
                continue;
            }
            raised(px, py, CELL, CELL);
            if (s == FLAGGED)
            {
                draw_flag(px, py);
                if (game == LOST && !mine[y][x])
                {
                    for (int i = 3; i < CELL - 3; ++i)
                    {
                        gfx_fill(px + i, py + i, 2, 1, 0x101010);
                        gfx_fill(px + CELL - 1 - i, py + i, 2, 1, 0x101010);
                    }
                }
            }
            else if (s == MARKED)
                gfx_text(px + (CELL - FONT_WIDTH) / 2, py + (CELL - FONT_HEIGHT) / 2, "?", 0x101010);
        }
    if (cursor_shown && cursor_x < field_w && cursor_y < field_h)
    {
        /* the keyboard's cell: a ring in the accent colour inside it */
        int px = a.x + cursor_x * CELL, py = a.y + cursor_y * CELL;
        uint32_t ring = COLOR_ACCENT;
        gfx_fill(px + 1, py + 1, CELL - 2, 2, ring);
        gfx_fill(px + 1, py + CELL - 3, CELL - 2, 2, ring);
        gfx_fill(px + 1, py + 1, 2, CELL - 2, ring);
        gfx_fill(px + CELL - 3, py + 1, 2, CELL - 2, ring);
    }
}

static void counter(int x, int y, int value)
{
    char text[8];
    bool negative = value < 0;
    value = negative ? -value : value;
    value = value > 999 ? 999 : value;
    char *end = text;
    if (negative)
        *end++ = '-';
    else
        *end++ = (char)('0' + value / 100);
    *end++ = (char)('0' + value / 10 % 10);
    *end++ = (char)('0' + value % 10);
    *end = '\0';
    gfx_fill(x, y, 3 * FONT_WIDTH * 2 + 8, FONT_HEIGHT * 2 - 2, 0x101010);
    gfx_text_scaled(x + 4, y - 1, text, 2, 0xFF3030);
}

#define FACE 32

static int face_x(const rect_t *a)
{
    return a->x + (a->w - FACE) / 2;
}

static void paint_bar(ui_widget_t *widget)
{
    rect_t a = widget->area;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    int y = a.y + (a.h - (FONT_HEIGHT * 2 - 2)) / 2;
    counter(a.x + 8, y, mines - flags_placed);
    counter(a.x + a.w - 8 - (3 * FONT_WIDTH * 2 + 8), y, seconds);
    int fx = face_x(&a);
    int fy = a.y + (a.h - FACE) / 2;
    raised(fx, fy, FACE, FACE);
    int cx = fx + FACE / 2;
    int cy = fy + FACE / 2;
    disc(cx, cy, 11, 0x202020);
    disc(cx, cy, 10, 0xFFD43B);
    if (game == WON)
    {
        gfx_fill(cx - 8, cy - 4, 16, 2, 0x202020);
        gfx_fill(cx - 7, cy - 4, 6, 4, 0x202020);
        gfx_fill(cx + 1, cy - 4, 6, 4, 0x202020);
    }
    else if (game == LOST)
    {
        for (int i = 0; i < 4; ++i)
        {
            gfx_fill(cx - 6 + i, cy - 5 + i, 1, 1, 0x202020);
            gfx_fill(cx - 3 - i, cy - 5 + i, 1, 1, 0x202020);
            gfx_fill(cx + 3 + i, cy - 5 + i, 1, 1, 0x202020);
            gfx_fill(cx + 6 - i, cy - 5 + i, 1, 1, 0x202020);
        }
    }
    else
    {
        gfx_fill(cx - 5, cy - 4, 3, 3, 0x202020);
        gfx_fill(cx + 3, cy - 4, 3, 3, 0x202020);
    }
    if (pressing && game == PLAYING)
        disc(cx, cy + 5, 3, 0x202020);
    else if (game == LOST)
    {
        gfx_fill(cx - 4, cy + 5, 9, 1, 0x202020);
        gfx_fill(cx - 5, cy + 6, 1, 2, 0x202020);
        gfx_fill(cx + 5, cy + 6, 1, 2, 0x202020);
    }
    else
    {
        gfx_fill(cx - 4, cy + 6, 9, 1, 0x202020);
        gfx_fill(cx - 5, cy + 4, 1, 2, 0x202020);
        gfx_fill(cx + 5, cy + 4, 1, 2, 0x202020);
    }
}

static void mouse_bar(ui_widget_t *widget, int event, int x, int y)
{
    rect_t a = widget->area;
    int fx = face_x(&a) - a.x;
    /* the face starts a new game when it is let go over it */
    static bool held;
    bool on_face = x >= fx && x < fx + FACE && y >= (a.h - FACE) / 2 && y < (a.h + FACE) / 2;
    if (event == UI_MOUSE_PRESS)
        held = on_face;
    else if (event == UI_MOUSE_RELEASE)
    {
        if (held && on_face)
            new_game();
        held = false;
    }
}

static void mouse_board(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    int cx = x / CELL;
    int cy = y / CELL;
    bool inside = x >= 0 && y >= 0 && cx < field_w && cy < field_h;
    if (cursor_shown && (event == UI_MOUSE_PRESS || event == UI_MOUSE_RIGHT))
        cursor_shown = false; /* the mouse took over */
    switch (event)
    {
    case UI_MOUSE_PRESS:
    case UI_MOUSE_DOUBLE:
    case UI_MOUSE_DRAG:
        pressing = inside;
        press_x = inside ? cx : -1;
        press_y = inside ? cy : -1;
        ui_refresh(0);
        break;
    case UI_MOUSE_RELEASE:
        pressing = false;
        if (inside)
            click(cx, cy);
        else
            ui_refresh(0);
        break;
    case UI_MOUSE_RIGHT:
        if (inside)
            flag(cx, cy);
        break;
    case UI_MOUSE_LEAVE:
        if (pressing)
        {
            pressing = false;
            ui_refresh(0);
        }
        break;
    default:
        break;
    }
}

/* Menus and dialogs */

static ui_widget_t custom_widgets[12];
static ui_widget_t *custom_spins[3];

static void custom_answer(ui_widget_t *widget)
{
    ui_dialog_end(widget->id);
}

static void build_custom(void)
{
    static const char *const names[3] = {"Width:", "Height:", "Mines:"};
    int values[3] = {custom_w, custom_h, custom_mines};
    int low[3] = {9, 9, 10};
    int high[3] = {MAX_W, MAX_H, (MAX_W - 1) * (MAX_H - 1)};
    for (int i = 0; i < 3; ++i)
    {
        ui_label(16, 44 + i * 34, 80, names[i]);
        custom_spins[i] = ui_spin(100, 40 + i * 34, 120, low[i], high[i], 1, values[i], 0);
    }
    ui_widget_t *w = ui_button(-232, -40, 100, "OK", custom_answer);
    w->id = 1;
    w->flags |= UI_DEFAULT;
    w = ui_button(-116, -40, 100, "Cancel", custom_answer);
    w->id = -1;
    w->flags |= UI_CANCEL;
}

static void choose_level(int next)
{
    if (next == 3)
    {
        if (ui_dialog("Custom field", 260, 200, custom_widgets, 12, build_custom) != 1)
            return;
        custom_w = custom_spins[0]->value;
        custom_h = custom_spins[1]->value;
        int most = (custom_w - 1) * (custom_h - 1);
        custom_mines = custom_spins[2]->value > most ? most : custom_spins[2]->value;
    }
    level = next;
    save_settings();
    new_game();
}

static void show_best(void)
{
    char text[160];
    char *end = text;
    for (int i = 0; i < 3; ++i)
    {
        end = text_append(text_append(end, levels[i].name), ": ");
        end = best[i] < 999 ? text_append(text_append_number(end, (uint32_t)best[i]), " s") : text_append(end, "-");
        end = text_append(end, i < 2 ? ".  " : ".");
    }
    gui_alert("Best times", text);
}

static gui_menu_item_t game_items[] = {{"New\tF2", 0},          {"Beginner", MENU_SEPARATOR},
                                       {"Intermediate", 0},     {"Expert", 0},
                                       {"Custom...", 0},        {"Marks (?)", MENU_SEPARATOR},
                                       {"Best times...", 0},    {"Reset best times", 0},
                                       {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t help_items[] = {{"How to play", 0}};
static const ui_menu_t menus[] = {{"Game", game_items, 9}, {"Help", help_items, 1}};

static void menu_chosen(ui_widget_t *widget)
{
    switch (widget->value * 100 + widget->id)
    {
    case 0: new_game(); break;
    case 1:
    case 2:
    case 3:
    case 4: choose_level(widget->id - 1); break;
    case 5:
        marks = !marks;
        save_settings();
        break;
    case 6: show_best(); break;
    case 7:
        if (gui_confirm("Minesweeper", "Forget all best times?"))
        {
            best[0] = best[1] = best[2] = 999;
            save_settings();
        }
        break;
    case 8: gui_quit(); break;
    case 100:
        gui_alert("How to play", "Open every cell without a mine. A number tells how many of the eight cells "
                                 "around it hide mines. The right button puts a flag on a cell you think hides a "
                                 "mine; clicking a number whose flags are all placed opens the cells around it. "
                                 "The first click is always safe. With the keyboard: the arrows choose a cell, "
                                 "Space or Enter opens it, F puts a flag.");
        break;
    default:
        break;
    }
    for (int i = 0; i < 4; ++i)
        game_items[1 + i].flags = (i == 0 ? MENU_SEPARATOR : 0) | (level == i ? MENU_CHECKED : 0);
    game_items[5].flags = MENU_SEPARATOR | (marks ? MENU_CHECKED : 0);
}

static void key(uint8_t key, uint8_t mods)
{
    if (key == KEY_F2)
    {
        new_game();
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_WIN))
        return;
    if (cursor_x >= field_w || cursor_y >= field_h)
        cursor_x = cursor_y = 0;
    bool was_shown = cursor_shown;
    switch (key)
    {
    case KEY_UP:
        cursor_y -= was_shown && cursor_y > 0;
        break;
    case KEY_DOWN:
        cursor_y += was_shown && cursor_y < field_h - 1;
        break;
    case KEY_LEFT:
        cursor_x -= was_shown && cursor_x > 0;
        break;
    case KEY_RIGHT:
        cursor_x += was_shown && cursor_x < field_w - 1;
        break;
    case KEY_HOME:
        cursor_x = 0;
        break;
    case KEY_END:
        cursor_x = field_w - 1;
        break;
    case ' ':
    case '\n':
    case '\r':
        cursor_shown = true;
        click(cursor_x, cursor_y);
        return;
    case 'f':
    case 'F':
        cursor_shown = true;
        flag(cursor_x, cursor_y);
        return;
    default:
        return;
    }
    cursor_shown = true;
    ui_refresh(board);
}

static void tick(uint32_t now)
{
    if (game != PLAYING || !placed)
        return;
    int elapsed = (int)((now - started_at) / 1000u) + 1;
    if (elapsed > 999)
        elapsed = 999;
    if (elapsed != seconds)
    {
        seconds = elapsed;
        ui_refresh(bar);
    }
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
    if (level < 3)
    {
        field_w = levels[level].w;
        field_h = levels[level].h;
    }
    else
    {
        field_w = custom_w;
        field_h = custom_h;
    }
    gui_spec_t spec = {.title = "Minesweeper", .width = window_w(), .height = window_h(), .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 2, menu_chosen);
    bar = ui_canvas(BORDER, UI_MENUBAR_HEIGHT + BORDER, -BORDER, BAR_H, paint_bar, mouse_bar);
    board = ui_canvas(board_x(), UI_MENUBAR_HEIGHT + BAR_H + 2 * BORDER, field_w * CELL, field_h * CELL, paint_board,
                      mouse_board);
    menu_chosen(&(ui_widget_t){.value = -1});
    new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 200});
    return 0;
}
