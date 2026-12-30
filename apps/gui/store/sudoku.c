#include "ui.h"
#include "sudoku_rules.h"

/* SUDOKU.BIN, a program of SYStore (/Store/SUDOKU): Sudoku with puzzles made here, four levels,
   each puzzle numbered and with exactly one solution (sudoku_rules.h). Digits go in from the
   keyboard or the pad under the board; notes keep the small candidate digits of a cell, and a
   digit put in takes itself out of the notes of its row, column and box. A digit that repeats
   in its row, column or box turns red; the cells of the chosen one's row, column and box and
   the same digit elsewhere are tinted. Undo, a hint (the right digit of the chosen cell) and
   the best time of each level in SUDOKU.CFG in the home folder. */

#define CELL 42
#define BOARD (9 * CELL + 4)
#define WIDTH 474
#define MARGIN 16
#define LEFT ((WIDTH - BOARD) / 2)
#define TOP 44
#define PAD_Y (TOP + BOARD + 10)
#define PAD_H 40
#define UNDO_LIMIT 400

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Sudoku",
    .keys = "wkbld",
    .colors = {0xFFFFFFu, 0x24292Fu, 0x3B6FD4u, 0xDCE7FAu, 0x57606Au},
    .pixels = {
        "                                ",
        "                                ",
        "  kkkkkkkkkkkkkkkkkkkkkkkkkkkk  ",
        "  kwwwwwwwwdwwwwwwwwkwwwwwwwwk  ",
        "  kwwbwwwwwdwwwwwwwwkwwwwbbwwk  ",
        "  kwbbwwwwwdwwwwwwwwkwwwbwwbwk  ",
        "  kwwbwwwwwdwwwwwwwwkwwwwwbwwk  ",
        "  kwwbwwwwwdwwwwwwwwkwwwwbwwwk  ",
        "  kwbbbwwwwdwwwwwwwwkwwwbbbbwk  ",
        "  kwwwwwwwwdwwwwwwwwkwwwwwwwwk  ",
        "  kddddddddddddddddddddddddddk  ",
        "  kwwwwwwwwdllllllllkwwwwwwwwk  ",
        "  kwwwwwwwwdllkkkkllkwwwwwwwwk  ",
        "  kwwwwwwwwdllllklllkwwwwwwwwk  ",
        "  kwwwwwwwwdlllkllllkwwwwwwwwk  ",
        "  kwwwwwwwwdlllkllllkwwwwwwwwk  ",
        "  kwwwwwwwwdlllkllllkwwwwwwwwk  ",
        "  kwwwwwwwwdllllllllkwwwwwwwwk  ",
        "  kkkkkkkkkkkkkkkkkkkkkkkkkkkk  ",
        "  kwwwwwwwwdwwwwwwwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwwbbbwwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwbwwwbwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwwbbbwwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwbwwwbwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwwbbbwwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwwwwwwwwkwwwwwwwwk  ",
        "  kwwwwwwwwdwwwwwwwwkwwwwwwwwk  ",
        "  kkkkkkkkkkkkkkkkkkkkkkkkkkkk  ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

typedef struct
{
    uint8_t digits[SD_CELLS];
    uint16_t notes[SD_CELLS];
} board_t;

static uint8_t given[SD_CELLS], solution[SD_CELLS];
static board_t now;
static board_t undo[UNDO_LIMIT];
static int undo_count;
static int chosen = 40;      /* the chosen cell */
static int level = SD_EASY;
static uint32_t number;      /* the puzzle's number */
static bool noting, playing, solved;
static uint32_t started_at, finished_ms, hints;
static uint32_t best_ms[SD_LEVELS];
static uint32_t number_source = 0x2545F491u;
static char config_path[PATH_CAPACITY];

static ui_widget_t widgets[16];
static ui_widget_t *board, *pad, *status, *notes_check;

static const char *const levels[] = {"Easy", "Medium", "Hard", "Expert"};

/* ------------------------------------------------------------------ settings */

static void load_settings(void)
{
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/SUDOKU.CFG");
    char data[96];
    uint32_t size = 0;
    if (app_api->read_file(config_path, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *cursor = data;
    uint32_t values[1 + SD_LEVELS] = {0};
    for (unsigned i = 0; i < 1 + SD_LEVELS; ++i)
    {
        char *word = text_word(&cursor);
        if (!word)
            break;
        (void)text_parse_number(word, &values[i]);
    }
    level = values[0] < SD_LEVELS ? (int)values[0] : SD_EASY;
    for (int i = 0; i < SD_LEVELS; ++i)
        best_ms[i] = values[1 + i];
}

static void save_settings(void)
{
    char text[96], *end = text;
    end = text_append_number(end, (uint32_t)level);
    for (int i = 0; i < SD_LEVELS; ++i)
    {
        *end++ = ' ';
        end = text_append_number(end, best_ms[i]);
    }
    *end++ = '\n';
    (void)app_api->write_file(config_path, (const uint8_t *)text, (uint32_t)(end - text));
}

/* ------------------------------------------------------------------ the game */

static void start(uint32_t which)
{
    number = which;
    sd_make(number, level, given, solution);
    now = (board_t){0};
    for (int cell = 0; cell < SD_CELLS; ++cell)
        now.digits[cell] = given[cell];
    undo_count = 0;
    playing = solved = false;
    finished_ms = hints = 0;
    chosen = 40;
    ui_refresh(0);
}

static void new_game(void)
{
    number_source ^= number_source << 13;
    number_source ^= number_source >> 17;
    number_source ^= number_source << 5;
    start(number_source % SD_PUZZLES + 1u);
}

static void remember(void)
{
    if (undo_count == UNDO_LIMIT)
    {
        for (int i = 1; i < UNDO_LIMIT; ++i)
            undo[i - 1] = undo[i];
        --undo_count;
    }
    undo[undo_count++] = now;
}

static void check_solved(void)
{
    for (int cell = 0; cell < SD_CELLS; ++cell)
        if (now.digits[cell] != solution[cell])
            return;
    solved = true;
    finished_ms = app_api->milliseconds() - started_at;
    if (!hints && (!best_ms[level] || finished_ms < best_ms[level]))
    {
        best_ms[level] = finished_ms;
        save_settings();
    }
}

/* Puts digit (0 clears) into the chosen cell, or turns its note on or off */
static void enter(int digit)
{
    if (solved || chosen < 0 || given[chosen])
        return;
    if (!playing)
    {
        playing = true;
        started_at = app_api->milliseconds();
    }
    if (noting && digit)
    {
        if (now.digits[chosen])
            return;
        remember();
        now.notes[chosen] ^= (uint16_t)(1u << digit);
    }
    else
    {
        if (now.digits[chosen] == digit && !(digit == 0 && now.notes[chosen]))
            return;
        remember();
        now.digits[chosen] = (uint8_t)digit;
        if (!digit)
            now.notes[chosen] = 0;
        else
            for (int other = 0; other < SD_CELLS; ++other)
                if (sd_peers(chosen, other))
                    now.notes[other] &= (uint16_t)~(1u << digit);
        check_solved();
    }
    ui_refresh(0);
}

static void hint(void)
{
    if (solved || chosen < 0 || given[chosen] || now.digits[chosen] == solution[chosen])
    {
        /* no cell or a right one chosen: the first empty or wrong cell gets its digit */
        if (solved)
            return;
        for (int cell = 0; cell < SD_CELLS; ++cell)
            if (!given[cell] && now.digits[cell] != solution[cell])
            {
                chosen = cell;
                break;
            }
        if (chosen < 0 || now.digits[chosen] == solution[chosen])
            return;
    }
    bool was = noting;
    noting = false;
    ++hints;
    enter(solution[chosen]);
    noting = was;
}

/* Fills every empty cell's notes with the digits it could still hold */
static void fill_notes(void)
{
    if (solved)
        return;
    remember();
    for (int cell = 0; cell < SD_CELLS; ++cell)
        now.notes[cell] = now.digits[cell] ? 0 : sd_candidates(now.digits, cell);
    ui_refresh(board);
}

static void undo_last(void)
{
    if (!undo_count || solved)
        return;
    now = undo[--undo_count];
    ui_refresh(0);
}

/* ------------------------------------------------------------------ drawing */

static int cell_x(int column)
{
    return 2 + column * CELL;
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_soft_round(a.x, a.y, a.w, a.h, 8, 0xFFFFFFu, 255);
    int chosen_digit = chosen >= 0 ? now.digits[chosen] : 0;
    for (int cell = 0; cell < SD_CELLS; ++cell)
    {
        int x = a.x + cell_x(sd_column(cell)), y = a.y + cell_x(sd_row(cell));
        uint32_t fill = 0xFFFFFFu;
        if (chosen >= 0 && sd_peers(chosen, cell))
            fill = 0xEEF3FBu;
        if (chosen_digit && now.digits[cell] == chosen_digit)
            fill = 0xD5E2F8u;
        if (cell == chosen)
            fill = 0xBCD2F7u;
        if (now.digits[cell] && sd_conflict(now.digits, cell))
            fill = cell == chosen ? 0xF4C7CBu : 0xFBE3E4u;
        if (fill != 0xFFFFFFu)
            gfx_fill(x + 1, y + 1, CELL - 1, CELL - 1, fill);
        if (now.digits[cell])
        {
            char text[2] = {(char)('0' + now.digits[cell]), 0};
            uint32_t ink = given[cell] ? 0x24292Fu : 0x2F5FC4u;
            if (sd_conflict(now.digits, cell) && !given[cell])
                ink = 0xD1242Fu;
            int old = given[cell] ? gfx_font(GFX_FONT_BOLD) : -1;
            gfx_text_scaled(x + (CELL - gfx_text_width(text) * 2) / 2 + 1, y + 5, text, 2, ink);
            if (old >= 0)
                gfx_font(old);
        }
        else if (now.notes[cell])
        {
            for (int d = 1; d <= 9; ++d)
                if (now.notes[cell] & (1u << d))
                {
                    char text[2] = {(char)('0' + d), 0};
                    int nx = x + 2 + (d - 1) % 3 * 13, ny = y + (d - 1) / 3 * 13;
                    gfx_text(nx + (13 - gfx_text_width(text)) / 2, ny, text,
                             d == chosen_digit ? 0x2F5FC4u : 0x6E7781u);
                }
        }
    }
    /* thin lines between cells, thick ones around the boxes */
    for (int i = 0; i <= 9; ++i)
    {
        bool thick = i % 3 == 0;
        uint32_t color = thick ? 0x24292Fu : 0xC5CCD6u;
        int at = cell_x(i) - (thick ? 1 : 0), width = thick ? 2 : 1;
        if (i == 9)
            at = cell_x(9) - 1;
        gfx_fill(a.x + at, a.y + 1, width, BOARD - 2, color);
        gfx_fill(a.x + 1, a.y + at, BOARD - 2, width, color);
    }
    gfx_soft_edge(a.x, a.y, a.w, a.h, 8, 0x24292Fu, 255);
    if (solved)
    {
        int w = 300, h = 86;
        int x = a.x + (a.w - w) / 2, y = a.y + (a.h - h) / 2;
        gfx_soft_shadow(x, y + 4, w, h, 12, 10, 80);
        gfx_soft_round(x, y, w, h, 12, 0xFFFFFFu, 245);
        const char *title = "Solved!";
        gfx_text_scaled(x + (w - gfx_text_width(title) * 2) / 2, y + 12, title, 2, 0x2F5FC4u);
        char line[96], *end = text_append_number(text_append(line, "In "), finished_ms / 60000u);
        *end++ = ':';
        end = text_append_two_digits(end, finished_ms / 1000u % 60u);
        if (hints)
            end = text_append(text_append_number(text_append(end, " with "), hints), hints == 1 ? " hint" : " hints");
        text_append(end, ". F2 starts another.");
        gfx_text(x + (w - gfx_text_width(line)) / 2, y + 56, line, 0x57606Au);
    }
}

static void board_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    int column = (x - 2) / CELL, row = (y - 2) / CELL;
    if (x < 2 || y < 2 || column > 8 || row > 8)
        return;
    chosen = row * 9 + column;
    ui_refresh(board);
}

/* The pad: 1 .. 9 and the eraser; a digit that is on the board nine times fades */
static void paint_pad(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, COLOR_WINDOW);
    int step = a.w / 10;
    for (int k = 0; k < 10; ++k)
    {
        int x = a.x + k * step, w = step - 6;
        int used = 0;
        for (int cell = 0; cell < SD_CELLS; ++cell)
            used += k < 9 && now.digits[cell] == k + 1 && !sd_conflict(now.digits, cell);
        bool done = k < 9 && used >= 9;
        gfx_soft_round(x, a.y, w, a.h, 10, done ? 0xEEF1F4u : 0xDCE7FAu, 255);
        const char *text = "\xE2\x8C\xAB"; /* the eraser */
        char digit[2] = {(char)('1' + k), 0};
        if (k < 9)
        {
            text = digit;
            gfx_text_scaled(x + (w - gfx_text_width(text) * 2) / 2, a.y + (a.h - 32) / 2, text, 2,
                            done ? 0xA0A8B2u : 0x2F5FC4u);
        }
        else
        {
            text = "Clear";
            gfx_text(x + (w - gfx_text_width(text)) / 2, a.y + (a.h - 16) / 2, text, 0x2F5FC4u);
        }
    }
}

static void pad_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)y;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    int step = widget->area.w / 10, k = x / step;
    if (k < 0 || k > 9 || x - k * step >= step - 6)
        return;
    enter(k < 9 ? k + 1 : 0);
}

static void paint_status(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, COLOR_WINDOW);
    uint32_t ms = solved ? finished_ms : playing ? app_api->milliseconds() - started_at : 0;
    char text[96], *end = text_append_number(text_append(text, "Time "), ms / 60000u);
    *end++ = ':';
    end = text_append_two_digits(end, ms / 1000u % 60u);
    if (best_ms[level])
    {
        end = text_append_number(text_append(end, "    Best "), best_ms[level] / 60000u);
        *end++ = ':';
        end = text_append_two_digits(end, best_ms[level] / 1000u % 60u);
    }
    if (hints)
        end = text_append_number(text_append(end, "    Hints "), hints);
    *end = '\0';
    gfx_text(a.x, a.y + 4, text, COLOR_TEXT);
    char right[40];
    text_append_number(text_append(right, "Puzzle "), number);
    gfx_text(a.x + a.w - gfx_text_width(right), a.y + 4, right, COLOR_MUTED);
}

/* ------------------------------------------------------------------ controls */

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

static void hint_clicked(ui_widget_t *widget)
{
    (void)widget;
    hint();
}

static void notes_clicked(ui_widget_t *widget)
{
    noting = widget->value != 0;
}

static void level_changed(ui_widget_t *widget)
{
    level = widget->value >= 0 && widget->value < SD_LEVELS ? widget->value : SD_EASY;
    save_settings();
    new_game();
}

static void set_noting(bool on)
{
    noting = on;
    notes_check->value = on;
    ui_refresh(notes_check);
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
        start(number); /* the same puzzle from the start */
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    int row = chosen / 9, column = chosen % 9;
    switch (key)
    {
    case KEY_UP:
        row = (row + 8) % 9;
        break;
    case KEY_DOWN:
        row = (row + 1) % 9;
        break;
    case KEY_LEFT:
        column = (column + 8) % 9;
        break;
    case KEY_RIGHT:
        column = (column + 1) % 9;
        break;
    case KEY_F2:
        new_game();
        return;
    case '\b':
    case KEY_DELETE:
    case '0':
        enter(0);
        return;
    case 'n':
    case 'N':
        set_noting(!noting);
        return;
    case 'h':
    case 'H':
        hint();
        return;
    case 'm':
    case 'M':
        fill_notes();
        return;
    case 27:
        gui_quit();
        return;
    default:
        if (key >= '1' && key <= '9')
        {
            /* Shift with a digit writes a note whatever the mode */
            bool was = noting;
            noting = noting || (mods & KEY_MOD_SHIFT);
            enter(key - '0');
            noting = was;
        }
        else if (mods & KEY_MOD_SHIFT)
        {
            /* Shift+1 .. 9 arrive as the symbols of the layout above the digits */
            static const char shifted[] = "!@#$%^&*(";
            for (int d = 0; d < 9; ++d)
                if (key == (uint8_t)shifted[d])
                {
                    bool was = noting;
                    noting = true;
                    enter(d + 1);
                    noting = was;
                }
        }
        return;
    }
    chosen = row * 9 + column;
    ui_refresh(board);
}

static void tick(uint32_t now_ms)
{
    (void)now_ms;
    if (playing && !solved)
        ui_refresh(status);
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
    gui_spec_t spec = {.title = "Sudoku", .width = WIDTH, .height = PAD_Y + PAD_H + 40,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_button(MARGIN, 10, 96, "New game", new_clicked)->flags |= UI_NO_FOCUS;
    ui_dropdown(MARGIN + 104, 10, 96, levels, SD_LEVELS, level, level_changed)->flags |= UI_NO_FOCUS;
    ui_button(MARGIN + 208, 10, 70, "Undo", undo_clicked)->flags |= UI_NO_FOCUS;
    ui_button(MARGIN + 286, 10, 84, "Hint", hint_clicked)->flags |= UI_NO_FOCUS;
    notes_check = ui_check(MARGIN + 378, 14, WIDTH - MARGIN * 2 - 378, "Notes", false, notes_clicked);
    notes_check->flags |= UI_NO_FOCUS;
    board = ui_canvas(LEFT, TOP, BOARD, BOARD, paint_board, board_mouse);
    pad = ui_canvas(LEFT, PAD_Y, BOARD, PAD_H, paint_pad, pad_mouse);
    status = ui_canvas(LEFT, PAD_Y + PAD_H + 8, BOARD, 22, paint_status, 0);
    /* a number as the argument starts that puzzle */
    uint32_t which = 0;
    const char *argument = text_arguments();
    if (argument && text_parse_number(argument, &which) && which >= 1u && which <= SD_PUZZLES)
        start(which);
    else
        new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 250});
    return 0;
}
