#include "gui.h"

/* /GUI/Core/Emoji.bin: the emoji panel. The compositor starts it for Win+. (or Win+;) with
   the id of the window that had the keys; a chosen emoji goes there as GUI_EVT_TEXT. The
   emoji and their English names come from /GUI/EMOJI.TXT (tools/make_emoji.py), the last
   ones used from /GUI/EMOJI.CFG. Typing searches the names; the arrows, Enter, Tab and the
   mouse choose. The panel stays open until Esc or a click outside it. */

#define PANEL_WIDTH 344
#define PANEL_HEIGHT 300
#define CELL 28
#define COLUMNS 12
#define GRID_TOP 64
#define GRID_ROWS 7
#define NAME_TOP (GRID_TOP + GRID_ROWS * CELL + 4)
#define LIST_FILE "/GUI/EMOJI.TXT"
#define RECENT_FILE "/GUI/EMOJI.CFG"
#define DATA_LIMIT (96u * 1024u)
#define EMOJI_LIMIT 2400
#define RECENT_LIMIT 36
#define GROUP_LIMIT 10

typedef struct
{
    const char *emoji;
    const char *name;
    uint8_t group;
} emoji_t;

static char data[DATA_LIMIT];
static emoji_t list[EMOJI_LIMIT];
static int count;
static const char *group_names[GROUP_LIMIT];
static const char *group_icons[GROUP_LIMIT];
static int group_count;
static int group_first[GROUP_LIMIT]; /* the first emoji of each group */
static char recent_text[RECENT_LIMIT * 32];
static const char *recent[RECENT_LIMIT];
static int recent_count;

static int shown[EMOJI_LIMIT]; /* indexes into list; -1 - k for recent[k] */
static int shown_count;
static int group = -1; /* -1: recent */
static int first_row;
static int chosen;
static int hover = -1;
static char search[32];
static uint32_t target;

static void load(void)
{
    uint32_t size = 0;
    if (app_api->read_at(LIST_FILE, 0, (uint8_t *)data, DATA_LIMIT - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    for (char *line = data; *line && count < EMOJI_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        char *tab = line;
        while (*tab && *tab != '\t')
            ++tab;
        char *second = *tab ? tab + 1 : tab;
        char *tab2 = second;
        while (*tab2 && *tab2 != '\t')
            ++tab2;
        if (*tab && *tab2)
        {
            *tab = *tab2 = '\0';
            if (text_same(line, "#group"))
            {
                if (group_count < GROUP_LIMIT)
                {
                    group_names[group_count] = second;
                    group_icons[group_count] = tab2 + 1;
                    group_first[group_count++] = -1;
                }
            }
            else if (line[0] != '#')
                for (int g = 0; g < group_count; ++g)
                    if (text_same(group_names[g], line))
                    {
                        if (group_first[g] < 0)
                            group_first[g] = count;
                        list[count++] = (emoji_t){second, tab2 + 1, (uint8_t)g};
                        break;
                    }
        }
        line = next;
    }
}

static void load_recent(void)
{
    uint32_t size = 0;
    if (app_api->read_at(RECENT_FILE, 0, (uint8_t *)recent_text, sizeof(recent_text) - 1,
                         &size) != FAT32_OK)
        size = 0;
    recent_text[size] = '\0';
    recent_count = 0;
    for (char *line = recent_text; *line && recent_count < RECENT_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        if (*line)
            recent[recent_count++] = line;
        line = next;
    }
}

static void save_recent(const char *emoji)
{
    char text[sizeof(recent_text)];
    char *p = text_append(text, emoji);
    p = text_append(p, "\n");
    for (int i = 0, kept = 1; i < recent_count && kept < RECENT_LIMIT; ++i)
        if (!text_same(recent[i], emoji) &&
            (unsigned)(p - text) + text_length(recent[i]) + 2 < sizeof(text))
        {
            p = text_append(p, recent[i]);
            p = text_append(p, "\n");
            ++kept;
        }
    (void)app_api->write_file(RECENT_FILE, (const uint8_t *)text, (uint32_t)(p - text));
    load_recent();
}

static const char *emoji_of(int item)
{
    return item < 0 ? recent[-1 - item] : list[item].emoji;
}

static const char *name_of(int item)
{
    if (item >= 0)
        return list[item].name;
    for (int i = 0; i < count; ++i)
        if (text_same(list[i].emoji, recent[-1 - item]))
            return list[i].name;
    return "";
}

static bool matches(const char *name)
{
    for (const char *start = name; *start; ++start)
    {
        unsigned i = 0;
        while (search[i] && start[i] && text_upper(start[i]) == text_upper(search[i]))
            ++i;
        if (!search[i])
            return true;
    }
    return false;
}

static void build(void)
{
    shown_count = 0;
    if (search[0])
    {
        for (int i = 0; i < count; ++i)
            if (matches(list[i].name))
                shown[shown_count++] = i;
    }
    else if (group < 0)
        for (int i = 0; i < recent_count; ++i)
            shown[shown_count++] = -1 - i;
    else
        for (int i = group_first[group] < 0 ? count : group_first[group];
             i < count && list[i].group == group; ++i)
            shown[shown_count++] = i;
    if (chosen >= shown_count)
        chosen = shown_count ? shown_count - 1 : 0;
    if (chosen < 0)
        chosen = 0;
}

static void keep_chosen_shown(void)
{
    int row = chosen / COLUMNS;
    if (row < first_row)
        first_row = row;
    else if (row >= first_row + GRID_ROWS)
        first_row = row - GRID_ROWS + 1;
}

/* The tab of a group shows its first emoji; the first tab is the recent ones */
static rect_t tab_area(int index)
{
    int tabs = group_count + 1;
    int width = (PANEL_WIDTH - 16) / tabs;
    return (rect_t){8 + index * width, 34, width, 26};
}

static void paint(void)
{
    int width = gui_width(), height = gui_height();
    gfx_fill(0, 0, width, height, theme->menu);
    gfx_soft_edge(0, 0, width, height, POPUP_RADIUS, theme->menu_edge, 255);
    /* The search */
    gfx_fill(8, 8, width - 16, 22, theme->field);
    gfx_frame(8, 8, width - 16, 22, theme->accent);
    if (search[0])
    {
        int x = gfx_text(14, 11, search, theme->text);
        gfx_fill(x, 11, 2, FONT_HEIGHT, theme->text);
    }
    else
        gfx_text(14, 11, "Search emoji", theme->muted);
    uint32_t ink = theme->bar_text, dim = theme->bar_dim;
    /* Groups */
    for (int i = 0; i <= group_count; ++i)
    {
        rect_t tab = tab_area(i);
        bool open = !search[0] && group == i - 1;
        if (open)
            gfx_fill(tab.x + 2, tab.y + tab.h - 3, tab.w - 4, 3, theme->accent);
        const char *icon = i ? group_icons[i - 1] : "\xF0\x9F\x95\x98"; /* clock */
        gfx_text(tab.x + (tab.w - 16) / 2, tab.y + 4, icon, ink);
    }
    gfx_fill(8, GRID_TOP - 2, width - 16, 1, theme->menu_edge);
    /* Emoji */
    int left = (width - COLUMNS * CELL) / 2;
    for (int row = 0; row < GRID_ROWS; ++row)
        for (int column = 0; column < COLUMNS; ++column)
        {
            int i = (first_row + row) * COLUMNS + column;
            if (i >= shown_count)
                break;
            int x = left + column * CELL, y = GRID_TOP + row * CELL;
            if (i == chosen)
                gfx_fill(x, y, CELL, CELL, theme->accent);
            else if (i == hover)
                gfx_fill(x, y, CELL, CELL, theme->task_hover);
            gfx_text(x + (CELL - 16) / 2, y + (CELL - 16) / 2, emoji_of(shown[i]), ink);
        }
    if (!shown_count)
        gfx_text(left + 4, GRID_TOP + 8,
                 search[0] ? "Nothing found" : group < 0 ? "No recent emoji yet" : "",
                 dim);
    /* The name of the chosen one */
    gfx_fill(8, NAME_TOP - 2, width - 16, 1, theme->menu_edge);
    int item = hover >= 0 && hover < shown_count ? hover : chosen;
    if (item < shown_count)
        gfx_text_fit(12, NAME_TOP + 4, name_of(shown[item]), width - 24, ink);
}

static void choose(int index)
{
    if (index < 0 || index >= shown_count)
        return;
    gui_text_t request = {.type = GUI_REQ_TEXT, .window = target};
    text_copy(request.text, emoji_of(shown[index]), sizeof(request.text));
    char emoji[GUI_TEXT_CAPACITY];
    text_copy(emoji, request.text, sizeof(emoji));
    (void)gui_send(&request, sizeof(request));
    save_recent(emoji);
    if (group < 0 && !search[0])
    {
        build();
        chosen = 0;
    }
}

static void changed(void)
{
    build();
    keep_chosen_shown();
    gui_refresh();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    unsigned length = text_length(search);
    if (key == 27)
        gui_quit();
    else if (key == '\n')
        choose(chosen);
    else if (key == '\b')
    {
        if (length)
        {
            search[length - 1] = '\0';
            chosen = first_row = 0;
        }
    }
    else if (key == '\t')
    {
        search[0] = '\0';
        int step = mods & KEY_MOD_SHIFT ? -1 : 1;
        group = (group + 1 + step + group_count + 1) % (group_count + 1) - 1;
        chosen = first_row = 0;
    }
    else if (key == KEY_LEFT && chosen > 0)
        --chosen;
    else if (key == KEY_RIGHT && chosen + 1 < shown_count)
        ++chosen;
    else if (key == KEY_UP && chosen >= COLUMNS)
        chosen -= COLUMNS;
    else if (key == KEY_DOWN && chosen + COLUMNS < shown_count)
        chosen += COLUMNS;
    else if (key >= 0x20 && key < 0x7F && length + 1 < sizeof(search))
    {
        search[length] = (char)key;
        search[length + 1] = '\0';
        chosen = first_row = 0;
    }
    else
        return;
    changed();
}

static int item_at(int x, int y)
{
    int left = (gui_width() - COLUMNS * CELL) / 2;
    if (x < left || x >= left + COLUMNS * CELL || y < GRID_TOP || y >= GRID_TOP + GRID_ROWS * CELL)
        return -1;
    int i = (first_row + (y - GRID_TOP) / CELL) * COLUMNS + (x - left) / CELL;
    return i < shown_count ? i : -1;
}

/* What is under the pointer: a tab (0 to group_count), an emoji (TAB_LIMIT and on) or -1 */
#define TAB_LIMIT 1000

static int spot_at(int x, int y)
{
    for (int i = 0; i <= group_count; ++i)
        if (rect_contains(&(rect_t){tab_area(i).x, tab_area(i).y, tab_area(i).w, tab_area(i).h},
                          x, y))
            return i;
    int i = item_at(x, y);
    return i >= 0 ? TAB_LIMIT + i : -1;
}

/* Tabs and emoji act when the button is let go over the one it was pressed on */
static int pressed_spot = -1;

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed_spot = spot_at(x, y);
}

static void release(int x, int y)
{
    int spot = spot_at(x, y);
    bool same = spot >= 0 && spot == pressed_spot;
    pressed_spot = -1;
    if (!same)
        return;
    if (spot < TAB_LIMIT)
    {
        search[0] = '\0';
        group = spot - 1;
        chosen = first_row = 0;
        changed();
        return;
    }
    chosen = spot - TAB_LIMIT;
    choose(chosen);
    gui_refresh();
}

static void move(int x, int y)
{
    int i = item_at(x, y);
    if (i != hover)
    {
        hover = i;
        gui_refresh();
    }
}

static void leave(void)
{
    move(-1, -1);
}

static void wheel(int steps)
{
    int rows = (shown_count + COLUMNS - 1) / COLUMNS;
    first_row += steps;
    if (first_row > rows - GRID_ROWS)
        first_row = rows - GRID_ROWS;
    if (first_row < 0)
        first_row = 0;
    gui_refresh();
}

static void close_panel(void)
{
    gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!text_parse_number(text_arguments(), &target) || !gui_connect())
        return 1;
    load();
    load_recent();
    if (!recent_count)
        group = 0;
    build();
    gui_info_t info;
    app_api->gui_info(&info);
    gui_spec_t spec = {.title = "Emoji",
                       .width = PANEL_WIDTH,
                       .height = PANEL_HEIGHT,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | WINDOW_ROUNDED,
                       .x = ((int)info.width - PANEL_WIDTH) / 2,
                       .y = ((int)info.height - PANEL_HEIGHT) / 2};
    if (!gui_open(&spec))
        return 1;
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .close = close_panel});
    return 0;
}
