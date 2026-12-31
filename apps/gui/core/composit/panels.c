/* The compositor: panels, display changes, the battery and the clock. Part of composit.c's
   translation unit: composit.c includes this file where it stands, so its types, state and the
   helpers above that point are in scope. */

/* New settings may change the resolution and the side of the taskbar. */
/* Hiding panels */

static void tuck(window_t *panel, bool tucked)
{
    if (panel->tucked == tucked)
        return;
    if (tucked && tip.shown && &windows[tip.window] == panel)
        hide_tip();
    damage_window(panel);
    panel->tucked = tucked;
    place_panel(panel);
    damage_window(panel);
}

static bool panel_menu_open(void)
{
    for (int i = 0; i < order_count; ++i)
        if (windows[order[i]].role == WINDOW_POPUP && windows[order[i]].panel_menu)
            return true;
    return false;
}

/* A panel that hides itself comes out when the pointer touches its strip or while one of its
   menus or Start is open, and goes back a moment after nothing keeps it out. */
static void check_panels(void)
{
    uint32_t now = app_api->milliseconds();
    bool menus = panel_menu_open();
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *panel = &windows[i];
        if (!panel->used || panel->role != WINDOW_PANEL)
            continue;
        rect_t shown = panel_frame(panel, false);
        rect_t reach = panel->tucked ? panel->frame : shown;
        /* Anywhere along the edge brings a hidden taskbar out, and its band keeps it out. */
        bool top = gui_settings.taskbar_top;
        if (panel->tucked)
            reach = (rect_t){0, top ? 0 : screen_h - PANEL_STRIP, screen_w, PANEL_STRIP};
        else
            reach = shown;
        bool needed = !gui_settings.taskbar_autohide || menus || rect_contains(&reach, pointer_x, pointer_y);
        if (panel->needed && !needed)
            panel->idle = now;
        panel->needed = needed;
        if (needed)
            tuck(panel, false);
        else if (!panel->tucked && now - panel->idle >= PANEL_HIDE_MS)
            tuck(panel, true);
    }
}

/* Time until a shown panel hides itself. */
static uint32_t panel_wait(void)
{
    uint32_t now = app_api->milliseconds();
    uint32_t wait = MSG_WAIT;
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        const window_t *panel = &windows[i];
        if (!panel->used || panel->role != WINDOW_PANEL || panel->needed || panel->tucked)
            continue;
        uint32_t passed = now - panel->idle;
        uint32_t left = passed >= PANEL_HIDE_MS ? 0 : PANEL_HIDE_MS - passed;
        wait = left < wait ? left : wait;
    }
    return wait;
}

static void relayout_all(void);

/* The display driver gave the display another size (the panel's native mode) */
/* GPUDEBUG.CFG's slow steps (GPU.DRV): after a new display the compositor logs its steps and
   waits after each, and after each picture for a while, so remote access sees the last one
   before a freeze */
static uint32_t slow_until;

static void slow_step(const char *what)
{
    if (!slow_until || (int32_t)(slow_until - app_api->milliseconds()) <= 0)
    {
        slow_until = 0;
        return;
    }
    (void)app_api->log(LOG_ADD, (uintptr_t)what, 0);
    app_api->sleep(1500);
}

static void display_changed(void)
{
    static char text[256];
    uint32_t size = 0;
    slow_until = 0;
    if (app_api->read_file("/SYSTEM/GPUDEBUG.CFG", (uint8_t *)text, sizeof(text) - 1, &size) == FAT32_OK)
    {
        text[size] = '\0';
        for (const char *p = text; *p; ++p)
            if (p[0] == 'S' && p[1] == 'L' && p[2] == 'O' && p[3] == 'W')
                slow_until = app_api->milliseconds() + 20000u;
    }
    slow_step("Debug: the display changed; it opens next");
    int old_w = screen_w, old_h = screen_h;
    if (!open_display(screen_w, screen_h))
        (void)open_display(old_w, old_h);
    slow_step(screen_w == old_w && screen_h == old_h ? "Debug: the display opened at the old size; relayout next"
                                                     : "Debug: the display opened at a new size; relayout next");
    relayout_all();
    slow_step("Debug: relaid out; the next picture is drawn");
}

static void apply_settings(void)
{
    int old_w = screen_w;
    int old_h = screen_h;
    settings_load();
    /* Setup may have made the compositor forget the window places. */
    if (!places_dirty)
    {
        place_count = 0;
        places_load();
    }
    if ((gui_settings.width != old_w || gui_settings.height != old_h) &&
        !open_display(gui_settings.width, gui_settings.height))
        (void)open_display(old_w, old_h);
    night_known = false; /* new hours count at once */
    view_settings();
    relayout_all();
}

/* Everything that depends on the screen's size, after it changed */
static void relayout_all(void)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        if (!window->used)
            continue;
        if (window->role == WINDOW_DESKTOP)
        {
            window->frame = screen();
            layout(window);
            request_resize(window);
        }
        else if (window->role == WINDOW_PANEL)
        {
            place_panel(window);
            request_resize(window);
        }
    }
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        window_t *window = &windows[i];
        if (!window->used || window->role != WINDOW_NORMAL)
            continue;
        if (window->maximized)
            set_frame(window, work_area_of(window));
        else if (window->shaded)
        {
            damage_window(window);
            window->frame = keep_reachable(window->frame);
            layout(window);
            damage_window(window);
        }
        else if (window->snapped)
            set_frame(window, snap_target(window->snap_side, window));
        else
        {
            rect_t frame = window->frame;
            rect_t around = screen_around(frame);
            frame.w = min(frame.w, around.w);
            frame.h = min(frame.h, work_area_in(around).h);
            /* a window of a screen that went away comes onto the nearest one */
            if (!rect_contains(&around, frame.x + frame.w / 2, frame.y + frame.h / 2))
            {
                frame.x = max(around.x, min(frame.x, around.x + around.w - frame.w));
                frame.y = max(around.y, min(frame.y, around.y + around.h - frame.h));
            }
            set_frame(window, keep_reachable(frame));
        }
    }
    gui_header_t event = {.type = GUI_EVT_SETTINGS};
    broadcast(&event, sizeof(event));
    damage(screen());
    panels_dirty = true;
}

/* EVENINGTHEME: when the night light's hours begin or end, the compositor takes the other
   theme and tells every program to (each one reads the clock itself), looking every half minute */
static uint32_t evening_checked;

static void check_evening(void)
{
    uint32_t now = app_api->milliseconds();
    if (now - evening_checked < NIGHT_CHECK_MS)
        return;
    evening_checked = now;
    if (!settings_evening_changed())
        return;
    settings_choose_theme();
    gui_header_t event = {.type = GUI_EVT_SETTINGS};
    broadcast(&event, sizeof(event));
    damage(screen());
    panels_dirty = true;
}

/* A note when the battery runs low while it gives the power: once at 10 % and once at 5 %,
   again only after the charger was in. With BATTERYOFF=ON the system shuts down at 3 %, like
   Start's Shut down, 15 s after a note; the charger put in before that keeps it on. */
#define BATTERY_CHECK_MS 30000u
#define BATTERY_OFF_PERCENT 3u
#define BATTERY_OFF_WAIT_MS 15000u
static uint32_t battery_checked;
static bool battery_checked_once;
static unsigned battery_warned; /* 0, 10 or 5 */
static bool battery_off_pending;
static uint32_t battery_off_at;
static uint32_t battery_started; /* the first look; for a minute an unknown state is asked again soon */
static bool battery_known;

static void check_battery(void)
{
    uint32_t now = app_api->milliseconds();
    /* ACPI may not know the battery yet when the desktop starts: then again after 2 s */
    uint32_t every = battery_off_pending                                    ? 1000u
                     : !battery_known && now - battery_started < 60000u ? 2000u
                                                                         : BATTERY_CHECK_MS;
    if (app_api->version < 17 || (battery_checked_once && now - battery_checked < every))
        return;
    if (!battery_checked_once)
        battery_started = now;
    battery_checked = now;
    battery_checked_once = true;
    power_status_t status;
    if (app_api->power(POWER_STATUS, (uintptr_t)&status) != 0 || !(status.flags & POWER_BATTERY) ||
        status.percent == POWER_UNKNOWN)
        return;
    battery_known = true;
    bool charging = (status.flags & (POWER_AC_ONLINE | POWER_CHARGING)) != 0;
    if (battery_off_pending && (charging || !gui_settings.battery_off))
    {
        battery_off_pending = false;
        if (charging)
            show_toast("Shutdown called off", "The charger is in.", 0);
    }
    else if (battery_off_pending && (int32_t)(now - battery_off_at) >= 0)
    {
        battery_off_pending = false;
        gui_command_t request = {.type = GUI_MSG_POWER, .command = GUI_POWER_OFF};
        send(leader_pid(), &request, sizeof(request));
        return;
    }
    if (!charging && gui_settings.battery_off && status.percent <= BATTERY_OFF_PERCENT && !battery_off_pending &&
        battery_warned != BATTERY_OFF_PERCENT)
    {
        battery_warned = BATTERY_OFF_PERCENT;
        battery_off_pending = true;
        battery_off_at = now + BATTERY_OFF_WAIT_MS;
        show_toast("Battery empty", "The system shuts down in 15 seconds. Connect the charger to keep it on.", 0);
        return;
    }
    if (charging)
        battery_warned = 0;
    else if (status.percent <= 5 && battery_warned != 5 && battery_warned != BATTERY_OFF_PERCENT)
    {
        battery_warned = 5;
        show_toast("Battery nearly empty", "5% or less is left. Save your work and connect the charger.", 0);
    }
    else if (status.percent <= 10 && !battery_warned)
    {
        battery_warned = 10;
        show_toast("Battery low", "10% or less is left. Connect the charger.", 0);
    }
}

/* The Calendar's note for today (/GUI/CALENDAR.CFG, a line YYYYMMDD=text) shows as a note
   once a day: when the desktop starts and when the day changes; REMIND=0 there (Calendar's
   menu) turns it off. A click on the note opens the Calendar. */
static uint32_t calendar_checked;
static bool calendar_checked_once;
static uint32_t calendar_day; /* YYYYMMDD looked at last */

static void check_calendar(void)
{
    uint32_t now = app_api->milliseconds();
    if (calendar_checked_once && now - calendar_checked < NIGHT_CHECK_MS)
        return;
    calendar_checked = now;
    calendar_checked_once = true;
    rtc_time_t time;
    if (!region_now(&time))
        return;
    uint32_t today = time.year * 10000u + time.month * 100u + time.day;
    if (today == calendar_day)
        return;
    calendar_day = today;
    static char data[28 * 1024];
    uint32_t size = 0;
    if (app_api->read_file("/GUI/CALENDAR.CFG", (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char key[10];
    char *end = text_append_number(key, today);
    end[0] = '=';
    end[1] = '\0';
    const char *note = 0;
    for (char *line = data; *line;)
    {
        char *stop = line;
        while (*stop && *stop != '\n' && *stop != '\r')
            ++stop;
        char next = *stop;
        *stop = '\0';
        if (text_same(line, "REMIND=0"))
            return;
        if (text_starts_with(line, key) && line[9])
            note = line + 9;
        line = next ? stop + 1 : stop;
    }
    if (note)
        show_toast("Calendar", note, "/GUI/Apps/Calendar.bin");
}

/* The Clock's daily alarm (/GUI/CLOCK.CFG: ALARM=1, ALARM_HOUR=, ALARM_MINUTE=) rings as a
   note with its sound while the Clock is closed; an open Clock rings it itself */
#define ALARM_CHECK_MS 10000u
static uint32_t alarm_checked;
static bool alarm_checked_once;
static int alarm_rung = -1; /* the day and minute it rang */

static bool clock_open(void)
{
    for (int i = 0; i < WINDOW_LIMIT; ++i)
    {
        if (!windows[i].used)
            continue;
        unsigned length = text_length(windows[i].program);
        if (length >= 9 && text_same_nocase(windows[i].program + length - 9, "clock.bin"))
            return true;
    }
    return false;
}

static void check_alarm(void)
{
    uint32_t now = app_api->milliseconds();
    if (alarm_checked_once && now - alarm_checked < ALARM_CHECK_MS)
        return;
    alarm_checked = now;
    alarm_checked_once = true;
    rtc_time_t time;
    if (!region_now(&time))
        return;
    int stamp = (int)time.day * 1440 + time.hour * 60 + time.minute;
    if (stamp == alarm_rung)
        return;
    static char data[2048];
    uint32_t size = 0;
    if (app_api->read_file("/GUI/CLOCK.CFG", (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    bool on = false;
    uint32_t hour = 7, minute = 0, number;
    for (char *line = data; *line;)
    {
        char *stop = line;
        while (*stop && *stop != '\n' && *stop != '\r')
            ++stop;
        char next = *stop;
        *stop = '\0';
        if (text_starts_with(line, "ALARM="))
            on = line[6] == '1';
        else if (text_starts_with(line, "ALARM_HOUR=") && text_parse_number(line + 11, &number))
            hour = number;
        else if (text_starts_with(line, "ALARM_MINUTE=") && text_parse_number(line + 13, &number))
            minute = number;
        line = next ? stop + 1 : stop;
    }
    if (!on || hour != time.hour || minute != time.minute)
        return;
    alarm_rung = stamp;
    if (clock_open())
        return;
    char text[8] = {(char)('0' + hour / 10), (char)('0' + hour % 10), ':', (char)('0' + minute / 10),
                    (char)('0' + minute % 10), '\0'};
    show_toast("Alarm", text, "/GUI/Apps/Clock.bin");
}
