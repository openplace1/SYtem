#ifndef SYTEM_GUI_PROTOCOL_H
#define SYTEM_GUI_PROTOCOL_H
#include "gui_api.h"
#include <stdint.h>

/*
 * Messages between desktop programs and the compositor (/GUI/Core/Compositor.bin). Programs
 * send requests (GUI_REQ_*) and get events (GUI_EVT_*); the kernel tells each side who sent a
 * message. Window pixels live in shared memory that the program creates for the compositor:
 * width * height 32-bit pixels, row after row.
 */

#define GUI_TITLE_CAPACITY 64u
#define GUI_PATH_CAPACITY 1024u
#define GUI_PROGRAM_CAPACITY 64u
#define GUI_PAYLOAD_CAPACITY 1904u
#define GUI_PLACE INT32_MIN /* gui_create_t.x/y: let the compositor choose */

/* Roles other than WINDOW_NORMAL belong to /GUI/Core programs, except popups. */
enum
{
    WINDOW_NORMAL,  /* frame, title bar and buttons; listed on the taskbar */
    WINDOW_DESKTOP, /* the whole screen, below all other windows */
    WINDOW_PANEL,   /* full width at the top or bottom edge; never takes the keyboard */
    WINDOW_POPUP    /* menus and dialogs above everything; a click outside closes them */
};

/* gui_create_t.flags */
#define WINDOW_FIXED 0x01u     /* the size cannot change and there is no maximize button */
#define WINDOW_MAXIMIZED 0x02u /* open maximized */
#define WINDOW_ROUNDED 0x04u   /* a popup with rounded corners and a soft shadow */
#define WINDOW_FULL 0x08u      /* the content fills the top row too; the capsules float over it */
#define WINDOW_ANIMATED 0x20u  /* the program animates the window's opening itself (Start) */
#define WINDOW_GLASS 0x10u     /* normal windows and popups: the clear byte of the pixels
                                  (PANEL_CLEAR) shows what is below, blurred, as the taskbar
                                  does; a glass popup draws its own shape and shadow */

/* The top row of normal windows: the title capsule at the left, the capsule of the buttons at
   the right. In WINDOW_FULL windows the program's own pixels show there, and the middle,
   GUI_CENTER_HALF to each side of the centre (or as much as GUI_REQ_CENTER asked), belongs to the
   program (the title capsule stops before it). GUI_BUTTONS_WIDTH is how much the capsule of
   the buttons and its gap take at the right; GUI_CAPSULE_ICON is the title capsule with only
   the icon. */
#define GUI_TOP_ROW 30
#define GUI_CENTER_HALF 120
#define GUI_BUTTONS_WIDTH 106
#define GUI_CAPSULE_ICON 29

enum
{
    GUI_REQ_CREATE = 0x100, /* gui_create_t; answered with GUI_EVT_CREATED */
    GUI_REQ_DESTROY,        /* gui_header_t */
    GUI_REQ_PRESENT,        /* gui_area_t: the area changed, in content coordinates */
    GUI_REQ_TITLE,          /* gui_title_t */
    GUI_REQ_ATTACH,         /* gui_attach_t: new pixels after GUI_EVT_RESIZE */
    GUI_REQ_COMMAND,        /* gui_command_t: own windows, or any window for /GUI/Core */
    GUI_REQ_GEOMETRY,       /* gui_area_t: position and content size the program asks for */
    GUI_REQ_DRAG,           /* gui_drag_t: start dragging items while the button is held */
    GUI_REQ_SETTINGS,       /* gui_header_t: /GUI/SETUP.CFG changed */
    GUI_REQ_FILES,          /* gui_files_t: a folder changed; every program hears it */
    GUI_REQ_CLIP_SET,       /* gui_clip_t */
    GUI_REQ_CLIP_GET,       /* gui_header_t; answered with GUI_EVT_CLIP */
    GUI_MSG_READY,          /* compositor to /GUI/Desktop.bin: the display is open */
    GUI_MSG_CLOSE,          /* gui_header_t, program to a helper it started (Start menu): close */
    GUI_MSG_SAVE,           /* gui_save_t, compositor to /GUI/Core/Saver.bin */
    GUI_REQ_SCREENSAVER,    /* gui_header_t: show the screen saver now, as Preview in Setup does */
    GUI_REQ_TOOLTIP,        /* gui_tooltip_t: a label beside a part of the window; no text hides it */
    GUI_REQ_TEXT,           /* gui_text_t, from /GUI/Core programs: typed text for a window */
    GUI_REQ_MENUS,          /* gui_menus_t: the menu titles the title capsule shows */
    GUI_REQ_MENU_OPENED,    /* gui_command_t: menu command - 1 is open now; 0: none is */
    GUI_REQ_MENU_ASK,       /* gui_command_t: open menu command (keys); GUI_EVT_APP_MENU answers */
    GUI_REQ_CENTER,         /* gui_command_t: WINDOW_FULL, the middle of the top row the program
                               uses is command pixels to each side of the centre (default
                               GUI_CENTER_HALF; 0: none, the title capsule may use it) */
    GUI_MSG_LOGIN,          /* gui_login_t, login screen to /GUI/Desktop.bin */
    GUI_MSG_LOGIN_RESULT,   /* gui_command_t, back: command is ACCOUNT_OK or the error */
    GUI_MSG_POWER,          /* gui_command_t, a /GUI/Core program to /GUI/Desktop.bin: GUI_POWER_* */
    GUI_MSG_SESSION_READY,  /* gui_header_t, /GUI/Desktop.bin to the compositor: what the start
                               of the session shows is there; the boot screen may go */
    GUI_REQ_LENS,           /* gui_lens_t: the parts of a panel or glass window that are liquid
                               glass lenses (README: Wygląd szkła) */
    GUI_REQ_LOCK,           /* gui_header_t: lock the screen (README: Blokada ekranu) */
    GUI_REQ_CLIP_ITEM,      /* gui_command_t, /GUI/Core only: text number command of the clipboard
                               history, newest first; GUI_EVT_CLIP answers, empty past the last */
    GUI_REQ_CLIP_PASTE,     /* gui_command_t, /GUI/Core only: history text number command onto
                               the clipboard and to the front; the window gets the keys */
    GUI_REQ_CLIP_FORGET,    /* gui_header_t, /GUI/Core only: empty the clipboard history */
    GUI_REQ_RECORD,         /* gui_header_t, /GUI/Core only: start or stop recording the screen */
    GUI_MSG_RECORD,         /* gui_save_t, compositor to /GUI/Core/Record.bin */
    GUI_REQ_ANCHOR,         /* gui_area_t, before the first present: the button of a panel a
                               popup opens from, in screen coordinates. On the floating taskbar
                               the popup grows out of it and shrinks back into it; on the flat
                               one it slides out of the bar (README: Animacje). */
    GUI_REQ_ANCHOR_POINT,   /* gui_area_t, before the first present: the point a menu was opened
                               at, as x and y from where the popup was asked to open (before the
                               compositor moved it onto the screen). The popup grows out of a
                               small drop there and shrinks back into it, with either taskbar. */
    GUI_REQ_REMOTE,         /* gui_header_t, /GUI/Core/Remote.bin only: the screen for remote
                               access; answered with GUI_EVT_REMOTE (README: Zdalny dostęp) */
    GUI_REQ_REMOTE_SHOT,    /* gui_header_t, from the remote access: copy the screen into its
                               gui_remote_t now and count done up to seq */
    GUI_REQ_REMOTE_INPUT,   /* gui_remote_input_t, from the remote access: a key or the pointer,
                               taken as if it came from the keyboard or the mouse */
    GUI_REQ_NOTIFY          /* gui_notify_t: a notification (it stays in the list of notices);
                               a click on it opens path, when there is one */
};

typedef struct
{
    uint32_t type;
    char title[48];
    char text[120];
    char path[64];
} gui_notify_t;

/* GUI_MSG_POWER */
enum
{
    GUI_POWER_LOGOUT,
    GUI_POWER_RESTART,
    GUI_POWER_OFF,
    GUI_POWER_SUSPEND /* S3, when S3=1 in BOOT.CFG; the session goes on after the wake-up */
};

typedef struct
{
    uint32_t type;
    char name[16];
    char password[64];
} gui_login_t;

enum
{
    GUI_EVT_CREATED = 0x200, /* gui_created_t */
    GUI_EVT_KEY,             /* gui_key_t */
    GUI_EVT_MOUSE,           /* gui_mouse_t */
    GUI_EVT_LEAVE,           /* gui_mouse_t: the pointer left the content */
    GUI_EVT_CLOSE,           /* gui_header_t: close button, Alt+F4, or a click outside a popup */
    GUI_EVT_MENU,            /* gui_header_t: Win key; for panels */
    GUI_EVT_WINDOWS,         /* gui_windows_t: the window list, in parts; for panels */
    GUI_EVT_RESIZE,          /* gui_size_t: draw at this size and attach new pixels */
    GUI_EVT_FOCUS,           /* gui_command_t: command is 1 when focused */
    GUI_EVT_DROP,            /* gui_drop_t */
    GUI_EVT_DRAG_END,        /* gui_drag_end_t: to the program that started a drag */
    GUI_EVT_SETTINGS,        /* gui_header_t: reload /GUI/SETUP.CFG */
    GUI_EVT_FILES,           /* gui_files_t */
    GUI_EVT_CLIP,            /* gui_clip_t */
    GUI_EVT_TEXT,            /* gui_text_t: text typed at once, such as an emoji from the panel */
    GUI_EVT_APP_MENU,        /* gui_app_menu_t: a menu title in the title capsule was chosen */
    GUI_EVT_TONE,            /* gui_command_t: to a window with liquid glass lenses: command is
                                GLASS_TONE_LIGHT or GLASS_TONE_DARK for what is below it now, 0
                                for the theme's own colors (README: Wygląd szkła) */
    GUI_EVT_GLASS,           /* gui_command_t: the glass quality the compositor chose under
                                GLASS=AUTO, GLASS_SIMPLE to GLASS_FULL; to every program */
    GUI_EVT_REMOTE           /* gui_command_t: command is the shared memory of the remote access
                                (gui_remote_t), or a negative error */
};

/* The menus of a window live in its title capsule: the program names them, the compositor
   shows them when the capsule opens and says which one was chosen and where its items go. */
#define GUI_MENU_LIMIT 8u
#define GUI_MENU_TITLE 20u

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t count;
    char titles[GUI_MENU_LIMIT][GUI_MENU_TITLE];
} gui_menus_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    int32_t index; /* of the menu */
    int32_t x;     /* where its items open, in content coordinates (above the content: y < 0) */
    int32_t y;
} gui_app_menu_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
} gui_header_t;

typedef struct
{
    uint32_t type;
    uint32_t tag;      /* returned in GUI_EVT_CREATED */
    uint32_t shm;      /* pixels, shared with the compositor */
    int32_t x;         /* frame position or GUI_PLACE; popups: relative to the parent content */
    int32_t y;
    uint32_t width;    /* content size */
    uint32_t height;
    uint32_t min_width;
    uint32_t min_height;
    uint32_t role;
    uint32_t flags;
    uint32_t parent;   /* popups: window the position refers to, or 0 for the screen */
    char title[GUI_TITLE_CAPACITY];
    char program[GUI_PROGRAM_CAPACITY]; /* whose icon the window shows; empty: the sender */
} gui_create_t;

typedef struct
{
    uint32_t type;
    uint32_t window; /* 0: refused */
    uint32_t tag;
    uint32_t width;  /* content size given; other than asked, the program attaches new pixels */
    uint32_t height;
    uint32_t glyphs; /* shared memory of GLYPHS.DAT that the program may map, or 0 */
} gui_created_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} gui_area_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    char title[GUI_TITLE_CAPACITY];
} gui_title_t;

#define GUI_TEXT_CAPACITY 64u

typedef struct
{
    uint32_t type;
    uint32_t window;
    char text[GUI_TEXT_CAPACITY]; /* UTF-8, ends with a zero */
} gui_text_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t shm;
    uint32_t width;
    uint32_t height;
} gui_attach_t;

enum
{
    WINDOW_ACTIVATE = 1, /* restore, raise and focus */
    WINDOW_MINIMIZE,
    WINDOW_MAXIMIZE,
    WINDOW_RESTORE,
    WINDOW_CLOSE,       /* ask the owner to close it */
    WINDOW_SHOW_DESKTOP, /* window 0, /GUI/Core only: minimize all windows or bring them back */
    WINDOW_FULLSCREEN    /* the whole screen without the frame; the taskbar hides while it is on top;
                            WINDOW_RESTORE brings the frame back */
};

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t command;
} gui_command_t;

/* GUI_REQ_LENS: rounded boxes in content coordinates. The compositor bends what is below them
   like a lens where the pixels are glass (PANEL_GLASS) and lights their edge; the pixels' own
   color stays the tint, and what they draw on the glass stays on it. */
#define GUI_LENS_LIMIT 24u
#define GUI_LENS_PRESSED 0x01u /* held down: the lens bulges under the pointer */
#define GUI_LENS_TONE 0x02u    /* the window follows the tone of what is below (GUI_EVT_TONE) */
#define GUI_LENS_FROST 0x04u   /* plain frost for now (moving): only measured for the tone */
typedef struct
{
    int16_t x, y, w, h;
    uint16_t radius;
    uint8_t flags;  /* GUI_LENS_* */
    uint8_t press;  /* how far it is held down, 0 to 255 (the effect of touch) */
    uint8_t glass;  /* how solid the window's bare glass is there (255 minus its clear byte) */
    uint8_t unused;
    uint32_t color; /* the color of its bare glass, 0xRRGGBB (for the contrast of text on it) */
} gui_lens_shape_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t count;
    gui_lens_shape_t shapes[GUI_LENS_LIMIT];
} gui_lens_t;
_Static_assert(sizeof(gui_lens_t) <= 1024, "lenses must fit one message");

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint8_t key; /* ASCII or KEY_* from input.h */
    uint8_t mods; /* KEY_MOD_* */
} gui_key_t;

#define GUI_MOUSE_DRAG 0x01u /* items are being dragged over the window */

typedef struct
{
    uint32_t type;
    uint32_t window;
    int16_t x; /* relative to the content */
    int16_t y;
    uint8_t buttons;
    uint8_t mods;
    int8_t wheel;
    uint8_t flags;
    uint32_t time; /* when the compositor took it (milliseconds); 0: not known */
} gui_mouse_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t width;
    uint32_t height;
} gui_size_t;

#define WINDOW_FOCUSED 0x01u
#define WINDOW_HIDDEN 0x02u /* minimized */

typedef struct
{
    uint32_t id;
    uint32_t pid;
    uint32_t flags;
    char title[GUI_TITLE_CAPACITY];
    char program[GUI_PROGRAM_CAPACITY];
} gui_entry_t;

#define GUI_ENTRY_PART 7u

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t total; /* normal windows, oldest first */
    uint32_t first; /* index of entries[0] */
    uint32_t count;
    uint32_t popups; /* popup windows open now */
    gui_entry_t entries[GUI_ENTRY_PART];
} gui_windows_t;

/* Dragged or copied items. GUI_ITEMS_FILES: the folder on the first line, then one name per
   line. GUI_ITEMS_LINKS: one "name<TAB>target<TAB>arguments" line per Start menu entry.
   GUI_ITEMS_TEXT: copied text. GUI_ITEMS_TEXT_FILE: the path of a file that holds copied text
   too long for one message. */
enum
{
    GUI_ITEMS_FILES = 1,
    GUI_ITEMS_LINKS,
    GUI_ITEMS_TEXT,
    GUI_ITEMS_TEXT_FILE
};

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t kind;
    uint32_t count;
    char label[GUI_TITLE_CAPACITY];
    char data[GUI_PAYLOAD_CAPACITY];
} gui_drag_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    int16_t x;
    int16_t y;
    uint8_t mods;
    uint8_t reserved[3];
    uint32_t source; /* pid of the program the items came from */
    uint32_t kind;
    uint32_t count;
    char data[GUI_PAYLOAD_CAPACITY];
} gui_drop_t;

typedef struct
{
    uint32_t type;
    uint32_t window;        /* the window the drag started from */
    uint32_t target_pid;    /* 0: dropped where nothing takes it */
    uint32_t target_window;
} gui_drag_end_t;

typedef struct
{
    uint32_t type;
    uint32_t window;
    char path[GUI_PATH_CAPACITY];
} gui_files_t;

enum
{
    GUI_CLIP_EMPTY,
    GUI_CLIP_COPY,
    GUI_CLIP_CUT
};

typedef struct
{
    uint32_t type;
    uint32_t window;
    uint32_t mode;
    uint32_t kind;
    uint32_t count;
    char data[GUI_PAYLOAD_CAPACITY];
} gui_clip_t;

#define GUI_CLIP_KEPT 8 /* texts the clipboard history (Win+V) keeps, in memory only */

_Static_assert(sizeof(gui_drop_t) <= MSG_SIZE_LIMIT, "drop events must fit one message");
_Static_assert(sizeof(gui_windows_t) <= MSG_SIZE_LIMIT, "window lists must fit one message");
_Static_assert(sizeof(gui_create_t) <= MSG_SIZE_LIMIT, "requests must fit one message");

/* A screenshot for /GUI/Core/Saver.bin to write: the BMP file lies in shared memory that only
   the compositor and the saver can map. The saver's exit code is 0 when the file is written. */
typedef struct
{
    uint32_t type;
    uint32_t shm;
    uint32_t size;
    char path[64];
} gui_save_t;

/* The shared memory of a recording (GUI_MSG_RECORD): this, then width * height pixels
   0x00RRGGBB. The compositor puts a frame there and counts frame up when taken has caught up;
   the recorder counts taken up when it has the frame. */
typedef struct
{
    uint32_t width;
    uint32_t height;
    volatile uint32_t frame;
    volatile uint32_t taken;
    volatile uint32_t time_ms; /* of the frame, from the start */
    volatile uint32_t stop;    /* set by the compositor: write the file and end */
    volatile uint32_t full;    /* set by the recorder: the file reached SVR_LIMIT */
    uint32_t reserved;
} gui_record_t;

/* The screen for remote access (GUI_REQ_REMOTE): this, then up to capacity pixels 0x00RRGGBB.
   On GUI_REQ_REMOTE_SHOT the compositor copies the screen there when it fits, with its size
   (0 x 0 when it does not), and sets done to seq. */
typedef struct
{
    uint32_t capacity; /* pixels */
    uint32_t width;
    uint32_t height;
    volatile uint32_t seq;
    volatile uint32_t done;
    uint32_t reserved[3];
} gui_remote_t;

typedef struct
{
    uint32_t type;
    input_event_t event;
} gui_remote_input_t;

/* The label goes above the area, or below it when there is no room; it never takes clicks or
   keys, and the compositor hides it when the pointer is pressed or leaves the window. */
typedef struct
{
    uint32_t type;
    uint32_t window;
    int32_t x; /* the area, in content coordinates */
    int32_t y;
    int32_t width;
    int32_t height;
    char text[48];
} gui_tooltip_t;

#endif
