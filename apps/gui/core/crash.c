#include "ui.h"
#include "lib/region.h"

/* /GUI/Core/Crash.bin PROGRAM<TAB>TITLE<TAB>REASON: the window the desktop opens when a
   program stops with an error (a processor exception, no memory or no stack). It says which
   program stopped and why, and offers Restart (the program again), Show log (the system log,
   where the desktop wrote the same line) and Close. */

#define LOG_PATH "/SYSTEM/LOG.TXT"

static ui_widget_t widgets[8];
static char program[PATH_CAPACITY];
static char title[GUI_TITLE_CAPACITY];
static char heading[GUI_TITLE_CAPACITY + 48];
static char reason[160];

static void restart_clicked(ui_widget_t *widget)
{
    (void)widget;
    int32_t result = gui_launch(program, "");
    if (result < 0)
    {
        gui_alert(heading, gui_error_text(result));
        return;
    }
    gui_quit();
}

static void log_clicked(ui_widget_t *widget)
{
    (void)widget;
    int32_t result = gui_open_path(LOG_PATH);
    if (result < 0)
        gui_alert(heading, gui_error_text(result));
}

static void close_clicked(ui_widget_t *widget)
{
    (void)widget;
    gui_quit();
}

/* The red sign beside the texts */
static void paint_sign(ui_widget_t *widget)
{
    int x = widget->area.x, y = widget->area.y;
    gfx_round_box(x, y, 40, 40, 20, 0xE5484Du, 0xE5484Du);
    gfx_fill(x + 18, y + 9, 4, 15, 0xFFFFFFu);
    gfx_fill(x + 18, y + 28, 4, 4, 0xFFFFFFu);
}

static void take(const char **from, char *into, unsigned capacity)
{
    unsigned used = 0;
    const char *p = *from;
    while (*p && *p != '\t')
    {
        if (used + 1 < capacity)
            into[used++] = *p;
        ++p;
    }
    into[used] = '\0';
    *from = *p ? p + 1 : p;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    const char *argument = text_arguments();
    take(&argument, program, sizeof(program));
    take(&argument, title, sizeof(title));
    take(&argument, reason, sizeof(reason));
    if (!title[0])
        text_copy(title, program[0] ? path_name(program) : "A program", sizeof(title));
    text_append(text_append(text_append(heading, title), " "), tr("stopped working"));
    gui_spec_t spec = {.title = "Program error", .width = 460, .height = 178, .flags = WINDOW_FIXED,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_canvas(18, 18, 40, 40, paint_sign, 0);
    ui_label(74, 18, -18, heading)->flags |= UI_BOLD;
    ui_label(74, 42, -18, reason[0] ? reason : tr("A processor error stopped it"))->flags |= UI_WRAP;
    ui_label(74, 84, -18, "Unsaved changes in it are lost. The system log has the details.")->flags |= UI_WRAP;
    ui_button(-336, -42, 104, "Show log", log_clicked);
    ui_widget_t *restart = ui_button(-224, -42, 104, "Restart", restart_clicked);
    restart->flags |= UI_DEFAULT;
    ui_button(-112, -42, 96, "Close", close_clicked)->flags |= UI_CANCEL;
    if (!program[0])
        ui_enable(restart, false);
    ui_focus(restart);
    ui_run(&(gui_handlers_t){0});
    return 0;
}
