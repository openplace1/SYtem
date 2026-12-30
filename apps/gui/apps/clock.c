#include "lib/region.h"
#include "ui.h"

/* /GUI/Apps/Clock.bin: an analog or digital clock with the date, a stopwatch with laps,
   a countdown timer and a daily alarm, which the desktop rings as a note while Clock is closed
   (composit.c). The time comes from the computer's clock. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Clock",
    .keys = "abcde",
    .colors = {0x2F81F7u, 0xFFFFFFu, 0x3A4250u, 0x1E242Eu, 0xE53935u},
    .pixels = {
        "                                ",
        "                                ",
        "            aaaaaaaa            ",
        "          aaaaaaaaaaaa          ",
        "        aaaaabbbbbbaaaaa        ",
        "       aaabbbbbbbbbbbbaaa       ",
        "      aaabbbbbbbcbbbbbbaaa      ",
        "     aaabbcbbbbbbbbbcbbbaaa     ",
        "    aaabbbbbbbddbbbbbbbbbaaa    ",
        "    aabbbbbbbbddbbbbbbbbbbaa    ",
        "   aabbcbbbbbbddbbbbbbbbcbbaa   ",
        "   aabbbbbbbbbddbbbbbbbbbbbaa   ",
        "  aaabbbbbbbbbddbbbbbbbbbbbaaa  ",
        "  aabbbbbbbbbbddbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbddbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbddbbbbbbbbbbbbaa  ",
        "  aabbcbbbbbbbddedbbbbbbbbcbaa  ",
        "  aabbbbbbbbbbbbddddbbbbbbbbaa  ",
        "  aabbbbbbbbbbbbbbdddbbbbbbbaa  ",
        "  aaabbbbbbbbbbbbbbddddbbbbaaa  ",
        "   aabbbbbbbbbbbbbbbbdbbcbbaa   ",
        "   aabbcbbbbbbbbbbbbbbbbbbbaa   ",
        "    aabbbbbbbbbbbbbbbbbbbbaa    ",
        "    aaabbbbbbbbbbbbbbbbbbaaa    ",
        "     aaabbbcbbbbbbbbcbbbaaa     ",
        "      aaabbbbbbbbbbbbbbaaa      ",
        "       aaabbbbbbcbbbbbaaa       ",
        "        aaaaabbbbbbaaaaa        ",
        "          aaaaaaaaaaaa          ",
        "            aaaaaaaa            ",
        "                                ",
        "                                ",
    },
};

#define CONFIG "/GUI/CLOCK.CFG"
#define LAP_LIMIT 99

/* sin(i * 6 degrees) * 1000; cos is 15 steps further. */
static const int16_t sine[60] = {
    0,    105,  208,  309,  407,  500,  588,  669,  743,  809,  866,  914,  951,  978,  995,
    1000, 995,  978,  951,  914,  866,  809,  743,  669,  588,  500,  407,  309,  208,  105,
    0,    -105, -208, -309, -407, -500, -588, -669, -743, -809, -866, -914, -951, -978, -995,
    -1000, -995, -978, -951, -914, -866, -809, -743, -669, -588, -500, -407, -309, -208, -105};

static const char *const tab_names[4] = {"Clock", "Stopwatch", "Timer", "Alarm"};

static ui_widget_t widgets[40];
static ui_widget_t *tabs;
static ui_widget_t *face;
static ui_widget_t *watch_view;
static ui_widget_t *timer_view;
static ui_widget_t *alarm_view;
static ui_widget_t *start_button;
static ui_widget_t *lap_button;
static ui_widget_t *lap_list;
static ui_widget_t *timer_start;
static ui_widget_t *timer_progress;
static ui_widget_t *spins[3];
static ui_widget_t *alarm_spins[2];
static ui_widget_t *alarm_check;

static rtc_time_t now_time;
static bool analog = true;
static bool show_seconds = true;
static bool hours24 = true;

/* Stopwatch */
static bool watch_running;
static uint32_t watch_start;
static uint32_t watch_total;
static uint32_t lap_start_total;
static char lap_texts[LAP_LIMIT][40];
static const char *lap_items[LAP_LIMIT];
static int lap_count;

/* Timer */
static bool timer_running;
static bool timer_paused;
static uint32_t timer_length;
static uint32_t timer_end;
static uint32_t timer_left;

/* Alarm */
static bool alarm_on;
static int alarm_hour = 7;
static int alarm_minute = 0;
static int alarm_rung_minute = -1;

static int day_of_week(int year, int month, int day)
{
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3)
        --year;
    return (year + year / 4 - year / 100 + year / 400 + offsets[month - 1] + day) % 7;
}

static char *two(char *out, int value)
{
    return text_append_two_digits(out, (uint32_t)value);
}

static char *time_text(char *out, int hour, int minute, int second, bool seconds)
{
    int shown = hour;
    if (!hours24)
    {
        shown = hour % 12;
        if (!shown)
            shown = 12;
    }
    char *end = hours24 ? two(out, shown) : text_append_number(out, (uint32_t)shown);
    end = two(text_append(end, ":"), minute);
    if (seconds)
        end = two(text_append(end, ":"), second);
    if (!hours24)
        end = text_append(end, hour < 12 ? " AM" : " PM");
    return end;
}

/* Elapsed milliseconds as M:SS.cc, or H:MM:SS.cc past an hour. */
static void watch_text(char *out, uint32_t ms)
{
    uint32_t centi = ms / 10 % 100;
    uint32_t seconds = ms / 1000;
    char *end = out;
    if (seconds >= 3600)
        end = text_append(text_append_number(end, seconds / 3600), ":");
    end = two(end, (int)(seconds / 60 % 60));
    end = two(text_append(end, ":"), (int)(seconds % 60));
    two(text_append(end, "."), (int)centi);
}

static uint32_t watch_now(void)
{
    return watch_total + (watch_running ? app_api->milliseconds() - watch_start : 0);
}

/* Drawing */

static void disc(int cx, int cy, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; ++dy)
    {
        int span = 0;
        while ((span + 1) * (span + 1) + dy * dy <= r * r)
            ++span;
        gfx_fill(cx - span, cy + dy, 2 * span + 1, 1, color);
    }
}

static void thick_line(int x0, int y0, int x1, int y1, int width, uint32_t color)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int error = dx + dy;
    for (;;)
    {
        gfx_fill(x0 - width / 2, y0 - width / 2, width, width, color);
        if (x0 == x1 && y0 == y1)
            break;
        int twice = 2 * error;
        if (twice >= dy)
        {
            error += dy;
            x0 += sx;
        }
        if (twice <= dx)
        {
            error += dx;
            y0 += sy;
        }
    }
}

static void hand(int cx, int cy, int step, int length, int tail, int width, uint32_t color)
{
    step = (step % 60 + 60) % 60;
    int s = sine[step];
    int c = sine[(step + 15) % 60];
    thick_line(cx - s * tail / 1000, cy + c * tail / 1000, cx + s * length / 1000, cy - c * length / 1000, width,
               color);
}

static void paint_face(ui_widget_t *widget)
{
    rect_t a = widget->area;
    rtc_time_t t = now_time;
    char text[48];
    char date[64];
    char *end = text_append(date, gui_day_name((unsigned)day_of_week(t.year, t.month, t.day), false));
    end = text_append(end, ", ");
    end = text_append_number(end, t.day);
    end = text_append(text_append(end, " "), gui_month_name(t.month, false));
    text_append_number(text_append(end, " "), t.year);
    if (!analog)
    {
        time_text(text, t.hour, t.minute, t.second, show_seconds);
        int scale = gfx_text_width(text) * 5 <= a.w - 20 ? 5 : (gfx_text_width(text) * 4 <= a.w - 20 ? 4 : 3);
        int width = gfx_text_width(text) * scale;
        int y = a.y + (a.h - FONT_HEIGHT * scale) / 2 - 16;
        gfx_text_scaled(a.x + (a.w - width) / 2, y, text, scale, theme->text);
        gfx_text(a.x + (a.w - gfx_text_width(date)) / 2, y + FONT_HEIGHT * scale + 16, date, theme->muted);
        return;
    }
    int r = (a.h - 60 < a.w - 20 ? a.h - 60 : a.w - 20) / 2;
    int cx = a.x + a.w / 2;
    int cy = a.y + 8 + r;
    disc(cx, cy + 3, r, theme->line);
    disc(cx, cy, r, theme->accent);
    disc(cx, cy, r - 4, theme->field);
    for (int i = 0; i < 60; ++i)
    {
        int s = sine[i];
        int c = sine[(i + 15) % 60];
        int at = r - 12;
        int x = cx + s * at / 1000;
        int y = cy - c * at / 1000;
        if (i % 5 == 0)
            gfx_fill(x - 2, y - 2, 4, 4, theme->text);
        else
            gfx_fill(x, y, 1, 1, theme->muted);
    }
    for (int hour = 1; hour <= 12; ++hour)
    {
        int s = sine[hour * 5 % 60];
        int c = sine[(hour * 5 + 15) % 60];
        int at = r - 30;
        char number[4];
        text_append_number(number, (uint32_t)hour);
        gfx_text(cx + s * at / 1000 - gfx_text_width(number) / 2, cy - c * at / 1000 - FONT_HEIGHT / 2, number,
                 theme->text);
    }
    hand(cx, cy, t.hour % 12 * 5 + t.minute / 12, r * 50 / 100, 10, 5, theme->text);
    hand(cx, cy, t.minute, r * 75 / 100, 12, 3, theme->text);
    if (show_seconds)
        hand(cx, cy, t.second, r * 85 / 100, 16, 1, 0xD03030);
    disc(cx, cy, 4, show_seconds ? 0xD03030 : theme->text);
    time_text(text, t.hour, t.minute, t.second, show_seconds);
    gfx_text(cx - gfx_text_width(text) / 2, cy + r + 12, text, theme->text);
    gfx_text(cx - gfx_text_width(date) / 2, cy + r + 30, date, theme->muted);
}

static void big_text(const rect_t *a, const char *text, uint32_t color)
{
    int scale = gfx_text_width(text) * 4 <= a->w - 16 ? 4 : 3;
    int width = gfx_text_width(text) * scale;
    gfx_text_scaled(a->x + (a->w - width) / 2, a->y + (a->h - FONT_HEIGHT * scale) / 2, text, scale, color);
}

static void paint_watch(ui_widget_t *widget)
{
    char text[32];
    watch_text(text, watch_now());
    ui_draw_sunken(widget->area.x, widget->area.y, widget->area.w, widget->area.h);
    big_text(&widget->area, text, watch_running ? theme->text : theme->muted);
}

static void paint_timer(ui_widget_t *widget)
{
    char text[32];
    uint32_t left = timer_left;
    if (timer_running && !timer_paused)
    {
        int32_t rest = (int32_t)(timer_end - app_api->milliseconds());
        left = rest > 0 ? (uint32_t)rest : 0;
    }
    uint32_t seconds = (left + 999) / 1000;
    char *end = two(text, (int)(seconds / 3600));
    end = two(text_append(end, ":"), (int)(seconds / 60 % 60));
    two(text_append(end, ":"), (int)(seconds % 60));
    ui_draw_sunken(widget->area.x, widget->area.y, widget->area.w, widget->area.h);
    big_text(&widget->area, text, timer_running && !timer_paused ? theme->text : theme->muted);
}

static void paint_alarm(ui_widget_t *widget)
{
    rect_t a = widget->area;
    char text[48];
    char *end = time_text(text, alarm_hour, alarm_minute, 0, false);
    (void)end;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    big_text(&a, text, alarm_on ? theme->text : theme->muted);
    const char *note = alarm_on ? "The alarm rings every day, also while Clock is closed." : "The alarm is off.";
    gfx_text(a.x + (a.w - gfx_text_width(note)) / 2, a.y + a.h - FONT_HEIGHT - 8, note, theme->muted);
}

/* Settings */

static void save_settings(void)
{
    char text[128];
    char *end = text_append(text, "ANALOG=");
    end = text_append(end, analog ? "1" : "0");
    end = text_append(text_append(end, "\nSECONDS="), show_seconds ? "1" : "0");
    end = text_append(text_append(end, "\nHOURS24="), hours24 ? "1" : "0");
    end = text_append(text_append(end, "\nALARM="), alarm_on ? "1" : "0");
    end = text_append_number(text_append(end, "\nALARM_HOUR="), (uint32_t)alarm_hour);
    end = text_append_number(text_append(end, "\nALARM_MINUTE="), (uint32_t)alarm_minute);
    end = text_append(end, "\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)text, (uint32_t)(end - text));
}

static void load_settings(void)
{
    static char text[256];
    uint32_t count = 0;
    if (app_api->read_file(CONFIG, (uint8_t *)text, sizeof(text) - 1, &count) != FAT32_OK)
        return;
    text[count] = '\0';
    const char *line = text;
    while (*line)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        uint32_t number = 0;
        if (text_starts_with(line, "ANALOG="))
            analog = line[7] == '1';
        else if (text_starts_with(line, "SECONDS="))
            show_seconds = line[8] == '1';
        else if (text_starts_with(line, "HOURS24="))
            hours24 = line[8] == '1';
        else if (text_starts_with(line, "ALARM="))
            alarm_on = line[6] == '1';
        else if (text_starts_with(line, "ALARM_HOUR=") && text_parse_number(line + 11, &number) && number < 24)
            alarm_hour = (int)number;
        else if (text_starts_with(line, "ALARM_MINUTE=") && text_parse_number(line + 13, &number) && number < 60)
            alarm_minute = (int)number;
        line = *end ? end + 1 : end;
    }
}

/* Actions */

static void tab_changed(ui_widget_t *widget)
{
    (void)widget;
}

static void style_changed(ui_widget_t *widget)
{
    analog = ui_radio_value(1) == 0;
    (void)widget;
    save_settings();
    ui_refresh(face);
}

static void option_changed(ui_widget_t *widget)
{
    if (widget->id == 1)
        show_seconds = widget->value != 0;
    else
        hours24 = widget->value != 0;
    save_settings();
    ui_refresh(face);
    ui_refresh(alarm_view);
}

static void watch_start_stop(ui_widget_t *widget)
{
    (void)widget;
    uint32_t now = app_api->milliseconds();
    if (watch_running)
    {
        watch_total += now - watch_start;
        watch_running = false;
    }
    else
    {
        watch_start = now;
        watch_running = true;
    }
    ui_set_text(start_button, watch_running ? "Stop" : "Start");
    ui_set_text(lap_button, watch_running || !watch_total ? "Lap" : "Reset");
    ui_enable(lap_button, watch_running || watch_total);
    ui_refresh(watch_view);
}

static void watch_lap(ui_widget_t *widget)
{
    (void)widget;
    if (!watch_running)
    {
        /* Reset */
        watch_total = 0;
        lap_start_total = 0;
        lap_count = 0;
        ui_set_items(lap_list, lap_items, 0);
        ui_set_text(lap_button, "Lap");
        ui_enable(lap_button, false);
        ui_refresh(watch_view);
        return;
    }
    if (lap_count == LAP_LIMIT)
        return;
    uint32_t total = watch_now();
    /* Newest first */
    for (int i = lap_count; i > 0; --i)
        memcpy(lap_texts[i], lap_texts[i - 1], sizeof(lap_texts[i]));
    char *end = text_append_number(text_append(lap_texts[0], "Lap "), (uint32_t)lap_count + 1);
    end = text_append(end, "    ");
    watch_text(end, total - lap_start_total);
    end += text_length(end);
    end = text_append(end, "    total ");
    watch_text(end, total);
    lap_start_total = total;
    ++lap_count;
    ui_set_items(lap_list, lap_items, lap_count);
}

static uint32_t timer_spins_ms(void)
{
    return ((uint32_t)spins[0]->value * 3600u + (uint32_t)spins[1]->value * 60u + (uint32_t)spins[2]->value) * 1000u;
}

static void timer_buttons(void)
{
    ui_set_text(timer_start, !timer_running || timer_paused ? (timer_paused ? "Resume" : "Start") : "Pause");
    for (int i = 0; i < 3; ++i)
        ui_enable(spins[i], !timer_running);
    ui_refresh(timer_view);
}

static void timer_start_pause(ui_widget_t *widget)
{
    (void)widget;
    uint32_t now = app_api->milliseconds();
    if (!timer_running)
    {
        timer_length = timer_spins_ms();
        if (!timer_length)
            return;
        timer_running = true;
        timer_paused = false;
        timer_end = now + timer_length;
    }
    else if (timer_paused)
    {
        timer_paused = false;
        timer_end = now + timer_left;
    }
    else
    {
        int32_t rest = (int32_t)(timer_end - now);
        timer_left = rest > 0 ? (uint32_t)rest : 0;
        timer_paused = true;
    }
    timer_buttons();
}

static void timer_reset(ui_widget_t *widget)
{
    (void)widget;
    timer_running = timer_paused = false;
    timer_left = timer_spins_ms();
    ui_set_value(timer_progress, 0);
    timer_buttons();
}

static void timer_spin_changed(ui_widget_t *widget)
{
    (void)widget;
    if (!timer_running)
    {
        timer_left = timer_spins_ms();
        ui_refresh(timer_view);
    }
}

static void preset(ui_widget_t *widget)
{
    if (timer_running)
        return;
    ui_set_value(spins[0], 0);
    ui_set_value(spins[1], widget->id);
    ui_set_value(spins[2], 0);
    timer_spin_changed(widget);
}

static void alarm_changed(ui_widget_t *widget)
{
    (void)widget;
    alarm_hour = alarm_spins[0]->value;
    alarm_minute = alarm_spins[1]->value;
    alarm_on = alarm_check->value != 0;
    alarm_rung_minute = -1;
    save_settings();
    ui_refresh(alarm_view);
}

static void tick(uint32_t now)
{
    rtc_time_t t;
    if (region_now(&t))
    {
        bool changed = t.second != now_time.second || t.minute != now_time.minute;
        now_time = t;
        if (changed && tabs->value == 0)
            ui_refresh(face);
        int minute_of_day = t.hour * 60 + t.minute;
        if (alarm_on && t.hour == alarm_hour && t.minute == alarm_minute && alarm_rung_minute != minute_of_day)
        {
            alarm_rung_minute = minute_of_day;
            char text[64];
            time_text(text_append(text, "It is "), t.hour, t.minute, 0, false);
            text_append(text + text_length(text), ".");
            gui_alert("Alarm", text);
        }
    }
    if (watch_running && tabs->value == 1)
        ui_refresh(watch_view);
    if (timer_running && !timer_paused)
    {
        int32_t rest = (int32_t)(timer_end - now);
        if (timer_length)
            ui_set_value(timer_progress, (int)(100 - (rest > 0 ? (uint32_t)rest : 0) * 100u / timer_length));
        if (tabs->value == 2)
            ui_refresh(timer_view);
        if (rest <= 0)
        {
            timer_running = false;
            timer_left = timer_spins_ms();
            timer_buttons();
            gui_set_title("Time is up - Clock");
            gui_alert("Timer", "Time is up.");
            gui_set_title("Clock");
            ui_set_value(timer_progress, 0);
        }
    }
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    if (key == ' ' && tabs->value == 1)
        watch_start_stop(0);
    else if ((key == 'l' || key == 'L') && tabs->value == 1 && watch_running)
        watch_lap(0);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_settings();
    (void)region_now(&now_time);
    for (int i = 0; i < LAP_LIMIT; ++i)
        lap_items[i] = lap_texts[i];
    gui_spec_t spec = {.title = "Clock",
                       .width = 380,
                       .height = 440,
                       .min_width = 340,
                       .min_height = 400,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    tabs = ui_tabs(8, 8, -8, tab_names, 4, tab_changed);
    /* Clock */
    face = ui_canvas(8, 44, -8, -76, paint_face, 0);
    face->page = 1;
    ui_radio(16, -62, 90, "Analog", 1, 0, analog, style_changed)->page = 1;
    ui_radio(110, -62, 90, "Digital", 1, 1, !analog, style_changed)->page = 1;
    ui_widget_t *w = ui_check(16, -34, 130, "Seconds", show_seconds, option_changed);
    w->id = 1;
    w->page = 1;
    w = ui_check(150, -34, 160, "24-hour clock", hours24, option_changed);
    w->id = 2;
    w->page = 1;
    /* Stopwatch */
    watch_view = ui_canvas(8, 44, -8, 96, paint_watch, 0);
    watch_view->page = 2;
    start_button = ui_button(8, 150, 120, "Start", watch_start_stop);
    start_button->page = 2;
    start_button->flags |= UI_DEFAULT;
    lap_button = ui_button(136, 150, 120, "Lap", watch_lap);
    lap_button->page = 2;
    lap_button->flags |= UI_DISABLED;
    lap_list = ui_list(8, 186, -8, -8, lap_items, 0, 0);
    lap_list->page = 2;
    /* Timer */
    timer_view = ui_canvas(8, 44, -8, 96, paint_timer, 0);
    timer_view->page = 3;
    static const char *const unit_names[3] = {"Hours", "Minutes", "Seconds"};
    static const int unit_max[3] = {23, 59, 59};
    for (int i = 0; i < 3; ++i)
    {
        ui_label(8 + i * 120, 150, 110, unit_names[i])->page = 3;
        spins[i] = ui_spin(8 + i * 120, 170, 110, 0, unit_max[i], 1, i == 1 ? 5 : 0, timer_spin_changed);
        spins[i]->page = 3;
    }
    timer_progress = ui_progress(8, 208, -8, 0);
    timer_progress->page = 3;
    timer_start = ui_button(8, 236, 120, "Start", timer_start_pause);
    timer_start->page = 3;
    ui_button(136, 236, 120, "Reset", timer_reset)->page = 3;
    static const int presets[4] = {1, 3, 10, 25};
    static const char *const preset_names[4] = {"1 min", "3 min", "10 min", "25 min"};
    ui_label(8, 276, -8, "Quick:")->page = 3;
    for (int i = 0; i < 4; ++i)
    {
        w = ui_button(8 + i * 88, 296, 80, preset_names[i], preset);
        w->id = presets[i];
        w->page = 3;
    }
    timer_left = timer_spins_ms();
    /* Alarm */
    alarm_view = ui_canvas(8, 44, -8, 120, paint_alarm, 0);
    alarm_view->page = 4;
    ui_label(8, 178, 110, "Hour")->page = 4;
    alarm_spins[0] = ui_spin(8, 198, 110, 0, 23, 1, alarm_hour, alarm_changed);
    alarm_spins[0]->page = 4;
    ui_label(128, 178, 110, "Minute")->page = 4;
    alarm_spins[1] = ui_spin(128, 198, 110, 0, 59, 1, alarm_minute, alarm_changed);
    alarm_spins[1]->page = 4;
    alarm_check = ui_check(8, 236, 200, "Alarm on", alarm_on, alarm_changed);
    alarm_check->page = 4;
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 50});
    return 0;
}
