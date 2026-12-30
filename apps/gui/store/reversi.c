#include "lib/region.h"
#include "ui.h"
#include "reversi_rules.h"

/* REVERSI.BIN, a program of SYStore (/Store/REVERSI): Reversi against the computer in three
   levels (reversi_rules.h). You play black and move first; the cells where you may move show
   a dot, the computer's last move a ring. The computer thinks after a short pause so that its
   move can be followed. Undo takes back your last move with the computer's answer. Wins,
   losses and the chosen level stay in REVERSI.CFG in the home folder. */

#define CELL 52
#define BOARD (8 * CELL + 4)
#define MARGIN 16
#define WIDTH (BOARD + 2 * MARGIN)
#define TOP 48
#define UNDO_LIMIT 64
#define THINK_MS 450 /* the pause before the computer's move */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Reversi",
    .keys = "gdkw",
    .colors = {0x2E8B57u, 0x1E6B41u, 0x1B1F23u, 0xF6F8FAu},
    .pixels = {
        "                                ",
        "                                ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ddddddddkkkkkkdddddddddddddd  ",
        "  ggggggdkkkkkkkkgggggdggggggd  ",
        "  ggggggkkkkkkkkkkggggdggggggd  ",
        "  ggggggkkkkkkkkkkggggdggggggd  ",
        "  ggggggkkkkkkkkkkggggdggggggd  ",
        "  ggggggkkkkkkkkkkggggdggggggd  ",
        "  ggggggkkkkkkkkkkggggdggggggd  ",
        "  ddddddkkkkkkkkkwwwwwwddddddd  ",
        "  ggggggdkkkkkkkwwwwwwwwgggggd  ",
        "  ggggggdgkkkkkwwwwwwwwwwggggd  ",
        "  ggggggdggggggwwwwwwwwwwggggd  ",
        "  ggggggdggggggwwwwwwwwwwggggd  ",
        "  ggggggdggggggwwwwwwwwwwggggd  ",
        "  ggggggdggggggwwwwwwwwwwggggd  ",
        "  dddddddddddddwwwwwwwwwwddddd  ",
        "  ggggggdggggggdwwwwwwwwgggggd  ",
        "  ggggggdggggggdgwwwwwwggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  ggggggdggggggdggggggdggggggd  ",
        "  dddddddddddddddddddddddddddd  ",
        "                                ",
        "                                ",
    },
};

typedef struct
{
    uint8_t board[RV_CELLS];
    int turn;
    int last; /* the computer's last move, or RV_NONE */
} position_t;

static position_t now;
static position_t undo[UNDO_LIMIT];
static int undo_count;
static int level = RV_MEDIUM;
static int cursor = 19; /* the cell the keyboard chooses */
static bool show_moves = true, over, passed;
static uint32_t think_at; /* when the computer moves; 0 while it is not its turn */
static uint32_t wins, losses, draws;
static char config_path[PATH_CAPACITY];

static ui_widget_t widgets[16];
static ui_widget_t *board_view, *status, *moves_check;

static const char *const levels[] = {"Easy", "Medium", "Hard"};

/* ------------------------------------------------------------------ settings */

static void load_settings(void)
{
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/REVERSI.CFG");
    char data[96];
    uint32_t size = 0;
    if (app_api->read_file(config_path, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *at = data;
    uint32_t values[5] = {RV_MEDIUM, 0, 0, 0, 1};
    for (unsigned i = 0; i < 5; ++i)
    {
        char *word = text_word(&at);
        if (!word)
            break;
        (void)text_parse_number(word, &values[i]);
    }
    level = values[0] < RV_LEVELS ? (int)values[0] : RV_MEDIUM;
    wins = values[1];
    losses = values[2];
    draws = values[3];
    show_moves = values[4] != 0;
}

static void save_settings(void)
{
    char text[96], *end = text_append_number(text, (uint32_t)level);
    uint32_t values[4] = {wins, losses, draws, show_moves ? 1u : 0u};
    for (int i = 0; i < 4; ++i)
        end = text_append_number(text_append(end, " "), values[i]);
    end = text_append(end, "\n");
    (void)app_api->write_file(config_path, (const uint8_t *)text, (uint32_t)(end - text));
}

/* ------------------------------------------------------------------ the game */

static void new_game(void)
{
    rv_start(now.board);
    now.turn = RV_BLACK;
    now.last = RV_NONE;
    undo_count = 0;
    over = passed = false;
    think_at = 0;
    cursor = 19;
    ui_refresh(board_view);
    ui_refresh(status);
}

static void finish(void)
{
    over = true;
    think_at = 0;
    int mine = rv_count(now.board, RV_BLACK), theirs = rv_count(now.board, RV_WHITE);
    if (mine > theirs)
        ++wins;
    else if (mine < theirs)
        ++losses;
    else
        ++draws;
    save_settings();
}

/* After a move of who: whose turn it is, a pass, or the end */
static void after_move(int who)
{
    int next = rv_next(now.board, who);
    passed = next == who; /* the other side had no move */
    if (next == RV_NONE)
    {
        finish();
        return;
    }
    now.turn = next;
    think_at = next == RV_WHITE ? app_api->milliseconds() + (passed ? 2 * THINK_MS : THINK_MS) : 0;
    if (next == RV_WHITE && !think_at)
        think_at = 1; /* 0 means no move waits */
}

static void play(int cell)
{
    if (over || now.turn != RV_BLACK || !rv_flips(now.board, cell, RV_BLACK))
        return;
    if (undo_count == UNDO_LIMIT)
    {
        for (int i = 1; i < UNDO_LIMIT; ++i)
            undo[i - 1] = undo[i];
        --undo_count;
    }
    undo[undo_count++] = now;
    (void)rv_play(now.board, cell, RV_BLACK);
    now.last = RV_NONE;
    cursor = cell;
    after_move(RV_BLACK);
    ui_refresh(board_view);
    ui_refresh(status);
}

static void computer_move(void)
{
    int cell = rv_choose(now.board, RV_WHITE, level);
    if (cell == RV_NONE)
        return;
    (void)rv_play(now.board, cell, RV_WHITE);
    now.last = cell;
    think_at = 0;
    after_move(RV_WHITE);
    ui_refresh(board_view);
    ui_refresh(status);
}

static void undo_last(void)
{
    if (!undo_count)
        return;
    if (over) /* the result stays counted; the game goes on from before */
        over = false;
    now = undo[--undo_count];
    think_at = 0;
    passed = false;
    ui_refresh(board_view);
    ui_refresh(status);
}

/* ------------------------------------------------------------------ drawing */

static void disc(int x, int y, int size, int who, unsigned alpha)
{
    uint32_t face = who == RV_BLACK ? 0x1B1F23u : 0xF6F8FAu, rim = who == RV_BLACK ? 0x000000u : 0xC9D1D9u;
    gfx_soft_shadow(x, y + 2, size, size, size / 2, 4, alpha * 70 / 255);
    gfx_soft_round(x, y, size, size, size / 2, rim, alpha);
    gfx_soft_round(x + 2, y + 2, size - 4, size - 4, (size - 4) / 2, face, alpha);
    /* a soft light at the top */
    gfx_soft_round(x + size / 4, y + 4, size / 2, size / 4, size / 8, 0xFFFFFFu, alpha * (who == RV_BLACK ? 22u : 90u) / 255);
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_soft_round(a.x, a.y, a.w, a.h, 10, 0x1E6B41u, 255);
    gfx_soft_round(a.x + 2, a.y + 2, a.w - 4, a.h - 4, 8, 0x2E8B57u, 255);
    for (int i = 1; i < 8; ++i)
    {
        gfx_fill(a.x + 2 + i * CELL, a.y + 4, 1, BOARD - 8, 0x1E6B41u);
        gfx_fill(a.x + 4, a.y + 2 + i * CELL, BOARD - 8, 1, 0x1E6B41u);
    }
    uint64_t moves = !over && now.turn == RV_BLACK && show_moves ? rv_moves(now.board, RV_BLACK) : 0;
    bool focused = ui_focused(widget);
    for (int cell = 0; cell < RV_CELLS; ++cell)
    {
        int x = a.x + 2 + cell % 8 * CELL, y = a.y + 2 + cell / 8 * CELL;
        if (now.board[cell])
            disc(x + 5, y + 5, CELL - 10, now.board[cell], 255);
        else if (moves & (1ull << cell))
            gfx_soft_round(x + CELL / 2 - 5, y + CELL / 2 - 5, 10, 10, 5, 0x1B1F23u, 70);
        if (cell == now.last)
            gfx_soft_edge(x + CELL / 2 - 6, y + CELL / 2 - 6, 12, 12, 6, 0xE5534Bu, 255);
        if (focused && cell == cursor && !over)
            gfx_soft_edge(x + 2, y + 2, CELL - 3, CELL - 3, 6, 0xFFD33Du, 255);
    }
    if (over)
    {
        int mine = rv_count(now.board, RV_BLACK), theirs = rv_count(now.board, RV_WHITE);
        int w = 300, h = 90;
        int x = a.x + (a.w - w) / 2, y = a.y + (a.h - h) / 2;
        gfx_soft_shadow(x, y + 4, w, h, 12, 10, 80);
        gfx_soft_round(x, y, w, h, 12, 0xFFFFFFu, 245);
        const char *title = tr(mine > theirs ? "You won!" : mine < theirs ? "The computer won" : "A draw");
        gfx_text_scaled(x + (w - gfx_text_width(title) * 2) / 2, y + 12, title, 2, mine >= theirs ? 0x2E8B57u : 0x57606Au);
        char line[96], *end = text_append_number(line, (uint32_t)mine);
        end = text_append_number(text_append(end, " : "), (uint32_t)theirs);
        text_append(text_append(end, ". "), tr("F2 starts another."));
        gfx_text(x + (w - gfx_text_width(line)) / 2, y + 58, line, 0x57606Au);
    }
}

static void board_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS)
        return;
    int column = (x - 2) / CELL, row = (y - 2) / CELL;
    if (x < 2 || y < 2 || column > 7 || row > 7)
        return;
    play(row * 8 + column);
}

static void paint_status(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, COLOR_WINDOW);
    /* the discs of each side */
    disc(a.x, a.y + 2, 18, RV_BLACK, 255);
    char text[64];
    text_append_number(text, (uint32_t)rv_count(now.board, RV_BLACK));
    gfx_text(a.x + 24, a.y + 4, text, COLOR_TEXT);
    disc(a.x + 64, a.y + 2, 18, RV_WHITE, 255);
    text_append_number(text, (uint32_t)rv_count(now.board, RV_WHITE));
    gfx_text(a.x + 88, a.y + 4, text, COLOR_TEXT);
    const char *say = over                                ? ""
                      : now.turn == RV_WHITE              ? (passed ? "You have no move: the computer plays again." : "The computer thinks...")
                      : passed                            ? "The computer has no move: your turn again."
                                                          : "Your turn (black).";
    gfx_text_fit(a.x + 130, a.y + 4, tr(say), a.w - 130 - 120, COLOR_MUTED);
    char score[64], *end = text_append_number(text_append(score, tr("Won ")), wins);
    text_append_number(text_append(end, tr(", lost ")), losses);
    gfx_text(a.x + a.w - gfx_text_width(score), a.y + 4, score, COLOR_MUTED);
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

static void moves_clicked(ui_widget_t *widget)
{
    show_moves = widget->value != 0;
    save_settings();
    ui_refresh(board_view);
}

static void level_changed(ui_widget_t *widget)
{
    level = widget->value >= 0 && widget->value < RV_LEVELS ? widget->value : RV_MEDIUM;
    save_settings();
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'z' || key == 'Z'))
    {
        undo_last();
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    int row = cursor / 8, column = cursor % 8;
    switch (key)
    {
    case KEY_UP:
        row = (row + 7) % 8;
        break;
    case KEY_DOWN:
        row = (row + 1) % 8;
        break;
    case KEY_LEFT:
        column = (column + 7) % 8;
        break;
    case KEY_RIGHT:
        column = (column + 1) % 8;
        break;
    case KEY_F2:
        new_game();
        return;
    case '\n':
    case ' ':
        play(cursor);
        return;
    case 27:
        gui_quit();
        return;
    default:
        return;
    }
    cursor = row * 8 + column;
    ui_refresh(board_view);
}

static void tick(uint32_t now_ms)
{
    if (think_at && now.turn == RV_WHITE && !over && (int32_t)(now_ms - think_at) >= 0)
        computer_move();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_settings();
    gui_spec_t spec = {.title = "Reversi", .width = WIDTH, .height = TOP + BOARD + 44,
                       .flags = WINDOW_FIXED, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_button(MARGIN, 10, 104, "New game", new_clicked)->flags |= UI_NO_FOCUS;
    ui_dropdown(MARGIN + 112, 10, 100, levels, RV_LEVELS, level, level_changed)->flags |= UI_NO_FOCUS;
    ui_button(MARGIN + 220, 10, 76, "Undo", undo_clicked)->flags |= UI_NO_FOCUS;
    moves_check = ui_check(MARGIN + 308, 14, WIDTH - MARGIN * 2 - 308, "Show moves", show_moves, moves_clicked);
    moves_check->flags |= UI_NO_FOCUS;
    board_view = ui_canvas(MARGIN, TOP, BOARD, BOARD, paint_board, board_mouse);
    status = ui_canvas(MARGIN, TOP + BOARD + 10, BOARD, 24, paint_status, 0);
    ui_focus(board_view);
    new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 100});
    return 0;
}
