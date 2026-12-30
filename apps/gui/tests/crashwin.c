#include "gui.h"

/* /Tests/WINCRASH.BIN: a window that writes to address 0 a second and a half after it opens,
   for the test of the desktop's crash window (README: Okno błędu programu). */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Crash test",
};

static uint32_t opened;

static void paint(void)
{
    gfx_fill(0, 0, gui_width(), gui_height(), 0x30A46Cu);
    gfx_text(16, 16, "This window stops with an error in a moment.", 0xFFFFFFu);
}

static void tick(uint32_t now)
{
    if (now - opened >= 1500u)
        *(volatile uint32_t *)(uintptr_t)0 = 1u;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = "Crash test", .width = 360, .height = 120, .x = 40, .y = 40};
    if (!gui_open(&spec))
        return 1;
    opened = app_api->milliseconds();
    gui_run(&(gui_handlers_t){.paint = paint, .tick = tick, .tick_ms = 100});
    return 0;
}
