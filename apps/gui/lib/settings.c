#include "lib/region.h"
#include "glass.h"
#include "gui.h"
#include <stddef.h>

#define THEME_NAME_CAPACITY 16 /* names in THEMES.CFG */

/* Desktop settings in /GUI/SETUP.CFG, one KEY=VALUE per line. The Setup program writes them
   and every desktop program reads them again when the compositor says they changed. */

/* The desktop's colors come from /GUI/THEMES.CFG; this theme stands in without the file, and
   parts the file leaves out of its first theme come from it. */
static const gui_theme_t fallback_theme = {
    .name = "Blue",
    .desktop_top = 0x2A5C8Au, .desktop_bottom = 0x0E2440u, .watermark = 0x1C3D63u,
    .selection = 0x3D6E9Eu, .accent = 0x2F81F7u, .accent_hover = 0x4493F8u,
    .accent_open = 0x1F6FEBu, .on_accent = 0xFFFFFFu, .title = 0x2F81F7u,
    .title_idle = 0x6E7781u, .title_text = 0xFFFFFFu, .bar = 0x1B1F24u, .bar_edge = 0x373E47u,
    .task = 0x2D333Bu, .task_hover = 0x3B434Du, .bar_text = 0xE6EDF3u, .bar_dim = 0x8B949Eu,
    .menu = 0x22272Eu, .menu_edge = 0x444C56u, .window = 0xF6F8FAu, .panel = 0xEAEEF2u,
    .field = 0xFFFFFFu, .text = 0x1F2328u, .muted = 0x656D76u, .line = 0xD0D7DEu,
    .button = 0xFBFCFDu, .button_edge = 0xB7C0C9u, .error = 0xCF222Eu};

gui_theme_t gui_themes[THEME_LIMIT];
unsigned gui_theme_count;
static char theme_names[THEME_LIMIT][THEME_NAME_CAPACITY];

const char *gui_terminal_names[TERMINAL_LIMIT];
uint32_t gui_terminal_colors[TERMINAL_LIMIT][3];
unsigned gui_terminal_count;
static char terminal_names[TERMINAL_LIMIT][THEME_NAME_CAPACITY];

uint16_t gui_resolutions[RESOLUTION_LIMIT][2];
unsigned gui_resolution_count;

const gui_theme_t *theme = &fallback_theme;
gui_settings_t gui_settings;
/* The theme with the accent color of the settings. */
static gui_theme_t own_theme;

/* Parts of a theme as THEMES.CFG names them */
static const struct
{
    const char *key;
    uint8_t offset;
} theme_parts[] = {
    {"desktop_top", offsetof(gui_theme_t, desktop_top)},
    {"desktop_bottom", offsetof(gui_theme_t, desktop_bottom)},
    {"watermark", offsetof(gui_theme_t, watermark)},
    {"selection", offsetof(gui_theme_t, selection)},
    {"accent", offsetof(gui_theme_t, accent)},
    {"accent_hover", offsetof(gui_theme_t, accent_hover)},
    {"accent_open", offsetof(gui_theme_t, accent_open)},
    {"on_accent", offsetof(gui_theme_t, on_accent)},
    {"title", offsetof(gui_theme_t, title)},
    {"title_idle", offsetof(gui_theme_t, title_idle)},
    {"title_text", offsetof(gui_theme_t, title_text)},
    {"bar", offsetof(gui_theme_t, bar)},
    {"bar_edge", offsetof(gui_theme_t, bar_edge)},
    {"task", offsetof(gui_theme_t, task)},
    {"task_hover", offsetof(gui_theme_t, task_hover)},
    {"bar_text", offsetof(gui_theme_t, bar_text)},
    {"bar_dim", offsetof(gui_theme_t, bar_dim)},
    {"menu", offsetof(gui_theme_t, menu)},
    {"menu_edge", offsetof(gui_theme_t, menu_edge)},
    {"window", offsetof(gui_theme_t, window)},
    {"panel", offsetof(gui_theme_t, panel)},
    {"field", offsetof(gui_theme_t, field)},
    {"text", offsetof(gui_theme_t, text)},
    {"muted", offsetof(gui_theme_t, muted)},
    {"line", offsetof(gui_theme_t, line)},
    {"button", offsetof(gui_theme_t, button)},
    {"button_edge", offsetof(gui_theme_t, button_edge)},
    {"error", offsetof(gui_theme_t, error)},
};

static gui_theme_t *theme_read; /* the theme the KEY=COLOR lines of THEMES.CFG are for */
static const char *theme_path;   /* the file read, for the log */
static char file_theme[THEME_NAME_CAPACITY]; /* a file of /GUI/Themes: the name of its theme */

/* A new theme: the colors of the first one (or of the built-in one) until lines change them */
static void start_theme(const char *name)
{
    theme_read = 0;
    if (gui_theme_count >= THEME_LIMIT)
        return;
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, name))
        {
            gui_data_problem(theme_path, "a theme of that name is there already; skipped");
            return;
        }
    theme_read = &gui_themes[gui_theme_count];
    *theme_read = gui_theme_count ? gui_themes[0] : fallback_theme;
    text_copy(theme_names[gui_theme_count], name, THEME_NAME_CAPACITY);
    theme_read->name = theme_names[gui_theme_count++];
}

static bool color_word(char **cursor, uint32_t *color)
{
    return text_parse_hex(text_word(cursor), color) && *color <= 0xFFFFFFu;
}

static void theme_line(char *line)
{
    char *cursor = line;
    char *word = text_word(&cursor);
    if (!word[0] || word[0] == '#')
        return;
    bool pairs = false;
    for (const char *p = word; *p && !pairs; ++p)
        pairs = *p == '=';
    if (pairs)
    {
        /* a file of /GUI/Themes may start with its colors: the theme has the file's name */
        if (!theme_read && file_theme[0])
        {
            start_theme(file_theme);
            file_theme[0] = '\0';
        }
        bool wrong = !theme_read;
        for (; theme_read && word[0]; word = text_word(&cursor))
        {
            char *value = word;
            while (*value && *value != '=')
                ++value;
            uint32_t color;
            if (!*value)
            {
                wrong = true;
                continue;
            }
            *value++ = '\0';
            if (!text_parse_hex(value, &color) || color > 0xFFFFFFu)
            {
                wrong = true;
                continue;
            }
            bool known = false;
            for (unsigned i = 0; i < sizeof(theme_parts) / sizeof(theme_parts[0]); ++i)
                if (text_same_nocase(word, theme_parts[i].key))
                {
                    *(uint32_t *)((uint8_t *)theme_read + theme_parts[i].offset) = color;
                    known = true;
                }
            wrong = wrong || !known;
        }
        if (wrong)
            gui_data_problem(theme_path, "a color is not understood (PART=RRGGBB); the theme keeps the color it had");
        return;
    }
    theme_read = 0;
    char *name = text_word(&cursor);
    if (!name[0])
    {
        gui_data_problem(theme_path, "not understood; skipped");
        return;
    }
    if (text_same_nocase(word, "theme"))
    {
        file_theme[0] = '\0';
        start_theme(name);
    }
    else if (text_same_nocase(word, "terminal") && gui_terminal_count < TERMINAL_LIMIT)
    {
        uint32_t *colors = gui_terminal_colors[gui_terminal_count];
        if (!color_word(&cursor, &colors[0]) || !color_word(&cursor, &colors[1]) ||
            !color_word(&cursor, &colors[2]))
        {
            gui_data_problem(theme_path, "a terminal needs three colors (RRGGBB); skipped");
            return;
        }
        text_copy(terminal_names[gui_terminal_count], name, THEME_NAME_CAPACITY);
        gui_terminal_names[gui_terminal_count] = terminal_names[gui_terminal_count];
        ++gui_terminal_count;
    }
    /* accent, gradient and solid are Setup's swatches; it reads them itself */
    else if (!text_same_nocase(word, "terminal") && !text_same_nocase(word, "accent") &&
             !text_same_nocase(word, "gradient") && !text_same_nocase(word, "solid"))
        gui_data_problem(theme_path, "not understood; skipped");
}

static void mode_line(char *line)
{
    uint16_t width, height;
    char *cursor = line;
    char *word = text_word(&cursor);
    if (!word[0] || word[0] == '#')
        return;
    if (!settings_mode(word, &width, &height))
        gui_data_problem(GUI_MODES_FILE, "not a screen size (WIDTHxHEIGHT); skipped");
    else if (gui_resolution_count < RESOLUTION_LIMIT)
    {
        gui_resolutions[gui_resolution_count][0] = width;
        gui_resolutions[gui_resolution_count][1] = height;
        ++gui_resolution_count;
    }
}

/* /GUI/Themes: one theme in each NAME.CFG, in the order of the names, after THEMES.CFG */
#define FOLDER_THEMES 16
static char folder_names[FOLDER_THEMES][THEME_NAME_CAPACITY + 4]; /* the name of a theme and .cfg */
static unsigned folder_count;

/* Long names, so that Mint.cfg is the theme Mint and not MINT */
static void theme_file_seen(const file_entry_t *entry)
{
    unsigned length = text_length(entry->name);
    if (entry->directory || length < 5 || length >= sizeof(folder_names[0]) ||
        !text_same_nocase(entry->name + length - 4, ".CFG") || folder_count >= FOLDER_THEMES)
        return;
    text_copy(folder_names[folder_count++], entry->name, sizeof(folder_names[0]));
}

static void themes_folder_load(void)
{
    folder_count = 0;
    if (file_list(GUI_THEMES_FOLDER, theme_file_seen) != FAT32_OK)
        return;
    for (unsigned i = 1; i < folder_count; ++i)
        for (unsigned k = i; k > 0 && text_compare_nocase(folder_names[k - 1], folder_names[k]) > 0; --k)
        {
            char swap[sizeof(folder_names[0])];
            text_copy(swap, folder_names[k], sizeof(swap));
            text_copy(folder_names[k], folder_names[k - 1], sizeof(swap));
            text_copy(folder_names[k - 1], swap, sizeof(swap));
        }
    static char path[64];
    for (unsigned i = 0; i < folder_count; ++i)
    {
        text_append(text_append(text_append(path, GUI_THEMES_FOLDER), "/"), folder_names[i]);
        /* the name without .CFG: Mint.cfg is the theme Mint */
        text_copy(file_theme, folder_names[i], sizeof(file_theme));
        file_theme[text_length(file_theme) - 4] = '\0';
        theme_read = 0;
        theme_path = path;
        (void)text_file_lines(path, theme_line);
    }
    file_theme[0] = '\0';
    theme_path = GUI_THEMES_FILE;
}

/* Themes, terminal colors and screen sizes; each list has one entry at least. */
static void lists_load(void)
{
    gui_theme_count = gui_terminal_count = gui_resolution_count = 0;
    theme_read = 0;
    file_theme[0] = '\0';
    theme_path = GUI_THEMES_FILE;
    (void)gui_data_lines(GUI_THEMES_FILE, theme_line);
    themes_folder_load();
    if (!gui_theme_count)
        gui_themes[gui_theme_count++] = fallback_theme;
    if (!gui_terminal_count)
    {
        static const uint32_t dark[3] = {0x0D1117u, 0xE6EDF3u, 0x8B949Eu};
        for (unsigned i = 0; i < 3; ++i)
            gui_terminal_colors[0][i] = dark[i];
        gui_terminal_names[gui_terminal_count++] = "Dark";
    }
    (void)gui_data_lines(GUI_MODES_FILE, mode_line);
    if (!gui_resolution_count)
    {
        gui_resolutions[0][0] = 800;
        gui_resolutions[0][1] = 600;
        gui_resolution_count = 1;
    }
}

/* WIDTHxHEIGHT of a size the screen takes. */
bool settings_mode(const char *text, uint16_t *width, uint16_t *height)
{
    char number[8];
    unsigned i = 0;
    while (text[i] && text[i] != 'x' && text[i] != 'X' && i + 1 < sizeof(number))
    {
        number[i] = text[i];
        ++i;
    }
    number[i] = '\0';
    uint32_t w, h;
    if ((text[i] != 'x' && text[i] != 'X') || !text_parse_number(number, &w) ||
        !text_parse_number(text + i + 1, &h))
        return false;
    if (w < 320 || w > 1920 || w % 8 || h < 200 || h > 1200)
        return false;
    *width = (uint16_t)w;
    *height = (uint16_t)h;
    return true;
}

static const char *const date_keys[] = {"ISO", "DMY", "MDY", "SHORT"};
static const char *const saver_keys[] = {"NONE", "STARS", "LINES", "BUBBLES", "CLOCK"};
static const char *const corner_keys[] = {"NONE", "START", "DESKTOP", "SAVER", "FILES", "RUN", "LOCK"};
static const char *const size_keys[] = {"SMALL", "NORMAL", "LARGE", "HUGE"};
static const char *const wallpaper_keys[] = {"GRADIENT", "SOLID"};
static const char *const fit_keys[] = {"STRETCH", "CENTER", "TILE", "FILL", "FIT"};
const uint8_t gui_slideshow_minutes[SLIDESHOW_CHOICES] = {0, 1, 5, 15, 30, 60};
const uint8_t gui_saver_minutes[SAVER_WAITS] = {1, 3, 5, 10, 15, 30};
const char *const gui_corner_names[CORNER_ACTIONS] = {"Nothing", "Start menu", "Show the desktop",
                                                      "Screen saver", "Files", "Run", "Lock"};
static const char *const spacing_keys[] = {"COMPACT", "NORMAL", "WIDE"};
static const char *const order_keys[] = {"NAME", "TYPE"};
static const char *const middle_keys[] = {"CLOSE", "NEW"};
static const char *const wheel_keys[] = {"NORMAL", "FAST", "FASTER"};

uint32_t wallpaper_top(void)
{
    return gui_settings.wall_colors ? gui_settings.wall_top : theme->desktop_top;
}

uint32_t wallpaper_bottom(void)
{
    return gui_settings.wall_colors ? gui_settings.wall_bottom : theme->desktop_bottom;
}

/* part/255 of the way from a to b */
static uint32_t mix(uint32_t a, uint32_t b, unsigned part)
{
    uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8)
    {
        uint32_t x = a >> shift & 255u;
        uint32_t y = b >> shift & 255u;
        out |= (x * (255u - part) + y * part) / 255u << shift;
    }
    return out;
}

static uint32_t readable_on(uint32_t color)
{
    uint32_t light = ((color >> 16 & 255u) * 77u + (color >> 8 & 255u) * 151u + (color & 255u) * 28u) >> 8;
    return light > 160 ? 0x000000u : 0xFFFFFFu;
}

uint8_t gui_glass_tone;
uint8_t gui_glass_level = GLASS_FULL;
static const char *const glass_quality_keys[GUI_GLASS_LEVELS] = {"AUTO", "FULL", "MEDIUM", "SIMPLE"};
static const char *const glass_bend_keys[GUI_GLASS_LEVELS] = {"OFF", "LOW", "NORMAL", "STRONG"};
static const char *const glass_rainbow_keys[GUI_GLASS_LEVELS] = {"OFF", "LOW", "MEDIUM", "HIGH"};
static const char *const glass_light_keys[GUI_GLASS_LEVELS] = {"OFF", "SOFT", "NORMAL", "BRIGHT"};
static const char *const glass_tint_keys[3] = {"AUTO", "LIGHT", "DARK"};
static const char *const bar_color_keys[3] = {"THEME", "WALLPAPER", "DARK"};
static void choose_theme(void);

static bool dark_rgb(uint32_t c)
{
    return (c >> 16 & 255u) * 77u + (c >> 8 & 255u) * 151u + (c & 255u) * 28u < 128u * 256u;
}

/* The theme whose taskbar is light (or dark), by name first: Light and Dark */
static const gui_theme_t *tone_donor(bool dark)
{
    const char *name = dark ? "Dark" : "Light";
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, name))
            return &gui_themes[i];
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (dark_rgb(gui_themes[i].bar) == dark)
            return &gui_themes[i];
    return 0;
}

/* The taskbar, Start and the menus get the brightness TASKBARCOLORS= asks for: that of the
   theme's windows, of the picture below the glass (the tone the compositor sent) or dark. A
   light taskbar for a theme with light windows is made of the theme's own colors, so it keeps
   their tint; otherwise the panel colors come from the other kind of theme (Light or Dark).
   The accent and the windows stay. */
static void apply_tone(void)
{
    bool dark;
    if (gui_settings.bar_colors == GUI_BAR_DARK)
        dark = true;
    else if (gui_settings.bar_colors == GUI_BAR_WALLPAPER)
    {
        if (gui_glass_tone != GLASS_TONE_LIGHT && gui_glass_tone != GLASS_TONE_DARK)
            return;
        dark = gui_glass_tone == GLASS_TONE_DARK;
    }
    else
        dark = dark_rgb(theme->window);
    if (dark_rgb(theme->bar) == dark)
        return;
    if (theme != &own_theme)
        own_theme = *theme;
    if (!dark && gui_settings.bar_colors == GUI_BAR_THEME && !dark_rgb(theme->panel) && dark_rgb(theme->text))
    {
        own_theme.bar = theme->panel;
        own_theme.bar_edge = theme->line;
        own_theme.task = mix(theme->panel, theme->text, 14);
        own_theme.task_hover = mix(theme->panel, theme->text, 28);
        own_theme.bar_text = theme->text;
        own_theme.bar_dim = theme->muted;
        own_theme.menu = theme->window;
        own_theme.menu_edge = theme->line;
        theme = &own_theme;
        return;
    }
    const gui_theme_t *donor = tone_donor(dark);
    if (!donor)
        return;
    own_theme.bar = donor->bar;
    own_theme.bar_edge = donor->bar_edge;
    own_theme.task = donor->task;
    own_theme.task_hover = donor->task_hover;
    own_theme.bar_text = donor->bar_text;
    own_theme.bar_dim = donor->bar_dim;
    own_theme.menu = donor->menu;
    own_theme.menu_edge = donor->menu_edge;
    theme = &own_theme;
}

void settings_tone(uint8_t tone)
{
    gui_glass_tone = tone;
    choose_theme();
}

bool settings_night_hours(void)
{
    rtc_time_t time;
    unsigned from = gui_settings.night_from, to = gui_settings.night_to;
    return region_now(&time) &&
           (from < to ? time.hour >= from && time.hour < to : from > to && (time.hour >= from || time.hour < to));
}

/* EVENINGTHEME in its hours: the theme's place, else that of THEME. The Contrast theme of
   accessibility stays at every hour. */
static bool evening_shown; /* the theme was chosen for the evening */

static unsigned wanted_theme(bool *evening)
{
    unsigned chosen = gui_settings.theme < gui_theme_count ? gui_settings.theme : 0;
    *evening = gui_settings.evening_theme && gui_settings.evening_theme <= gui_theme_count &&
               !text_same_nocase(gui_themes[chosen].name, "Contrast") && settings_night_hours();
    return *evening ? gui_settings.evening_theme - 1u : chosen;
}

bool settings_evening_changed(void)
{
    if (!gui_settings.evening_theme && !evening_shown)
        return false;
    bool evening;
    (void)wanted_theme(&evening);
    return evening != evening_shown;
}

void settings_choose_theme(void)
{
    choose_theme();
}

static void choose_theme(void)
{
    const gui_theme_t *base = &gui_themes[wanted_theme(&evening_shown)];
    theme = base;
    bool from_wallpaper = gui_settings.accent_wallpaper && gui_settings.wall_accent_known;
    if (!gui_settings.own_accent && !from_wallpaper)
    {
        apply_tone();
        return;
    }
    uint32_t accent = (from_wallpaper ? gui_settings.wall_accent : gui_settings.accent) & 0xFFFFFFu;
    own_theme = *base;
    own_theme.accent = accent;
    own_theme.accent_hover = mix(accent, 0xFFFFFFu, 48);
    own_theme.accent_open = mix(accent, 0x000000u, 48);
    own_theme.on_accent = readable_on(accent);
    own_theme.selection = mix(accent, base->desktop_bottom, 80);
    /* Title bars in the accent color take it; darker ones get a dark shade of it. */
    own_theme.title = base->title == base->accent ? accent : mix(accent, base->bar, 150);
    own_theme.title_text = readable_on(own_theme.title);
    theme = &own_theme;
    apply_tone();
}

/* The numbers of the glass: a key, where it goes, and its range. Out of range values are
   brought into it; a value that is no number leaves the default. */
static const struct
{
    const char *key;
    uint8_t *value;
    uint8_t low, high;
} fine_keys[] = {{"GLASSPOWER", &gui_settings.glass_power, 0, 100},
                 {"GLASSREFRACT", &gui_settings.glass_refract, 0, 200},
                 {"GLASSBEVEL", &gui_settings.glass_bevel, 20, 200},
                 {"GLASSDISPERSE", &gui_settings.glass_disperse, 0, 100},
                 {"GLASSSHINE", &gui_settings.glass_shine, 0, 200},
                 {"GLASSTINTING", &gui_settings.glass_tinting, 0, 200},
                 {"BLURRADIUS", &gui_settings.blur_radius, 1, GUI_BLUR_MAX}};

static bool fine_key(const char *key, const char *value)
{
    for (unsigned i = 0; i < sizeof(fine_keys) / sizeof(fine_keys[0]); ++i)
        if (text_same_nocase(key, fine_keys[i].key))
        {
            uint32_t number;
            if (text_parse_number(value, &number))
                *fine_keys[i].value = (uint8_t)(number < fine_keys[i].low    ? fine_keys[i].low
                                                : number > fine_keys[i].high ? fine_keys[i].high
                                                                             : number);
            return true;
        }
    return false;
}

const uint16_t gui_zoom_steps[GUI_ZOOM_STEPS] = {100, 150, 200, 300, 400};
static const char *const filter_keys[GUI_FILTERS] = {"NONE", "INVERT", "GRAY", "WARM"};

static void defaults(void)
{
    gui_settings = (gui_settings_t){.width = 800,
                                    .anim_speed = 100,
                                    .zoom = 100,
                                    .zoom_smooth = true,
                                    .night_from = 20,
                                    .night_to = 7,
                                    .glass_lens = true,
                                    .recent = true,
                                    .clip_history = true,
                                    .glass_power = 100,
                                    .glass_refract = GUI_GLASS_UNSET,
                                    .glass_bevel = GUI_GLASS_UNSET,
                                    .glass_disperse = GUI_GLASS_UNSET,
                                    .glass_shine = GUI_GLASS_UNSET,
                                    .glass_tinting = GUI_GLASS_UNSET,
                                    .blur = true,
                                    .blur_radius = 3,
                                    .effects = true,
                                    .height = 600,
                                    .watermark = true,
                                    .clock = true,
                                    .clock_date = true,
                                    .all_programs = true,
                                    .icon_spacing = SPACING_NORMAL,
                                    .icon_grid = true,
                                    .icons_shown = true,
                                    .window_snap = true,
                                    .remember = true,
                                    .shadows = true,
                                    .glass_terminal = true,
                                    .accent = 0x2F81F7u,
                                    .saver_minutes = 5,
                                    .glass_quality = GUI_GLASS_AUTO,
                                    .glass_bend = 2,
                                    .glass_rainbow = 1,
                                    .glass_light = 2,
                                    .panel_size = PANEL_NORMAL,
                                    .volume_icon = true,
                                    .battery_icon = true,
                                    .double_click_ms = 450,
                                    .icon_set = GUI_DEFAULT_ICONS};
    /* the look the welcome offers first: the Light theme with its blue accent, on Silk */
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, GUI_DEFAULT_THEME))
            gui_settings.theme = (uint8_t)i;
    gui_settings.own_accent = true;
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    gui_settings.fit = FIT_FILL;
    text_copy(gui_settings.image, GUI_DEFAULT_WALLPAPER, sizeof(gui_settings.image));
}

static int find(const char *value, const char *const *keys, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (text_same_nocase(value, keys[i]))
            return (int)i;
    return -1;
}

static void apply(const char *key, const char *value)
{
    bool on = text_same_nocase(value, "ON") || text_same_nocase(value, "YES");
    bool off = text_same_nocase(value, "OFF") || text_same_nocase(value, "NO");
    int index;
    if (text_same_nocase(key, "RESOLUTION"))
        (void)settings_mode(value, &gui_settings.width, &gui_settings.height);
    else if (text_same_nocase(key, "THEME"))
    {
        for (unsigned i = 0; i < gui_theme_count; ++i)
            if (text_same_nocase(value, gui_themes[i].name))
                gui_settings.theme = (uint8_t)i;
    }
    else if (text_same_nocase(key, "ACCENT"))
    {
        uint32_t color;
        gui_settings.own_accent = text_parse_hex(value, &color);
        if (gui_settings.own_accent)
            gui_settings.accent = color & 0xFFFFFFu;
        gui_settings.accent_wallpaper = text_same_nocase(value, "WALLPAPER");
    }
    else if (text_same_nocase(key, "WALLACCENT"))
    {
        uint32_t color;
        gui_settings.wall_accent_known = text_parse_hex(value, &color) && color <= 0xFFFFFFu;
        gui_settings.wall_accent = gui_settings.wall_accent_known ? color : 0u;
    }
    else if (text_same_nocase(key, "DATEFORMAT") && (index = find(value, date_keys, 4)) >= 0)
        gui_settings.date_format = (uint8_t)index;
    else if (text_same_nocase(key, "TERMINAL"))
    {
        for (unsigned i = 0; i < gui_terminal_count; ++i)
            if (text_same_nocase(value, gui_terminal_names[i]))
                gui_settings.terminal = (uint8_t)i;
    }
    else if (text_same_nocase(key, "SCREENSAVER") && (index = find(value, saver_keys, 5)) >= 0)
        gui_settings.screensaver = (uint8_t)index;
    else if (text_same_nocase(key, "CORNERS"))
    {
        /* Four words with commas between them */
        const char *word = value;
        for (int corner = 0; corner < 4 && *word; ++corner)
        {
            char name[12];
            unsigned length = 0;
            while (word[length] && word[length] != ',' && length + 1 < sizeof(name))
            {
                name[length] = word[length];
                ++length;
            }
            name[length] = '\0';
            index = find(name, corner_keys, CORNER_ACTIONS);
            gui_settings.corners[corner] = (uint8_t)(index > 0 ? index : 0);
            while (*word && *word != ',')
                ++word;
            if (*word == ',')
                ++word;
        }
    }
    else if (text_same_nocase(key, "TASKSIZE"))
    {
        index = find(value, size_keys, PANEL_SIZES);
        gui_settings.panel_size = (uint8_t)(index >= 0 ? index : PANEL_NORMAL);
    }
    else if (text_same_nocase(key, "TASKSTYLE"))
        gui_settings.panel_flat = text_same_nocase(value, "FLAT"); /* older CLASSIC and DOCK float */
    else if (text_same_nocase(key, "GLASS") && (index = find(value, glass_quality_keys, GUI_GLASS_LEVELS)) >= 0)
        gui_settings.glass_quality = (uint8_t)index;
    else if (text_same_nocase(key, "GLASSBEND") && (index = find(value, glass_bend_keys, GUI_GLASS_LEVELS)) >= 0)
        gui_settings.glass_bend = (uint8_t)index;
    else if (text_same_nocase(key, "GLASSRAINBOW") && (index = find(value, glass_rainbow_keys, GUI_GLASS_LEVELS)) >= 0)
        gui_settings.glass_rainbow = (uint8_t)index;
    else if (text_same_nocase(key, "GLASSLIGHT") && (index = find(value, glass_light_keys, GUI_GLASS_LEVELS)) >= 0)
        gui_settings.glass_light = (uint8_t)index;
    else if (text_same_nocase(key, "GLASSTINT") && (index = find(value, glass_tint_keys, 3)) >= 0)
        gui_settings.glass_tint = (uint8_t)index;
    else if (text_same_nocase(key, "TASKBARCOLORS") && (index = find(value, bar_color_keys, 3)) >= 0)
        gui_settings.bar_colors = (uint8_t)index;
    else if (fine_key(key, value))
        ;
    else if (text_same_nocase(key, "ANIMATIONS"))
    {
        uint32_t speed;
        if (text_parse_number(value, &speed))
            gui_settings.anim_speed = (uint16_t)(speed > GUI_ANIM_SPEED_MAX ? GUI_ANIM_SPEED_MAX : speed);
    }
    else if (text_same_nocase(key, "OPENTEXT"))
        gui_settings.text_in_viewer = text_same_nocase(value, "VIEWER");
    else if (text_same_nocase(key, "OPENPICTURES"))
        gui_settings.pictures_in_paint = text_same_nocase(value, "PAINT");
    else if (text_same_nocase(key, "OPENOTHER"))
        gui_settings.others_in_notepad = text_same_nocase(value, "NOTEPAD");
    else if (text_same_nocase(key, "SAVERWAIT"))
    {
        uint32_t minutes = 0;
        if (text_parse_number(value, &minutes))
            for (unsigned i = 0; i < SAVER_WAITS; ++i)
                if (gui_saver_minutes[i] == minutes)
                    gui_settings.saver_minutes = (uint8_t)minutes;
    }
    else if (text_same_nocase(key, "STARTTITLE"))
        text_copy(gui_settings.start_title, value, sizeof(gui_settings.start_title));
    else if (text_same_nocase(key, "ICONSET") || (text_same_nocase(key, "ICONS") && !on && !off))
    {
        /* a folder's name, not a path; NONE is the built-in icons, nothing the colour set.
           ICONS=ON and OFF show or hide the desktop's icons (below); older versions wrote
           the set as ICONS=Flat too, which still reads. */
        bool plain = text_length(value) < sizeof(gui_settings.icon_set);
        for (const char *c = value; *c && plain; ++c)
            plain = *c != '/' && *c != '.';
        text_copy(gui_settings.icon_set, !value[0] ? GUI_DEFAULT_ICONS : !plain || text_same_nocase(value, "NONE") ? "" : value,
                  sizeof(gui_settings.icon_set));
    }
    else if (text_same_nocase(key, "WALLPAPER"))
    {
        if ((index = find(value, wallpaper_keys, 2)) >= 0)
            gui_settings.wallpaper = (uint8_t)index;
        else if (value[0] == '/')
        {
            gui_settings.wallpaper = WALLPAPER_IMAGE;
            text_copy(gui_settings.image, value, sizeof(gui_settings.image));
        }
    }
    else if (text_same_nocase(key, "FIT") && (index = find(value, fit_keys, 5)) >= 0)
        gui_settings.fit = (uint8_t)index;
    else if (text_same_nocase(key, "ICONSPACING") && (index = find(value, spacing_keys, 3)) >= 0)
        gui_settings.icon_spacing = (uint8_t)index;
    else if (text_same_nocase(key, "ICONORDER") && (index = find(value, order_keys, 2)) >= 0)
        gui_settings.icon_order = (uint8_t)index;
    else if (text_same_nocase(key, "TASKMIDDLE") && (index = find(value, middle_keys, 2)) >= 0)
        gui_settings.task_middle = (uint8_t)index;
    else if (text_same_nocase(key, "WHEEL") && (index = find(value, wheel_keys, 3)) >= 0)
        gui_settings.wheel_speed = (uint8_t)index;
    else if (text_same_nocase(key, "ICONSIDE"))
        gui_settings.icon_right = text_same_nocase(value, "RIGHT");
    else if (text_same_nocase(key, "ICONFLOW"))
        gui_settings.icon_rows = text_same_nocase(value, "ROWS");
    else if (text_same_nocase(key, "TASKBAR"))
        gui_settings.taskbar_top = text_same_nocase(value, "TOP");
    else if (text_same_nocase(key, "STARTICONS"))
        gui_settings.small_start_icons = text_same_nocase(value, "SMALL");
    else if (text_same_nocase(key, "WALLCOLORS"))
    {
        /* THEME, or the top and bottom colors as RRGGBB,RRGGBB. */
        char top[12];
        unsigned i = 0;
        while (value[i] && value[i] != ',' && i < sizeof(top) - 1)
        {
            top[i] = value[i];
            ++i;
        }
        top[i] = '\0';
        uint32_t first, second;
        if (value[i] == ',' && text_parse_hex(top, &first) && text_parse_hex(value + i + 1, &second))
        {
            gui_settings.wall_colors = true;
            gui_settings.wall_top = first & 0xFFFFFFu;
            gui_settings.wall_bottom = second & 0xFFFFFFu;
        }
        else
            gui_settings.wall_colors = false;
    }
    else if (text_same_nocase(key, "SLIDESHOW"))
    {
        uint32_t minutes = 0;
        gui_settings.slideshow = 0;
        if (text_parse_number(value, &minutes))
            for (unsigned i = 0; i < SLIDESHOW_CHOICES; ++i)
                if (gui_slideshow_minutes[i] == minutes)
                    gui_settings.slideshow = (uint8_t)minutes;
    }
    else if (text_same_nocase(key, "ZOOM"))
    {
        /* the step at or below the number: 100 (off) to 400 */
        uint32_t percent = 0;
        if (text_parse_number(value, &percent))
            for (unsigned i = 0; i < GUI_ZOOM_STEPS; ++i)
                if (percent >= gui_zoom_steps[i])
                    gui_settings.zoom = gui_zoom_steps[i];
    }
    else if (text_same_nocase(key, "COLORFILTER") && (index = find(value, filter_keys, GUI_FILTERS)) >= 0)
        gui_settings.color_filter = (uint8_t)index;
    else if (text_same_nocase(key, "EVENINGTHEME"))
    {
        gui_settings.evening_theme = 0;
        for (unsigned i = 0; i < gui_theme_count; ++i)
            if (text_same_nocase(value, gui_themes[i].name))
                gui_settings.evening_theme = (uint8_t)(i + 1);
    }
    else if (text_same_nocase(key, "NIGHTFROM") || text_same_nocase(key, "NIGHTTO"))
    {
        uint32_t hour;
        bool from = text_same_nocase(key, "NIGHTFROM");
        if (text_parse_number(value, &hour) && hour <= (from ? 23u : 24u))
            *(from ? &gui_settings.night_from : &gui_settings.night_to) = (uint8_t)hour;
    }
    else if (text_same_nocase(key, "DOUBLECLICK"))
    {
        uint32_t ms;
        if (text_parse_number(value, &ms) && ms >= 200 && ms <= 1000)
            gui_settings.double_click_ms = (uint16_t)ms;
    }
    else if (on || off)
    {
        static const struct
        {
            const char *key;
            bool *flag;
        } flags[] = {{"WATERMARK", &gui_settings.watermark},   {"CLOCK", &gui_settings.clock},
                     {"SECONDS", &gui_settings.clock_seconds}, {"DATE", &gui_settings.clock_date},
                     {"ALLPROGRAMS", &gui_settings.all_programs},
                     {"ICONGRID", &gui_settings.icon_grid},    {"SNAP", &gui_settings.window_snap},
                     {"REMEMBER", &gui_settings.remember},     {"ICONS", &gui_settings.icons_shown},
                     {"ICONKEEP", &gui_settings.icon_keep},    {"ICONLOCK", &gui_settings.icon_lock},
                     {"BUTTONSWAP", &gui_settings.swap_buttons}, {"AUTOHIDE", &gui_settings.taskbar_autohide},
                     {"SHUFFLE", &gui_settings.shuffle},       {"SHADOWS", &gui_settings.shadows},
                     {"TERMGLASS", &gui_settings.glass_terminal},
                     {"BIGCURSOR", &gui_settings.large_cursor}, {"CLOCK12", &gui_settings.clock_12h},
                     {"STARTWIDE", &gui_settings.start_wide},
                     {"SINGLECLICK", &gui_settings.single_click}, {"DESKCLOCK", &gui_settings.desk_clock},
                     {"VOLUMEICON", &gui_settings.volume_icon},
                     {"BATTERYICON", &gui_settings.battery_icon},
                     {"BATTERYOFF", &gui_settings.battery_off},
                     {"REMOTE", &gui_settings.remote},
                     {"HIDEPOINTER", &gui_settings.hide_typing},
                     {"GLASSREDUCE", &gui_settings.glass_reduce},
                     {"GLASSSTATS", &gui_settings.glass_stats},
                     {"FPS", &gui_settings.show_fps},
                     {"RECENT", &gui_settings.recent},
                     {"SAVERLOCK", &gui_settings.saver_lock},
                     {"QUIET", &gui_settings.quiet},
                     {"CLIPHISTORY", &gui_settings.clip_history},
                     {"LIQUIDGLASS", &gui_settings.glass_lens},
                     {"BLUR", &gui_settings.blur},
                     {"EFFECTS", &gui_settings.effects},
                     {"SMOOTHZOOM", &gui_settings.zoom_smooth},
                     {"NIGHTLIGHT", &gui_settings.night_auto}};
        for (unsigned i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i)
            if (text_same_nocase(key, flags[i].key))
                *flags[i].flag = on;
    }
}

void settings_defaults(gui_settings_t *out)
{
    gui_settings_t now = gui_settings;
    defaults();
    *out = gui_settings;
    gui_settings = now;
}

void settings_load(void)
{
    static char data[4096];
    uint32_t size = 0;
    region_reload(); /* the language and the time zone may have changed too */
    lists_load();
    defaults();
    if (app_api->read_file(GUI_SETUP_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        size = 0;
    data[size] = '\0';
    char *line = data;
    while (*line)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char saved = *end;
        *end = '\0';
        char *equals = line;
        while (*equals && *equals != '=')
            ++equals;
        if (*equals == '=' && line[0] != '#')
        {
            *equals = '\0';
            apply(line, equals + 1);
            *equals = '=';
        }
        *end = saved;
        line = *end ? end + 1 : end;
    }
    if (gui_settings.wallpaper == WALLPAPER_IMAGE && !gui_settings.image[0])
        gui_settings.wallpaper = WALLPAPER_GRADIENT;
    path_spelling(gui_settings.image, sizeof(gui_settings.image)); /* the long names of older settings' pictures */
    motion_theme.speed = gui_settings.anim_speed;
    motion_theme.reduced = gui_settings.glass_reduce;
    choose_theme();
}

static char *put(char *target, const char *key, const char *value)
{
    target = text_append(target, key);
    target = text_append(target, "=");
    target = text_append(target, value);
    return text_append(target, "\n");
}

/* A name of THEMES.CFG in capitals, as the settings have always been written */
static char *put_name(char *target, const char *key, const char *name)
{
    char upper[THEME_NAME_CAPACITY];
    unsigned i = 0;
    for (; name[i] && i + 1 < sizeof(upper); ++i)
        upper[i] = text_upper(name[i]);
    upper[i] = '\0';
    return put(target, key, upper);
}

static char *put_flag(char *target, const char *key, bool value)
{
    return put(target, key, value ? "ON" : "OFF");
}

bool settings_save(void)
{
    static char data[4096];
    char mode[16];
    char number[12];
    char *end = text_append_number(mode, gui_settings.width);
    *end++ = 'x';
    text_append_number(end, gui_settings.height);
    text_append_number(number, gui_settings.double_click_ms);
    char *out = text_append(data, "# SYtem desktop settings; the Setup program writes this file.\n");
    out = put(out, "RESOLUTION", mode);
    out = put_name(out, "THEME", gui_themes[gui_settings.theme < gui_theme_count ? gui_settings.theme : 0].name);
    out = put_name(out, "EVENINGTHEME", gui_settings.evening_theme && gui_settings.evening_theme <= gui_theme_count
                                            ? gui_themes[gui_settings.evening_theme - 1].name
                                            : "OFF");
    out = put(out, "WALLPAPER", gui_settings.wallpaper == WALLPAPER_IMAGE
                                    ? gui_settings.image
                                    : wallpaper_keys[gui_settings.wallpaper & 1]);
    out = put(out, "FIT", fit_keys[gui_settings.fit % 5]);
    char colors[16] = "THEME";
    if (gui_settings.wall_colors)
        text_append_hex(text_append(text_append_hex(colors, gui_settings.wall_top, 6), ","), gui_settings.wall_bottom, 6);
    out = put(out, "WALLCOLORS", colors);
    char minutes[4];
    text_append_number(minutes, gui_settings.slideshow);
    out = put(out, "SLIDESHOW", minutes);
    out = put_flag(out, "SHUFFLE", gui_settings.shuffle);
    out = put_flag(out, "WATERMARK", gui_settings.watermark);
    out = put(out, "TASKBAR", gui_settings.taskbar_top ? "TOP" : "BOTTOM");
    out = put_flag(out, "AUTOHIDE", gui_settings.taskbar_autohide);
    out = put_flag(out, "CLOCK", gui_settings.clock);
    out = put_flag(out, "SECONDS", gui_settings.clock_seconds);
    out = put_flag(out, "DATE", gui_settings.clock_date);
    out = put(out, "STARTICONS", gui_settings.small_start_icons ? "SMALL" : "LARGE");
    out = put_flag(out, "ALLPROGRAMS", gui_settings.all_programs);
    out = put(out, "ICONSPACING", spacing_keys[gui_settings.icon_spacing % 3]);
    out = put_flag(out, "ICONGRID", gui_settings.icon_grid);
    out = put_flag(out, "ICONS", gui_settings.icons_shown);
    out = put(out, "ICONSIDE", gui_settings.icon_right ? "RIGHT" : "LEFT");
    out = put(out, "ICONFLOW", gui_settings.icon_rows ? "ROWS" : "COLUMNS");
    out = put_flag(out, "ICONKEEP", gui_settings.icon_keep);
    out = put(out, "ICONORDER", order_keys[gui_settings.icon_order & 1]);
    out = put_flag(out, "ICONLOCK", gui_settings.icon_lock);
    out = put_flag(out, "SNAP", gui_settings.window_snap);
    out = put_flag(out, "REMEMBER", gui_settings.remember);
    out = put(out, "TASKMIDDLE", middle_keys[gui_settings.task_middle % 2]);
    out = put(out, "WHEEL", wheel_keys[gui_settings.wheel_speed % 3]);
    out = put_flag(out, "BUTTONSWAP", gui_settings.swap_buttons);
    out = put(out, "DOUBLECLICK", number);
    char accent[12] = "THEME";
    if (gui_settings.accent_wallpaper)
        text_copy(accent, "WALLPAPER", sizeof(accent));
    else if (gui_settings.own_accent)
        text_append_hex(accent, gui_settings.accent, 6);
    out = put(out, "ACCENT", accent);
    char wall_accent[8] = "NONE";
    if (gui_settings.wall_accent_known)
        text_append_hex(wall_accent, gui_settings.wall_accent, 6);
    out = put(out, "WALLACCENT", wall_accent);
    out = put_flag(out, "SHADOWS", gui_settings.shadows);
    out = put_flag(out, "TERMGLASS", gui_settings.glass_terminal);
    out = put_flag(out, "BIGCURSOR", gui_settings.large_cursor);
    out = put_flag(out, "CLOCK12", gui_settings.clock_12h);
    out = put(out, "DATEFORMAT", date_keys[gui_settings.date_format % 4]);
    out = put(out, "STARTTITLE", gui_settings.start_title);
    out = put(out, "ICONSET", gui_settings.icon_set[0] ? gui_settings.icon_set : "NONE");
    out = put_flag(out, "STARTWIDE", gui_settings.start_wide);
    out = put_flag(out, "SINGLECLICK", gui_settings.single_click);
    out = put_name(out, "TERMINAL", gui_terminal_names[gui_settings.terminal % gui_terminal_count]);
    out = put(out, "SCREENSAVER", saver_keys[gui_settings.screensaver % 5]);
    char wait[4] = "";
    text_append_number(wait, gui_settings.saver_minutes);
    out = put(out, "SAVERWAIT", wait);
    char corners[40] = "";
    char *corner_end = corners;
    for (int i = 0; i < 4; ++i)
        corner_end = text_append(text_append(corner_end, i ? "," : ""),
                                 corner_keys[gui_settings.corners[i] % CORNER_ACTIONS]);
    out = put(out, "CORNERS", corners);
    out = put_flag(out, "DESKCLOCK", gui_settings.desk_clock);
    out = put(out, "TASKSIZE", size_keys[gui_settings.panel_size % PANEL_SIZES]);
    out = put(out, "TASKSTYLE", gui_settings.panel_flat ? "FLAT" : "FLOAT");
    out = put_flag(out, "VOLUMEICON", gui_settings.volume_icon);
    out = put_flag(out, "BATTERYICON", gui_settings.battery_icon);
    out = put_flag(out, "BATTERYOFF", gui_settings.battery_off);
    out = put_flag(out, "REMOTE", gui_settings.remote);
    out = put_flag(out, "HIDEPOINTER", gui_settings.hide_typing);
    out = put(out, "GLASS", glass_quality_keys[gui_settings.glass_quality % GUI_GLASS_LEVELS]);
    out = put(out, "GLASSBEND", glass_bend_keys[gui_settings.glass_bend % GUI_GLASS_LEVELS]);
    out = put(out, "GLASSRAINBOW", glass_rainbow_keys[gui_settings.glass_rainbow % GUI_GLASS_LEVELS]);
    out = put(out, "GLASSLIGHT", glass_light_keys[gui_settings.glass_light % GUI_GLASS_LEVELS]);
    out = put(out, "GLASSTINT", glass_tint_keys[gui_settings.glass_tint % 3]);
    out = put(out, "TASKBARCOLORS", bar_color_keys[gui_settings.bar_colors % 3]);
    out = put_flag(out, "GLASSREDUCE", gui_settings.glass_reduce);
    if (gui_settings.glass_stats)
        out = put_flag(out, "GLASSSTATS", true);
    char speed[8] = "";
    text_append_number(speed, gui_settings.anim_speed);
    out = put(out, "ANIMATIONS", speed);
    out = put_flag(out, "RECENT", gui_settings.recent);
    out = put_flag(out, "SAVERLOCK", gui_settings.saver_lock);
    out = put_flag(out, "QUIET", gui_settings.quiet);
    out = put_flag(out, "CLIPHISTORY", gui_settings.clip_history);
    out = put_flag(out, "LIQUIDGLASS", gui_settings.glass_lens);
    out = put_flag(out, "BLUR", gui_settings.blur);
    out = put_flag(out, "EFFECTS", gui_settings.effects);
    for (unsigned i = 0; i < sizeof(fine_keys) / sizeof(fine_keys[0]); ++i)
    {
        uint8_t value = *fine_keys[i].value;
        if (value == GUI_GLASS_UNSET)
            continue; /* follows the levels */
        char number[8] = "";
        text_append_number(number, value);
        out = put(out, fine_keys[i].key, number);
    }
    out = put_flag(out, "FPS", gui_settings.show_fps);
    char zoom[8] = "";
    text_append_number(zoom, gui_settings.zoom);
    out = put(out, "ZOOM", zoom);
    out = put_flag(out, "SMOOTHZOOM", gui_settings.zoom_smooth);
    out = put(out, "COLORFILTER", filter_keys[gui_settings.color_filter % GUI_FILTERS]);
    out = put_flag(out, "NIGHTLIGHT", gui_settings.night_auto);
    char hours[2][4] = {"", ""};
    text_append_number(hours[0], gui_settings.night_from);
    text_append_number(hours[1], gui_settings.night_to);
    out = put(out, "NIGHTFROM", hours[0]);
    out = put(out, "NIGHTTO", hours[1]);
    out = put(out, "OPENTEXT", gui_settings.text_in_viewer ? "VIEWER" : "NOTEPAD");
    out = put(out, "OPENPICTURES", gui_settings.pictures_in_paint ? "PAINT" : "VIEWER");
    out = put(out, "OPENOTHER", gui_settings.others_in_notepad ? "NOTEPAD" : "VIEWER");
    choose_theme();
    return app_api->write_file(GUI_SETUP_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}
