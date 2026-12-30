#ifndef SYTEM_GPU_EXTEND_H
#define SYTEM_GPU_EXTEND_H
#include <stdbool.h>
#include <stdint.h>
#include "gui_api.h"

/* The extended desktop on Intel Ironlake (README: Rozszerzony pulpit): one wide linear buffer
   in RAM, mapped into the GTT, holds both screens side by side, the monitor right or left of the
   panel. Each plane scans its part out with the buffer's stride from a byte offset (DSPLINOFF)
   into the same surface; the compositor draws the whole as one image. EXTEND_MONITOR makes the
   buffer the monitor's own size for plane B alone (only the monitor, not scaled).
   Pure logic: tools/tests/test_gpu.c tests it on the host. */

#define EXTEND_PAGE 4096u
#define EXTEND_PAGES_LIMIT 8192u /* 32 MiB: two 1920x1080 screens and more */
#define EXTEND_STRIDE_ALIGN 64u  /* the planes' strides are multiples of 64 bytes */

/* Where the monitor is (DRIVER_DEVICE_GPU_EXTEND a - 1) */
enum
{
    EXTEND_RIGHT = 0, /* the monitor right of the panel */
    EXTEND_LEFT,      /* the monitor left of the panel */
    EXTEND_MONITOR,   /* only the monitor, at its own size (the panel is dark) */
    EXTEND_LAYOUTS
};

typedef struct
{
    uint32_t width, height; /* the whole desktop */
    uint32_t pitch;         /* bytes from one row to the next */
    uint32_t bytes, pages;
    uint32_t offset_a;      /* plane A's DSPLINOFF: the panel's first pixel */
    uint32_t offset_b;      /* plane B's DSPLINOFF: the monitor's first pixel */
    uint32_t layout;        /* EXTEND_* */
    gui_screens_t screens;  /* the panel first (it holds the taskbar), then the monitor; only
                               the monitor for EXTEND_MONITOR */
} extend_plan_t;

/* False when a size is out of the planes' range or the buffer would be too big */
static inline bool extend_plan(uint32_t panel_w, uint32_t panel_h, uint32_t monitor_w, uint32_t monitor_h,
                               uint32_t layout, extend_plan_t *plan)
{
    if (layout >= EXTEND_LAYOUTS || panel_w < 320 || panel_h < 200 || monitor_w < 320 || monitor_h < 200 ||
        panel_w > 4096 || panel_h > 4096 || monitor_w > 4096 || monitor_h > 4096 || panel_w + monitor_w > 8192)
        return false;
    bool only = layout == EXTEND_MONITOR;
    uint32_t width = only ? monitor_w : panel_w + monitor_w;
    uint32_t height = only || monitor_h > panel_h ? monitor_h : panel_h;
    uint32_t pitch = (width * 4u + EXTEND_STRIDE_ALIGN - 1u) & ~(EXTEND_STRIDE_ALIGN - 1u);
    uint64_t bytes = (uint64_t)pitch * height;
    uint64_t pages = (bytes + EXTEND_PAGE - 1u) / EXTEND_PAGE;
    if (pages > EXTEND_PAGES_LIMIT)
        return false;
    uint32_t panel_x = layout == EXTEND_LEFT ? monitor_w : 0;
    uint32_t monitor_x = layout == EXTEND_RIGHT ? panel_w : 0;
    *plan = (extend_plan_t){.width = width,
                            .height = height,
                            .pitch = pitch,
                            .bytes = (uint32_t)bytes,
                            .pages = (uint32_t)pages,
                            .offset_a = panel_x * 4u,
                            .offset_b = monitor_x * 4u,
                            .layout = layout,
                            .screens = {.width = width, .height = height, .count = only ? 1u : 2u}};
    gui_screen_t monitor = {(int32_t)monitor_x, 0, (int32_t)monitor_w, (int32_t)monitor_h};
    if (only)
        plan->screens.screens[0] = monitor;
    else
    {
        plan->screens.screens[0] = (gui_screen_t){(int32_t)panel_x, 0, (int32_t)panel_w, (int32_t)panel_h};
        plan->screens.screens[1] = monitor;
    }
    return true;
}

#endif
