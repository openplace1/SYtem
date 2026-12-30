#ifndef SYTEM_GUI_INTERNAL_H
#define SYTEM_GUI_INTERNAL_H
#include "gui.h"

typedef struct
{
    uint32_t id;
    uint32_t shm;
    uint32_t *shared;   /* the pixels the compositor shows */
    uint32_t back_shm;  /* 0 when pixels is shared itself (no memory for a second copy) */
    uint32_t *pixels;   /* where the program draws; only finished areas reach shared */
    int width;
    int height;
    rect_t dirty;
    bool has_dirty;
    uint32_t flags;                 /* WINDOW_* it was opened with */
    rect_t glass[GUI_GLASS_LIMIT];  /* parts drawn as glass over what is below them */
    int glass_count;
    int center_half;                /* the middle of the top row asked for, or -1 */
    gui_lens_shape_t lens[GUI_LENS_LIMIT]; /* the lenses named while it is painted */
    int lens_count;
    gui_lens_shape_t lens_sent[GUI_LENS_LIMIT]; /* what the compositor has */
    int lens_sent_count;
} gui_surface_t;

extern gui_surface_t gui_main;

bool gfx_load_font(void);
void gfx_bind(uint32_t *surface, int surface_width, int surface_height);
bool surface_open(gui_surface_t *surface, const gui_spec_t *spec);
void surface_close(gui_surface_t *surface);
void surface_refresh(gui_surface_t *surface, const rect_t *area);
/* Draws the changed area and tells the compositor. */
void surface_paint(gui_surface_t *surface, void (*paint)(void));
/* Draws the window at a new size into new pixels, then hands them to the compositor. */
bool surface_resize(gui_surface_t *surface, int width, int height, void (*resized)(void),
                    void (*paint)(void));
void gui_paint_main(void);
/* The window that menus open over, when it is not the main window (an SDK dialog). */
extern uint32_t gui_popup_parent;
/* An event that is not for an open menu or dialog: new sizes and settings apply at once,
   input is dropped and the rest waits for the main loop. */
void gui_background(const uint8_t *message, uint32_t size, uint32_t sender);
/* The same while the program is busy, as with a long script: the window's keys and mouse wait for
   the main loop in their order instead (at most 64, moves of the pointer folded together). */
void gui_busy(const uint8_t *message, uint32_t size, uint32_t sender);

#endif
