#include "lib/region.h"
#include "ui.h"

/* FOCUS.BIN, a sample program of SYStore (/Store/FOCUS): a timer for working in rounds. A
   round of focus (25 minutes) is followed by a short break (5), and every fourth by a long one
   (15). The ring empties as the time goes; at the end a notification tells what comes next
   (gui_notify) and the next part waits for Start. The lengths and the rounds of today are kept in
   FOCUS.CFG of the home folder. Keys: Space starts or pauses, R resets, S skips. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Focus",
    .keys = "rwdgk",
    .colors = {0xE5484Du, 0xFFFFFFu, 0x8C1D22u, 0x30A46Cu, 0x2B2B2Bu},
    .pixels = {
        "                                ",
        "                                ",
        "              gg                ",
        "             gggg   g           ",
        "              ggggggg           ",
        "          rrrrrggggrrrr         ",
        "        rrrrrrrrggrrrrrrr       ",
        "       rrrrrrrrrrrrrrrrrrr      ",
        "      rrrrrrrrrrrrrrrrrrrrr     ",
        "     rrrrrrrrrrwrrrrrrrrrrrr    ",
        "     rrrrrrrrrrwrrrrrrrrrrrr    ",
        "    rrrrrrrrrrrwrrrrrrrrrrrrr   ",
        "    rrrrrrrrrrrwrrrrrrrrrrrrr   ",
        "    rrrrrrrrrrrwrrrrrrrrrrrrr   ",
        "    rrrrrrrrrrrwwwwwwrrrrrrrr   ",
        "    rrrrrrrrrrrrrrrrrrrrrrrrr   ",
        "    rrrrrrrrrrrrrrrrrrrrrrrrr   ",
        "    rrrrrrrrrrrrrrrrrrrrrrrrr   ",
        "     rrrrrrrrrrrrrrrrrrrrrrr    ",
        "     drrrrrrrrrrrrrrrrrrrrrd    ",
        "      drrrrrrrrrrrrrrrrrrrd     ",
        "       ddrrrrrrrrrrrrrrrdd      ",
        "        dddrrrrrrrrrrrddd       ",
        "          ddddddddddddd         ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    PART_FOCUS,
    PART_SHORT,
    PART_LONG
};

static const char *const part_names[] = {"Focus", "Short break", "Long break"};
static const uint32_t part_colors[] = {0xE5484Du, 0x30A46Cu, 0x0090FFu};

static ui_widget_t widgets[16];
static ui_widget_t *ring, *status_bar, *start_button, *focus_spin, *short_spin, *long_spin;
static int part = PART_FOCUS;
static int minutes[3] = {25, 5, 15};
static uint32_t left_ms;      /* of the part, while paused */
static uint32_t ends_at;      /* milliseconds() when it ends, while running */
static bool running;
static int rounds_done;       /* focus rounds since the last long break */
static int today_count;       /* focus rounds finished today */
static char today[12];        /* YYYY-MM-DD of today_count */
static char config_path[PATH_CAPACITY];
static char status_text[96];

/* sin of x in radians, good to 1e-6 for a ring */
static double sine(double x)
{
    const double pi = 3.14159265358979;
    while (x > pi)
        x -= 2 * pi;
    while (x < -pi)
        x += 2 * pi;
    double term = x, sum = x;
    for (int n = 1; n < 9; ++n)
    {
        term *= -x * x / ((2 * n) * (2 * n + 1));
        sum += term;
    }
    return sum;
}

static void date_today(char *out)
{
    rtc_time_t now = {0};
    (void)app_api->rtc_read(&now);
    char *end = text_append_number(out, now.year);
    *end++ = '-';
    *end++ = (char)('0' + now.month / 10);
    *end++ = (char)('0' + now.month % 10);
    *end++ = '-';
    *end++ = (char)('0' + now.day / 10);
    *end++ = (char)('0' + now.day % 10);
    *end = '\0';
}

static uint32_t length_ms(int which)
{
    return (uint32_t)minutes[which] * 60000u;
}

static uint32_t remaining(void)
{
    if (!running)
        return left_ms;
    uint32_t now = app_api->milliseconds();
    return (int32_t)(ends_at - now) > 0 ? ends_at - now : 0;
}

/* FOCUS.CFG: FOCUS=, SHORT=, LONG= minutes, DAY= and DONE= the rounds of that day */
static void config_line(char *line)
{
    static const char *const keys[] = {"FOCUS=", "SHORT=", "LONG="};
    for (int i = 0; i < 3; ++i)
        if (text_starts_with(line, keys[i]))
        {
            uint32_t value = 0;
            if (text_parse_number(line + text_length(keys[i]), &value) && value >= 1 && value <= 120)
                minutes[i] = (int)value;
        }
    if (text_starts_with(line, "DAY="))
        text_copy(today, line + 4, sizeof(today));
    if (text_starts_with(line, "DONE="))
    {
        uint32_t value = 0;
        if (text_parse_number(line + 5, &value))
            today_count = (int)value;
    }
}

static void save_config(void)
{
    char data[128];
    char *end = text_append_number(text_append(data, "FOCUS="), (uint32_t)minutes[0]);
    end = text_append_number(text_append(end, "\nSHORT="), (uint32_t)minutes[1]);
    end = text_append_number(text_append(end, "\nLONG="), (uint32_t)minutes[2]);
    end = text_append(text_append(end, "\nDAY="), today);
    end = text_append(text_append_number(text_append(end, "\nDONE="), (uint32_t)today_count), "\n");
    (void)app_api->write_file(config_path, (const uint8_t *)data, (uint32_t)(end - data));
}

static void say(void)
{
    char *end = text_append(text_append(status_text, tr("Today")), ": ");
    end = text_append_number(end, (uint32_t)today_count);
    end = text_append(end, tr(today_count == 1 ? " round of focus" : " rounds of focus"));
    end = text_append(text_append(end, "  \xC2\xB7  "), tr("Until the long break"));
    text_append_number(text_append(end, ": "), (uint32_t)(4 - rounds_done % 4));
    ui_set_text(status_bar, status_text);
}

static void set_part(int which)
{
    part = which;
    running = false;
    left_ms = length_ms(part);
    ui_set_text(start_button, "Start");
    ui_refresh(ring);
}

/* The part ended (or was skipped): count a focus round and go on to the break or to focus */
static void next_part(bool finished)
{
    int was = part;
    if (was == PART_FOCUS)
    {
        char date[12];
        date_today(date);
        if (!text_same(date, today))
        {
            text_copy(today, date, sizeof(today));
            today_count = 0;
        }
        if (finished)
            ++today_count;
        ++rounds_done;
        save_config();
        set_part(rounds_done % 4 ? PART_SHORT : PART_LONG);
    }
    else
        set_part(PART_FOCUS);
    if (finished)
        gui_notify("Focus", was == PART_FOCUS ? (part == PART_LONG ? "Well done. Time for a long break."
                                                                    : "Well done. Time for a short break.")
                                              : "The break is over. Ready to focus?", 0);
    say();
}

static void start_pause(ui_widget_t *widget)
{
    (void)widget;
    if (running)
    {
        left_ms = remaining();
        running = false;
        ui_set_text(start_button, "Resume");
    }
    else
    {
        ends_at = app_api->milliseconds() + left_ms;
        running = true;
        ui_set_text(start_button, "Pause");
    }
    ui_refresh(ring);
}

static void reset(ui_widget_t *widget)
{
    (void)widget;
    set_part(part);
}

static void skip(ui_widget_t *widget)
{
    (void)widget;
    next_part(false);
}

static void lengths_changed(ui_widget_t *widget)
{
    (void)widget;
    minutes[0] = focus_spin->value;
    minutes[1] = short_spin->value;
    minutes[2] = long_spin->value;
    save_config();
    if (!running && left_ms != length_ms(part))
        set_part(part);
}

static void paint_ring(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    int size = a.w < a.h ? a.w : a.h;
    int radius = size / 2 - 14, cx = a.x + a.w / 2, cy = a.y + a.h / 2;
    if (radius < 30)
        return;
    uint32_t color = part_colors[part];
    uint32_t total = length_ms(part), left = remaining();
    double share = total ? (double)left / total : 0;
    /* the track, then the part still left from twelve o'clock clockwise */
    const double pi = 3.14159265358979;
    int steps = 120;
    for (int i = 0; i < steps; ++i)
    {
        double a0 = 2 * pi * i / steps, a1 = 2 * pi * (i + 1.6) / steps; /* overlapping: no seams */
        bool lit = (double)(i + 1) / steps <= share + 0.5 / steps;
        if (!lit && i + 1 == steps)
            a1 = 2 * pi; /* the track ends where it began */
        /* gfx_soft_line takes 1/16 pixels */
        int x0 = cx * 16 + (int)(radius * 16 * sine(a0)), y0 = cy * 16 - (int)(radius * 16 * sine(a0 + pi / 2));
        int x1 = cx * 16 + (int)(radius * 16 * sine(a1)), y1 = cy * 16 - (int)(radius * 16 * sine(a1 + pi / 2));
        gfx_soft_line(x0, y0, x1, y1, 12 * 16, lit ? color : theme->line, lit ? 255u : 160u);
    }
    /* the time left, large, and the part's name */
    uint32_t seconds = (left + 999) / 1000;
    char text[16];
    char *end = text_append_number(text, seconds / 60);
    *end++ = ':';
    *end++ = (char)('0' + seconds % 60 / 10);
    *end++ = (char)('0' + seconds % 10);
    *end = '\0';
    int scale = radius > 110 ? 5 : radius > 70 ? 4 : 3;
    gfx_text_scaled(cx - gfx_text_width(text) * scale / 2, cy - FONT_HEIGHT * scale / 2 - 8, text, scale, theme->text);
    const char *name = tr(part_names[part]);
    gfx_text(cx - gfx_text_width(name) / 2, cy + FONT_HEIGHT * scale / 2 + 2, name, color);
    if (!running && left < total)
    {
        const char *paused = tr("Paused");
        gfx_text(cx - gfx_text_width(paused) / 2, cy + FONT_HEIGHT * scale / 2 + 22, paused, theme->muted);
    }
}

static void tick(uint32_t now)
{
    (void)now;
    if (!running)
        return;
    if (!remaining())
    {
        running = false;
        next_part(true);
        return;
    }
    ui_refresh(ring);
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return;
    if (key == ' ')
        start_pause(0);
    else if (key == 'r' || key == 'R')
        reset(0);
    else if (key == 's' || key == 'S')
        skip(0);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    const char *home = app_api->env_get("HOME");
    text_append(text_append(config_path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/FOCUS.CFG");
    (void)text_file_lines(config_path, config_line);
    char date[12];
    date_today(date);
    if (!text_same(date, today))
    {
        text_copy(today, date, sizeof(today));
        today_count = 0;
    }
    gui_spec_t spec = {.title = "Focus", .width = 450, .height = 480, .min_width = 450, .min_height = 420,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ring = ui_canvas(14, 10, -14, -(UI_STATUS_HEIGHT + 96), paint_ring, 0);
    start_button = ui_button(14, -(UI_STATUS_HEIGHT + 82), 120, "Start", start_pause);
    start_button->flags |= UI_DEFAULT;
    ui_button(142, -(UI_STATUS_HEIGHT + 82), 90, "Reset", reset);
    ui_button(240, -(UI_STATUS_HEIGHT + 82), 90, "Skip", skip);
    ui_label(14, -(UI_STATUS_HEIGHT + 40), 46, "Focus")->flags |= UI_MUTED;
    focus_spin = ui_spin(60, -(UI_STATUS_HEIGHT + 44), 86, 1, 120, 1, minutes[0], lengths_changed);
    ui_label(160, -(UI_STATUS_HEIGHT + 40), 46, "Break")->flags |= UI_MUTED;
    short_spin = ui_spin(206, -(UI_STATUS_HEIGHT + 44), 86, 1, 60, 1, minutes[1], lengths_changed);
    ui_label(306, -(UI_STATUS_HEIGHT + 40), 40, "Long")->flags |= UI_MUTED;
    long_spin = ui_spin(346, -(UI_STATUS_HEIGHT + 44), 86, 1, 120, 1, minutes[2], lengths_changed);
    status_bar = ui_status("");
    ui_layout();
    set_part(PART_FOCUS);
    say();
    ui_run(&(gui_handlers_t){.key = key, .tick = tick, .tick_ms = 250});
    return 0;
}
