#ifndef SYTEM_GUI_H
#define SYTEM_GUI_H
#include "motion.h"
#include "app_info.h"
#include "draw_list.h"
#include "gpu_draw.h"
#include "protocol.h"
#include "runtime.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Library for desktop programs: windows drawn into shared memory and shown by the compositor,
   an event loop that calls the program's handlers, menus and dialogs, the theme and settings
   from /GUI/SETUP.CFG, Start menu entries, shortcuts and file operations. */

#define FONT_WIDTH 8
#define FONT_HEIGHT 16
#define SCROLLBAR_WIDTH 16
#define VERSION_TEXT "SYtem 0.7"

#define GUI_APPS "/GUI/Apps"
#define GUI_DESKTOP_FOLDER "/GUI/Desktop"
#define GUI_SETUP_FILE "/GUI/SETUP.CFG"
#define GUI_THEMES_FILE "/GUI/THEMES.CFG" /* colors of themes, terminals and Setup's swatches */
#define GUI_MODES_FILE "/GUI/MODES.CFG"   /* screen sizes Setup offers */
#define GUI_DATES_FILE "/GUI/DATES.CFG"   /* names of months and days */
#define GUI_TYPES_FILE "/GUI/TYPES.CFG"   /* kinds of documents by extension */
#define GUI_THEMES_FOLDER "/GUI/Themes"   /* more themes, one file each (NAME.CFG) */
#define GUI_KEYS_FILE "/GUI/KEYS.CFG"     /* the Win shortcuts, WIN+KEY=WHAT */
#define GUI_SOUNDS_FILE "/GUI/SOUNDS.CFG" /* the system sounds: ON=, VOLUME=, EVENT=FILE */
#define GUI_SOUNDS_FOLDER "/GUI/Sounds"   /* their WAV files */
#define GUI_CHIME "/GUI/Core/Chime.bin"   /* plays one: "EVENT" or "EVENT test" */
#define GUI_CRASH "/GUI/Core/Crash.bin"
#define GUI_RECORDER "/GUI/Core/Record.bin" /* writes screen recordings (svr.c) */
#define GUI_REMOTE "/GUI/Core/Remote.bin"     /* remote access while REMOTE=ON (README: Zdalny dostęp) */
#define GUI_RECORDINGS "/Pictures/Recordings"
#define GUI_START_FILE "/GUI/START.CFG"
#define GUI_ICONS_FILE "/GUI/ICONS.CFG"
#define GUI_PINS_FILE "/GUI/PINS.CFG"
#define PIN_FILE_BYTES (16 * 240) /* the most the taskbar writes: 16 pins of up to 240 bytes */
/* Programs that start with the desktop, one "path [arguments]" a line; Setup writes it. */
#define GUI_AUTOSTART_FILE "/GUI/STARTUP.CFG"
#define GUI_TASKS "/GUI/Apps/Tasks.bin"
#define GUI_CONSOLE "/GUI/Core/Console.bin"
#define GUI_EMOJI "/GUI/Core/Emoji.bin" /* the emoji panel, Win+. */
#define GUI_CLIPS "/GUI/Core/Clips.bin" /* the clipboard history, Win+V */
#define GUI_FILES "/GUI/Apps/Files.bin"
#define GUI_VIEWER "/GUI/Apps/Viewer.bin"
#define GUI_PLAYER "/GUI/Apps/Player.bin"
#define GUI_ARCHIVES "/GUI/Apps/ARCHIVE.BIN" /* SYStore's Archives, once installed */
#define GUI_READER "/GUI/Apps/READER.BIN"     /* SYStore's Reader of Markdown, once installed */
#define GUI_DOWNLOADS "/GUI/Apps/Downloads.bin"
#define GUI_NOTEPAD "/GUI/Apps/Notepad.bin"
#define GUI_PAINT "/GUI/Apps/Paint.bin"
#define GUI_SETUP "/GUI/Apps/Setup.bin"
#define GUI_BROWSER "/GUI/Apps/Browser.bin"
#define GUI_WALLPAPERS "/Pictures/Wallpapers"

/* The program's name and icon in its file, for the desktop and the Start menu. The explicit
   alignment keeps GCC from moving it past offset 24 (app.ld checks the place). */
#define APP_INFO                                                                               \
    __attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info

typedef struct
{
    const char *name;
    uint32_t desktop_top;
    uint32_t desktop_bottom;
    uint32_t watermark;
    uint32_t selection;
    uint32_t accent;
    uint32_t accent_hover;
    uint32_t accent_open;
    uint32_t on_accent;
    uint32_t title;
    uint32_t title_idle;
    uint32_t title_text;
    uint32_t bar;
    uint32_t bar_edge;
    uint32_t task;
    uint32_t task_hover;
    uint32_t bar_text;
    uint32_t bar_dim;
    uint32_t menu;
    uint32_t menu_edge;
    uint32_t window;
    uint32_t panel;
    uint32_t field;
    uint32_t text;
    uint32_t muted;
    uint32_t line;
    uint32_t button;
    uint32_t button_edge;
    uint32_t error;
} gui_theme_t;

extern const gui_theme_t *theme;
#define COLOR_WINDOW (theme->window)
#define COLOR_PANEL (theme->panel)
#define COLOR_FIELD (theme->field)
#define COLOR_TEXT (theme->text)
#define COLOR_MUTED (theme->muted)
#define COLOR_LINE (theme->line)
#define COLOR_ACCENT (theme->accent)
#define COLOR_ON_ACCENT (theme->on_accent)
#define COLOR_ERROR (theme->error)

enum
{
    WALLPAPER_GRADIENT,
    WALLPAPER_SOLID,
    WALLPAPER_IMAGE /* a BMP file */
};

enum
{
    FIT_STRETCH,
    FIT_CENTER,
    FIT_TILE,
    FIT_FILL, /* covers the screen and cuts off what does not fit */
    FIT_FIT   /* shows the whole picture, with bars of the wallpaper color */
};

/* Sizes of the taskbar (panel.c). It floats: its window spans the screen edge and is clear
   apart from four rounded parts (Start, search, programs, clock), PANEL_GAP from the edge. */
enum
{
    PANEL_SMALL,
    PANEL_NORMAL,
    PANEL_LARGE,
    PANEL_HUGE
};
#define PANEL_SIZES 4
#define PANEL_GAP 8    /* around the rounded parts of the taskbar */
#define PANEL_MARGIN 12 /* between the screen side and the outer parts */
#define PANEL_SPACE 8   /* between the parts */
#define PANEL_CLOCK_WIDTH 156 /* the time and the date with Show the desktop */
#define PANEL_FLAT_CLOCK 96   /* the same on the flat taskbar, Show the desktop being a thin strip */
#define PANEL_FLAT_STRIP 6    /* Show the desktop at the end of the flat taskbar */
#define POPUP_RADIUS 12 /* of popups opened with WINDOW_ROUNDED */
/* The taskbar's window has a clear byte in each pixel: 0 is solid, 255 clear, between them the
   compositor blurs what is below and mixes the pixel over it (frosted glass). PANEL_GLASS is
   how solid its glass is; the compositor blurs fully from there on. */
#define PANEL_CLEAR 0xFF000000u
#define PANEL_GLASS 150u

/* What touching a corner of the screen with the pointer does */
enum
{
    CORNER_NONE,
    CORNER_START,
    CORNER_DESKTOP,
    CORNER_SAVER,
    CORNER_FILES,
    CORNER_RUN,
    CORNER_LOCK
};
#define CORNER_ACTIONS 7
extern const char *const gui_corner_names[CORNER_ACTIONS];

/* Screen savers the compositor shows when the mouse and keyboard rest (screensaver.c). */
enum
{
    SAVER_NONE,
    SAVER_STARS,
    SAVER_LINES,
    SAVER_BUBBLES,
    SAVER_CLOCK
};
#define SAVER_WAITS 6
extern const uint8_t gui_saver_minutes[SAVER_WAITS];

/* Minutes between pictures of a wallpaper slideshow. */
#define SLIDESHOW_CHOICES 6
extern const uint8_t gui_slideshow_minutes[SLIDESHOW_CHOICES];

enum
{
    SPACING_COMPACT,
    SPACING_NORMAL,
    SPACING_WIDE
};

enum
{
    ORDER_NAME,
    ORDER_TYPE
};

/* How the taskbar shows the date. */
enum
{
    DATE_ISO,  /* 2026-10-19 */
    DATE_DMY,  /* 19.10.2026 */
    DATE_MDY,  /* 10/19/2026 */
    DATE_SHORT /* Mon 19 Oct */
};

/* Colors of console windows from THEMES.CFG: background, text and dimmed text. */
#define TERMINAL_LIMIT 8
extern const char *gui_terminal_names[TERMINAL_LIMIT];
extern uint32_t gui_terminal_colors[TERMINAL_LIMIT][3];
extern unsigned gui_terminal_count; /* 1 at least */

/* What the middle button does on a window button of the taskbar. */
enum
{
    MIDDLE_CLOSE,
    MIDDLE_NEW
};

typedef struct
{
    uint16_t width;
    uint16_t height;
    uint8_t theme;
    uint8_t wallpaper;
    uint8_t fit;
    bool watermark;
    bool taskbar_top;
    bool taskbar_autohide; /* the taskbar hides at the screen edge until it is needed */
    uint8_t bar_colors;    /* GUI_BAR_THEME, GUI_BAR_WALLPAPER or GUI_BAR_DARK (TASKBARCOLORS=) */
    bool clock;
    bool clock_seconds;
    bool clock_date;
    bool small_start_icons;
    bool all_programs;
    uint8_t icon_spacing;
    bool icon_grid;   /* desktop icons snap to the grid */
    bool icons_shown; /* the desktop shows its icons */
    bool icon_right;  /* the grid starts at the right edge */
    bool icon_rows;   /* the grid fills rows first, not columns */
    bool icon_keep;   /* icons stay arranged in icon_order */
    uint8_t icon_order;
    bool icon_lock;   /* icons cannot be moved by hand */
    bool window_snap; /* windows snap to screen edges and halves */
    bool remember;    /* windows open where they were last closed */
    uint8_t task_middle;  /* MIDDLE_* */
    bool swap_buttons;    /* the right button clicks and the left one opens menus */
    uint8_t wheel_speed;  /* a wheel step scrolls 1 + wheel_speed times as far */
    uint16_t double_click_ms;
    char image[96];   /* WALLPAPER_IMAGE */
    bool wall_colors;     /* wall_top and wall_bottom replace the colors of the theme */
    uint32_t wall_top;    /* the top of the gradient */
    uint32_t wall_bottom; /* the bottom of the gradient, the one color and bars beside pictures */
    uint8_t slideshow;    /* minutes until the next picture of the folder; 0 keeps one */
    bool shuffle;         /* the slideshow picks pictures at random */
    bool own_accent;      /* accent replaces the accent color of the theme */
    uint32_t accent;
    bool accent_wallpaper; /* ACCENT=WALLPAPER: the accent comes from the wallpaper (vivid.h) */
    bool wall_accent_known; /* WALLACCENT=: the color Wallpaper.bin found in the wallpaper, if any */
    uint32_t wall_accent;
    bool shadows;         /* windows cast shadows */
    bool glass_terminal;  /* terminal windows are frosted glass over what is below them */
    bool large_cursor;    /* the pointer is twice as large */
    bool clock_12h;       /* the taskbar clock counts to 12 with AM and PM */
    uint8_t date_format;  /* DATE_* */
    char start_title[24]; /* the top line of the Start menu; empty: the version */
    char icon_set[16];    /* ICONSET=: a folder of /GUI/Icons whose icons come first (GUI_DEFAULT_ICONS
                             without the key); empty: none (ICONSET=NONE) */
    bool start_wide;      /* a wider Start menu */
    bool recent;          /* RECENT=OFF: files and programs opened are not remembered */
    bool saver_lock;      /* SAVERLOCK=ON: the screen saver locks the screen */
    bool quiet;           /* QUIET=ON (Do not disturb): notes go only into GUI_NOTICES_FILE */
    bool clip_history;    /* CLIPHISTORY=OFF: the compositor keeps no history of copied texts (Win+V) */
    bool single_click;    /* desktop icons open with one click */
    uint8_t terminal;     /* colors of console windows, below TERMINAL_SCHEMES */
    uint8_t screensaver;  /* SAVER_* */
    uint8_t saver_minutes; /* rest before the screen saver starts; one of gui_saver_minutes */
    uint8_t corners[4];   /* CORNER_* for top left, top right, bottom left and bottom right */
    bool desk_clock;      /* a large clock on the desktop */
    bool text_in_viewer;  /* text files open in Viewer instead of Notepad */
    bool pictures_in_paint; /* pictures open in Paint instead of Viewer */
    bool others_in_notepad; /* other files open in Notepad instead of Viewer */
    uint8_t panel_size;   /* PANEL_* for the taskbar */
    bool panel_flat;      /* TASKSTYLE=FLAT: one flat bar along the screen edge instead of floating parts */
    bool volume_icon;     /* a speaker next to the clock while a sound driver runs */
    bool battery_icon;    /* the battery next to them, when ACPI shows one */
    bool battery_off;     /* BATTERYOFF: shut down at 3 % on battery (off by default) */
    bool remote;          /* REMOTE: remote access from the local network (off by default) */
    bool hide_typing;     /* the pointer hides while keys type into a window */
    /* Liquid glass (README: Wygląd szkła) */
    uint8_t glass_quality; /* GUI_GLASS_AUTO, _FULL, _MEDIUM or _SIMPLE */
    uint8_t glass_bend;    /* refraction: 0 off to 3 strong (GUI_GLASS_LEVELS) */
    uint8_t glass_rainbow; /* dispersion: 0 off to 3 high */
    uint8_t glass_light;   /* the edge light: 0 off to 3 bright */
    uint8_t glass_tint;    /* 0 follows what is below, GLASS_TONE_LIGHT or GLASS_TONE_DARK */
    bool glass_reduce;     /* reduce transparency and motion */
    bool glass_stats;      /* the compositor writes its frame times to /GUI/GLASS.TXT */
    /* Liquid glass and blur (README: Wygląd szkła). GUI_GLASS_UNSET in a fine value: it
       follows the levels above (GLASSBEND, GLASSRAINBOW, GLASSLIGHT) */
    bool glass_lens;       /* LIQUIDGLASS=OFF: panels are frosted, without lenses */
    uint8_t glass_power;   /* GLASSPOWER= 0 to 100: the whole lens at once; 100 is the normal look */
    uint8_t glass_refract; /* GLASSREFRACT= how far the edge bends, percent of normal, 0 to 200 */
    uint8_t glass_bevel;   /* GLASSBEVEL= how wide the curved edge is, percent, 20 to 200 */
    uint8_t glass_disperse; /* GLASSDISPERSE= colors split at the edge, 0 to 100 (0 to 0.5) */
    uint8_t glass_shine;   /* GLASSSHINE= the light of the edge, percent, 0 to 200 */
    uint8_t glass_tinting; /* GLASSTINTING= saturation and tint, percent, 0 to 200 */
    bool blur;             /* BLUR=OFF: glass shows what is below sharp */
    uint8_t blur_radius;   /* BLURRADIUS= 1 to 12 pixels of a picture half as large */
    bool effects;          /* EFFECTS=OFF: solid panels, no glass and no blur; motion stays */
    uint16_t anim_speed;   /* ANIMATIONS=: percent of the normal speed, 0 turns animations off */
    bool show_fps;         /* FPS=ON: the compositor shows its frame rate and frame time */
    /* Accessibility (README: Ułatwienia dostępu) */
    uint16_t zoom;         /* ZOOM=: the magnifier at login, percent: 100 (off), 150, 200, 300 or 400 */
    bool zoom_smooth;      /* SMOOTHZOOM=OFF: magnified pixels stay square */
    uint8_t color_filter;  /* COLORFILTER=: GUI_FILTER_* over the whole screen */
    bool night_auto;       /* NIGHTLIGHT=ON: GUI_FILTER_WARM by itself in the evening, with no other filter */
    uint8_t night_from;    /* NIGHTFROM=: the hour it comes on (0-23, default 20) */
    uint8_t night_to;      /* NIGHTTO=: the hour it goes off (0-24, default 7); equal hours: never */
    uint8_t evening_theme; /* EVENINGTHEME=: the theme (place + 1) for the night light's hours; 0: none */
} gui_settings_t;
#define GUI_ZOOM_STEPS 5
extern const uint16_t gui_zoom_steps[GUI_ZOOM_STEPS]; /* 100 (off) to 400 percent */
#define GUI_FILTER_NONE 0
#define GUI_FILTER_INVERT 1
#define GUI_FILTER_GRAY 2
#define GUI_FILTER_WARM 3 /* night light: less blue and a little less green */
#define GUI_FILTERS 4
#define GUI_ANIM_SPEED_MAX 400
#define GUI_GLASS_UNSET 255
#define GUI_BLUR_MAX 12
#define GUI_GLASS_AUTO 0
#define GUI_GLASS_FULL 1
#define GUI_GLASS_MEDIUM 2
#define GUI_GLASS_SIMPLE 3
#define GUI_GLASS_LEVELS 4
/* Under GUI_GLASS_AUTO the compositor picks the quality from how long its frames take and
   tells every program (GUI_EVT_GLASS); GLASS_FULL until then. */
extern uint8_t gui_glass_level;

extern gui_settings_t gui_settings;
/* The wallpaper colors: the chosen ones, or the theme's. */
uint32_t wallpaper_top(void);
uint32_t wallpaper_bottom(void);
/* Themes from THEMES.CFG and screen sizes from MODES.CFG, 1 of each at least. */
#define THEME_LIMIT 16
#define RESOLUTION_LIMIT 8
extern gui_theme_t gui_themes[THEME_LIMIT];
extern unsigned gui_theme_count;
extern uint16_t gui_resolutions[RESOLUTION_LIMIT][2];
extern unsigned gui_resolution_count;
/* Reads the lists above and /GUI/SETUP.CFG; missing or unknown values keep their defaults. */
void settings_load(void);
/* The settings of a missing /GUI/SETUP.CFG, without changing gui_settings */
void settings_defaults(gui_settings_t *out);
/* The tone the compositor chose for this program's liquid glass (GUI_EVT_TONE): with
   GLASS_TONE_LIGHT or GLASS_TONE_DARK the colors of the taskbar and menus in theme are those of
   the Light or the Dark theme when the theme's own are the other way; 0 keeps them. */
/* The colors of the taskbar, Start and menus (TASKBARCOLORS=, README: Pasek zadań):
   THEME gives them the brightness of the theme's windows (a light theme, a light taskbar),
   WALLPAPER the tone of the picture below the glass (GUI_EVT_TONE), DARK always dark ones. */
#define GUI_BAR_THEME 0u
#define GUI_BAR_WALLPAPER 1u
#define GUI_BAR_DARK 2u
extern uint8_t gui_glass_tone;
void settings_tone(uint8_t tone);
/* WIDTHxHEIGHT of a size the screen takes. */
bool settings_mode(const char *text, uint16_t *width, uint16_t *height);
bool settings_save(void);
/* Whether the clock is in the night light's hours (NIGHTFROM to NIGHTTO), and whether
   EVENINGTHEME then gives another theme than the one theme now has; the compositor looks every
   half minute and sends GUI_EVT_SETTINGS when it does, so every program takes the new one. */
bool settings_night_hours(void);
bool settings_evening_changed(void);
/* Chooses the theme again from the settings and the clock */
void settings_choose_theme(void);
/* The height of the taskbar's window, which is the band of the screen edge it keeps for itself,
   the height of its rounded parts, and the size of its icons. */
int gui_panel_height(void);
int gui_panel_band(void);
int gui_panel_pill(void);
int gui_panel_icon(void);
/* The flat taskbar (TASKSTYLE=FLAT): one bar of glass on the screen edge, its parts as high as
   it is and no gap around them (gui_panel_gap is 0). Popups of the taskbar touch it and have
   square corners: gui_panel_popup_x and _y place them, gui_panel_popup_flags is
   WINDOW_ROUNDED only for the floating taskbar. */
bool gui_panel_flat(void);
int gui_panel_gap(void);
int gui_panel_popup_x(int screen_width, int anchor, int width);
int gui_panel_popup_y(int screen_height, int height);
uint32_t gui_panel_popup_flags(void);

typedef struct
{
    int x;
    int y;
    int w;
    int h;
} rect_t;

/* The parts of the taskbar in its window, which spans the screen width: the round Start
   button, the search and the clock part. The programs take the middle of the room between the
   search and the clock. gui_panel_top is where the window starts on the screen. */
int gui_panel_side(int screen_width);
void gui_panel_parts(int screen_width, rect_t *start, rect_t *search, rect_t *clock);
/* A part of the taskbar (gui_panel_parts) on the screen */
rect_t gui_panel_on_screen(int screen_height, rect_t part);
int gui_panel_top(int screen_height);

/* Rows of a list or text view; grab is the thumb offset while it is dragged, otherwise -1. */
typedef struct
{
    int total;
    int visible;
    int first;
    int grab;
} scroll_t;

typedef struct
{
    void (*paint)(void); /* draws the whole content; drawing is clipped to the changed area */
    void (*key)(uint8_t key, uint8_t mods);
    void (*press)(int x, int y, bool twice);
    void (*drag)(int x, int y); /* pointer moves with the left button held */
    void (*release)(int x, int y);
    void (*move)(int x, int y); /* pointer moves over the window, no button held */
    void (*leave)(void);
    void (*wheel)(int steps);       /* positive scrolls down */
    void (*context)(int x, int y);  /* right button */
    void (*middle)(int x, int y);   /* middle button */
    void (*close)(void);            /* close button; without a handler the program ends */
    void (*menu)(void);             /* Win key, for panels */
    void (*windows)(const gui_entry_t *entries, unsigned count, unsigned popups); /* panels */
    void (*resize)(void);           /* the window has a new size; all of it is repainted */
    void (*focus)(bool focused);
    void (*drop)(const gui_drop_t *drop);
    void (*drag_over)(int x, int y); /* items are dragged over the window; -1, -1 when they leave */
    void (*drag_end)(const gui_drag_end_t *end);
    void (*settings)(void); /* SETUP.CFG changed; the new theme is loaded and all is repainted */
    void (*files)(const char *folder);
    void (*clipboard)(const gui_clip_t *clip);
    void (*child)(uint32_t pid, int32_t code); /* a SPAWN_NOTIFY child ended */
    void (*message)(uint32_t sender, const void *data, uint32_t size); /* anything else */
    void (*tick)(uint32_t now);
    uint32_t tick_ms; /* 0: no ticks */
    /* Text typed at once (UTF-8), such as an emoji from the panel; without a handler its ASCII
       characters come to key. */
    void (*text)(const char *text);
    /* A menu title in the title capsule was chosen: open that menu's items at x, y */
    void (*app_menu)(int index, int x, int y);
} gui_handlers_t;

typedef struct
{
    const char *title;
    int width; /* content size */
    int height;
    int min_width; /* 0: a third of the size */
    int min_height;
    uint32_t role;
    uint32_t flags;
    int32_t x; /* GUI_PLACE, or the frame position; popups: relative to the parent content */
    int32_t y;
    uint32_t parent;
    const char *program; /* whose icon the window shows; 0: this program */
} gui_spec_t;

bool rect_contains(const rect_t *rect, int x, int y);
rect_t rect_union(const rect_t *a, const rect_t *b);
rect_t rect_intersection(const rect_t *a, const rect_t *b);

/* For the compositor: begin starts a saver for the screen size, step moves it on and tells which
   part changed and how many milliseconds the next frame waits, draw paints that part. */
void screensaver_begin(int kind, int width, int height, uint32_t seed);
uint32_t screensaver_step(rect_t *changed);
void screensaver_draw(const rect_t *clip);

/* Connects to the compositor, loads the font and settings; prints why it failed. */
bool gui_connect(void);
/* Before gui_open: the window goes to the program host instead of the compositor, which then
   speaks the compositor's protocol for it, as a browser shows a frame of a page made by another
   process. Messages from host with types from GUI_EMBED_FIRST on go to the message handler. */
#define GUI_EMBED_FIRST 0x400u
void gui_embed(uint32_t host);
/* Opens the program's main window. Prints why it failed. */
bool gui_open(const gui_spec_t *spec);
uint32_t gui_window(void);
uint32_t gui_compositor(void);
void gui_set_title(const char *title);
/* Runs until the window is closed, gui_quit is called or the desktop ends. */
void gui_run(const gui_handlers_t *handlers);
void gui_quit(void);
/* Handles a message as gui_run would: for messages a program took out of the queue itself
   (net_other_message keeps them while a network call waits). */
void gui_dispatch(const void *message, uint32_t size, uint32_t sender);
/* Another time between ticks for the running gui_run, which had some */
void gui_set_tick(uint32_t ms);
void gui_refresh(void);
void gui_refresh_area(int x, int y, int w, int h);
void gui_refresh_rect(const rect_t *area);
int gui_width(void);
int gui_height(void);
/* KEY_MOD_* bits of the last key or mouse event. */
uint8_t gui_mods(void);
/* MOUSE_* bits held at the last mouse event of the main window. */
uint8_t gui_buttons(void);
/* A second window beside the main one, such as the folder menu of Start: usually a popup with
   the main window as its parent. It takes its own events with its own handlers while the main
   window keeps working, and its paint handler draws in its own coordinates. Opening another
   closes it; it closes with the main window. */
bool gui_child_open(const gui_spec_t *spec, const gui_handlers_t *handlers);
void gui_child_close(void);
/* Moves or resizes the second window; x and y are on the screen. */
void gui_child_geometry(int32_t x, int32_t y, int width, int height);
bool gui_child_shown(void);
void gui_child_refresh(void);
void gui_child_refresh_rect(const rect_t *area);
bool gui_send(const void *message, uint32_t size);
void gui_command(uint32_t window, uint32_t command);
/* Moves or resizes the program's own window; x and y may be GUI_PLACE to keep the place. */
void gui_geometry(int32_t x, int32_t y, int width, int height);
/* The main window over the whole screen without its frame, or back (WINDOW_FULLSCREEN) */
void gui_fullscreen(bool on);
void gui_drag(uint32_t kind, uint32_t count, const char *label, const char *data);
void gui_notify_files(const char *folder);
/* Keeps a message that came while the program waited for another reply, e.g. of the sound
   driver, for the main loop; a sound_other_t of sound/client.h. */
void gui_defer(uint32_t sender, const void *message, uint32_t size);
void gui_notify_settings(void);
/* While a video plays: the screens stay lit and no screen saver starts (POWER_AWAKE, asked at
   most every 20 s however often this is called) */
void gui_keep_awake(void);
/* Shows the chosen screen saver at once; moving the mouse or a key ends it. */
void gui_screensaver(void);
void gui_lock(void); /* the lock screen (Win+L) */
/* A notification at the corner of the screen (title and text are translated with tr); a click on
   it opens path (gui_open_path), which may be 0. Do not disturb keeps it in the list only. */
void gui_notify(const char *title, const char *text, const char *path);
/* Shows a label above an area of the window (below it near the top of the screen), or hides
   it when text is 0 or empty. */
void gui_tooltip(const rect_t *area, const char *text);
void gui_clip_set(uint32_t mode, uint32_t kind, uint32_t count, const char *data);
void gui_clip_request(void);

/* Menus and dialogs open above the main window and return when they close. */
#define MENU_DISABLED 0x01u
#define MENU_SEPARATOR 0x02u /* a line before the item */
#define MENU_CHECKED 0x04u

typedef struct
{
    const char *label;
    uint8_t flags;
} gui_menu_item_t;

/* x and y are in window coordinates; returns the chosen item or -1. */
int gui_menu(int x, int y, const gui_menu_item_t *items, unsigned count);
/* After gui_menu returns -1: -1 or 1 when the Left or Right key left the menu, else 0 */
extern int gui_menu_step;
/* The menus of the window live in its title capsule, which the compositor draws: the program
   names them (up to GUI_MENU_LIMIT), says which one is open, and asks for one when its keys
   (F10, Alt+letter) open it. A chosen title comes to handlers.app_menu. ui_menubar does all
   of this. */
void gui_set_menus(const char *const *titles, unsigned count);
void gui_menu_opened(int index); /* -1: none */
void gui_menu_ask(int index);
bool gui_prompt(const char *title, const char *label, char *text, unsigned capacity);
/* The same for a password: the field shows stars */
bool gui_prompt_secret(const char *title, const char *label, char *text, unsigned capacity);
bool gui_confirm(const char *title, const char *text);
/* Like gui_confirm, but answers No by itself after the given number of seconds. */
bool gui_confirm_timed(const char *title, const char *text, unsigned seconds);
void gui_alert(const char *title, const char *text);

/* Starts a program the way the desktop does, with an optional argument; returns its PID or
   a PROCESS_* error. Programs without windows get a console window. */
int32_t gui_launch(const char *path, const char *argument);
/* Opens anything: programs start, folders open in Files, shortcuts follow their target and
   other files open in the Viewer. */
int32_t gui_open_path(const char *path);
const char *gui_error_text(int32_t error);

/* Motion and the animation engine: motion.h */
static inline rect_t motion_rect(rect_t from, rect_t to, unsigned amount)
{
    int a = (int)amount;
    return (rect_t){from.x + (to.x - from.x) * a / 256, from.y + (to.y - from.y) * a / 256,
                    from.w + (to.w - from.w) * a / 256, from.h + (to.h - from.h) * a / 256};
}
/* step is called about every 16 ms from gui_run until it returns false (up to four steps at
   once; giving one again while it runs keeps it). The SDK widgets use it, and programs may. */
void gui_animate(bool (*step)(uint32_t now));

void gfx_set_clip(const rect_t *clip);
/* Sends the next gfx_* calls into a picture of the program, such as text put on a drawing;
   drawing the window binds the window again. */
void gfx_draw_into(uint32_t *picture, int picture_width, int picture_height);
/* The clip in force, so that a part of the drawing can be clipped further and then put back. */
rect_t gfx_get_clip(void);
/* The pixels the gfx_* calls draw into now (the window, or a picture), and their size */
uint32_t *gfx_target(int *width, int *height);
bool gfx_visible(const rect_t *rect);
void gfx_fill(int x, int y, int w, int h, uint32_t color);
void gfx_frame(int x, int y, int w, int h, uint32_t color);
void gfx_gradient(int x, int y, int w, int h, uint32_t top, uint32_t bottom);
/* Halves the brightness of what is drawn there, or blends it towards a color. */
void gfx_shade(int x, int y, int w, int h);
void gfx_blend(int x, int y, int w, int h, uint32_t color, unsigned alpha);
/* Text is UTF-8; a byte that starts no valid sequence is a character of code page 437. Each
   character takes one 8x16 cell, an emoji (also a sequence such as a family) or a wide Chinese,
   Japanese or Korean character two. count is in
   bytes and widths in cells. */
enum
{
    TEXT_VGA,   /* glyph: a character of the VGA font */
    TEXT_CELL,  /* glyph: a cell of GLYPHS.DAT */
    TEXT_EMOJI, /* glyph: a 16x16 picture of GLYPHS.DAT */
    TEXT_WIDE,  /* glyph: a 16x16 cell of GLYPHS.DAT */
    TEXT_NONE,  /* invisible, such as U+200B */
    TEXT_SANS   /* glyph: a character of Inter in GLYPHS.DAT, with its own width */
};
typedef struct
{
    uint32_t code;  /* the first code point; 0 for a code page 437 byte */
    uint32_t glyph;
    uint8_t kind;   /* TEXT_* */
    uint8_t cells;  /* 0, 1 or 2 cells of monospaced text */
    uint8_t size;   /* bytes */
    uint8_t width;  /* pixels in the font chosen with gfx_font */
} text_char_t;
/* The font of the gfx_text* calls: Inter at 13 pixels (the default), its SemiBold, or the
   monospaced cells (JetBrains Mono, 8x16) of consoles and editors. Returns the one before. */
enum
{
    GFX_FONT_SANS,
    GFX_FONT_BOLD,
    GFX_FONT_MONO
};
int gfx_font(int mode);
/* Widths in pixels in the chosen font: of count bytes of text; how many bytes fit in width;
   the boundary between characters nearest to x pixels from the start. */
int text_width_count(const char *text, unsigned count);
unsigned text_bytes_of_width(const char *text, unsigned count, int width);
unsigned text_bytes_near(const char *text, unsigned count, int x);
/* The character at text, from at most count bytes; returns its size in bytes. */
unsigned text_char(const char *text, unsigned count, text_char_t *c);
unsigned text_cells(const char *text, unsigned count);
/* The code point of a character of the VGA font (code page 437) */
uint32_t text_vga_code(uint8_t index);
/* Writes a code point as UTF-8 and a zero after it; returns where the zero is */
char *text_append_utf8(char *end, uint32_t code);
/* How many bytes of text fill at most cells cells, ending between characters */
unsigned text_bytes_of_cells(const char *text, unsigned count, unsigned cells);
/* Where the character before or after the one at byte at starts */
unsigned text_previous(const char *text, unsigned at);
unsigned text_next(const char *text, unsigned at);
/* The shared glyphs of the compositor: the id from GUI_EVT_CREATED, or the compositor's own */
void gfx_glyphs(uint32_t shm);
void gfx_glyphs_at(const uint8_t *data, uint32_t size);
int gfx_char(int x, int y, const text_char_t *c, uint32_t color);
/* A glyph of the VGA font by its number, as Charmap shows them */
void gfx_glyph(int x, int y, uint8_t index, uint32_t color);
int gfx_text(int x, int y, const char *text, uint32_t color);
int gfx_text_count(int x, int y, const char *text, unsigned count, uint32_t color);
/* Draws text in at most width pixels, ending with "..." when it is cut. */
int gfx_text_fit(int x, int y, const char *text, int width, uint32_t color);
/* Breaks text at spaces into lines of at most fit pixels: gives the length in bytes of the
   first line and returns where the next one starts. */
const char *text_wrap(const char *text, unsigned fit, unsigned *length);
/* Draws text in lines at most width pixels wide and returns how many there are;
   gfx_text_lines only counts them. */
int gfx_text_wrap(int x, int y, const char *text, int width, int line_height, uint32_t color);
int gfx_text_lines(const char *text, int width);
void gfx_text_scaled(int x, int y, const char *text, int scale, uint32_t color);
int gfx_text_width(const char *text);
/* Copies pixels; the source has stride pixels per row. */
void gfx_blit(int x, int y, const uint32_t *pixels, int w, int h, int stride);
/* Draws a 32x32 app icon, or 16x16 when small; dimmed icons belong to programs that cannot
   start here. */
void gfx_icon(int x, int y, const app_info_t *info, bool dimmed);
void gfx_icon_small(int x, int y, const app_info_t *info, bool dimmed);
/* An icon of any size: shrunk icons mix the pixels they cover and edges are blended. */
void gfx_icon_sized(int x, int y, const app_info_t *info, int size, bool dimmed);
/* Pixels 0xAARRGGBB with straight alpha, laid over what is there; alpha 255 keeps theirs */
void gfx_argb(int x, int y, const uint32_t *argb, int w, int h, unsigned alpha);
/* The colour icon of a program (by its name) or a file kind ("TFOLDER") from NAME.SIC of the
   chosen icon set (README: Zestawy ikon), size pixels wide; false when the set has none, and
   the caller draws its own. gfx_icon and gfx_file_icon ask it first. */
bool gui_color_icon(int x, int y, const char *name, int size, bool dimmed);
bool gui_color_icon_file(int x, int y, const char *file, int size, bool dimmed);
/* How far a rounded corner of this radius is cut in on its row-th row from the edge. */
int gfx_round_inset(int radius, int row);
/* A box with rounded corners and a one-pixel edge. */
void gfx_round_box(int x, int y, int w, int h, int radius, uint32_t fill, uint32_t edge);
/* Smooth shapes, mixed by how much of each pixel they cover, laid over what is there with
   alpha 0 to 255; they also work on surfaces with a clear byte (PANEL_CLEAR). A box, the one
   pixel wide line just inside its edge, and a shadow fading out over spread pixels. */
void gfx_soft_round(int x, int y, int w, int h, int radius, uint32_t color, unsigned alpha);
void gfx_soft_edge(int x, int y, int w, int h, int radius, uint32_t color, unsigned alpha);
/* A smooth line between two points given in 1/16 pixels, thick 1/16 pixels, flat ends */
void gfx_soft_line(int x0, int y0, int x1, int y1, int thick, uint32_t color, unsigned alpha);
void gfx_soft_shadow(int x, int y, int w, int h, int radius, int spread, unsigned alpha);
/* Rounded boxes melted into one where they come within smoothing pixels (liquid groups) */
void gfx_soft_blob(const rect_t *boxes, const int *radii, int count, int smoothing, uint32_t color, unsigned alpha);
/* The same for a box drawn over it right after, which hides the shadow inside it: those pixels
   are left out (much faster for windows). */
/* Frosted glass: a rounded box over what is drawn already, which shows through blurred and
   tinted with the window color, with a soft shadow and a thin light edge. Parts drawn so are
   named with gui_set_glass, so that a change near them draws them again whole. */
void gfx_glass(int x, int y, int w, int h, int radius);
/* Liquid glass over what is drawn already (README: Wygląd szkła): a lens that bends it at the
   edge, tinted with tint by amount (0 to 256), with the light of the edge. Large parts
   (GFX_LENS_LARGE) get the wide band of panels, the rest the thin one of buttons. Returns false
   when the quality is Simple or transparency is reduced, and the caller draws plain glass. */
#define GFX_LENS_LARGE 0x01u
/* clear glass: no contrast layer (the tint stays as given even over a busy backdrop), for
   lenses that keep the text on them readable in their own way */
#define GFX_LENS_CLEAR 0x02u
/* held down by amount (0 to 256): the lens bulges under the pointer */
#define GFX_LENS_PRESS(amount) (((unsigned)(amount) & 511u) << 8)
bool gfx_lens(int x, int y, int w, int h, int radius, uint32_t tint, unsigned amount, unsigned flags);
/* Where the pointer is over the main window, for the light of lenses (the library tells it) */
void gfx_lens_pointer(int x, int y, bool inside);

/* Draw lists (draw_list.h, README: Grafika na GPU). gfx_record makes the drawing calls above
   write commands into list instead of pixels; the target, clip and font still change at once.
   When the list is full, at gfx_record_barrier and when recording stops (gfx_record with 0),
   what was recorded goes to flush, or with flush 0 is drawn by gfx_replay. Code that writes
   pixels of the target itself, or changes pixels a command may point at, calls
   gfx_record_barrier first. Pixels of gfx_argb and gfx_blit are copied into the list unless
   they lie in memory given to gfx_record_stable (until gfx_record_unstable). gfx_replay draws
   a list with the processor, pixel for pixel as the calls would have. gfx_direct_draws counts
   calls that were drawn at once because the list could not hold them. */
void gfx_record(draw_list_t *list, void (*flush)(draw_list_t *list));
bool gfx_recording(void);
void gfx_record_barrier(void);
void gfx_record_stable(const void *start, uint32_t bytes);
void gfx_record_unstable(const void *start);
void gfx_replay(const draw_list_t *list);
uint32_t gfx_direct_draws(void);

/* The GPU (gpu_draw.h, README: Grafika na GPU). Shared memory given to gfx_gpu_surface (its
   mapped start, size and shm id) may be drawn by the GPU: gfx_fill and gfx_blit of at least
   4096 visible pixels whose target (and source) lie in it go to the kernel when gfx_gpu()
   says the GPU draws for programs and is faster at them than the processor (GPU_INFO), and
   are in memory when they return. gfx_stretch draws
   source (sw x sh, rows of stride pixels) stretched over w x h at alpha (255: copied), only
   with the GPU: false means the caller draws it. gfx_gpu_draws counts what the GPU drew. */
void gfx_gpu_surface(const void *start, uint32_t bytes, uint32_t shm);
void gfx_gpu_forget(const void *start);
bool gfx_gpu(void);
uint32_t gfx_gpu_draws(void);
bool gfx_stretch(int x, int y, int w, int h, const uint32_t *source, int sw, int sh, int stride, unsigned alpha,
                 bool linear);
/* Lower down: gfx_gpu_caps is info[3] of GPU_INFO (GPU_FASTER_*, GPU_HAS_*, GPU_EVERYTHING; 0
   without the GPU); gfx_gpu_source makes a surface of a picture in such memory (false when it
   is not); gfx_gpu_draw draws count rectangles (with their sources and clips) into target, w x h
   with rows of stride pixels, and is true when the GPU drew them.
   gfx_gpu_choice_t picks the GPU or the processor for one kind of work by measuring both on
   this computer: gfx_gpu_choose says which to use now (by turns at first; always the GPU
   with GPU_EVERYTHING), gfx_gpu_measured takes the cycles (gfx_cycles) and pixels of what
   was done; after 16 of each the faster stays, and the system log says so with name. */
uint32_t gfx_gpu_caps(void);
/* gfx_stretch_opaque: a picture of alpha 255 in such memory stretched bilinearly over w x h by
   the GPU into a window, whose clear bytes stay (G7, video); false: the caller draws it */
bool gfx_stretch_opaque(int x, int y, int w, int h, const uint32_t *source, int sw, int sh, int stride);
bool gfx_gpu_source(const uint32_t *start, int w, int h, int stride, gpu_surface_t *out);
bool gfx_gpu_draw(uint32_t *target, int w, int h, int stride, const gpu_op_t *ops, int count);
/* One lens (gpu_draw.h GPU_LENS, its surfaces filled in): true when the GPU drew it */
bool gfx_gpu_lens(const gpu_lens_t *lens);
typedef struct
{
    const char *name;
    uint64_t cycles[2], pixels[2]; /* [0] the processor, [1] the GPU */
    uint32_t tries[2];
    bool decided, gpu;
} gfx_gpu_choice_t;
uint64_t gfx_cycles(void);
/* Runs of one translucency (alpha bytes 1 to 254) of at least min_run pixels in the rows of
   part, the pixel (x, y) at pixels[(y - origin_y) * stride + x - origin_x], none inside a skip
   rectangle: rows[y - part.y] gets the runs of each row (up to GFX_ROW_RUNS), and out the
   rectangles of equal runs in consecutive rows, each once, with its alpha byte (false from out
   stops it, and then the result is false). The compositor frosts glass this way with the GPU. */
#define GFX_ROW_RUNS 4
typedef struct
{
    int16_t from[GFX_ROW_RUNS], to[GFX_ROW_RUNS];
    uint8_t count;
} gfx_row_runs_t;
typedef bool (*gfx_run_fn)(void *context, rect_t box, uint32_t alpha_byte);
bool gfx_alpha_runs(const uint32_t *pixels, int stride, rect_t part, int origin_x, int origin_y, int min_run,
                    const rect_t *skip, int skip_count, gfx_row_runs_t *rows, gfx_run_fn out, void *context);
bool gfx_gpu_choose(const gfx_gpu_choice_t *choice);
/* Glass on the processor: w x h of source (rows of stride) at half size into small_w x small_h
   (each pixel the average of four, the edge repeated, alpha 0); a box blur of radius 1..12
   along count pixels step apart in lines line_step apart, or down the columns of a picture */
void gfx_halve(const uint32_t *source, int stride, int w, int h, uint32_t *out, int small_w, int small_h);
void gfx_blur_pass(const uint32_t *from, uint32_t *to, int count, int lines, int step, int line_step, int radius);
void gfx_blur_columns(const uint32_t *from, uint32_t *to, int width, int height, int radius);
void gfx_gpu_measured(gfx_gpu_choice_t *choice, bool gpu, uint64_t cycles, uint64_t pixels);
#define GUI_GLASS_LIMIT 8
#define GUI_GLASS_MARGIN 12 /* what the blur and the shadow of glass reach around it */
void gui_set_glass(const rect_t *areas, int count);
/* Liquid glass for panels and glass windows (WINDOW_GLASS): while the window is painted, each
   rounded part of glass is named here (content coordinates; color and glass: the color of its
   bare glass and how solid it is drawn, 255 minus the clear byte; flags GUI_LENS_*, press 0 to
   255); after the paint the
   compositor gets the list when it changed and draws those parts as lenses. A paint that
   names none takes them away. */
void gui_lens_add(int x, int y, int w, int h, int radius, uint32_t color, unsigned glass, unsigned flags, unsigned press);
/* WINDOW_FULL: how much of the middle of the top row the program draws in (GUI_REQ_CENTER) */
void gui_set_center(int half);
/* A popup of the taskbar names the button it opens from (screen coordinates), right after
   gui_open: it grows out of it (README: Animacje) */
void gui_set_anchor(rect_t button);
/* The WINDOW_* flags the main window was opened with */
uint32_t gui_flags(void);
void gfx_soft_shadow_behind(int x, int y, int w, int h, int radius, int spread, unsigned alpha);
/* How much of pixel (px, py) the rounded box covers: 0 to 256. */
unsigned gfx_soft_cover(int px, int py, int x, int y, int w, int h, int radius);

void draw_button(int x, int y, int w, int h, const char *label);
void draw_button_state(int x, int y, int w, int h, const char *label, bool hover, bool focused);
void draw_field(int x, int y, int w, int h, const char *text, bool caret);
void draw_check(int x, int y, const char *label, bool checked, bool radio);
void scroll_clamp(scroll_t *scroll);
bool scroll_by(scroll_t *scroll, int rows);
void scroll_reveal(scroll_t *scroll, int row);
void scroll_draw(const scroll_t *scroll, int x, int y, int height);
bool scroll_press(scroll_t *scroll, int y, int height);
bool scroll_drag(scroll_t *scroll, int y, int height);

/* Byte copies from memory.c. */
void *memcpy(void *target, const void *source, size_t count);
void *memmove(void *target, const void *source, size_t count);
void *memset(void *target, int value, size_t count);

unsigned text_length(const char *text);
void text_copy(char *target, const char *source, unsigned capacity);
/* The same, but cut between characters (and emoji sequences) when the text does not fit */
void text_copy_whole(char *target, const char *source, unsigned capacity);
bool text_same(const char *a, const char *b);
bool text_same_nocase(const char *a, const char *b);
int text_compare(const char *a, const char *b);
int text_compare_nocase(const char *a, const char *b);
char *text_append(char *target, const char *source);
char *text_append_number(char *target, uint32_t value);
char *text_append_two_digits(char *target, unsigned value);
char *text_append_size(char *target, uint32_t bytes);
bool text_parse_number(const char *text, uint32_t *value);
char *text_append_hex(char *target, uint32_t value, unsigned digits);
bool text_parse_hex(const char *text, uint32_t *value);
bool text_starts_with(const char *text, const char *prefix);
char text_upper(char c);
const char *text_fs_error(fat32_result_t result);
/* Calls line with each line of a text file, without its end and cut to 255 characters; false
   when the file cannot be read. */
bool text_file_lines(const char *path, void (*line)(char *text));
/* Adds a line to the system log (/SYSTEM/LOG.TXT, the log command): data files that are
   missing or broken say so there, and the program goes on with its defaults. Up to three
   parts are joined, so a path and a line number need no buffer. */
void gui_log(const char *first, const char *second, const char *third);
/* text_file_lines for a data file of the system: a missing file goes to the log ("the defaults
   are used"); gui_data_problem logs a line the reader does not understand, with its number. */
bool gui_data_lines(const char *path, void (*line)(char *text));
void gui_data_problem(const char *path, const char *problem);
/* The number of the line text_file_lines gives at the moment, from 1 */
extern unsigned text_line_number;

/* Win shortcuts (shortcuts.c): /GUI/KEYS.CFG over the built-in table */
enum
{
    SHORTCUT_NOTHING,
    SHORTCUT_DESKTOP,
    SHORTCUT_LOCK,
    SHORTCUT_FILES,
    SHORTCUT_RUN,
    SHORTCUT_EMOJI,
    SHORTCUT_CLIPBOARD,
    SHORTCUT_SEARCH,
    SHORTCUT_SCREEN,
    SHORTCUT_WINDOW_SHOT,
    SHORTCUT_START,
    SHORTCUT_TASKS,
    SHORTCUT_SETUP,
    SHORTCUT_TERMINAL,
    SHORTCUT_BROWSER,
    SHORTCUT_RECORD,
    SHORTCUT_ZOOM_IN,  /* the magnifier: more */
    SHORTCUT_ZOOM_OUT, /* less, and off at 100% */
    SHORTCUT_PROGRAM, /* program holds the path and the arguments */
    SHORTCUT_KINDS
};
#define SHORTCUT_LIMIT 32

typedef struct
{
    char key;     /* a-z or . ; , / - ' [ ] = */
    uint8_t mods; /* KEY_MOD_SHIFT, KEY_MOD_ALT */
    uint8_t action;
    char program[96];
} gui_shortcut_t;

extern gui_shortcut_t gui_shortcuts[SHORTCUT_LIMIT];
extern unsigned gui_shortcut_count;
extern const char *const gui_shortcut_words[SHORTCUT_KINDS]; /* in the file: desktop, lock... */
extern const char *const gui_shortcut_names[SHORTCUT_KINDS]; /* for people: Show the desktop... */
void shortcuts_defaults(void);
void shortcuts_load(void);
bool shortcuts_save(void);
bool shortcut_key_allowed(char key);
void shortcut_name(const gui_shortcut_t *shortcut, char *out); /* Win+Shift+S */
/* The shortcut of Win with key and mods (Shift, Alt), or 0 */
const gui_shortcut_t *shortcut_find(char key, uint8_t mods);

/* Screen recordings (svr.c, README: Nagrywanie ekranu) */
#define SVR_HEADER 32u
#define SVR_FRAME_MS 100u              /* ten frames a second */
#define SVR_LIMIT (6u * 1024u * 1024u) /* the largest file */
typedef struct
{
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t frames;
    uint32_t length_ms;
} svr_info_t;
/* The changes from before (0: none, all pixels) to now; 0 when capacity is too small */
uint32_t svr_encode(const uint32_t *before, const uint32_t *now, uint32_t pixels, uint8_t *out, uint32_t capacity);
/* Applies a frame's changes to frame; false when they do not fit pixels */
bool svr_decode(const uint8_t *data, uint32_t size, uint32_t *frame, uint32_t pixels);
bool svr_header(const uint8_t *data, uint32_t size, svr_info_t *info);
uint32_t svr_get32(const uint8_t *p);
void svr_put32(uint8_t *p, uint32_t value);
/* Starts or stops recording the screen (/GUI/Core programs); whether a recording runs */
void gui_record(void);
bool gui_recording(void);

/* System sounds (sounds.c): /GUI/SOUNDS.CFG over the built-in choices, off by default */
enum
{
    GUI_SOUND_START,
    GUI_SOUND_LOCK,
    GUI_SOUND_UNLOCK,
    GUI_SOUND_NOTIFICATION,
    GUI_SOUND_ERROR,
    GUI_SOUND_SCREENSHOT,
    GUI_SOUND_EVENTS
};

typedef struct
{
    bool on;
    uint8_t volume;                    /* 0..100 */
    char file[GUI_SOUND_EVENTS][64];   /* a name in /GUI/Sounds, a whole path, or empty */
} gui_sounds_t;

extern gui_sounds_t gui_sounds;
extern const char *const gui_sound_events[GUI_SOUND_EVENTS];      /* in the file: start, lock... */
extern const char *const gui_sound_event_names[GUI_SOUND_EVENTS]; /* for people */
void sounds_defaults(void);
void sounds_load(void);
bool sounds_save(void);
int sound_event_index(const char *name);               /* -1 when there is no such event */
bool sound_event_path(unsigned event, char *path);     /* false: the event is silent */
/* The next word of a line, ended in place; cursor moves past it. "" at the end. */
char *text_word(char **cursor);
/* Names of months (1 to 12) and week days (0 is Sunday) from DATES.CFG, brief ones for narrow
   places. Without the file the brief English names stand in for both. */
const char *gui_month_name(unsigned month, bool brief);
const char *gui_day_name(unsigned day, bool brief);
/* The time (24 or 12 hours; AM or PM in suffix) and the day, as the clocks show them */
bool gui_clock_texts(char *time_text, char *suffix, char *date_text);
/* The arguments after the program name in the command line. */
const char *text_arguments(void);

/* Programs in /GUI/Apps, sorted by name, for the desktop and the Start menu. */
#define GUI_PROGRAM_LIMIT 32u

typedef struct
{
    char path[48];
    bool runs; /* SYB4 at app level, so the desktop can start it */
    app_info_t info;
} gui_program_t;

unsigned gui_programs(gui_program_t *list, unsigned capacity);
/* Reads a program's name and icon; false when it cannot start from the desktop. */
bool gui_program_info(const char *path, app_info_t *info);
/* Icon of programs without their own. */
/* The icon of programs without their own, from /GUI/Icons/PROGRAM.ICN; empty without it. */
const app_info_t *gui_default_icon(void);

/* Paths and files. Names may be long (up to 255 characters, any case, spaces and longer types
   such as .jpeg); a path holds up to 1023 bytes. */
#define PATH_CAPACITY 1024u
/* What was opened last (README: Start): gui_open_path notes every file, folder and program it
   opens in /GUI/RECENT.CFG, the newest first, unless Setup turned it off; Start shows them */
#define GUI_RECENT_FILE "/GUI/RECENT.CFG"
#define GUI_RECENT_BYTES 4096u
void gui_recent_note(const char *path);
/* Up to limit paths (each capacity bytes) of things that still exist, the newest first */
unsigned gui_recent(char *paths, unsigned capacity, unsigned limit);
void gui_recent_clear(void);
/* The last notes of the desktop, newest first: "HH:MM<TAB>title<TAB>text" lines, written by the
   compositor and shown by quick settings (/GUI/Core/Quick.bin) */
#define GUI_NOTICES_FILE "/GUI/NOTICES.TXT"
#define GUI_NOTICES_BYTES 2048u
#define GUI_NOTICES_KEPT 12u

enum
{
    KIND_FILE,
    KIND_FOLDER,
    KIND_PROGRAM,
    KIND_LINK,
    KIND_TEXT,
    KIND_IMAGE
};

const char *path_name(const char *path);
void path_parent(char *path);
bool path_child(char *target, const char *folder, const char *name);
bool path_inside(const char *path, const char *folder);
/* Resolves input against the folder base: ".", ".." and relative names; names keep their
   spelling (the file systems find them in any case). */
bool path_normalize(const char *base, const char *input, char *output);
/* Writes path (an absolute plain path in capacity bytes) as its names are spelled on the
   disk, also for the old 8.3 names of system files: "/PICTURES/WALLPAPR/AURORA.BMP" becomes
   "/Pictures/Wallpapers/Aurora.bmp". Names it does not find stay; a longer result is dropped. */
void path_spelling(char *path, unsigned capacity);
int file_kind(const char *name, bool directory);
const char *file_kind_text(int kind);
/* Icons of the text files in /GUI/Icons: found gets each one with its colors and rows. */
#define GUI_ICONS_FOLDER "/GUI/Icons/"
#define GUI_DEFAULT_ICONS "Color" /* the colour icons of icons/ (tools/make_sic.py) */
/* The wallpaper and theme of a desktop nobody chose a look for: what the welcome offers first */
#define GUI_DEFAULT_WALLPAPER "/Pictures/Wallpapers/Silk.jpg"
#define GUI_DEFAULT_THEME "Light"
#define GUI_ICON_LIMIT 32
typedef struct
{
    char name[16];
    char keys[16]; /* the characters of colors[] in the rows */
    uint32_t colors[16];
    unsigned key_count;
    char rows[GUI_ICON_LIMIT][GUI_ICON_LIMIT] __attribute__((nonstring)); /* padded with spaces */
    unsigned size; /* rows */
} gui_icon_text_t;
bool gui_icon_file(const char *path, void (*found)(const gui_icon_text_t *icon));
/* /GUI/Icons/SET/file when the chosen icon set has it, else /GUI/Icons/file */
void gui_icon_path(char *path, const char *file);
/* Draws an icon of the text files size pixels wide, scaled from its own size when it differs */
void gui_icon_draw(int x, int y, const gui_icon_text_t *icon, int size);
/* Whether a file is a web page by TYPES.CFG, which the Browser opens. */
bool file_web_page(const char *name);
/* Sound and video (MEDIA= of /GUI/TYPES.CFG): the Player opens them */
bool file_media(const char *name);
void gfx_file_icon(int x, int y, int kind, bool small);
/* A free name in the folder made from the wanted one: it keeps its spelling, and when the
   name is used it gets " (2)", " (3)"... before its type. name holds NAME_CAPACITY bytes. */
#define NAME_CAPACITY 256u
bool file_free_long_name(const char *folder, const char *wanted, char *name);
/* Whether a name is a plain upper case 8.3 name */
bool file_short_name(const char *name);
/* Whether a file or folder may have this name: 1 to 255 bytes, no control characters and none
   of " * / : < > ? \ |, not "." or "..", no space or dot at its end. */
bool file_name_valid(const char *name);
/* A folder entry with its long name */
typedef struct
{
    char name[NAME_CAPACITY];
    uint32_t size; /* 0xFFFFFFFF for files of 4 GiB or more */
    bool directory;
} file_entry_t;
/* Visits the entries of a folder with their long names, without "." and ".." and without the
   other volumes that show in the root. visit may not list folders itself. */
fat32_result_t file_list(const char *folder, void (*visit)(const file_entry_t *entry));
/* Moves or copies into the folder, taking a free name when the wanted one is used. Folders are
   copied with everything inside. */
fat32_result_t file_transfer(const char *source, const char *folder, bool copy, char *final_path);
fat32_result_t file_remove_tree(const char *path);
bool file_exists(const char *path, bool *directory);

typedef struct
{
    char name[GUI_TITLE_CAPACITY];
    char target[PATH_CAPACITY];
    char args[96];
} gui_link_t;

bool link_read(const char *path, gui_link_t *link);
bool link_write(const char *path, const gui_link_t *link);
/* Writes a shortcut in the folder named after the target; final_path gets its path. */
bool link_create(const char *folder, const gui_link_t *link, char *final_path);
/* A display name for a path: the program name of programs, otherwise the file name. */
void link_describe(const char *path, gui_link_t *link);

/* /GUI/START.CFG: "Name=/path arguments" lines, "[Folder]" starts a folder. */
#define START_ITEM_LIMIT 64u
#define START_FOLDER_LIMIT 16u
#define START_NAME_CAPACITY 25u

typedef struct
{
    char name[START_NAME_CAPACITY];
    uint8_t folder; /* 0: top level, otherwise folders[folder - 1] */
    char target[PATH_CAPACITY];
    char args[96];
} start_item_t;

typedef struct
{
    start_item_t items[START_ITEM_LIMIT];
    unsigned item_count;
    char folders[START_FOLDER_LIMIT][START_NAME_CAPACITY];
    unsigned folder_count;
} start_menu_t;

/* A missing file gives the default menu. */
void start_load(start_menu_t *menu);
bool start_save(const start_menu_t *menu);
/* Adds dropped items to a folder (0: top level); returns how many were added. */
unsigned start_add_items(start_menu_t *menu, unsigned folder, const gui_drop_t *drop);
bool start_add(start_menu_t *menu, unsigned folder, const char *name, const char *target,
               const char *args);
int start_folder_find(const start_menu_t *menu, const char *name);

/* Pictures from 24- and 32-bit BMP files, in shared memory of the program. */
typedef struct
{
    uint32_t shm;
    uint32_t *pixels;
    int width;
    int height;
} gui_image_t;

/* Returns 0, or why the picture cannot be shown. */
const char *image_load(const char *path, gui_image_t *image);
/* Whether this program also reads PNG, JPEG, GIF and WebP (it is linked with the decoders) */
bool image_formats(void);
void image_free(gui_image_t *image);
/* Draws the picture at a new size into target, which has stride pixels per row. */
void image_scale(const gui_image_t *image, uint32_t *target, int width, int height, int stride);
/* The same for a part of the picture. */
void image_scale_part(const gui_image_t *image, const rect_t *part, uint32_t *target, int width, int height,
                      int stride);
/* A small copy of a BMP file for previews. The file is read a row at a time, so big pictures
   need no memory; false when it is not a picture that can be shown. */
/* image_load for a picture shown at width x height or smaller: JPEG files at least 8 times as large
   come at 1/8 of their sides, with a fraction of the memory */
const char *image_load_small(const char *path, int width, int height, gui_image_t *image);
bool image_thumbnail(const char *path, uint32_t *target, int width, int height, int stride);

/* Lines of items in a drag or clipboard payload. */
const char *items_next(const char *data, char *line, unsigned capacity);

#endif
