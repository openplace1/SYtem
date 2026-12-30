#include "log_api.h"
#include "lib/region.h"
#include "accounts.h"
#include "ui.h"
#include "net/client.h"
#include "net/settings.h"
#include "sound/client.h"
#include "gpu_api.h"

/* /GUI/Apps/Setup.bin changes the desktop settings in /GUI/SETUP.CFG: the resolution, colors,
   wallpaper, desktop icons, taskbar, Start menu and windows. Every change applies at once;
   a new resolution can be taken back. The Sound page sets the volumes the sound driver keeps
   in /GUI/SOUND.CFG. The Internet page shows the network and edits
   /Drivers/NETWORK.CFG, which the kernel lets only this file and net typed at the system
   shell prompt save; its changes wait for Apply. The argument names the page to open, such
   as "taskbar".
     - typing (outside a field) searches the options of all pages; the results show where
       each one is with the found letters marked, and choosing one opens its page with the
       option focused;
     - Ctrl+Z takes the last change of the desktop settings back (a slider dragged counts as
       one change);
     - the wheel glides the page and it bounces a little at its ends. */

#define WIDTH 700
#define NARROW_WIDTH 640 /* narrower, the categories, their pages and a page take turns */
#define HEIGHT 420
#define ROW 26
#define CONTROL_LIMIT 128
#define PANE_TOP (GUI_TOP_ROW + 34) /* below the page name */
#define PANE_BOTTOM 34                /* the room of the floating notice */
#define CATEGORY_TOP (GUI_TOP_ROW + 12) /* the first page name on the floating card */
#define CATEGORY_ROW 30
#define KEEP_ASK_MS 700u
#define PICTURE_LIMIT 16
#define GALLERY_LIMIT 24
#define THUMB_W 80
#define THUMB_H 60
#define CELL_W 92
#define CELL_H 86
#define SWATCH_SIZE 30
#define THUMB_BUDGET_MS 120u
#define NET_ASK_MS 1000u
#define NET_ANSWER_MS 3000u
#define NET_ASKING 1 /* net_state before the first answer */
#define LABEL_W 100  /* names in front of values and fields */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Settings",
    .keys = "dltke",
    .colors = {0x57606Au, 0xEAEEF2u, 0x8C959Fu, 0x2F81F7u, 0x1F6FEBu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "    dddddddddddddddddddddddd    ",
        "   dlllllllllllllllllllllllld   ",
        "   dlllllllllllllllllllllllld   ",
        "   dllllleeeeeellllllllllllld   ",
        "   dlllllekkkkellllllllllllld   ",
        "   dlllllekkkkellllllllllllld   ",
        "   dlllttekkkkettttttttttllld   ",
        "   dlllttekkkkettttttttttllld   ",
        "   dlllllekkkkellllllllllllld   ",
        "   dlllllekkkkelleeeeeellllld   ",
        "   dllllleeeeeellekkkkellllld   ",
        "   dlllllllllllllekkkkellllld   ",
        "   dlllttttttttttekkkkettllld   ",
        "   dlllttttttttttekkkkettllld   ",
        "   dlllllllllllllekkkkellllld   ",
        "   dlllllllleeeeeekkkkellllld   ",
        "   dllllllllekkkkeeeeeellllld   ",
        "   dllllllllekkkkelllllllllld   ",
        "   dllltttttekkkketttttttllld   ",
        "   dllltttttekkkketttttttllld   ",
        "   dllllllllekkkkelllllllllld   ",
        "   dllllllllekkkkelllllllllld   ",
        "   dlllllllleeeeeelllllllllld   ",
        "    dddddddddddddddddddddddd    ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    PAGE_DISPLAY,
    PAGE_APPEARANCE,
    PAGE_DESKTOP,
    PAGE_TASKBAR,
    PAGE_SOUND,
    PAGE_START,
    PAGE_WINDOWS,
    PAGE_PROGRAMS,
    PAGE_SHORTCUTS,
    PAGE_INTERNET,
    PAGE_REGION,
    PAGE_LOG,
    PAGE_ACCESS,
    PAGE_COUNT
};

static const char *const page_names[PAGE_COUNT] = {"Display", "Appearance", "Desktop",   "Taskbar",
                                                   "Sound",   "Start menu", "Windows",   "Programs",
                                                   "Shortcuts", "Internet", "Region", "Log", "Accessibility"};
static const char *const page_keys[PAGE_COUNT] = {"display", "appearance", "desktop",   "taskbar",
                                                  "sound",   "start",      "windows",   "programs",
                                                  "shortcuts", "internet", "region", "log", "accessibility"};

/* The sidebar groups the pages in categories (README: Setup). Only the category of the page
   shown is open; a click on another opens it with its first page. */
enum
{
    CATEGORY_SYSTEM,
    CATEGORY_LOOK,
    CATEGORY_APPS,
    CATEGORY_NETWORK,
    CATEGORY_COUNT
};

static const char *const category_names[CATEGORY_COUNT] = {"System", "Look", "Windows and programs", "Network"};
static const int8_t category_pages[CATEGORY_COUNT][5] = {
    {PAGE_DISPLAY, PAGE_SOUND, PAGE_REGION, PAGE_ACCESS, PAGE_LOG},
    {PAGE_APPEARANCE, PAGE_DESKTOP, PAGE_TASKBAR, PAGE_START, -1},
    {PAGE_WINDOWS, PAGE_PROGRAMS, PAGE_SHORTCUTS, -1, -1},
    {PAGE_INTERNET, -1, -1, -1, -1}};

/* A row of the sidebar: a category (page -1) or one of its pages */
typedef struct
{
    int8_t category;
    int8_t page;
} side_row_t;

#define SIDE_ROWS (CATEGORY_COUNT + PAGE_COUNT)

static int category_of(int value)
{
    for (int c = 0; c < CATEGORY_COUNT; ++c)
        for (int i = 0; i < 5 && category_pages[c][i] >= 0; ++i)
            if (category_pages[c][i] == value)
                return c;
    return 0;
}

/* The page before or after one in the order of the sidebar, round */
static int page_beside(int value, int step)
{
    int order[PAGE_COUNT], count = 0, at = 0;
    for (int c = 0; c < CATEGORY_COUNT; ++c)
        for (int i = 0; i < 5 && category_pages[c][i] >= 0; ++i)
        {
            if (category_pages[c][i] == value)
                at = count;
            order[count++] = category_pages[c][i];
        }
    return order[(at + step + count) % count];
}

enum
{
    CONTROL_HEADING,
    CONTROL_TEXT,
    CONTROL_KEYS, /* a shortcut and what it does */
    CONTROL_VALUE, /* a name and its value, such as the network's address */
    CONTROL_RADIO,
    CONTROL_CHECK,
    CONTROL_BUTTON,
    CONTROL_FIELD,
    CONTROL_STEPPER,
    CONTROL_PICTURE, /* a wallpaper of the gallery; value is its place */
    CONTROL_SWATCH,  /* a color; id is SWATCH_*, value the place in its list */
    CONTROL_SLIDER,  /* a volume (id 0 is the master volume, 1 and on the programs'), or SLIDER_* */
    CONTROL_RESULT,  /* a found option; id is its place in found */
    CONTROL_PREVIEW  /* what the glass looks like now, drawn with the desktop's own glass */
};

enum
{
    SWATCH_GRADIENT,
    SWATCH_SOLID,
    SWATCH_ACCENT
};

enum
{
    GROUP_RESOLUTION,
    GROUP_THEME,
    GROUP_WALLPAPER,
    GROUP_FIT,
    GROUP_SPACING,
    GROUP_TASKBAR,
    GROUP_ICON_SIDE,
    GROUP_ICON_FLOW,
    GROUP_ICON_ORDER,
    GROUP_TASK_MIDDLE,
    GROUP_WHEEL,
    GROUP_SLIDESHOW,
    GROUP_DATE_FORMAT,
    GROUP_TERMINAL,
    GROUP_SAVER,
    GROUP_SAVER_WAIT,
    GROUP_OPEN_TEXT,
    GROUP_OPEN_PICTURES,
    GROUP_OPEN_OTHER,
    GROUP_PANEL_SIZE,
    GROUP_PANEL_STYLE,
    GROUP_NET_MODE,
    GROUP_NET_DNS,
    GROUP_LANGUAGE,
    GROUP_KEYBOARD,
    GROUP_ZONE,
    GROUP_GLASS_QUALITY,
    GROUP_GLASS_BEND,
    GROUP_GLASS_RAINBOW,
    GROUP_GLASS_LIGHT,
    GROUP_GLASS_TINT,
    GROUP_ANIM_SPEED,
    GROUP_BAR_COLORS,
    GROUP_SHORTCUT,       /* the Win shortcut chosen on the Shortcuts page */
    GROUP_SHORTCUT_ACTION, /* what it does */
    GROUP_SOUND_EVENT,     /* the system sound chosen on the Sound page */
    GROUP_SOUND_FILE,      /* its WAV file */
    GROUP_ICON_SET,        /* Built-in or a folder of /GUI/Icons */
    GROUP_ZOOM,            /* the magnifier at login: gui_zoom_steps */
    GROUP_COLOR_FILTER,    /* GUI_FILTER_* */
    GROUP_SCREENS,         /* GPU_SCREENS_*: the panel and a monitor (GPU.DRV) */
    GROUP_SCREEN_OFF,      /* minutes of rest before the screens go dark (GPU.DRV) */
    GROUP_LID              /* GPU_LID_*: what a closed lid does */
};

enum
{
    FLAG_WATERMARK,
    FLAG_GRID,
    FLAG_CLOCK,
    FLAG_SECONDS,
    FLAG_DATE,
    FLAG_SMALL_START,
    FLAG_ALL_PROGRAMS,
    FLAG_SNAP,
    FLAG_REMEMBER,
    FLAG_SHOW_ICONS,
    FLAG_ICON_KEEP,
    FLAG_ICON_LOCK,
    FLAG_SWAP_BUTTONS,
    FLAG_AUTOHIDE,
    FLAG_SHUFFLE,
    FLAG_SHADOWS,
    FLAG_GLASS_TERMINAL,
    FLAG_LARGE_CURSOR,
    FLAG_CLOCK_12H,
    FLAG_START_WIDE,
    FLAG_SINGLE_CLICK,
    FLAG_DESK_CLOCK,
    FLAG_HIDE_TYPING,
    FLAG_VOLUME_ICON,
    FLAG_BATTERY_ICON,
    FLAG_BATTERY_OFF,
    FLAG_REMOTE,
    FLAG_AUTOLOGIN,
    FLAG_GLASS_REDUCE,
    FLAG_SHOW_FPS,
    FLAG_RECENT,
    FLAG_SAVER_LOCK,
    FLAG_LIQUID_GLASS,
    FLAG_GLASS_ADVANCED,
    FLAG_BLUR,
    FLAG_NO_EFFECTS,
    FLAG_CLIP_HISTORY,
    FLAG_SYSTEM_SOUNDS,
    FLAG_SMOOTH_ZOOM,
    FLAG_NIGHT_AUTO,
    FLAG_CONTRAST, /* the theme named Contrast */
    FLAG_EVENING,  /* EVENINGTHEME: the Dark theme in the night light's hours */
    FLAG_POWER_DIM, /* GPU.DRV: dim the backlight on battery */
    FLAG_POWER_RC6, /* GPU.DRV: RC6 */
    FLAG_POWER_RECOVER, /* GPU.DRV: RECOVER= (the GPU starts again after a hang) */
    FLAG_STARTER = 200, /* and one after it for each program that starts with the desktop */
    FLAG_SOUND_OFF = 230,
    FLAG_APP_OFF = 231 /* and one after it for each program of the Sound page */
};

enum
{
    ACTION_BROWSE,
    ACTION_RESET_START,
    ACTION_UNPIN,
    ACTION_FORGET,
    ACTION_DEFAULTS,
    ACTION_ACCENT,
    ACTION_START_TITLE,
    ACTION_PREVIEW,
    ACTION_STARTER_ADD,
    ACTION_NET_APPLY,
    ACTION_NET_UNDO,
    ACTION_NET_RENEW,
    ACTION_SOUND_TEST,
    ACTION_SOUND_FORGET,
    ACTION_GLASS_RESET,
    ACTION_RECENT_CLEAR,
    ACTION_PAGE_DEFAULTS,
    ACTION_SHORTCUT_ADD,
    ACTION_SOUND_PLAY,
    ACTION_CORNER /* and the three after it: top left, top right, bottom left, bottom right */
};

/* Fields: the wallpaper's picture and the network settings. */
enum
{
    FIELD_PICTURE,
    FIELD_ADDRESS,
    FIELD_GATEWAY,
    FIELD_DNS
};

typedef struct
{
    uint8_t type;
    uint8_t id;
    int16_t value;
    const char *label;
    const char *detail;
    rect_t area;
} control_t;

static int page = PAGE_DISPLAY;
static control_t controls[CONTROL_LIMIT];
static int control_count;
static int content_height;
static int scroll_y;
static int hover = -1;

/* Search (README: Setup) */
#define FOUND_LIMIT 48
#define FIND_CAPACITY 48
static char find[FIND_CAPACITY];
static bool finding;
static struct
{
    int8_t page;
    uint8_t type, id;
    int16_t value;
    char label[80], where[96];
} found[FOUND_LIMIT];
static int found_count;
static bool found_stale = true;

/* Ctrl+Z: the settings before the last change */
static gui_settings_t undo_settings, saved_settings;
static bool undo_ready;
static uint32_t applied_at;

/* The pane glides with the wheel */
static glide_t pane_glide;
static uint32_t pane_glide_at;
static void focus_control(int index);
static int hover_page = -1; /* the row of the sidebar under the pointer */
/* A narrow Setup shows one level at a time: 0 the categories, 1 the pages of open_category,
   2 the page itself, with a back arrow before its name */
static int stack_level = 2;
static int open_category;
/* The control with the keyboard focus, kept by what it is since the list is built again;
   focus_type 0 means the page list has it. The ring shows once the keyboard is used. */
static uint8_t focus_type;
static uint8_t focus_id;
static int16_t focus_value;
static bool focus_shown;
static bool editing;
static uint8_t edit_field;
static char edit_text[128]; /* at least NET_SETTING_CAPACITY */
static char notice[96];
static bool notice_error;
static char resolution_labels[8][24];

/* Wallpaper and accent colors from THEMES.CFG; the first of each list follows the theme. */
#define SWATCH_LIMIT 16
typedef struct
{
    char name[12];
    uint32_t top; /* and the one color of solids and accents */
    uint32_t bottom;
} swatch_t;
static swatch_t gradients[SWATCH_LIMIT], solids[SWATCH_LIMIT], accents[SWATCH_LIMIT];
static unsigned gradient_count, solid_count, accent_count;

static void swatch_line(char *line)
{
    char *cursor = line;
    const char *kind = text_word(&cursor);
    bool gradient = text_same_nocase(kind, "gradient");
    swatch_t *list = gradient ? gradients : text_same_nocase(kind, "solid") ? solids
                                          : text_same_nocase(kind, "accent") ? accents
                                                                              : 0;
    unsigned *count = gradient ? &gradient_count : list == solids ? &solid_count : &accent_count;
    if (!list || *count == SWATCH_LIMIT)
        return;
    swatch_t *swatch = &list[*count];
    text_copy(swatch->name, text_word(&cursor), sizeof(swatch->name));
    uint32_t top, bottom = 0;
    if (!swatch->name[0] || !text_parse_hex(text_word(&cursor), &top) || top > 0xFFFFFFu ||
        (gradient && (!text_parse_hex(text_word(&cursor), &bottom) || bottom > 0xFFFFFFu)))
        return;
    swatch->top = top;
    swatch->bottom = gradient ? bottom : top;
    ++*count;
}

static void swatches_load(void)
{
    gradients[0] = solids[0] = accents[0] = (swatch_t){.name = "Theme"};
    gradient_count = solid_count = accent_count = 1;
    (void)text_file_lines(GUI_THEMES_FILE, swatch_line);
}

/* Wallpapers in /Pictures/Wallpapers with small pictures that are made a few at a time. */
static char gallery[GALLERY_LIMIT][PATH_CAPACITY];
static char gallery_names[GALLERY_LIMIT][13];
static unsigned gallery_count;
static bool gallery_listed;
static uint32_t *thumbs; /* GALLERY_LIMIT pictures of THUMB_W x THUMB_H, in shared memory */
static uint8_t thumb_state[GALLERY_LIMIT]; /* 0 waiting, 1 shown, 2 cannot be read */

/* Programs that start with the desktop (/GUI/STARTUP.CFG). A cleared box takes a program off
   the list in the file; it stays on the page until Setup closes, so it can come back. */
#define STARTER_LIMIT 16
static char starters[STARTER_LIMIT][PATH_CAPACITY];
static char starter_labels[STARTER_LIMIT][72];
static bool starter_on[STARTER_LIMIT];
static unsigned starter_count;
static bool starters_loaded;

/* The Internet page asks the network driver for its state once a second and edits a copy
   of the settings, which Apply saves. Replies come as messages, so the window keeps working
   while the driver answers. */
static net_settings_text_t net_saved;
static net_settings_text_t net_draft;
static bool net_own_dns; /* the draft names the DNS servers itself */
static bool net_draft_read;
static net_status_t net_now;
static int32_t net_state = NET_ASKING; /* 0 with an answer, or NET_NO_DRIVER, NET_TIMEOUT */
static uint32_t net_pid;
static uint32_t net_last_id;
static uint32_t net_status_id; /* the last request that brings the state */
static bool net_waiting;
static uint32_t net_asked;
static char net_file[16]; /* the driver's file, such as E1000.DRV */
static char net_card[48];
static char net_address[64];
static char net_server[48];
static char net_gateway[24];
static char net_dns[64];
static char net_ipv6[NET_IP_TEXT]; /* the address from the router, or the link-local one */
_Static_assert(sizeof(edit_text) >= NET_SETTING_CAPACITY, "a network field fits in edit_text");
static char net_mac[24];
static char net_traffic[64];

/* What the Internet page shows of the network, summed: the window is painted again only when
   that changed, not for each of the replies that come twice a second */
static uint32_t net_shown(void)
{
    const char *const texts[] = {net_file, net_card, net_address, net_server, net_gateway,
                                 net_dns, net_ipv6, net_mac, net_traffic};
    uint32_t sum = 2166136261u ^ (uint32_t)net_state;
    for (unsigned i = 0; i < sizeof(texts) / sizeof(texts[0]); ++i)
        for (const char *c = texts[i];; ++c)
        {
            sum = (sum ^ (uint8_t)*c) * 16777619u;
            if (!*c)
                break;
        }
    return sum;
}

/* The Sound page asks the sound driver for the volumes once a second while it shows. A test
   sound plays from a stream of Setup's own until it is heard. */
#define SOUND_ASK_MS 1000u
#define SLIDER_VALUE_W 56 /* the percentage after a slider */
#define TEST_RATE 22050u
static sound_status_t sound_now;
static int32_t sound_state = SOUND_NO_DRIVER;
static uint32_t sound_asked;
static bool sound_ever_asked;
static int sliding = -1; /* the slider being dragged */
static sound_t test_sound;
static uint32_t test_started;

static bool keep_pending;
static uint32_t keep_time;
static uint16_t keep_width;
static uint16_t keep_height;

#include "setup/controls.c"
#include "setup/services.c"
#include "setup/pages.c"
#include "setup/values.c"
#include "setup/actions.c"
#include "setup/paint.c"
#include "setup/input.c"

/* Small pictures of the gallery, made while there is time left in this tick. */
static void make_thumbs(uint32_t now)
{
    if (!thumbs || page != PAGE_DESKTOP || gui_settings.wallpaper != WALLPAPER_IMAGE)
        return;
    for (int i = 0; i < control_count; ++i)
    {
        const control_t *control = &controls[i];
        if (control->type != CONTROL_PICTURE || thumb_state[control->value])
            continue;
        if (app_api->milliseconds() - now >= THUMB_BUDGET_MS)
            return;
        int value = control->value;
        thumb_state[value] = image_thumbnail(gallery[value], thumbs + value * THUMB_W * THUMB_H, THUMB_W,
                                             THUMB_H, THUMB_W)
                                 ? 1
                                 : 2;
        rect_t area = control->area;
        gui_refresh_area(area.x, area.y, area.w, area.h);
    }
}

/* While the Internet page shows, the driver is asked for its state once a second. */
static void net_tick(uint32_t now)
{
    if (page != PAGE_INTERNET)
        return;
    if (net_waiting && now - net_asked >= NET_ANSWER_MS)
    {
        net_waiting = false;
        net_state = NET_TIMEOUT;
        gui_refresh();
    }
    if (!net_waiting && (net_state == NET_ASKING || now - net_asked >= NET_ASK_MS))
        (void)net_send(NET_STATUS);
}

/* A new resolution stays only when it is confirmed. */
static void tick(uint32_t now)
{
    if (glass_pending && now - glass_saved >= GLASS_SAVE_MS)
        apply();
    make_thumbs(now);
    net_tick(now);
    test_tick(now);
    if (page == PAGE_SOUND && sliding < 0)
        sound_ask(false);
    if (page == PAGE_DISPLAY)
        screens_ask(false);
    if (screens_keep >= 0 && now - screens_keep_at >= KEEP_ASK_MS)
    {
        int back = screens_keep;
        screens_keep = -1;
        if (screens.mode == GPU_SCREENS_EXTERNAL &&
            !gui_confirm_timed("Display", "Keep only the second screen? Without an answer both screens come back.", 15))
        {
            screens.mode = (uint32_t)back;
            screens_send(GPU_MSG_SCREENS_SET, (uint32_t)back);
            build();
            gui_refresh();
        }
    }
    if (!keep_pending || now - keep_time < KEEP_ASK_MS)
        return;
    keep_pending = false;
    uint16_t width = keep_width;
    uint16_t height = keep_height;
    if (gui_settings.width == width && gui_settings.height == height)
        return;
    if (fixed_screen()) /* the screen kept its size: nothing to take back */
        return;
    if (!gui_confirm_timed("Display", "Keep this resolution? Without an answer the old one comes back.", 15))
    {
        gui_settings.width = width;
        gui_settings.height = height;
        apply();
    }
}

static void settings(void)
{
    if (edit_field == FIELD_PICTURE)
        finish_editing(false);
    gallery_listed = false;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    swatches_load();
    for (unsigned i = 0; i < gui_resolution_count && i < 8; ++i)
    {
        char *out = text_append_number(resolution_labels[i], gui_resolutions[i][0]);
        text_append_number(text_append(out, " x "), gui_resolutions[i][1]);
    }
    saved_settings = gui_settings;
    const char *argument = text_arguments();
    for (int i = 0; i < PAGE_COUNT; ++i)
        if (text_same_nocase(argument, page_keys[i]))
            page = i;
    open_category = category_of(page);
    gui_spec_t spec = {.title = "Settings",
                       .width = WIDTH,
                       .height = HEIGHT,
                       .min_width = 380,
                       .min_height = 300,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE,
                       .flags = WINDOW_FULL};
    if (!gui_open(&spec))
        return 1;
    gui_set_center(0); /* nothing of Setup's stands in the top row */
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .drag = drag,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .text = typed,
                              .settings = settings,
                              .message = message,
                              .tick = tick,
                              .tick_ms = 200});
    return 0;
}
