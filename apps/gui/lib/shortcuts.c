#include "gui.h"

/* The desktop's Win shortcuts (README: Skróty): /GUI/KEYS.CFG has lines WIN+KEY=WHAT, where KEY
   is a letter or one of . ; , / - ' [ ] = with SHIFT+ or ALT+ before it if wanted, and WHAT an
   action word or a program's path (with arguments after a space). The built-in table stands in
   for what the file leaves out or gets wrong (the system log says what); WHAT=nothing turns a
   built-in one off. Win with the digits (pinned programs) and the arrows stay as they are. */

const char *const gui_shortcut_words[SHORTCUT_KINDS] = {
    "nothing", "desktop", "lock", "files", "run", "emoji", "clipboard", "search", "screenshot",
    "window-screenshot", "start", "tasks", "setup", "terminal", "browser", "record", "zoom-in", "zoom-out", ""};
const char *const gui_shortcut_names[SHORTCUT_KINDS] = {
    "Nothing", "Show the desktop", "Lock the screen", "Files", "Run a program or open a file",
    "Emoji", "Clipboard history", "Search programs, settings, files", "Save the screen as a picture",
    "Save the focused window", "Start menu", "Tasks", "Settings", "Terminal", "Browser",
    "Record the screen (again: stop)", "Magnifier: closer", "Magnifier: farther (off at 100%)", "A program"};

gui_shortcut_t gui_shortcuts[SHORTCUT_LIMIT];
unsigned gui_shortcut_count;

static const struct
{
    char key;
    uint8_t mods;
    uint8_t action;
} built_in[] = {
    {'d', 0, SHORTCUT_DESKTOP},     {'l', 0, SHORTCUT_LOCK},  {'e', 0, SHORTCUT_FILES},
    {'r', 0, SHORTCUT_RUN},         {'.', 0, SHORTCUT_EMOJI}, {';', 0, SHORTCUT_EMOJI},
    {'v', 0, SHORTCUT_CLIPBOARD},   {'s', 0, SHORTCUT_SEARCH},
    {'s', KEY_MOD_SHIFT, SHORTCUT_SCREEN}, {'s', KEY_MOD_ALT, SHORTCUT_WINDOW_SHOT},
    {'r', KEY_MOD_ALT, SHORTCUT_RECORD}, {'=', 0, SHORTCUT_ZOOM_IN},   {'-', 0, SHORTCUT_ZOOM_OUT}};

static bool starts(const char *text, const char *prefix)
{
    while (*prefix && text_upper(*text) == text_upper(*prefix))
        ++text, ++prefix;
    return !*prefix;
}

bool shortcut_key_allowed(char key)
{
    if (key >= 'a' && key <= 'z')
        return true;
    for (const char *c = ".;,/-'[]="; *c; ++c)
        if (*c == key)
            return true;
    return false;
}

static gui_shortcut_t *place_of(char key, uint8_t mods)
{
    for (unsigned i = 0; i < gui_shortcut_count; ++i)
        if (gui_shortcuts[i].key == key && gui_shortcuts[i].mods == mods)
            return &gui_shortcuts[i];
    if (gui_shortcut_count >= SHORTCUT_LIMIT)
        return 0;
    gui_shortcut_t *s = &gui_shortcuts[gui_shortcut_count++];
    *s = (gui_shortcut_t){.key = key, .mods = mods};
    return s;
}

void shortcuts_defaults(void)
{
    gui_shortcut_count = 0;
    for (unsigned i = 0; i < sizeof(built_in) / sizeof(built_in[0]); ++i)
        place_of(built_in[i].key, built_in[i].mods)->action = built_in[i].action;
}

/* WIN+[SHIFT+][ALT+]KEY: false when the line names no shortcut SYtem takes */
static bool parse_keys(const char *text, char *key, uint8_t *mods)
{
    *mods = 0;
    if (!starts(text, "WIN+"))
        return false;
    text += 4;
    for (;;)
    {
        if (starts(text, "SHIFT+") && text[6])
        {
            *mods |= KEY_MOD_SHIFT;
            text += 6;
        }
        else if (starts(text, "ALT+") && text[4])
        {
            *mods |= KEY_MOD_ALT;
            text += 4;
        }
        else
            break;
    }
    char c = text[0] >= 'A' && text[0] <= 'Z' ? (char)(text[0] - 'A' + 'a') : text[0];
    *key = c;
    return !text[1] && shortcut_key_allowed(c);
}

static void keys_line(char *line)
{
    while (*line == ' ' || *line == '\t')
        ++line;
    if (!line[0] || line[0] == '#')
        return;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (*value && value > line && value[-1] == '+' && value[1] == '=')
        ++value; /* WIN+==WHAT: the key is = itself */
    if (!*value)
    {
        gui_data_problem(GUI_KEYS_FILE, "not WIN+KEY=WHAT; skipped");
        return;
    }
    *value++ = '\0';
    char *end = value - 1;
    while (end > line && (end[-1] == ' ' || end[-1] == '\t'))
        *--end = '\0';
    while (*value == ' ')
        ++value;
    char key;
    uint8_t mods;
    if (!parse_keys(line, &key, &mods))
    {
        gui_data_problem(GUI_KEYS_FILE, "the keys are not WIN+ and a letter (SHIFT+ or ALT+ may come before it); skipped");
        return;
    }
    uint8_t action = SHORTCUT_KINDS;
    for (uint8_t k = 0; k < SHORTCUT_PROGRAM; ++k)
        if (text_same_nocase(value, gui_shortcut_words[k]))
            action = k;
    if (action == SHORTCUT_KINDS && value[0] == '/')
        action = SHORTCUT_PROGRAM;
    if (action == SHORTCUT_KINDS)
    {
        gui_data_problem(GUI_KEYS_FILE, "an unknown action (or a program without its whole path); the usual one stays");
        return;
    }
    gui_shortcut_t *s = place_of(key, mods);
    if (!s)
    {
        gui_data_problem(GUI_KEYS_FILE, "too many shortcuts; skipped");
        return;
    }
    s->action = action;
    text_copy(s->program, action == SHORTCUT_PROGRAM ? value : "", sizeof(s->program));
}

void shortcuts_load(void)
{
    shortcuts_defaults();
    (void)gui_data_lines(GUI_KEYS_FILE, keys_line);
}

void shortcut_name(const gui_shortcut_t *s, char *out)
{
    char *end = text_append(out, "Win+");
    if (s->mods & KEY_MOD_SHIFT)
        end = text_append(end, "Shift+");
    if (s->mods & KEY_MOD_ALT)
        end = text_append(end, "Alt+");
    char key[2] = {s->key >= 'a' && s->key <= 'z' ? (char)(s->key - 'a' + 'A') : s->key, '\0'};
    text_append(end, key);
}

bool shortcuts_save(void)
{
    static char data[SHORTCUT_LIMIT * 96 + 512];
    char *out = text_append(data, "# Shortcuts of the desktop, WIN+KEY=WHAT (Setup > Shortcuts writes this file).\n"
                                  "# WHAT: nothing, desktop, lock, files, run, emoji, clipboard, search, screenshot,\n"
                                  "# window-screenshot, start, tasks, setup, terminal, browser, record, zoom-in, zoom-out,\n"
                                  "# or a program's\n"
                                  "# path.\n");
    for (unsigned i = 0; i < gui_shortcut_count; ++i)
    {
        const gui_shortcut_t *s = &gui_shortcuts[i];
        char name[24];
        shortcut_name(s, name);
        for (char *c = name; *c; ++c)
            *c = text_upper(*c);
        out = text_append(text_append(text_append(out, name), "="),
                          s->action == SHORTCUT_PROGRAM ? s->program : gui_shortcut_words[s->action]);
        out = text_append(out, "\n");
    }
    (void)app_api->create_file(GUI_KEYS_FILE);
    return app_api->write_file(GUI_KEYS_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}

const gui_shortcut_t *shortcut_find(char key, uint8_t mods)
{
    if (key >= 'A' && key <= 'Z')
        key = (char)(key - 'A' + 'a');
    mods &= KEY_MOD_SHIFT | KEY_MOD_ALT;
    for (unsigned i = 0; i < gui_shortcut_count; ++i)
        if (gui_shortcuts[i].key == key && gui_shortcuts[i].mods == mods)
            return gui_shortcuts[i].action == SHORTCUT_NOTHING ? 0 : &gui_shortcuts[i];
    return 0;
}
