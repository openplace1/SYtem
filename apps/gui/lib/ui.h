#ifndef SYTEM_UI_H
#define SYTEM_UI_H
#include "glass.h"
#include "gui.h"

/* The SDK: ready widgets for desktop programs, drawn in the colors of the theme and worked by
   mouse and keyboard the same way in every program.

   A program keeps its widgets in an array, gives it to ui_begin and adds widgets with the
   ui_* functions below, then calls ui_run instead of gui_run. Places are in pixels of the
   window content: a negative x or y counts from the right or bottom edge, and a width or
   height of 0 or less stretches the widget to that distance from the right or bottom edge,
   so widgets follow the window when it changes size. Tab and Shift+Tab move the focus, Space
   and Enter press, arrows change choices, Esc presses the Cancel button.

   Widgets call their action after every change the user makes; the widget is passed in, so
   one function can serve several. Programs read and change the fields of a widget directly
   and call ui_refresh(widget) after changing it. See /Docs/SDK.txt for a walk through. */

enum
{
    UI_LABEL = 1,
    UI_BUTTON,
    UI_TOOL,      /* a flat toolbar button with a 16x16 icon */
    UI_CHECK,
    UI_RADIO,
    UI_FIELD,     /* one line of text */
    UI_LIST,
    UI_DROPDOWN,
    UI_SLIDER,
    UI_SPIN,      /* a number with - and + */
    UI_PROGRESS,
    UI_TABS,
    UI_GROUP,     /* a frame with a title around other widgets */
    UI_SEPARATOR,
    UI_COLOR,     /* a color that opens the color dialog */
    UI_CANVAS,    /* drawn and worked by the program */
    UI_MENUBAR,
    UI_STATUS,
    UI_SCROLL,    /* a scroll bar for a canvas */
    UI_BAR        /* a floating glass box that other floating widgets stand on */
};

#define UI_HIDDEN 0x0001u
#define UI_DISABLED 0x0002u
#define UI_DEFAULT 0x0004u    /* button: Enter presses it */
#define UI_CANCEL 0x0008u     /* button: Esc presses it */
#define UI_FOCUSABLE 0x0010u  /* canvas: takes the keyboard focus */
#define UI_ALIGN_RIGHT 0x0020u
#define UI_ALIGN_CENTER 0x0040u
#define UI_MUTED 0x0080u      /* label in the muted color */
#define UI_BOLD 0x0100u
#define UI_HORIZONTAL 0x0200u /* scroll bar */
#define UI_BARE 0x0200u       /* field: no background or frame; the program paints them below */
#define UI_TOGGLE 0x0400u     /* tool: shows pressed while value is not 0 */
#define UI_NUMBER 0x0800u     /* field: digits only */
#define UI_WRAP 0x1000u       /* label: breaks into lines */
#define UI_TAB_KEYS 0x2000u   /* canvas: hears Tab itself; Ctrl+Tab moves the focus */
#define UI_NO_FOCUS 0x4000u   /* never takes the keyboard focus, like calculator keys */
#define UI_OPAQUE 0x8000u     /* canvas: paints every pixel of its area, so the window's
                                 background is not painted under it first (no blank frame) */
#define UI_FLOAT 0x10000u     /* floats over the rest of the window: drawn after it (bars and the
                                 status as glass), and takes the mouse before what is below */

/* What a canvas hears through its mouse function; x and y are inside the canvas. */
enum
{
    UI_MOUSE_PRESS,
    UI_MOUSE_DOUBLE,
    UI_MOUSE_DRAG,
    UI_MOUSE_RELEASE,
    UI_MOUSE_MOVE,
    UI_MOUSE_LEAVE,
    UI_MOUSE_RIGHT,      /* right button pressed */
    UI_MOUSE_RIGHT_DRAG, /* moved with the right button held */
    UI_MOUSE_RIGHT_UP,
    UI_MOUSE_WHEEL       /* x is the number of steps, positive down */
};

/* Small pictures for tools: up to 8 keys, a color for each, ' ' is clear. */
typedef struct
{
    char keys[8];
    uint32_t colors[8];
    char pixels[16][16] __attribute__((nonstring));
} ui_icon_t;

/* A menu of the menu bar; items may change before it opens. */
typedef struct
{
    const char *title;
    gui_menu_item_t *items;
    unsigned count;
} ui_menu_t;

typedef struct ui_widget ui_widget_t;

struct ui_widget
{
    uint8_t type;
    uint8_t page;  /* shown only while the tabs show this page (1 is the first); 0 always */
    uint32_t flags;
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    rect_t area;   /* the place in the window now */
    const char *text;
    int value;     /* check: 0 or 1; radio: 1 when chosen; slider, spin, progress; list,
                      dropdown and tabs: the chosen item; color: 0xRRGGBB; menu bar: the menu */
    int min;
    int max;
    int step;
    int id;        /* radio: its value in the group; tool: anything; menu bar: the chosen item */
    int group;     /* radio: the group */
    const char *const *items; /* list, dropdown, tabs: the texts */
    int count;
    const char *(*item)(ui_widget_t *widget, int index); /* list: row text when items is 0 */
    /* list: draws a row itself, in color, instead of the text */
    void (*draw)(ui_widget_t *widget, int index, const rect_t *row, uint32_t color);
    char *buffer;  /* field */
    unsigned capacity;
    int caret;     /* field: caret and the other end of the selection */
    int anchor;
    int offset;    /* field: first character shown */
    scroll_t scroll;   /* list; scroll bar: points at the scroll of the view */
    scroll_t *target;
    const ui_icon_t *icon;
    const ui_menu_t *menus;
    void (*action)(ui_widget_t *widget);
    void (*paint)(ui_widget_t *widget);                           /* canvas */
    void (*mouse)(ui_widget_t *widget, int event, int x, int y);  /* canvas */
    bool (*key)(ui_widget_t *widget, uint8_t key, uint8_t mods);  /* canvas with focus */
    bool (*typed)(ui_widget_t *widget, const char *text);         /* canvas with focus: UTF-8 */
    void *data;
};

typedef struct
{
    ui_widget_t *widgets;
    int count;
    int capacity;
    int focus;
    int hover;
    int pressed;   /* a button held down, or a slider, list or scroll bar being dragged */
    int page;      /* the page the tabs show */
    int width;
    int height;
    int pointer_x;
    int pointer_y;
    bool focus_shown;
    int result;    /* dialogs: what ui_dialog returns */
    bool done;
    void *surface; /* where the form is drawn; 0 for the main window */
} ui_form_t;

/* The form of the main window, set up by ui_begin. */
extern ui_form_t ui_main;

void ui_begin(ui_widget_t *widgets, int capacity);
/* Adds a widget to the form that ui_begin set up last, or that ui_dialog builds now. */
ui_widget_t *ui_add(uint8_t type, int x, int y, int w, int h, const char *text);
ui_widget_t *ui_label(int x, int y, int w, const char *text);
ui_widget_t *ui_button(int x, int y, int w, const char *text, void (*action)(ui_widget_t *));
ui_widget_t *ui_tool(int x, int y, const ui_icon_t *icon, const char *text, void (*action)(ui_widget_t *));
ui_widget_t *ui_check(int x, int y, int w, const char *text, bool checked, void (*action)(ui_widget_t *));
ui_widget_t *ui_radio(int x, int y, int w, const char *text, int group, int id, bool chosen,
                      void (*action)(ui_widget_t *));
ui_widget_t *ui_field(int x, int y, int w, char *buffer, unsigned capacity, void (*action)(ui_widget_t *));
ui_widget_t *ui_list(int x, int y, int w, int h, const char *const *items, int count,
                     void (*action)(ui_widget_t *));
ui_widget_t *ui_dropdown(int x, int y, int w, const char *const *items, int count, int chosen,
                         void (*action)(ui_widget_t *));
ui_widget_t *ui_slider(int x, int y, int w, int min, int max, int value, void (*action)(ui_widget_t *));
ui_widget_t *ui_spin(int x, int y, int w, int min, int max, int step, int value, void (*action)(ui_widget_t *));
ui_widget_t *ui_progress(int x, int y, int w, int value);
ui_widget_t *ui_tabs(int x, int y, int w, const char *const *items, int count, void (*action)(ui_widget_t *));
ui_widget_t *ui_group(int x, int y, int w, int h, const char *title);
ui_widget_t *ui_separator(int x, int y, int w);
ui_widget_t *ui_color(int x, int y, int w, uint32_t color, void (*action)(ui_widget_t *));
ui_widget_t *ui_canvas(int x, int y, int w, int h, void (*paint)(ui_widget_t *),
                       void (*mouse)(ui_widget_t *, int, int, int));
ui_widget_t *ui_scrollbar(int x, int y, int w, int h, scroll_t *target, bool horizontal,
                          void (*action)(ui_widget_t *));
/* The menu bar sits at the top; its action hears value (the menu) and id (the item). */
ui_widget_t *ui_menubar(const ui_menu_t *menus, int count, void (*action)(ui_widget_t *));
/* The status floats at the bottom as a glass pill; text on the left, items on the right. A
   program that keeps UI_STATUS_HEIGHT free at the bottom shows it on the window background;
   one that lets its content run under it leaves ui_bottom() free at the end of what it shows. */
ui_widget_t *ui_status(const char *text);
/* A floating glass box (radius: half the height for low ones) */
ui_widget_t *ui_bar(int x, int y, int w, int h);
/* The tools given float in one glass bar: in a WINDOW_FULL window it stands in the middle of
   the top row, between the title capsule and the buttons, when there is room, else just below
   the row; in other windows at the top left. gaps: bit i leaves a space after tool i. Hidden
   tools leave the bar; with all hidden it hides. */
ui_widget_t *ui_toolbar(ui_widget_t *const *tools, int count, uint32_t gaps);
/* One widget, such as tabs, stands where the toolbar would (instead of one) */
void ui_top_widget(ui_widget_t *widget);
/* Where the program's own things start so that nothing floating at the top covers them: the
   top row of a WINDOW_FULL window and the toolbar below it */
int ui_top(void);
/* What the floating status covers at the bottom (0 without it) */
int ui_bottom(void);

/* Heights of the standard parts, for placing the rest. */
#define UI_ROW 26        /* buttons, fields, dropdowns, checks */
#define UI_MENUBAR_HEIGHT 0 /* the menus live in the title capsule of the window */
#define UI_TOOLBAR_HEIGHT 30
#define UI_STATUS_HEIGHT 32  /* the room under the floating status pill */
#define UI_STATUS_PILL 24
#define UI_BAR_HEIGHT 26     /* the glass bar of tools */
#define UI_LIST_ROW 20

void ui_refresh(const ui_widget_t *widget);
void ui_set_text(ui_widget_t *widget, const char *text);
void ui_set_value(ui_widget_t *widget, int value);
void ui_enable(ui_widget_t *widget, bool enabled);
void ui_show(ui_widget_t *widget, bool shown);
void ui_focus(ui_widget_t *widget);
bool ui_focused(const ui_widget_t *widget);
/* The id of the chosen radio of a group, or -1. */
int ui_radio_value(int group);
void ui_radio_choose(int group, int id);
/* A list or dropdown takes new items; the choice stays when it still exists. */
void ui_set_items(ui_widget_t *widget, const char *const *items, int count);
/* Places the widgets again after the program changed their places. */
void ui_layout(void);

/* Runs the main window. Handlers given here hear what the widgets do not take: keys the focused
   widget leaves (shortcuts), drops, settings, ticks and so on; paint draws over the widgets. */
void ui_run(const gui_handlers_t *handlers);

/* Text on the clipboard, also longer than one message: copied text is kept in /GUI/CLIP.TXT
   when it does not fit. ui_paste asks for the clipboard; the text arrives through paste. */
void ui_copy(const char *text, unsigned length);
void ui_paste(void (*paste)(const char *text, unsigned length));

/* Dialogs: a form in a window above the main one. build adds the widgets with ui_* calls;
   an action calls ui_dialog_end with the result. Returns that result, or -1 for Esc or close. */
int ui_dialog(const char *title, int width, int height, ui_widget_t *widgets, int capacity,
              void (*build)(void));
void ui_dialog_end(int result);

/* Asks for a file. extension, such as "BMP", limits the list; 0 shows all files. The path
   holds the start and comes back with the choice. */
bool ui_open_file(const char *title, const char *extension, char *path, unsigned capacity);
bool ui_save_file(const char *title, const char *extension, char *path, unsigned capacity);
bool ui_pick_color(const char *title, uint32_t *color);

/* Drawing helpers that the widgets use, for programs that draw their own. */
void ui_draw_icon(int x, int y, const ui_icon_t *icon, bool dimmed);
/* Reads icons of these names from an icon file (lib/gui.h); those it lacks stay empty. */
void ui_icons_read(const char *path, const char *const *names, ui_icon_t *const *icons, unsigned count);
void ui_tool_icons_ready(void);
void ui_draw_sunken(int x, int y, int w, int h);
void ui_draw_scroll(const scroll_t *scroll, const rect_t *area, bool horizontal);

/* Icons for the usual commands. */
extern ui_icon_t ui_icon_new;
extern ui_icon_t ui_icon_open;
extern ui_icon_t ui_icon_save;
extern ui_icon_t ui_icon_cut;
extern ui_icon_t ui_icon_copy;
extern ui_icon_t ui_icon_paste;
extern ui_icon_t ui_icon_undo;
extern ui_icon_t ui_icon_redo;
extern ui_icon_t ui_icon_find;
extern ui_icon_t ui_icon_up;
extern ui_icon_t ui_icon_folder_new;

/* Liquid glass: every number of its look in one place, for the compositor, the panels, the
   widgets and the programs of SYStore alike (README: Wygląd szkła). The settings of Setup
   change some of them (ui_glass reads gui_settings each time). */
typedef struct
{
    glass_lens_t lens;          /* panels, the Start panel, menus: glass_adapt makes it smaller
                                   for small parts */
    glass_lens_t control;       /* buttons, switches, sliders inside programs */
    int quality;                /* GLASS_SIMPLE, GLASS_MEDIUM or GLASS_FULL now */
    unsigned saturation;        /* 256 keeps the colors */
    unsigned dispersion;        /* 0 to 256 */
    unsigned specular;          /* 0 to 256 */
    unsigned noise;             /* 0 to 8 */
    int light_x, light_y;       /* toward the light when the pointer is far, 256 long */
    unsigned pointer_light;     /* how much the pointer turns the light toward itself, 0 to 256 */
    unsigned press_scale;       /* 256 is the full size: a held part shrinks to this */
    unsigned elasticity;        /* how far a held part stretches toward the pointer, 256 = all */
    unsigned bulge;             /* how much a held lens bends more under the pointer, 0 to 256 */
    uint32_t press_ms, release_ms, morph_ms;
    int smoothing;              /* pixels over which neighbouring shapes melt together */
    bool opaque;                /* reduce transparency and motion, or no effects: solid glass */
    bool blur;                  /* what is below glass is blurred */
    int blur_radius;            /* of each of the two box passes, pixels of a half size picture */
    int tone;                   /* 0: follows what is below (adaptive), or GLASS_TONE_LIGHT/DARK */
} ui_glass_t;

const ui_glass_t *ui_glass(void);
/* Liquid glass's lens (glass_draw, the same arguments and answer), drawn by the GPU where it
   was measured faster on this computer (README: Grafika na GPU, G4c): the source, the target
   and the map's texture (made here, in memory of its own) must lie in memory given to
   gfx_gpu_surface; a pressed lens's bulge and the noise stay the processor's. */
unsigned gfx_glass_draw(const glass_map_t *map, int x, int y, const glass_source_t *source,
                        const glass_target_t *target, const glass_look_t *look);

#endif
