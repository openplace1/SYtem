#include "ui.h"

/* /GUI/Apps/Run.bin: opens a program, folder or file by its name, the way Win+R does.
   Names of programs in /GUI/Apps and commands in /BIN need no path; words after a program
   go to it as its argument. /GUI/RUN.CFG keeps the last entries for Up, Down and the list
   button. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Run",
    .keys = "abcdefg",
    .colors = {0x4A5568u, 0x2F81F7u, 0xF4F6FAu, 0x8C959Fu, 0xFFFFFFu, 0x1A7F37u, 0x2DA44Eu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        " aaaaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbba   ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbba   ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbba   ",
        " abbbbbbbbbbbbbbbbbbbbbbbbbba   ",
        " acccccccccccccccccccccccccca   ",
        " acccccccccccccccccccccccccca   ",
        " acccccccccccccccccccccccccca   ",
        " acccddddddddddddddddddddccca   ",
        " acccdeeeeeeeeeeeeeeeeeedccca   ",
        " acccdeaaaaaaaaeeeeeeeeedccca   ",
        " acccdeaaaaaaaaeeeeeeeeedccca   ",
        " acccdeeeeeeeeeeeeeeeeeedccca   ",
        " acccddddddddddddddddddddccca   ",
        " acccccccccccccccccccccfcccca   ",
        " acccccccccccccccccccccffccca   ",
        " acccccccccccccccccccccfgfcca   ",
        " accccccccccccccffffffffggffa   ",
        " accccccccccccccfgggggggggggf   ",
        " accccccccccccccfggggggggggggf  ",
        " accccccccccccccfgggggggggggggf ",
        " aaaaaaaaaaaaaaafggggggggggggf  ",
        "                fgggggggggggf   ",
        "                ffffffffggff    ",
        "                       fgf      ",
        "                       ff       ",
        "                       f        ",
        "                                ",
    },
};

#define HISTORY_FILE "/GUI/RUN.CFG"
#define ALIASES_FILE "/GUI/ALIASES.CFG" /* other names of programs: NAME=program */
#define HISTORY_LIMIT 12
#define LINE_CAPACITY 128

static ui_widget_t widgets[10];
static ui_widget_t *field;
static char line[LINE_CAPACITY];
static char typed[LINE_CAPACITY];
static char history[HISTORY_LIMIT][LINE_CAPACITY];
static unsigned history_count;
static int history_at = -1; /* the entry Up and Down put in the field; -1: what was typed */

static const char *alias_wanted;
static char alias_found[96];

static void alias_line(char *text)
{
    char *value = text;
    while (*value && *value != '=')
        ++value;
    if (text[0] == '#' || !*value || alias_found[0])
        return;
    *value++ = '\0';
    if (text_same_nocase(text, alias_wanted))
        text_copy(alias_found, value, sizeof(alias_found));
}

static void history_load(void)
{
    static char data[HISTORY_LIMIT * LINE_CAPACITY];
    uint32_t size = 0;
    if (app_api->read_file(HISTORY_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *start = data;
    while (*start && history_count < HISTORY_LIMIT)
    {
        char *end = start;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char next = *end;
        *end = '\0';
        if (*start)
            text_copy(history[history_count++], start, LINE_CAPACITY);
        start = next ? end + 1 : end;
    }
}

/* The newest entry goes first; an older copy of it goes away. */
static void history_add(const char *entry)
{
    unsigned keep = 0;
    char kept[HISTORY_LIMIT][LINE_CAPACITY];
    for (unsigned i = 0; i < history_count && keep < HISTORY_LIMIT - 1; ++i)
        if (!text_same_nocase(history[i], entry))
            text_copy(kept[keep++], history[i], LINE_CAPACITY);
    text_copy(history[0], entry, LINE_CAPACITY);
    for (unsigned i = 0; i < keep; ++i)
        text_copy(history[i + 1], kept[i], LINE_CAPACITY);
    history_count = keep + 1;
    static char data[HISTORY_LIMIT * (LINE_CAPACITY + 2)];
    char *out = data;
    for (unsigned i = 0; i < history_count; ++i)
        out = text_append(text_append(out, history[i]), "\r\n");
    (void)app_api->write_file(HISTORY_FILE, (const uint8_t *)data, (uint32_t)(out - data));
}

static void set_line(const char *text)
{
    text_copy(line, text, sizeof(line));
    field->anchor = 0;
    field->caret = (int)text_length(line);
    field->offset = 0;
    ui_refresh(field);
}

static bool exists(const char *path)
{
    fat32_entry_t entry;
    return app_api->stat(path, &entry) == FAT32_OK;
}

/* A path as it is, or with .BIN when that names a program */
static bool try_path(char *path, unsigned capacity)
{
    if (exists(path))
        return true;
    unsigned length = text_length(path);
    for (unsigned i = length; i > 0 && path[i - 1] != '/'; --i)
        if (path[i - 1] == '.')
            return false;
    if (length + 5 > capacity)
        return false;
    text_copy(path + length, ".BIN", 5);
    if (exists(path))
        return true;
    path[length] = '\0';
    return false;
}

/* What a name stands for: a path, another name of a program, a program in /GUI/Apps, a
   command in /BIN or something in the root folder. */
static bool resolve(const char *name, char *path, unsigned capacity)
{
    if (name[0] == '/')
    {
        text_copy(path, name, capacity);
        return try_path(path, capacity);
    }
    alias_wanted = name;
    alias_found[0] = '\0';
    (void)gui_data_lines(ALIASES_FILE, alias_line);
    if (alias_found[0])
    {
        text_copy(path, alias_found, capacity);
        return exists(path);
    }
    static const char *const folders[] = {GUI_APPS, "/BIN", "/"};
    for (unsigned i = 0; i < sizeof(folders) / sizeof(folders[0]); ++i)
        if (path_child(path, folders[i], name) && try_path(path, capacity))
            return true;
    return false;
}

static void ok_clicked(ui_widget_t *widget)
{
    (void)widget;
    char text[LINE_CAPACITY];
    const char *start = line;
    while (*start == ' ')
        ++start;
    text_copy(text, start, sizeof(text));
    for (unsigned length = text_length(text); length && text[length - 1] == ' '; --length)
        text[length - 1] = '\0';
    if (!text[0])
        return;
    char name[LINE_CAPACITY];
    unsigned split = 0;
    while (text[split] && text[split] != ' ')
        ++split;
    text_copy(name, text, split + 1);
    const char *argument = text + split;
    while (*argument == ' ')
        ++argument;
    char path[PATH_CAPACITY];
    if (!resolve(name, path, sizeof(path)))
    {
        char message[LINE_CAPACITY + 64];
        char *out = text_append(text_append(message, "SYtem cannot find \""), name);
        (void)text_append(out, "\". Check the name and try again.");
        gui_alert("Run", message);
        ui_focus(field);
        return;
    }
    int32_t result = argument[0] ? gui_launch(path, argument) : gui_open_path(path);
    if (result < 0)
    {
        gui_alert("Run", gui_error_text(result));
        ui_focus(field);
        return;
    }
    history_add(text);
    gui_quit();
}

static void cancel_clicked(ui_widget_t *widget)
{
    (void)widget;
    gui_quit();
}

static void browse_clicked(ui_widget_t *widget)
{
    (void)widget;
    char path[PATH_CAPACITY] = "";
    if (ui_open_file("Browse", "BIN", path, sizeof(path)))
        set_line(path);
    ui_focus(field);
}

static void history_clicked(ui_widget_t *widget)
{
    if (!history_count)
        return;
    gui_menu_item_t items[HISTORY_LIMIT];
    for (unsigned i = 0; i < history_count; ++i)
        items[i] = (gui_menu_item_t){history[i], 0};
    int choice = gui_menu(field->x, widget->y + widget->h, items, history_count);
    if (choice >= 0)
    {
        history_at = choice;
        set_line(history[choice]);
    }
    ui_focus(field);
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if ((key != KEY_UP && key != KEY_DOWN) || !history_count)
        return;
    if (history_at < 0)
        text_copy(typed, line, sizeof(typed));
    int next = history_at + (key == KEY_UP ? 1 : -1);
    next = next >= (int)history_count ? (int)history_count - 1 : (next < -1 ? -1 : next);
    if (next == history_at)
        return;
    history_at = next;
    set_line(history_at < 0 ? typed : history[history_at]);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    history_load();
    gui_spec_t spec = {.title = "Run", .width = 420, .height = 150, .flags = WINDOW_FIXED,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_label(16, 12, -16, "Type the name of a program, folder or file, and SYtem will open it for you.")->flags |=
        UI_WRAP;
    ui_label(16, 66, 50, "Open:");
    field = ui_field(66, 62, -48, line, sizeof(line), 0);
    ui_button(-42, 62, 26, "\x1F", history_clicked)->flags |= UI_NO_FOCUS;
    ui_button(-316, -42, 92, "OK", ok_clicked)->flags |= UI_DEFAULT;
    ui_button(-216, -42, 92, "Cancel", cancel_clicked)->flags |= UI_CANCEL;
    ui_button(-116, -42, 100, "Browse...", browse_clicked);
    if (history_count)
        set_line(history[0]);
    ui_focus(field);
    gui_handlers_t handlers = {.key = key};
    ui_run(&handlers);
    return 0;
}
