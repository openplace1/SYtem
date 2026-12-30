#include "ui.h"

/* /GUI/Apps/Snake.bin: steer the snake with the arrow keys or WASD to the apples; each one
   makes it longer. Every fifth apple brings a golden one for a few seconds, worth five. The
   game ends when the snake hits itself, or a wall when walls are on. Three speeds, each with
   its best score in /GUI/SNAKE.CFG. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Snake",
    .keys = "abcdef",
    .colors = {0x3A4A3Au, 0x1E2A1Eu, 0x4CAF50u, 0x8BC34Au, 0x000000u, 0xE53935u},
    .pixels = {
        "                                ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbccccccccccccddddbbbbbba ",
        " abbbbbbccccccccccccddedbbbbbba ",
        " abbbbbbccccccccccccddddbbbbbba ",
        " abbbbbbccccccccccccddddbbbbbba ",
        " abbbbbbccccbbbbbbbbbbbbbbbbbba ",
        " abbbbbbccccbbbbbbbbbbbbbbbbbba ",
        " abbbbbbccccbbbbbbbbbbbbbbbbbba ",
        " abbbbbbccccbbbbbbbbbbbbbbbbbba ",
        " abbbbbbccccccccccccbbbbbbbbbba ",
        " abbbbbbccccccccccccbbbbbbbbbba ",
        " abbbbbbccccccccccccbbbbbbbbbba ",
        " abbbbbbccccccccccccbbbbbbbbbba ",
        " abbbbbbbbbbbbbbccccbbbbfffbbba ",
        " abbbbbbbbbbbbbbccccbbbbfffbbba ",
        " abbbbbbbbbbbbbbccccbbbbfffbbba ",
        " abbbbbbbbbbbbbbccccbbbbbbbbbba ",
        " abbccccccccccccccccbbbbbbbbbba ",
        " abbccccccccccccccccbbbbbbbbbba ",
        " abbccccccccccccccccbbbbbbbbbba ",
        " abbccccccccccccccccbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbbbba ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa ",
        "                                ",
    },
};

#define CONFIG "/GUI/SNAKE.CFG"
#define COLS 24
#define ROWS 18
#define CELL 18
#define MARGIN 12
#define BAR_H 34
#define MAX_LENGTH (COLS * ROWS)
#define GOLD_MS 6000u

enum
{
    READY,
    PLAYING,
    PAUSED,
    OVER
};

static const struct
{
    const char *name;
    uint32_t step_ms;
    uint32_t points;
} speeds[] = {{"Slow", 170, 1}, {"Normal", 115, 2}, {"Fast", 75, 3}};

static ui_widget_t widgets[6];
static ui_widget_t *bar;
static ui_widget_t *board;
static int8_t snake_x[MAX_LENGTH];
static int8_t snake_y[MAX_LENGTH];
static int length;
static int grow;
static int dir_x;
static int dir_y;
static int8_t queue[3][2];
static int queued;
static int food_x;
static int food_y;
static int gold_x = -1;
static int gold_y = -1;
static uint32_t gold_until;
static int eaten;
static uint32_t score;
static uint32_t best[3];
static int speed = 1;
static bool walls = true;
static int state = READY;
static uint32_t last_step;
static uint32_t seed;

static uint32_t random_next(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static void save_settings(void)
{
    char text[120];
    char *end = text_append_number(text_append(text, "SPEED="), (uint32_t)speed);
    end = text_append(text_append(end, "\nWALLS="), walls ? "1" : "0");
    for (int i = 0; i < 3; ++i)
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
    static char text[160];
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
        if (text_starts_with(line, "SPEED=") && text_parse_number(line + 6, &n) && n < 3)
            speed = (int)n;
        else if (text_starts_with(line, "WALLS="))
            walls = line[6] == '1';
        else if (text_starts_with(line, "BEST") && line[4] >= '0' && line[4] <= '2' && line[5] == '=' &&
                 text_parse_number(line + 6, &n))
            best[line[4] - '0'] = n;
        line = *end ? end + 1 : end;
    }
}

static bool on_snake(int x, int y)
{
    for (int i = 0; i < length; ++i)
        if (snake_x[i] == x && snake_y[i] == y)
            return true;
    return false;
}

/* A cell away from the snake and both apples; the old place of the apple being moved counts too. */
static void free_cell(int *out_x, int *out_y)
{
    int x;
    int y;
    do
    {
        x = (int)(random_next() % COLS);
        y = (int)(random_next() % ROWS);
    } while (on_snake(x, y) || (x == food_x && y == food_y) || (x == gold_x && y == gold_y));
    *out_x = x;
    *out_y = y;
}

static void new_game(void)
{
    length = 3;
    for (int i = 0; i < length; ++i)
    {
        snake_x[i] = (int8_t)(6 - i);
        snake_y[i] = ROWS / 2;
    }
    grow = 0;
    dir_x = 1;
    dir_y = 0;
    queued = 0;
    score = 0;
    eaten = 0;
    gold_x = gold_y = -1;
    food_x = food_y = -1;
    free_cell(&food_x, &food_y);
    state = READY;
    ui_refresh(0);
}

static void game_over(void)
{
    state = OVER;
    if (score > best[speed])
    {
        best[speed] = score;
        save_settings();
    }
    ui_refresh(0);
}

static void step(uint32_t now)
{
    if (queued)
    {
        dir_x = queue[0][0];
        dir_y = queue[0][1];
        for (int i = 1; i < queued; ++i)
        {
            queue[i - 1][0] = queue[i][0];
            queue[i - 1][1] = queue[i][1];
        }
        --queued;
    }
    int x = snake_x[0] + dir_x;
    int y = snake_y[0] + dir_y;
    if (!walls)
    {
        x = (x + COLS) % COLS;
        y = (y + ROWS) % ROWS;
    }
    else if (x < 0 || y < 0 || x >= COLS || y >= ROWS)
    {
        game_over();
        return;
    }
    /* The tail moves away in this step unless the snake grows. */
    int solid = grow > 0 ? length : length - 1;
    for (int i = 0; i < solid; ++i)
        if (snake_x[i] == x && snake_y[i] == y)
        {
            game_over();
            return;
        }
    if (grow > 0 && length < MAX_LENGTH)
    {
        ++length;
        --grow;
    }
    for (int i = length - 1; i > 0; --i)
    {
        snake_x[i] = snake_x[i - 1];
        snake_y[i] = snake_y[i - 1];
    }
    snake_x[0] = (int8_t)x;
    snake_y[0] = (int8_t)y;
    if (x == food_x && y == food_y)
    {
        score += speeds[speed].points;
        ++grow;
        ++eaten;
        free_cell(&food_x, &food_y);
        if (eaten % 5 == 0 && gold_x < 0)
        {
            free_cell(&gold_x, &gold_y);
            gold_until = now + GOLD_MS;
        }
    }
    else if (x == gold_x && y == gold_y)
    {
        score += 5 * speeds[speed].points;
        grow += 3;
        gold_x = gold_y = -1;
    }
    if (gold_x >= 0 && (int32_t)(now - gold_until) >= 0)
        gold_x = gold_y = -1;
    if (length >= MAX_LENGTH)
        game_over();
    ui_refresh(0);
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

static uint32_t mix(uint32_t a, uint32_t b, int part, int whole)
{
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8)
    {
        int x = (int)(a >> shift & 255u);
        int y = (int)(b >> shift & 255u);
        out |= (uint32_t)(x + (y - x) * part / whole) << shift;
    }
    return out;
}

static void apple(int x, int y, uint32_t color)
{
    round_rect(x + 3, y + 4, CELL - 6, CELL - 6, 5, color);
    gfx_fill(x + CELL / 2 - 1, y + 1, 2, 4, 0x6D4C2Fu);
    gfx_fill(x + CELL / 2 + 1, y + 2, 4, 2, 0x3E8E2Fu);
    gfx_fill(x + 6, y + 7, 2, 3, 0xFFFFFFu);
}

static void paint_board(ui_widget_t *widget)
{
    rect_t a = widget->area;
    for (int y = 0; y < ROWS; ++y)
        for (int x = 0; x < COLS; ++x)
            gfx_fill(a.x + x * CELL, a.y + y * CELL, CELL, CELL, (x + y) & 1 ? 0xA2D149u : 0xAAD751u);
    apple(a.x + food_x * CELL, a.y + food_y * CELL, 0xE7471Du);
    if (gold_x >= 0)
        apple(a.x + gold_x * CELL, a.y + gold_y * CELL, 0xF4B400u);
    for (int i = length - 1; i >= 0; --i)
    {
        int px = a.x + snake_x[i] * CELL;
        int py = a.y + snake_y[i] * CELL;
        uint32_t color = mix(0x3E64D8u, 0x86A8F7u, i, length);
        if (i > 0)
        {
            /* A bridge to the next part keeps the body in one piece. */
            int dx = snake_x[i - 1] - snake_x[i];
            int dy = snake_y[i - 1] - snake_y[i];
            if (dx == 1 || dx == -1)
                gfx_fill(px + (dx > 0 ? CELL / 2 : -CELL / 2), py + 2, CELL, CELL - 4, color);
            else if (dy == 1 || dy == -1)
                gfx_fill(px + 2, py + (dy > 0 ? CELL / 2 : -CELL / 2), CELL - 4, CELL, color);
        }
        round_rect(px + 2, py + 2, CELL - 4, CELL - 4, 4, color);
    }
    /* Eyes look the way the snake goes. */
    int hx = a.x + snake_x[0] * CELL + CELL / 2;
    int hy = a.y + snake_y[0] * CELL + CELL / 2;
    int side_x = dir_y ? 4 : 0;
    int side_y = dir_x ? 4 : 0;
    for (int e = -1; e <= 1; e += 2)
    {
        int ex = hx + e * side_x + dir_x * 2 - 2;
        int ey = hy + e * side_y + dir_y * 2 - 2;
        gfx_fill(ex, ey, 4, 4, 0xFFFFFFu);
        gfx_fill(ex + 1 + dir_x, ey + 1 + dir_y, 2, 2, 0x111111u);
    }
    const char *title = state == READY ? "Snake" : state == PAUSED ? "Paused" : state == OVER ? "Game over" : 0;
    if (!title)
        return;
    gfx_blend(a.x, a.y, a.w, a.h, 0x1F2D10u, 120);
    int width = (int)text_length(title) * FONT_WIDTH * 3;
    gfx_text_scaled(a.x + (a.w - width) / 2, a.y + a.h / 2 - 52, title, 3, 0xFFFFFFu);
    const char *hint = state == READY    ? "Press an arrow key to start."
                       : state == PAUSED ? "P or Space goes on."
                                         : "Space or F2 plays again.";
    gfx_text(a.x + (a.w - gfx_text_width(hint)) / 2, a.y + a.h / 2 + 8, hint, 0xFFFFFFu);
}

static void paint_bar(ui_widget_t *widget)
{
    rect_t a = widget->area;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    char text[96];
    char *end = text_append_number(text_append(text, "Score: "), score);
    end = text_append_number(text_append(end, "    Length: "), (uint32_t)length);
    end = text_append_number(text_append(end, "    Best: "), best[speed]);
    int y = a.y + (a.h - FONT_HEIGHT) / 2;
    gfx_text(a.x + 10, y, text, theme->text);
    char right[32];
    end = text_append(text_append(right, speeds[speed].name), walls ? ", walls" : ", no walls");
    gfx_text(a.x + a.w - 10 - gfx_text_width(right), y, right, theme->muted);
}

/* Input */

static void turn(int x, int y)
{
    if (state == OVER || state == PAUSED)
        return;
    int last_x = queued ? queue[queued - 1][0] : dir_x;
    int last_y = queued ? queue[queued - 1][1] : dir_y;
    if ((x == last_x && y == last_y) || (x == -last_x && y == -last_y))
    {
        if (state == READY && x == last_x && y == last_y)
        {
            state = PLAYING;
            last_step = app_api->milliseconds();
            ui_refresh(0);
        }
        return;
    }
    if (queued < 3)
    {
        queue[queued][0] = (int8_t)x;
        queue[queued][1] = (int8_t)y;
        ++queued;
    }
    if (state == READY)
    {
        state = PLAYING;
        last_step = app_api->milliseconds();
        ui_refresh(0);
    }
}

static void pause_game(void)
{
    if (state == PLAYING)
        state = PAUSED;
    else if (state == PAUSED)
    {
        state = PLAYING;
        last_step = app_api->milliseconds();
    }
    else
        return;
    ui_refresh(0);
}

static gui_menu_item_t game_items[] = {{"New game\tF2", 0}, {"Pause\tP", 0},          {"Slow", MENU_SEPARATOR},
                                       {"Normal", 0},       {"Fast", 0},              {"Walls", MENU_SEPARATOR},
                                       {"Best scores", 0},  {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t help_items[] = {{"How to play", 0}};
static const ui_menu_t menus[] = {{"Game", game_items, 8}, {"Help", help_items, 1}};

static void show_best(void)
{
    char text[120];
    char *end = text;
    for (int i = 0; i < 3; ++i)
    {
        end = text_append_number(text_append(text_append(end, speeds[i].name), ": "), best[i]);
        end = text_append(end, i < 2 ? ".  " : ".");
    }
    gui_alert("Best scores", text);
}

static void menu_chosen(ui_widget_t *widget)
{
    switch (widget->value * 100 + widget->id)
    {
    case 0: new_game(); break;
    case 1: pause_game(); break;
    case 2:
    case 3:
    case 4:
        if (speed != widget->id - 2)
        {
            speed = widget->id - 2;
            save_settings();
            new_game();
        }
        break;
    case 5:
        walls = !walls;
        save_settings();
        new_game();
        break;
    case 6: show_best(); break;
    case 7: gui_quit(); break;
    case 100:
        gui_alert("How to play", "The arrow keys or W A S D steer the snake to the apples; each apple makes it "
                                 "longer. Every fifth apple brings a golden one for a few seconds, worth five apples. "
                                 "Do not run into yourself or, with walls on, into a wall. P or Space pauses.");
        break;
    default:
        break;
    }
    for (int i = 0; i < 3; ++i)
        game_items[2 + i].flags = (i == 0 ? MENU_SEPARATOR : 0) | (speed == i ? MENU_CHECKED : 0);
    game_items[5].flags = MENU_SEPARATOR | (walls ? MENU_CHECKED : 0);
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & (KEY_MOD_ALT | KEY_MOD_CTRL))
        return;
    switch (key)
    {
    case KEY_LEFT: case 'a': case 'A': turn(-1, 0); break;
    case KEY_RIGHT: case 'd': case 'D': turn(1, 0); break;
    case KEY_UP: case 'w': case 'W': turn(0, -1); break;
    case KEY_DOWN: case 's': case 'S': turn(0, 1); break;
    case 'p': case 'P': pause_game(); break;
    case ' ':
        if (state == OVER)
            new_game();
        else if (state == READY)
            turn(dir_x, dir_y);
        else
            pause_game();
        break;
    case KEY_F2: new_game(); break;
    default: break;
    }
}

static void tick(uint32_t now)
{
    if (state != PLAYING)
        return;
    if (now - last_step >= speeds[speed].step_ms)
    {
        last_step += speeds[speed].step_ms;
        if (now - last_step >= speeds[speed].step_ms)
            last_step = now; /* after a stall, go on from now instead of hurrying */
        step(now);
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
    int top = UI_MENUBAR_HEIGHT + MARGIN;
    gui_spec_t spec = {.title = "Snake", .width = COLS * CELL + 2 * MARGIN,
                       .height = top + BAR_H + 8 + ROWS * CELL + MARGIN, .flags = WINDOW_FIXED,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 2, menu_chosen);
    bar = ui_canvas(MARGIN, top, COLS * CELL, BAR_H, paint_bar, 0);
    board = ui_canvas(MARGIN, top + BAR_H + 8, COLS * CELL, ROWS * CELL, paint_board, 0);
    menu_chosen(&(ui_widget_t){.value = -1});
    new_game();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 15});
    return 0;
}
