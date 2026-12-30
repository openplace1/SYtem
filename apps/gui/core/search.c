#include "lib/region.h"
#include "accounts.h"
#include "gui.h"
#include "ui.h"
#include "calc.h"

/* /GUI/Core/Search.bin: the search of the taskbar. It opens above the search part (or under it
   when the taskbar is at the top) and finds, as the user types:

   - programs of /GUI/Apps by name or file name,
   - pages of Setup by name and by words of what they hold,
   - files and folders in the home folder (without accounts the root folder), to a few levels;
   - and first, when the search is a sum such as 12*7 (calc.c, as in Start), its result, which
     Enter copies.

   The arrows move the choice, Enter opens it (the first result unless another is chosen), Esc
   or a click outside closes the search. An empty search lists the programs. */

#define WIDTH 440
#define MARGIN 12
#define FIELD_H 34
#define ROW 30
#define ROWS 10
#define LIST_TOP (MARGIN + FIELD_H + 8)
#define HEIGHT (LIST_TOP + ROWS * ROW + MARGIN)
#define FILE_LIMIT 400
#define FILE_DEPTH 3
#define RESULT_LIMIT 64

enum
{
    FOUND_HEADING,
    FOUND_PROGRAM,
    FOUND_SETTING,
    FOUND_FILE,
    FOUND_SUM
};

static char sum_text[40]; /* "= 84" while the search is a sum */

typedef struct
{
    uint8_t kind;
    int16_t index;
    int16_t score; /* lower is better: 0 the name starts with the search */
} found_t;

/* Setup pages and the words that lead to them */
static const struct
{
    const char *name;
    const char *key;
    const char *words;
} pages[] = {
    {"Display", "display", "screen resolution size mode monitor refresh"},
    {"Appearance", "appearance", "theme dark light accent color colour title buttons shadows cursor"},
    {"Desktop", "desktop", "wallpaper background picture slideshow icons screen saver corners clock"},
    {"Taskbar", "taskbar", "panel clock date seconds pins hide autohide top bottom size volume search"},
    {"Sound", "sound", "volume audio speaker mute music"},
    {"Start menu", "start", "start menu programs folders entries"},
    {"Windows", "windows", "snap double click title wheel middle keyboard mouse pointer"},
    {"Programs", "programs", "open with viewer notepad paint terminal startup autostart"},
    {"Shortcuts", "shortcuts", "keys keyboard shortcuts hotkeys"},
    {"Internet", "internet", "network ethernet dhcp dns address proxy"},
    {"Region", "region", "language keyboard layout polish english time zone summer date format automatic login"},
};
#define PAGE_COUNT ((int)(sizeof(pages) / sizeof(pages[0])))

static gui_program_t programs[GUI_PROGRAM_LIMIT];
static unsigned program_count;
static app_info_t setup_info;

typedef struct
{
    char path[PATH_CAPACITY];
    const char *name; /* in path */
    bool folder;
} file_t;
static file_t files[FILE_LIMIT];
static int file_count;
static bool files_read;
static char home[PATH_CAPACITY];

static found_t found[RESULT_LIMIT];
static int found_count;
static int chosen;   /* among the results that can be opened; -1: none */
static int hover = -1;
static int first;    /* the first row shown */
static char search[48];

/* Finding */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* -1 when the text does not hold the search; 0 when it starts with it, 1 when a word of it
   does, 2 anywhere else */
static int match(const char *text, const char *wanted)
{
    if (!wanted[0])
        return 0;
    for (int at = 0; text[at]; ++at)
    {
        int i = 0;
        while (wanted[i] && lower(text[at + i]) == lower(wanted[i]))
            ++i;
        if (!wanted[i])
            return at == 0 ? 0 : (text[at - 1] == ' ' || text[at - 1] == '_' || text[at - 1] == '.') ? 1 : 2;
    }
    return -1;
}

static void add(uint8_t kind, int index, int score)
{
    if (found_count < RESULT_LIMIT)
        found[found_count++] = (found_t){kind, (int16_t)index, (int16_t)score};
}

/* Results of one kind after their heading, best first */
static void sort_group(int from)
{
    for (int i = from + 1; i < found_count; ++i)
        for (int j = i; j > from && found[j].score < found[j - 1].score; --j)
        {
            found_t swap = found[j];
            found[j] = found[j - 1];
            found[j - 1] = swap;
        }
}

/* System folders are left out when the search reads the whole disk */
static bool system_folder(const char *path)
{
    static const char *const skipped[] = {"/GUI", "/System", "/Store", "/Drivers", "/BOOT", "/HOME", "/TRASH", "/BIN"};
    for (unsigned i = 0; i < sizeof(skipped) / sizeof(skipped[0]); ++i)
        if (text_same_nocase(path, skipped[i]))
            return true;
    return false;
}

static void read_folder(const char *path, int depth)
{
    static fs_entry_t part[16];
    for (uint32_t skip = 0; file_count < FILE_LIMIT; skip += 16)
    {
        uint32_t count = 0;
        if (app_api->list_long(path, skip, part, 16, &count) != FAT32_OK)
            return;
        for (uint32_t i = 0; i < count && file_count < FILE_LIMIT; ++i)
        {
            const fs_entry_t *entry = &part[i];
            if (entry->name[0] == '.' || (entry->flags & FS_ENTRY_LINK && entry->flags & FS_ENTRY_DIRECTORY))
                continue;
            file_t *file = &files[file_count];
            if (!path_child(file->path, path, entry->name) || (!home[0] && !depth && system_folder(file->path)))
                continue;
            file->name = path_name(file->path);
            file->folder = (entry->flags & FS_ENTRY_DIRECTORY) != 0;
            ++file_count;
        }
        if (count < 16)
            break;
    }
    if (depth + 1 >= FILE_DEPTH)
        return;
    /* Then the folders found here, one level down */
    int end = file_count;
    for (int i = 0; i < end && file_count < FILE_LIMIT; ++i)
    {
        char parent[PATH_CAPACITY];
        text_copy(parent, files[i].path, sizeof(parent));
        path_parent(parent);
        if (files[i].folder && text_same_nocase(parent, path))
            read_folder(files[i].path, depth + 1);
    }
}

static void read_files(void)
{
    if (!files_read)
        read_folder(home[0] ? home : "/", 0);
    files_read = true;
}

static void build(void)
{
    found_count = 0;
    int64_t value;
    sum_text[0] = '\0';
    if (search[0] && calc_eval(search, &value))
    {
        calc_format(value, text_append(sum_text, "= "), sizeof(sum_text) - 2);
        add(FOUND_SUM, 0, -1);
    }
    int from = found_count;
    add(FOUND_HEADING, FOUND_PROGRAM, -1);
    for (unsigned i = 0; i < program_count; ++i)
    {
        if (!programs[i].runs)
            continue;
        int score = match(programs[i].info.name, search);
        int translated = match(tr(programs[i].info.name), search);
        if (translated >= 0 && (score < 0 || translated < score))
            score = translated;
        int by_file = match(path_name(programs[i].path), search);
        if (score < 0 || (by_file >= 0 && by_file < score))
            score = by_file;
        if (score >= 0)
            add(FOUND_PROGRAM, (int)i, score);
    }
    if (found_count == from + 1)
        found_count = from;
    else
        sort_group(from + 1);
    if (search[0])
    {
        from = found_count;
        add(FOUND_HEADING, FOUND_SETTING, -1);
        for (int i = 0; i < PAGE_COUNT; ++i)
        {
            int score = match(pages[i].name, search);
            int translated = match(tr(pages[i].name), search);
            if (translated >= 0 && (score < 0 || translated < score))
                score = translated;
            if (score < 0 && (match(pages[i].words, search) >= 0 || match(tr(pages[i].words), search) >= 0))
                score = 3;
            if (score >= 0)
                add(FOUND_SETTING, i, score);
        }
        if (found_count == from + 1)
            found_count = from;
        else
            sort_group(from + 1);
        read_files();
        from = found_count;
        add(FOUND_HEADING, FOUND_FILE, -1);
        for (int i = 0; i < file_count; ++i)
        {
            int score = match(files[i].name, search);
            if (score >= 0)
                add(FOUND_FILE, i, score);
        }
        if (found_count == from + 1)
            found_count = from;
        else
            sort_group(from + 1);
    }
    chosen = -1;
    for (int i = 0; i < found_count && chosen < 0; ++i)
        if (found[i].kind != FOUND_HEADING)
            chosen = i;
    first = 0;
    hover = -1;
}

/* Opening */

static void open_found(int index)
{
    if (index < 0 || index >= found_count)
        return;
    const found_t *item = &found[index];
    int32_t result = 0;
    if (item->kind == FOUND_PROGRAM)
        result = gui_launch(programs[item->index].path, 0);
    else if (item->kind == FOUND_SETTING)
        result = gui_launch(GUI_SETUP, pages[item->index].key);
    else if (item->kind == FOUND_FILE)
        result = gui_open_path(files[item->index].path);
    else if (item->kind == FOUND_SUM)
        ui_copy(sum_text + 2, text_length(sum_text + 2));
    else
        return;
    if (result < 0)
        gui_alert("Search", gui_error_text(result));
    gui_quit();
}

/* Drawing */

static const char *heading_text(int kind)
{
    return tr(kind == FOUND_PROGRAM ? "Programs" : kind == FOUND_SETTING ? "Settings" : "Files");
}

static void paint(void)
{
    int width = gui_width(), height = gui_height();
    gfx_fill(0, 0, width, height, theme->menu);
    gfx_soft_edge(0, 0, width, height, POPUP_RADIUS, theme->menu_edge, 255);
    /* The field: a magnifier, the text and the caret */
    gfx_soft_round(MARGIN, MARGIN, width - 2 * MARGIN, FIELD_H, FIELD_H / 2, theme->field, 255);
    gfx_soft_edge(MARGIN, MARGIN, width - 2 * MARGIN, FIELD_H, FIELD_H / 2, theme->accent, 255);
    int x = MARGIN + 14, y = MARGIN + (FIELD_H - 13) / 2;
    gfx_soft_round(x, y, 11, 11, 6, theme->text, 255);
    gfx_soft_round(x + 2, y + 2, 7, 7, 4, theme->field, 255);
    for (int i = 0; i < 4; ++i)
        gfx_soft_round(x + 8 + i, y + 8 + i, 3, 3, 1, theme->text, 255);
    int text_x = x + 24, text_y = MARGIN + (FIELD_H - FONT_HEIGHT) / 2;
    if (search[0])
    {
        int end = gfx_text_fit(text_x, text_y, search, width - MARGIN - 12 - text_x, theme->text);
        gfx_fill(end + 1, text_y, 2, FONT_HEIGHT, theme->text);
    }
    else
    {
        gfx_fill(text_x, text_y, 2, FONT_HEIGHT, theme->text);
        gfx_text(text_x + 6, text_y, tr("Programs, settings and files"), theme->muted);
    }
    if (!found_count)
    {
        gfx_text(MARGIN + 8, LIST_TOP + 8, tr("Nothing found."), theme->bar_dim);
        return;
    }
    for (int row = 0; row < ROWS && first + row < found_count; ++row)
    {
        int i = first + row;
        const found_t *item = &found[i];
        int top = LIST_TOP + row * ROW;
        if (item->kind == FOUND_HEADING)
        {
            gfx_text(MARGIN + 6, top + ROW - FONT_HEIGHT - 3, heading_text(item->index), theme->accent);
            continue;
        }
        bool picked = i == chosen;
        if (picked)
            gfx_soft_round(MARGIN, top + 1, width - 2 * MARGIN, ROW - 2, 8, theme->accent, 255);
        else if (i == hover)
            gfx_soft_round(MARGIN, top + 1, width - 2 * MARGIN, ROW - 2, 8, theme->task_hover, 255);
        uint32_t ink = picked ? theme->on_accent : theme->bar_text;
        uint32_t dim = picked ? theme->on_accent : theme->bar_dim;
        int icon_y = top + (ROW - APP_ICON_SIZE / 2) / 2;
        const char *name = "";
        const char *note = "";
        if (item->kind == FOUND_PROGRAM)
        {
            gfx_icon_small(MARGIN + 8, icon_y, &programs[item->index].info, false);
            name = programs[item->index].info.name[0] ? tr(programs[item->index].info.name)
                                                      : path_name(programs[item->index].path);
            note = tr("Program");
        }
        else if (item->kind == FOUND_SETTING)
        {
            gfx_icon_small(MARGIN + 8, icon_y, &setup_info, false);
            name = tr(pages[item->index].name);
            note = tr("Settings");
        }
        else if (item->kind == FOUND_SUM)
        {
            /* a round "=" badge and the result */
            gfx_soft_round(MARGIN + 6, icon_y - 2, 20, 20, 10, picked ? theme->on_accent : theme->accent, 255);
            gfx_text(MARGIN + 12, icon_y, "=", picked ? theme->accent : theme->on_accent);
            name = sum_text;
            note = tr("Enter copies");
        }
        else
        {
            const file_t *file = &files[item->index];
            gfx_file_icon(MARGIN + 8, icon_y, file_kind(file->name, file->folder), true);
            name = file->name;
            note = file->path;
        }
        int name_x = MARGIN + 8 + APP_ICON_SIZE / 2 + 10;
        int text_top = top + (ROW - FONT_HEIGHT) / 2;
        int note_room = (width - 2 * MARGIN) / 3;
        int end = gfx_text_fit(name_x, text_top, name, width - MARGIN - 16 - note_room - name_x, ink);
        int note_x = end + 16 > width - MARGIN - 8 - note_room ? end + 16 : width - MARGIN - 8 - note_room;
        if (note_x < width - MARGIN - 24)
            gfx_text_fit(note_x, text_top, note, width - MARGIN - 8 - note_x, dim);
    }
}

/* Keys */

static void reveal(void)
{
    if (chosen < 0)
        return;
    int top = chosen > 0 && found[chosen - 1].kind == FOUND_HEADING ? chosen - 1 : chosen;
    if (top < first)
        first = top;
    if (chosen >= first + ROWS)
        first = chosen - ROWS + 1;
}

static void step(int direction)
{
    for (int i = chosen + direction; i >= 0 && i < found_count; i += direction)
        if (found[i].kind != FOUND_HEADING)
        {
            chosen = i;
            reveal();
            return;
        }
    if (direction < 0)
        first = 0;
}

static void key(uint8_t key, uint8_t mods)
{
    unsigned length = text_length(search);
    if (key == 27)
    {
        gui_quit();
        return;
    }
    if ((mods & KEY_MOD_WIN) && (key == 's' || key == 'S'))
    {
        gui_quit();
        return;
    }
    if (key == '\n')
    {
        open_found(chosen);
        return;
    }
    if (key == KEY_UP)
        step(-1);
    else if (key == KEY_DOWN)
        step(1);
    else if (key == '\b')
    {
        if (!length)
            return;
        search[length - 1] = '\0';
        build();
    }
    else if (key >= 0x20 && key < 0x7F && !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_WIN)) &&
             length + 1 < sizeof(search))
    {
        search[length] = (char)key;
        search[length + 1] = '\0';
        build();
    }
    else
        return;
    gui_refresh();
}

/* Mouse */

static int row_at(int x, int y)
{
    if (x < MARGIN || x >= gui_width() - MARGIN || y < LIST_TOP)
        return -1;
    int i = first + (y - LIST_TOP) / ROW;
    return (y - LIST_TOP) / ROW < ROWS && i < found_count && found[i].kind != FOUND_HEADING ? i : -1;
}

/* A row opens when the button is let go over the row it was pressed on */
static int pressed_row = -1;

static void press(int x, int y, bool twice)
{
    (void)twice;
    pressed_row = row_at(x, y);
}

static void release(int x, int y)
{
    int i = row_at(x, y);
    if (i >= 0 && i == pressed_row)
        open_found(i);
    pressed_row = -1;
}

static void move(int x, int y)
{
    int i = row_at(x, y);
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
    first += steps * 3;
    if (first > found_count - ROWS)
        first = found_count - ROWS;
    if (first < 0)
        first = 0;
    gui_refresh();
}

static void close_search(void)
{
    gui_quit();
}

static void find_home(void)
{
    account_info_t me;
    if (app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&me, 0, 0) == 1 && me.name[0])
        text_copy(home, me.home, sizeof(home));
    const char *env_home = app_api->env_get("HOME");
    if (env_home && env_home[0])
        text_copy(home, env_home, sizeof(home));
    unsigned length = text_length(home);
    while (length && home[length - 1] == '/')
        home[--length] = '\0';
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    find_home();
    program_count = gui_programs(programs, GUI_PROGRAM_LIMIT);
    if (!gui_program_info(GUI_SETUP, &setup_info))
        setup_info = *gui_default_icon();
    build();
    gui_info_t info;
    app_api->gui_info(&info);
    rect_t start, part, clock;
    gui_panel_parts((int)info.width, &start, &part, &clock);
    /* over the search part: 8 pixels from the floating taskbar, touching the flat one */
    int x = part.x;
    int margin = gui_panel_flat() ? 0 : PANEL_MARGIN;
    if (x + WIDTH > (int)info.width - margin)
        x = (int)info.width - margin - WIDTH;
    int top = gui_panel_top((int)info.height);
    int space = gui_panel_flat() ? 0 : 8;
    int y = gui_settings.taskbar_top ? top + gui_panel_gap() + part.h + space : top + gui_panel_gap() - space - HEIGHT;
    gui_spec_t spec = {.title = "Search",
                       .width = WIDTH,
                       .height = HEIGHT,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | gui_panel_popup_flags(),
                       .x = x < 0 ? 0 : x,
                       .y = y < 0 ? 0 : y};
    if (!gui_open(&spec))
        return 1;
    gui_set_anchor(gui_panel_on_screen((int)info.height, part)); /* it grows out of the search */
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .close = close_search});
    return 0;
}
