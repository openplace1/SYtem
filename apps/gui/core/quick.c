#include "gpu_api.h"
#include "driver_api.h"
#include "lib/region.h"
#include "gui.h"
#include "ui.h"

/* /GUI/Core/Quick.bin: quick settings, which the clock of the taskbar opens over itself (the
   argument is the clock's place across the screen). At the top the time and the day; then
   switches for the dark colors, Liquid Glass, animations and Do not disturb (QUIET=ON: notes
   go only into this list), which change /GUI/SETUP.CFG at once; buttons for Lock, Calendar and
   Setup; at the bottom the last notes of the desktop (/GUI/NOTICES.TXT, which the compositor
   writes) with Clear. A click outside or Esc closes it. */

#define WIDTH 300
#define MARGIN 14
#define ROW 30
#define CLOCK_H 84
#define NOTE_LIMIT 6
#define NOTE_H (2 * FONT_HEIGHT + 12)

static ui_widget_t widgets[32];
static ui_widget_t *clock_view;
static ui_widget_t *notes_view;
static ui_widget_t *clear_button;
static char clock_shown[16];

/* The notes, newest first: "time<TAB>title<TAB>text" lines */
static char notes_text[GUI_NOTICES_BYTES];
static struct
{
    const char *time, *title, *text;
} notes[NOTE_LIMIT];
static int note_count;

static void read_notes(void)
{
    uint32_t size = 0;
    if (app_api->read_file(GUI_NOTICES_FILE, (uint8_t *)notes_text, sizeof(notes_text) - 1, &size) != FAT32_OK)
        size = 0;
    notes_text[size] = '\0';
    note_count = 0;
    for (char *line = notes_text; *line && note_count < NOTE_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        char *parts[3] = {line, 0, 0};
        for (int part = 1; part < 3; ++part)
        {
            char *tab = parts[part - 1];
            while (*tab && *tab != '\t')
                ++tab;
            if (!*tab)
                break;
            *tab = '\0';
            parts[part] = tab + 1;
        }
        if (parts[1])
        {
            for (char *c = parts[2] ? parts[2] : parts[1]; *c; ++c)
                if (*c == '\r')
                    *c = '\0';
            notes[note_count].time = parts[0];
            notes[note_count].title = parts[1];
            notes[note_count].text = parts[2] ? parts[2] : "";
            ++note_count;
        }
        line = next;
    }
}

static void paint_clock(ui_widget_t *widget)
{
    rect_t area = widget->area;
    char time_text[16], suffix[4], date_text[32];
    if (!gui_clock_texts(time_text, suffix, date_text))
        return;
    text_copy(clock_shown, time_text, sizeof(clock_shown));
    gfx_text_scaled(area.x, area.y + 2, time_text, 3, theme->text);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text_fit(area.x, area.y + 3 * FONT_HEIGHT + 10, date_text, area.w, theme->muted);
    (void)gfx_font(font);
}

static void paint_notes(ui_widget_t *widget)
{
    rect_t area = widget->area;
    if (!note_count)
    {
        gfx_text_fit(area.x, area.y + 6, tr("No notifications"), area.w, theme->muted);
        return;
    }
    for (int i = 0; i < note_count; ++i)
    {
        int y = area.y + i * NOTE_H;
        gfx_soft_round(area.x, y + 2, area.w, NOTE_H - 4, 10, theme->text, 14);
        gfx_soft_round(area.x + 6, y + 9, 3, NOTE_H - 18, 1, theme->accent, 255);
        int time_w = gfx_text_width(notes[i].time);
        gfx_text(area.x + area.w - 10 - time_w, y + 6, notes[i].time, theme->muted);
        gfx_text_fit(area.x + 16, y + 6, notes[i].title, area.w - 32 - time_w, theme->text);
        gfx_text_fit(area.x + 16, y + 8 + FONT_HEIGHT, notes[i].text, area.w - 26, theme->muted);
    }
}

/* Settings */

static int theme_named(const char *name)
{
    for (unsigned i = 0; i < gui_theme_count; ++i)
        if (text_same_nocase(gui_themes[i].name, name))
            return (int)i;
    return 0;
}

static bool dark_now(void)
{
    uint32_t color = gui_themes[gui_settings.theme < gui_theme_count ? gui_settings.theme : 0].window;
    return ((color >> 16 & 255u) + (color >> 8 & 255u) + (color & 255u)) < 3u * 110u;
}

static void save(void)
{
    if (settings_save())
        gui_notify_settings();
}

static void dark_changed(ui_widget_t *widget)
{
    gui_settings.theme = (uint8_t)theme_named(widget->value ? "Dark" : "Blue");
    save();
}

static void glass_changed(ui_widget_t *widget)
{
    gui_settings.glass_lens = widget->value != 0;
    save();
}

static void motion_changed(ui_widget_t *widget)
{
    gui_settings.anim_speed = widget->value ? 100 : 0;
    save();
}

static void quiet_changed(ui_widget_t *widget)
{
    gui_settings.quiet = widget->value != 0;
    save();
}

/* The magnifier at 200% (or off), inverted colors and the night light, as Setup's Accessibility page sets them */
static void zoom_changed(ui_widget_t *widget)
{
    gui_settings.zoom = widget->value ? 200 : 100;
    save();
}

static void invert_changed(ui_widget_t *widget)
{
    gui_settings.color_filter = widget->value ? GUI_FILTER_INVERT : GUI_FILTER_NONE;
    save();
}

static void warm_changed(ui_widget_t *widget)
{
    gui_settings.color_filter = widget->value ? GUI_FILTER_WARM : GUI_FILTER_NONE;
    save();
}

static void record_changed(ui_widget_t *widget)
{
    (void)widget;
    gui_record(); /* the panel goes so the recording starts without it */
    gui_quit();
}

#define BACKLIGHT_LEAST_PERCENT 5

/* The panel's backlight through the display driver (GPU.DRV, gpu_api.h), when one runs */
static uint32_t display_driver;
static int brightness = -1;

static void ask_brightness(void)
{
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.role == DRIVER_ROLE_DISPLAY && info.pid)
            display_driver = info.pid;
    if (!display_driver)
        return;
    gpu_backlight_msg_t ask = {.type = GPU_MSG_BACKLIGHT_GET};
    if (app_api->msg_send(display_driver, &ask, sizeof(ask)) < 0)
        return;
    static uint8_t message[MSG_SIZE_LIMIT];
    uint32_t until = app_api->milliseconds() + 500u;
    for (;;)
    {
        int32_t wait = (int32_t)(until - app_api->milliseconds());
        if (wait <= 0)
            return;
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, (uint32_t)wait);
        const gpu_backlight_msg_t *reply = (const gpu_backlight_msg_t *)message;
        if (size >= (int32_t)sizeof(*reply) && sender == display_driver && reply->type == GPU_MSG_BACKLIGHT)
        {
            if (reply->available)
                brightness = (int)reply->percent;
            return;
        }
    }
}

static void brightness_changed(ui_widget_t *widget)
{
    gpu_backlight_msg_t set = {.type = GPU_MSG_BACKLIGHT_SET, .percent = (uint32_t)widget->value};
    (void)app_api->msg_send(display_driver, &set, sizeof(set));
}

static void lock_clicked(ui_widget_t *widget)
{
    (void)widget;
    gui_lock();
    gui_quit();
}

static void calendar_clicked(ui_widget_t *widget)
{
    (void)widget;
    (void)gui_launch("/GUI/Apps/Calendar.bin", 0);
    gui_quit();
}

static void setup_clicked(ui_widget_t *widget)
{
    (void)widget;
    (void)gui_launch(GUI_SETUP, 0);
    gui_quit();
}

static void clear_clicked(ui_widget_t *widget)
{
    (void)widget;
    (void)app_api->write_file(GUI_NOTICES_FILE, (const uint8_t *)"", 0);
    read_notes();
    ui_enable(clear_button, false);
    ui_refresh(notes_view);
}

static void close_window(void)
{
    gui_quit();
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == 27)
        gui_quit();
}

static void tick(uint32_t now)
{
    (void)now;
    char time_text[16], suffix[4], date_text[32];
    if (gui_clock_texts(time_text, suffix, date_text) && !text_same(time_text, clock_shown))
        ui_refresh(clock_view);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    ask_brightness();
    if (!gui_connect())
        return 1;
    read_notes();
    int shown = note_count ? note_count : 1;
    int notes_h = note_count ? shown * NOTE_H : FONT_HEIGHT + 12;
    int height = MARGIN + CLOCK_H + 7 * ROW + 8 + UI_ROW + 16 + ROW + notes_h + MARGIN + (brightness >= 0 ? ROW : 0);
    gui_info_t info;
    app_api->gui_info(&info);
    uint32_t anchor = info.width - WIDTH / 2 - 8;
    const char *argument = text_arguments();
    if (argument)
        (void)text_parse_number(argument, &anchor);
    int x = gui_panel_popup_x((int)info.width, (int)anchor, WIDTH);
    int y = gui_panel_popup_y((int)info.height, height);
    gui_spec_t spec = {.title = "Quick settings",
                       .width = WIDTH,
                       .height = height,
                       .role = WINDOW_POPUP,
                       .flags = WINDOW_FIXED | gui_panel_popup_flags(),
                       .x = x,
                       .y = y};
    if (!gui_open(&spec))
        return 1;
    rect_t start_part, search_part, clock_part;
    gui_panel_parts((int)info.width, &start_part, &search_part, &clock_part);
    gui_set_anchor(gui_panel_on_screen((int)info.height, clock_part)); /* it grows out of the clock */
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    int top = MARGIN;
    clock_view = ui_canvas(MARGIN, top, -MARGIN, CLOCK_H, paint_clock, 0);
    top += CLOCK_H;
    ui_widget_t *first = ui_check(MARGIN, top, -MARGIN, "Dark colors", dark_now(), dark_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Liquid Glass", gui_settings.glass_lens, glass_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Animations", gui_settings.anim_speed != 0, motion_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Do not disturb", gui_settings.quiet, quiet_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Record the screen", gui_recording(), record_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Magnifier", gui_settings.zoom > 100, zoom_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Inverted colors", gui_settings.color_filter == GUI_FILTER_INVERT,
                   invert_changed);
    top += ROW;
    (void)ui_check(MARGIN, top, -MARGIN, "Night light", gui_settings.color_filter == GUI_FILTER_WARM, warm_changed);
    top += ROW + 8;
    if (brightness >= 0)
    {
        ui_label(MARGIN, top + 6, 96, "Brightness");
        (void)ui_slider(MARGIN + 100, top, -MARGIN, BACKLIGHT_LEAST_PERCENT, 100, brightness, brightness_changed);
        top += ROW;
    }
    int third = (WIDTH - 2 * MARGIN - 16) / 3;
    (void)ui_button(MARGIN, top, third, "Lock", lock_clicked);
    (void)ui_button(MARGIN + third + 8, top, third, "Calendar", calendar_clicked);
    (void)ui_button(MARGIN + 2 * (third + 8), top, third, "Settings", setup_clicked);
    top += UI_ROW + 8;
    ui_separator(MARGIN, top + 2, -MARGIN);
    top += 8;
    ui_label(MARGIN, top + 6, WIDTH / 2, "Notifications")->flags |= UI_BOLD;
    clear_button = ui_button(WIDTH - MARGIN - 80, top + 2, 80, "Clear", clear_clicked);
    ui_enable(clear_button, note_count > 0);
    top += ROW;
    notes_view = ui_canvas(MARGIN, top, -MARGIN, notes_h, paint_notes, 0);
    ui_focus(first);
    ui_run(&(gui_handlers_t){.key = key, .close = close_window, .tick = tick, .tick_ms = 1000});
    return 0;
}
