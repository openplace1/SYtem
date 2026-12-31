#include "log_api.h"
#include "lib/region.h"
#include "console.h"
#include "glass.h"
#include "accounts.h"
#include "gui_internal.h"
#include "ui.h"

/*
 * /GUI/Core/Compositor.bin: the compositor. It runs in Ring 3 like every other desktop program.
 * Programs draw their windows into shared memory; the compositor keeps the stacking order,
 * draws frames, shadows and the pointer into its own image and asks the kernel to copy the
 * changed parts to the display. All keyboard and mouse input arrives here as messages and
 * goes on to the window it belongs to. Windows can be moved, resized from any edge,
 * maximized, snapped to screen halves and quarters, rolled up to their title bar, kept on
 * top and switched with Alt+Tab; a window menu (Alt+Space) moves and sizes them from the
 * keyboard. Items can be dragged between programs. Win+Shift+S saves the screen and Win+Alt+S
 * the focused window as a picture in /Pictures/Screenshots.
 */

#define WINDOW_LIMIT 64
#define TITLE_HEIGHT GUI_TOP_ROW /* the top row: the title capsule and the capsule of the buttons */
#define BORDER 4
#define CAPSULE_HEIGHT 22
#define CAPSULE_TOP 4
#define CAPSULE_GAP 6    /* between a capsule and the side of the window */
#define CAPSULE_BUTTON 30 /* one button in the capsule */
#define MENU_SPACE 9     /* between the title and the menu titles of an open capsule */
#define GLOW_MS 110u     /* a button lights up or goes dark */
#define PUSH_MS 60u      /* a button goes down or up */
#define EXPAND_MS 160u   /* the title capsule opens or closes */
#define FRAME_MS 15u     /* between frames of an animation */
#define SHADOW 4
#define CORNER 16
#define DIRTY_LIMIT 24
#define ICON_LIMIT 24
#define PLACE_LIMIT 32
#define PLACES_FILE "/GUI/WINDOWS.CFG"
#define PLACES_DELAY_MS 1500u
#define CURSOR_SIZE 17
#define SWITCH_CELL 184  /* Alt+Tab: the widest place of a window; smaller when many do not fit */
#define SWITCH_RADIUS 18
#define SNAP_CORNER 48
#define PANEL_STRIP 2 /* what a hidden panel leaves on the screen */
#define ROUND_SHADOW 8 /* the soft shadow of rounded popups and windows */
#define WINDOW_RADIUS 10 /* of windows that are not maximized or snapped */
#define PANEL_HIDE_MS 700u
#define MENU_ROW 24
#define MENU_GAP 9
#define MENU_PAD 4
#define TOAST_MS 5000u
#define TOAST_RADIUS 14
#define HUNG_MS 5000u       /* a program that leaves messages unread this long does not respond */
#define HUNG_CHECK_MS 1000u
#define SAVER_GRACE_MS 800u /* input right after a screen saver starts does not end it */
#define MENU_HOLD_MS 500u   /* keys typed after the Start key wait this long for its menu */
#define HELD_LIMIT 32u
#define SHOTS_FOLDER "/Pictures/Screenshots"
#define GUI_RUN "/GUI/Apps/Run.bin"
#define GUI_SAVER "/GUI/Core/Saver.bin"

enum
{
    HIT_NONE,
    HIT_FRAME,
    HIT_CONTENT,
    HIT_TITLE,
    HIT_CLOSE,
    HIT_MAXIMIZE,
    HIT_MINIMIZE,
    HIT_EDGE,
    HIT_CAPSULE, /* the title capsule, apart from its menu titles */
    HIT_APP_MENU /* a menu title in the open capsule: hit_menu says which */
};

enum
{
    EDGE_LEFT = 1,
    EDGE_RIGHT = 2,
    EDGE_TOP = 4,
    EDGE_BOTTOM = 8
};

enum
{
    MODE_NONE,
    MODE_CAPTURE,
    MODE_MOVE,
    MODE_RESIZE,
    MODE_DRAG,
    MODE_BUTTON /* a capsule button is held down; it acts when let go over it */
};

/* Where a snapped window sits; SNAP_MAXIMIZE only marks the top edge while dragging. */
enum
{
    SNAP_NONE,
    SNAP_LEFT,
    SNAP_RIGHT,
    SNAP_TOP_LEFT,
    SNAP_TOP_RIGHT,
    SNAP_BOTTOM_LEFT,
    SNAP_BOTTOM_RIGHT,
    SNAP_TALL,
    SNAP_MAXIMIZE
};

/* The window menu */
enum
{
    ITEM_RESTORE,
    ITEM_MOVE,
    ITEM_SIZE,
    ITEM_MINIMIZE,
    ITEM_MAXIMIZE,
    ITEM_ROLL_UP,
    ITEM_ON_TOP,
    ITEM_DESK_LEFT,
    ITEM_DESK_RIGHT,
    ITEM_CLOSE,
    ITEM_COUNT
};

enum
{
    KEYS_NONE,
    KEYS_MOVE,
    KEYS_SIZE
};

enum
{
    CURSOR_ARROW,
    CURSOR_EW,
    CURSOR_NS,
    CURSOR_NWSE,
    CURSOR_NESW
};

/* Transitions (README: Animacje): a window opens from where it was started, shrinks into the
   taskbar and comes back from it, and a closed window fades away from a picture of it. The
   frame moves from `from` to `to` and the opacity from alpha_from to alpha_to; the lengths and
   the speed are those of motion_theme. A popup of the taskbar that names its button
   (GUI_REQ_ANCHOR) grows out of it on the floating taskbar and shrinks back into it when it
   closes, and slides out of the flat one. */
enum
{
    FX_NONE,
    FX_OPEN,
    FX_CLOSE,
    FX_MINIMIZE,
    FX_RESTORE,
    FX_SLIDE, /* glass popups: up a few pixels into place (their glass cannot be scaled) */
    FX_POP,   /* other popups: they grow a little and fade in */
    FX_MORPH, /* a popup of the floating taskbar: a glass shape grows from its button (from) to
                 its card (to) and the content shows through it */
    FX_REVEAL /* a popup of the flat taskbar: it slides out of the bar */
};

typedef struct
{
    uint8_t kind;
    uint8_t curve;
    uint32_t start, length;
    rect_t from, to;
    unsigned alpha_from, alpha_to;
    rect_t drawn; /* the area of the last frame, damaged again by the next */
    int16_t radius_from, radius_to; /* FX_MORPH: the corners of the shape */
} transition_t;

typedef struct
{
    bool used;
    uint32_t id;
    uint32_t owner;
    uint32_t role;
    uint32_t flags;
    bool minimized;
    bool maximized;
    bool fullscreen;  /* maximized over the whole screen, without the frame (WINDOW_FULLSCREEN) */
    bool snapped;
    int snap_side;    /* SNAP_* while snapped */
    bool topmost;     /* stays above the other windows */
    bool shaded;      /* rolled up to its title bar */
    int shade_height; /* frame height before rolling up */
    rect_t frame;   /* on screen, decorations included */
    rect_t content; /* on screen */
    rect_t restore; /* frame before maximize or snap */
    int min_width;  /* content */
    int min_height;
    char title[GUI_TITLE_CAPACITY];
    char program[GUI_PROGRAM_CAPACITY];
    uint32_t shm;
    const uint32_t *pixels;
    int surface_width;
    int surface_height;
    bool resize_pending; /* GUI_EVT_RESIZE sent, waiting for new pixels */
    int asked_width;
    int asked_height;
    uint32_t stamp; /* focus order, for Alt+Tab */
    bool tucked;     /* a panel hidden at the screen edge */
    bool needed;     /* a panel that the pointer or a menu keeps out */
    uint32_t idle;   /* when that panel stopped being needed */
    bool panel_menu; /* a popup of a panel or of a program it started, such as Start */
    bool anchored;   /* GUI_REQ_ANCHOR: it opens from the button anchor (screen places) */
    bool anchor_point; /* GUI_REQ_ANCHOR_POINT: a menu growing out of where it was opened */
    rect_t anchor;
    int asked_x, asked_y; /* a popup: where it was asked to open, on the screen, before fitting */
    bool hung;       /* its program does not respond; closing it ends the program */
    /* The menus its program named (GUI_REQ_MENUS), which the title capsule shows when open */
    char menus[GUI_MENU_LIMIT][GUI_MENU_TITLE];
    int menu_count;
    int menu_open;   /* the menu whose items are open, or -1 */
    int menu_wanted; /* the menu the program was told to open, or -1 */
    bool menu_send;  /* tell it once the capsule is open */
    bool expanded;   /* the title capsule is open */
    int expand;      /* how far it is open, 0 to 256 */
    int center_half; /* WINDOW_FULL: the middle of the top row that is the program's */
    uint8_t glow[3]; /* how lit minimize, maximize and close are */
    uint8_t push[3]; /* how far down they are */
    uint32_t row;    /* the color of its program's top row, which the top row and border take */
    /* Its liquid glass lenses (GUI_REQ_LENS), in content coordinates */
    gui_lens_shape_t lens[GUI_LENS_LIMIT];
    int lens_count;
    uint8_t tone;                  /* GLASS_TONE_* told to its owner (GUI_EVT_TONE), 0: none yet */
    int8_t light[GUI_LENS_LIMIT];  /* the light of each lens, of glass_directions */
    transition_t fx;               /* an opening, minimizing or restoring under way */
    bool presented;                /* its program has drawn it once: it may open now */
    /* The blur of what is below its glass, kept (draw_glass): while nothing below changes
       (backdrop_ok), the glass of a window that draws a part of itself again takes it as it
       is, and only that part is drawn */
    uint32_t *kept_in, *kept_out; /* the halved picture below and its blur */
    uint32_t kept_room, kept_words;
    int32_t kept_shm;
    rect_t kept_area;
    int kept_radius;
    bool backdrop_ok;
    uint8_t desk; /* the virtual desktop it is on */
    bool away;    /* hidden because another desktop is in view (not minimized by its user) */
} window_t;

typedef struct
{
    char program[GUI_PROGRAM_CAPACITY];
    rect_t frame; /* position of the frame, size of the content */
    bool maximized;
} place_t;

static window_t windows[WINDOW_LIMIT];
static int order[WINDOW_LIMIT]; /* stacking order, bottom first */
static int order_count;
static uint32_t next_id;
static uint32_t next_stamp;
static unsigned placed;

static uint32_t *back;
static uint32_t back_shm;
static int screen_w;
static int screen_h;
static rect_t dirty[DIRTY_LIMIT];
static unsigned dirty_count;
static bool panels_dirty;

static int pointer_x;
static int pointer_y;
static uint8_t buttons;
static uint8_t modifiers;
static int cursor = CURSOR_ARROW;
static int mode;
static int active = -1; /* the window being captured, moved or resized */
static int hovered = -1; /* the window that gets pointer events */
static int sent_window = -1; /* the window and place of the last pointer event sent */
static int sent_x;
static int sent_y;
static int focus = -1;
static int grab_x;
static int grab_y;
static rect_t grab_frame;
static rect_t grab_restore; /* where a window snapped by dragging comes back to */
static int grab_edges;
static uint8_t grab_button = MOUSE_LEFT;
static bool snap_shown;
static rect_t snap_rect;
static int hover_window = -1;
static int hover_button = HIT_NONE;
static int hover_menu = -1;         /* the menu title under the pointer in hover_window */
static int hit_menu = -1;           /* set by hit() for HIT_APP_MENU */
static int pressed_window = -1;     /* the window whose capsule button is held */
static int pressed_button = HIT_NONE;
static bool capsule_grab;           /* a move began on the title capsule */
static int capsule_x, capsule_y;    /* where */
static uint32_t anim_time;
static int click_x, click_y;  /* where the last press was, which windows opened from it start from */
static uint32_t click_time;
/* Closed windows fading out: a picture of each, smaller than the window when it was large */
#define GHOST_LIMIT 4
#define GHOST_WIDTH 640
typedef struct
{
    bool used;
    transition_t fx;
    uint32_t *pixels;
    int width, height;
    uint32_t shm;
} ghost_t;
static ghost_t ghosts[GHOST_LIMIT];
/* Closed popups of the floating taskbar: their glass shrinks back into the button */
#define SHRINK_LIMIT 4
static transition_t shrinks[SHRINK_LIMIT];
static struct
{
    uint32_t frames, last_report, frame_ms, fps;
    rect_t area;
} fps;
static rect_t fx_frame(const transition_t *fx, uint32_t now, unsigned *alpha);
static void draw_fps(void);
static uint32_t title_click_time;
static uint32_t title_click_id;

static bool switching;
static int switch_list[WINDOW_LIMIT];
static int switch_count;
static int switch_index;

static struct
{
    uint32_t source;
    uint32_t window;
    int target;
    gui_drag_t request;
} drag;

static gui_clip_t clipboard;
static gui_clip_t clip_history[GUI_CLIP_KEPT]; /* the last texts copied, newest first (Win+V) */
static int clip_kept;

static struct
{
    char program[GUI_PROGRAM_CAPACITY];
    app_info_t info;
} icons[ICON_LIMIT];
static unsigned icon_next;

static place_t places[PLACE_LIMIT];
static unsigned place_count;
static bool places_dirty;
static uint32_t places_time;

static uint32_t hidden_ids[WINDOW_LIMIT]; /* windows Win+D minimized */
/* Virtual desktops (Ctrl+Win+Left/Right): the one in view, and until when its name shows */
#define DESK_COUNT 4
#define DESK_SHOWN_MS 900u
static int desk;
static uint32_t desk_shown_until;
static void switch_desk(int to, bool carry);
static rect_t desk_area(void);
static void draw_desk(void);
static unsigned hidden_count;
static uint32_t other_ids[WINDOW_LIMIT]; /* windows Win+Home minimized */
static unsigned other_count;

static struct
{
    bool open;
    int window;
    int hover;
    rect_t area;
    spring_t light; /* the top of the highlight, which glides between items */
    bool lit;
} window_menu;

static int keys_mode; /* KEYS_MOVE or KEYS_SIZE: arrows move or size keys_window */
static int keys_window = -1;
static rect_t keys_start;
static bool keys_snapped;

static uint8_t cursor_shapes[5][CURSOR_SIZE][CURSOR_SIZE];

/* X is the outline, . the fill; the hot spot is the top-left corner. */
static const char *const arrow_shape[20] = {
    "X",          "XX",         "X.X",        "X..X",        "X...X",        "X....X",       "X.....X",
    "X......X",   "X.......X",  "X........X", "X.........X", "X......XXXXX", "X...X..X",     "X..X X..X",
    "X.X  X..X",  "XX    X..X", "X     X..X", "       X..X", "       X..X",  "        XX",
};

static void slow_step(const char *what); /* panels.c: GPUDEBUG.CFG slow steps */
#include "composit/geometry.c"
#include "composit/windows.c"
#include "composit/frames.c"
#include "composit/overlays.c"
#include "composit/effects.c"
#include "composit/view.c"
#include "composit/shots.c"
#include "composit/keys.c"
#include "composit/mouse.c"
#include "composit/panels.c"
#include "composit/lock.c"
#include "composit/programs.c"

static void handle(uint32_t sender, const uint8_t *message, uint32_t size)
{
    uint32_t type = size >= 4 ? *(const uint32_t *)message : 0;
    if (sender == 0)
    {
        if (type == KERNEL_MSG_INPUT && size >= sizeof(kernel_input_t))
        {
            input_time = ((const kernel_input_t *)message)->time;
            take_input(&((const kernel_input_t *)message)->event);
            input_time = 0;
        }
        else if (type == KERNEL_MSG_CHILD && size >= sizeof(kernel_process_t))
        {
            if (saving.pid && ((const kernel_process_t *)message)->pid == (uint32_t)saving.pid)
                shot_saved();
            if (recording.pid && ((const kernel_process_t *)message)->pid == (uint32_t)recording.pid)
                record_ended();
        }
        else if (type == KERNEL_MSG_POWER && size >= sizeof(kernel_power_t) &&
                 ((const kernel_power_t *)message)->action == KERNEL_POWER_AWAKE)
            damage(screen()); /* the display forgot its picture in S3 */
        else if (type == KERNEL_MSG_DISPLAY && size >= sizeof(kernel_display_t))
            display_changed();
        else if (type == KERNEL_MSG_MEMORY && size >= sizeof(kernel_memory_t))
        {
            const kernel_memory_t *memory = (const kernel_memory_t *)message;
            char text[96];
            text_append(text_append(text_append_number(text, memory->free_kib / 1024u), " "),
                        tr("MiB free. Close programs you do not need."));
            show_toast("Memory is low", text, 0);
        }
        else if (type == KERNEL_MSG_EXIT && size >= sizeof(kernel_process_t))
        {
            uint32_t pid = ((const kernel_process_t *)message)->pid;
            if (remote.pid && pid == (uint32_t)remote.pid)
                remote_ended();
            tell_failure((const kernel_process_t *)message);
            for (int i = 0; i < WINDOW_LIMIT; ++i)
                if (windows[i].used && windows[i].owner == pid)
                    destroy(i);
            if (mode == MODE_DRAG && drag.source == pid)
            {
                damage(drag_area());
                mode = MODE_NONE;
            }
        }
        return;
    }
    int index;
    switch (type)
    {
    case GUI_REQ_CREATE:
        if (size >= sizeof(gui_create_t))
        {
            gui_create_t request = *(const gui_create_t *)message;
            request.title[sizeof(request.title) - 1] = '\0';
            request.program[sizeof(request.program) - 1] = '\0';
            create(sender, &request);
        }
        break;
    case GUI_REQ_DESTROY:
        if (size >= sizeof(gui_header_t) && (index = owned(((const gui_header_t *)message)->window, sender)) >= 0)
            destroy(index);
        break;
    case GUI_REQ_PRESENT:
        if (size >= sizeof(gui_area_t) && (index = owned(((const gui_area_t *)message)->window, sender)) >= 0)
        {
            const gui_area_t *area = (const gui_area_t *)message;
            window_t *window = &windows[index];
            if (!window->presented)
            {
                /* the first picture of a window: it opens from where it was started */
                window->presented = true;
                if (window->flags & WINDOW_ANIMATED)
                    ;
                else if (window->role == WINDOW_POPUP && window->anchored)
                    transition(window, gui_panel_flat() && !window->anchor_point ? FX_REVEAL : FX_MORPH);
                else if (window->role == WINDOW_NORMAL && !window->minimized)
                    transition(window, FX_OPEN);
                else if (window->role == WINDOW_POPUP)
                    transition(window, (window->flags & WINDOW_GLASS) ? FX_SLIDE : FX_POP);
            }
            if (!window->minimized)
            {
                rect_t part = {window->content.x + area->x, window->content.y + area->y, area->width,
                               area->height};
                rect_t inside = rect_intersection(&part, &window->content);
                damage_source = index;
                damage(inside);
                damage_source = -1;
            }
            if (area->y <= 0)
                check_row(&windows[index]);
        }
        break;
    case GUI_REQ_TITLE:
        if (size >= sizeof(gui_title_t) && (index = owned(((const gui_title_t *)message)->window, sender)) >= 0)
        {
            text_copy(windows[index].title, ((const gui_title_t *)message)->title, GUI_TITLE_CAPACITY);
            if (windows[index].role == WINDOW_NORMAL)
                damage(title_area(&windows[index]));
            panels_dirty = true;
        }
        break;
    case GUI_REQ_MENUS:
        if (size >= sizeof(gui_menus_t) && (index = owned(((const gui_menus_t *)message)->window, sender)) >= 0)
        {
            const gui_menus_t *request = (const gui_menus_t *)message;
            window_t *window = &windows[index];
            window->menu_count = (int)min((int)request->count, (int)GUI_MENU_LIMIT);
            for (int i = 0; i < window->menu_count; ++i)
            {
                memcpy(window->menus[i], request->titles[i], GUI_MENU_TITLE);
                window->menus[i][GUI_MENU_TITLE - 1] = '\0';
            }
            if (!window->menu_count)
                window->expanded = false;
            if (window->role == WINDOW_NORMAL)
                damage(title_area(window));
        }
        break;
    case GUI_REQ_LENS:
        if (size >= offsetof(gui_lens_t, shapes) && (index = owned(((const gui_lens_t *)message)->window, sender)) >= 0)
        {
            const gui_lens_t *request = (const gui_lens_t *)message;
            window_t *window = &windows[index];
            uint32_t count = request->count > GUI_LENS_LIMIT ? GUI_LENS_LIMIT : request->count;
            uint32_t room = (size - (uint32_t)offsetof(gui_lens_t, shapes)) / (uint32_t)sizeof(gui_lens_shape_t);
            count = count < room ? count : room;
            int kept = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                gui_lens_shape_t shape = request->shapes[i];
                /* only sensible boxes inside the window's pixels */
                if (shape.w <= 0 || shape.h <= 0 || shape.x < 0 || shape.y < 0 ||
                    shape.x + shape.w > window->surface_width || shape.y + shape.h > window->surface_height)
                    continue;
                window->lens[kept++] = shape;
            }
            window->lens_count = kept;
            for (int i = 0; i < (int)GUI_LENS_LIMIT; ++i)
                window->light[i] = -1;
            if (window->fx.kind == FX_MORPH) /* the card is known now: the glass grows into it */
            {
                int radius = 0;
                window->fx.to = morph_target(window, &radius);
                window->fx.radius_to = (int16_t)radius;
            }
            damage_window(window);
        }
        break;
    case GUI_REQ_ANCHOR:
        if (size >= sizeof(gui_area_t) && (index = owned(((const gui_area_t *)message)->window, sender)) >= 0)
        {
            const gui_area_t *area = (const gui_area_t *)message;
            window_t *window = &windows[index];
            /* a button on the screen, of a sensible size */
            if (window->role == WINDOW_POPUP && !window->presented && area->width > 0 && area->height > 0 &&
                area->width <= screen_w && area->height <= screen_h && area->x > -screen_w && area->x < screen_w &&
                area->y > -screen_h && area->y < screen_h)
            {
                window->anchored = true;
                window->anchor = (rect_t){area->x + origin_x(), area->y + origin_y(), area->width, area->height};
            }
        }
        break;
    case GUI_REQ_ANCHOR_POINT:
        if (size >= sizeof(gui_area_t) && (index = owned(((const gui_area_t *)message)->window, sender)) >= 0)
        {
            const gui_area_t *area = (const gui_area_t *)message;
            window_t *window = &windows[index];
            /* a point in or near the popup as it was asked for: a small round drop there */
            if (window->role == WINDOW_POPUP && !window->presented && area->x >= -64 && area->y >= -64 &&
                area->x <= window->frame.w + 64 && area->y <= window->frame.h + 64)
            {
                enum { DROP = 14 };
                int x = window->asked_x + area->x, y = window->asked_y + area->y;
                /* the drop stays on the screen and within reach of the popup moved onto it */
                x = max(min(x, window->frame.x + window->frame.w), window->frame.x);
                y = max(min(y, window->frame.y + window->frame.h), window->frame.y);
                window->anchored = true;
                window->anchor_point = true;
                window->anchor = (rect_t){x - DROP / 2, y - DROP / 2, DROP, DROP};
            }
        }
        break;
    case GUI_REQ_CENTER:
        if (size >= sizeof(gui_command_t) && (index = owned(((const gui_command_t *)message)->window, sender)) >= 0)
        {
            window_t *window = &windows[index];
            uint32_t asked = ((const gui_command_t *)message)->command;
            int half = asked > 4000u ? 4000 : (int)asked;
            if (half != window->center_half && window->role == WINDOW_NORMAL)
            {
                window->center_half = half;
                damage(title_area(window));
            }
        }
        break;
    case GUI_REQ_MENU_OPENED:
        if (size >= sizeof(gui_command_t) && (index = owned(((const gui_command_t *)message)->window, sender)) >= 0)
        {
            window_t *window = &windows[index];
            int menu = (int)((const gui_command_t *)message)->command - 1;
            window->menu_open = menu >= 0 && menu < window->menu_count ? menu : -1;
            if (window->menu_open >= 0)
            {
                window->expanded = true;
                window->menu_wanted = -1;
            }
            else if (window->menu_wanted < 0)
                window->expanded = false;
            damage(title_area(window));
        }
        break;
    case GUI_REQ_MENU_ASK:
        if (size >= sizeof(gui_command_t) && (index = owned(((const gui_command_t *)message)->window, sender)) >= 0)
        {
            window_t *window = &windows[index];
            int menu = (int)((const gui_command_t *)message)->command;
            if (window->role == WINDOW_NORMAL && menu >= 0 && menu < window->menu_count)
            {
                window->expanded = true;
                window->menu_wanted = menu;
                window->menu_send = true;
                if (window->expand == 256)
                    send_app_menu(index, menu);
                damage(title_area(window));
            }
        }
        break;
    case GUI_REQ_REMOTE:
        remote_open(sender);
        break;
    case GUI_REQ_REMOTE_SHOT:
        if (remote.pid && sender == (uint32_t)remote.pid)
            remote_shot();
        break;
    case GUI_REQ_REMOTE_INPUT:
        if (remote.pid && sender == (uint32_t)remote.pid && size >= sizeof(gui_remote_input_t))
            take_input(&((const gui_remote_input_t *)message)->event);
        break;
    case GUI_REQ_TEXT:
        /* The emoji panel types into the window it was opened for */
        /* the remote access types into the window that has the keys (window 0) */
        if (size >= sizeof(gui_text_t) && core_process(sender) &&
            (index = remote.pid && sender == (uint32_t)remote.pid && !((const gui_text_t *)message)->window
                         ? focus
                         : find(((const gui_text_t *)message)->window)) >= 0 &&
            windows[index].used)
        {
            gui_text_t event = *(const gui_text_t *)message;
            event.type = GUI_EVT_TEXT;
            event.text[GUI_TEXT_CAPACITY - 1] = '\0';
            send(windows[index].owner, &event, sizeof(event));
        }
        break;
    case GUI_REQ_ATTACH:
        if (size >= sizeof(gui_attach_t) && (index = owned(((const gui_attach_t *)message)->window, sender)) >= 0)
            attach(index, (const gui_attach_t *)message);
        break;
    case GUI_REQ_COMMAND:
        if (size >= sizeof(gui_command_t))
            command(sender, (const gui_command_t *)message);
        break;
    case GUI_REQ_GEOMETRY:
        if (size >= sizeof(gui_area_t))
            geometry(sender, (const gui_area_t *)message);
        break;
    case GUI_REQ_DRAG:
        if (size >= sizeof(gui_drag_t))
            start_drag(sender, (const gui_drag_t *)message);
        break;
    case GUI_REQ_SETTINGS:
        apply_settings();
        shortcuts_load();
        sounds_load();
        break;
    case GUI_REQ_SCREENSAVER:
        start_saver(gui_settings.screensaver);
        break;
    case GUI_REQ_LOCK:
        lock_begin();
        break;
    case GUI_REQ_NOTIFY:
        if (size >= sizeof(gui_notify_t))
        {
            gui_notify_t note = *(const gui_notify_t *)message;
            note.title[sizeof(note.title) - 1] = note.text[sizeof(note.text) - 1] = note.path[sizeof(note.path) - 1] = 0;
            if (note.title[0])
                show_toast(note.title, note.text, note.path[0] ? note.path : 0);
        }
        break;
    case GUI_MSG_SESSION_READY:
        if (sender == leader_pid())
            boot_ready();
        break;
    case GUI_REQ_TOOLTIP:
        if (size >= sizeof(gui_tooltip_t))
        {
            gui_tooltip_t request = *(const gui_tooltip_t *)message;
            request.text[sizeof(request.text) - 1] = '\0';
            int index = owned(request.window, sender);
            /* Only the window under the pointer may show one. */
            if (index >= 0 && (index == hovered || !request.text[0]))
                show_tip(index, &request);
        }
        break;
    case GUI_REQ_FILES:
        if (size >= sizeof(gui_files_t))
        {
            gui_files_t event = *(const gui_files_t *)message;
            event.type = GUI_EVT_FILES;
            event.path[sizeof(event.path) - 1] = '\0';
            broadcast(&event, sizeof(event));
        }
        break;
    case GUI_REQ_CLIP_SET:
        if (size >= sizeof(gui_clip_t))
        {
            clipboard = *(const gui_clip_t *)message;
            clipboard.data[sizeof(clipboard.data) - 1] = '\0';
            remember_clip();
        }
        break;
    case GUI_REQ_CLIP_ITEM:
        if (size >= sizeof(gui_command_t) && core_process(sender))
        {
            const gui_command_t *ask = (const gui_command_t *)message;
            static gui_clip_t reply;
            if (ask->command < (uint32_t)clip_kept && gui_settings.clip_history)
                reply = clip_history[ask->command];
            else
                reply = (gui_clip_t){.mode = GUI_CLIP_EMPTY};
            reply.type = GUI_EVT_CLIP;
            reply.window = ask->window;
            send(sender, &reply, sizeof(reply));
        }
        break;
    case GUI_REQ_CLIP_PASTE:
        if (size >= sizeof(gui_command_t) && core_process(sender) &&
            ((const gui_command_t *)message)->command < (uint32_t)clip_kept)
        {
            const gui_command_t *paste = (const gui_command_t *)message;
            clipboard = clip_history[paste->command];
            remember_clip();
            if ((index = find(paste->window)) >= 0)
                activate(index); /* the panel's GUI_REQ_TEXT that follows types into it */
        }
        break;
    case GUI_REQ_RECORD:
        if (core_process(sender))
            record_toggle();
        break;
    case GUI_REQ_CLIP_FORGET:
        if (core_process(sender))
        {
            clip_kept = 0;
            for (int i = 0; i < GUI_CLIP_KEPT; ++i)
                clip_history[i] = (gui_clip_t){0};
        }
        break;
    case GUI_REQ_CLIP_GET:
        if (size >= sizeof(gui_header_t))
        {
            gui_clip_t reply = clipboard;
            reply.type = GUI_EVT_CLIP;
            reply.window = ((const gui_header_t *)message)->window;
            send(sender, &reply, sizeof(reply));
        }
        break;
    default:
        break;
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 9)
        return -1;
    app_bind(api);
    gui_info_t info;
    api->gui_info(&info);
    if (info.state != GUI_STARTING && info.state != GUI_RUNNING)
    {
        console_print("The compositor runs only as part of the desktop (/GUI/Desktop.bin).\n");
        return 1;
    }
    if (!gfx_load_font())
        return 1;
    glyphs_load();
    settings_load();
    shortcuts_load();
    sounds_load();
    if (!open_display(gui_settings.width, gui_settings.height) && !open_display(800, 600))
    {
        console_print("Compositor: the display cannot open.\n");
        return 1;
    }
    view_settings(); /* the magnifier and filter of SETUP.CFG */
    boot_load();
    places_load();
    build_cursors();
    idle_since = api->milliseconds();
    drag.target = -1;
    flush();
    gui_header_t ready = {.type = GUI_MSG_READY};
    session_leader = info.leader;
    send(info.leader, &ready, sizeof(ready));
    system_sound(GUI_SOUND_START);
    static uint8_t message[MSG_SIZE_LIMIT];
    for (;;)
    {
        flush();
        uint32_t timeout = places_dirty ? PLACES_DELAY_MS : MSG_WAIT;
        uint32_t panel = panel_wait();
        timeout = panel < timeout ? panel : timeout;
        uint32_t note = toast_wait();
        timeout = note < timeout ? note : timeout;
        uint32_t rest = saver_wait();
        timeout = rest < timeout ? rest : timeout;
        uint32_t hung = hung_wait();
        timeout = hung < timeout ? hung : timeout;
        uint32_t hold = hold_wait();
        timeout = hold < timeout ? hold : timeout;
        uint32_t moving = anim_wait();
        timeout = moving < timeout ? moving : timeout;
        uint32_t filming = record_wait();
        timeout = filming < timeout ? filming : timeout;
        if (night_known && timeout > NIGHT_CHECK_MS)
            timeout = NIGHT_CHECK_MS;
        uint32_t sender = 0;
        int32_t size = api->msg_receive(message, sizeof(message), &sender, timeout);
        if (size < 0)
            break;
        for (unsigned handled = 0; size > 0; ++handled)
        {
            handle(sender, message, (uint32_t)size);
            if (handled >= 128)
                break;
            size = api->msg_receive(message, sizeof(message), &sender, 0);
        }
        if (places_dirty && api->milliseconds() - places_time >= PLACES_DELAY_MS && mode == MODE_NONE)
            places_save();
        check_panels();
        if (toast.shown && toast_wait() == 0)
            hide_toast();
        check_saver();
        view_settings(); /* the night light's hour */
        check_evening();
        check_battery();
        check_calendar();
        check_alarm();
        if (hung_wait() == 0)
            check_hung();
        if (hold_wait() == 0)
            release_keys();
        animate();
        boot_step();
        flush();
        record_frame();
        recheck_pointer();
    }
    return 0;
}
