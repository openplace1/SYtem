#include "lib/region.h"
#include "gui.h"
#include "sound/client.h"

/* /GUI/Core/Taskbar.bin: the taskbar. It floats over the screen edge in rounded parts of
   frosted glass, with clear gaps around them that let the pointer through:

   - the round Start button,
   - the search, which opens /GUI/Core/Search.bin above it (also Win+S),
   - the programs, across all the room left: from the left the pinned ones, then the other
     running ones, as icons; a short line under a running program, a long one in the accent
     color for the window in front; the name shows in a label. Any icon can be dragged to
     another place, and a running program dragged among the pins is pinned there,
   - the round speaker of the sound driver,
   - the time over the date and Show the desktop, always as wide.

   The window spans the screen edge; its pixels carry a clear byte (PANEL_CLEAR) and the
   compositor blurs what is below the glass. The flat taskbar (TASKSTYLE=FLAT) has the same
   parts on one bar of liquid glass along the edge, as high as they are: a square Start, a
   search field, the programs with a line under the running ones (a lit cell for the window in
   front), the speaker, the clock and a thin Show the desktop strip at the end. Pins can be dragged to new places, programs
   dropped on the bar are pinned, items held over a running program bring its window up and
   Win+1 to Win+9 bring up the pinned programs. */

#define START_PATH "/GUI/Core/Start.bin"
#define SEARCH_PATH "/GUI/Core/Search.bin"
#define CALENDAR_PATH "/GUI/Apps/Calendar.bin"
#define VOLUME_PATH "/GUI/Core/Volume.bin"
#define QUICK_PATH "/GUI/Core/Quick.bin"
#define VOLUME_ASK_MS 1000u
#define VOLUME_STEP 5u /* the wheel over the speaker */
#define BATTERY_ASK_MS 10000u
#define BATTERY_LOW 10u /* percent: the charge turns red */
#define TASK_LIMIT 64
#define PIN_LIMIT 16
#define ITEM_LIMIT (PIN_LIMIT + TASK_LIMIT)
#define DRAG_DISTANCE 6
#define HOVER_OPEN_MS 700u
#define TIP_MS 500u   /* until the taskbar names what is under the pointer */
#define GLASS 170u    /* how solid the glass of the parts is */
#define HOVER 70u     /* the light over what is under the pointer */
#define PAD 6         /* inside the parts, at their ends */
#define MORE_WIDTH 28

enum
{
    TARGET_NONE,
    TARGET_START,
    TARGET_SEARCH,
    TARGET_ITEM,
    TARGET_MORE,
    TARGET_VOLUME,
    TARGET_BATTERY,
    TARGET_CLOCK,
    TARGET_DESKTOP
};

typedef struct
{
    int kind;
    int index;
} target_t;

typedef struct
{
    char target[PATH_CAPACITY];
    char args[96];
    app_info_t info;
    bool runs;
} pin_t;

/* A program in the middle: a pin, or a running program that is not pinned */
typedef struct
{
    int pin;             /* index in pins, or -1 */
    const char *program; /* the pin's target or the program of its first window */
    int first;           /* its first window in tasks, or -1 */
    int windows;
    bool focused; /* one of its windows has the focus */
    bool hidden;  /* all its windows are minimized */
} item_t;

static gui_entry_t tasks[TASK_LIMIT];
static int task_count;
static pin_t pins[PIN_LIMIT];
static int pin_count;
static item_t items[ITEM_LIMIT];
static int item_count;

static struct
{
    char program[GUI_PROGRAM_CAPACITY];
    app_info_t info;
} icons[24];
static unsigned icon_next;

/* Layout, in the window */
static int pill;      /* the height of the parts */
static int icon_size; /* of the programs */
static int cell;      /* the room of each program */
static rect_t start_rect;
static rect_t search_rect;
static rect_t apps_rect; /* the part with the programs */
static int items_left;
static int shown_items;
static rect_t more_rect;
static rect_t right_rect; /* the clock and Show the desktop */
/* Places of the programs: order[slot] is the item shown there, slot_of[item] its place. A
   dragged item takes the place under the pointer. */
static int order[ITEM_LIMIT];
static int slot_of[ITEM_LIMIT];
static int drag_item = -1;
static int drag_slot;
static rect_t volume_rect;
static rect_t battery_rect;
static rect_t clock_rect;
static rect_t desktop_rect;
static bool show_date;
static char time_text[16];
static char date_text[20];

/* The speaker: shown while a sound driver runs, asked for its volume now and then */
static bool sound_here;
static uint32_t sound_master;
static bool sound_muted;
static uint32_t sound_asked;

/* The battery: shown when the kernel reads one through ACPI (API version 17) */
static bool battery_here;
static uint32_t battery_percent;
static uint32_t battery_flags;
static uint32_t battery_minutes;
static uint32_t battery_asked;
static bool battery_asked_once;
static char battery_text[8];

static target_t hover = {TARGET_NONE, 0};
static target_t pressed = {TARGET_NONE, 0};
static int press_x;
static int press_y;
static bool moving;
static bool exported;
static bool open_at_press; /* Start or Search was open when it was pressed */
static int32_t start_pid;
static int32_t search_pid;
static int32_t volume_pid;
static int32_t quick_pid; /* quick settings, over the clock */
static target_t drag_hover = {TARGET_NONE, 0};
static uint32_t drag_since;
static target_t tip = {TARGET_NONE, 0};
static uint32_t tip_since;
static bool tip_shown;
static bool tip_quiet; /* after a click, until the pointer reaches something else */

/* Icons */

static const app_info_t *icon_for(const char *program)
{
    for (unsigned i = 0; i < 24; ++i)
        if (icons[i].program[0] && text_same_nocase(icons[i].program, program))
            return &icons[i].info;
    unsigned slot = icon_next++ % 24;
    text_copy(icons[slot].program, program, sizeof(icons[slot].program));
    (void)gui_program_info(program, &icons[slot].info);
    return &icons[slot].info;
}

/* Pins: /GUI/PINS.CFG holds one "path arguments" line per pinned program. */

static void pins_save(void)
{
    static char data[PIN_FILE_BYTES];
    char *out = data;
    *out = '\0';
    for (int i = 0; i < pin_count; ++i)
    {
        out = text_append(out, pins[i].target);
        if (pins[i].args[0])
            out = text_append(text_append(out, " "), pins[i].args);
        out = text_append(out, "\n");
    }
    (void)app_api->write_file(GUI_PINS_FILE, (const uint8_t *)data, text_length(data));
}

static bool pin_add(const char *target, const char *args, int position)
{
    if (pin_count >= PIN_LIMIT || file_kind(target, false) != KIND_PROGRAM)
        return false;
    for (int i = 0; i < pin_count; ++i)
        if (text_same_nocase(pins[i].target, target) && text_same(pins[i].args, args))
            return false;
    position = position < 0 || position > pin_count ? pin_count : position;
    for (int i = pin_count; i > position; --i)
        pins[i] = pins[i - 1];
    pin_t *pin = &pins[position];
    text_copy(pin->target, target, sizeof(pin->target));
    text_copy(pin->args, args, sizeof(pin->args));
    pin->runs = gui_program_info(target, &pin->info);
    ++pin_count;
    return true;
}

static void pin_remove(int index)
{
    for (int i = index; i + 1 < pin_count; ++i)
        pins[i] = pins[i + 1];
    --pin_count;
}

static void pins_load(void)
{
    static char data[PIN_FILE_BYTES + 1];
    uint32_t size = 0;
    pin_count = 0;
    if (app_api->read_file(GUI_PINS_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        size = 0;
    data[size] = '\0';
    const char *next = data;
    char line[PATH_CAPACITY + 96];
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char *args = line;
        while (*args && *args != ' ')
            ++args;
        if (*args)
            *args++ = '\0';
        while (*args == ' ')
            ++args;
        if (line[0] != '/')
            continue;
        path_spelling(line, PATH_CAPACITY); /* pins of older systems use 8.3 names */
        (void)pin_add(line, args, -1);
    }
}

/* Programs that windows belong to can be started again, apart from console windows. */
static bool can_start(const char *program)
{
    return file_kind(program, false) == KIND_PROGRAM && !text_same_nocase(program, GUI_CONSOLE);
}

/* Clock */

static int week_day(int year, int month, int day)
{
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3)
        --year;
    return (year + year / 4 - year / 100 + year / 400 + offsets[(month + 11) % 12] + day) % 7;
}

/* time_text and date_text as Setup formats them; empty without the clock. */
static void clock_read(void)
{
    rtc_time_t time;
    time_text[0] = date_text[0] = '\0';
    if (!gui_settings.clock || !region_now(&time))
        return;
    char *out = date_text;
    switch (gui_settings.date_format)
    {
    case DATE_DMY:
        out = text_append_two_digits(out, time.day);
        out = text_append_two_digits(text_append(out, "."), time.month);
        (void)text_append_number(text_append(out, "."), time.year);
        break;
    case DATE_MDY:
        out = text_append_two_digits(out, time.month);
        out = text_append_two_digits(text_append(out, "/"), time.day);
        (void)text_append_number(text_append(out, "/"), time.year);
        break;
    case DATE_SHORT:
    {
        const char *day = gui_day_name((unsigned)week_day(time.year, time.month, time.day), true);
        out = text_append_number(text_append(text_append(out, day), " "), time.day);
        (void)text_append(text_append(out, " "), gui_month_name(time.month, true));
        break;
    }
    default:
        out = text_append_number(out, time.year);
        out = text_append_two_digits(text_append(out, "-"), time.month);
        (void)text_append_two_digits(text_append(out, "-"), time.day);
        break;
    }
    unsigned hour = time.hour;
    out = gui_settings.clock_12h ? text_append_number(time_text, hour % 12 ? hour % 12 : 12)
                                 : text_append_two_digits(time_text, hour);
    out = text_append_two_digits(text_append(out, ":"), time.minute);
    if (gui_settings.clock_seconds)
        out = text_append_two_digits(text_append(out, ":"), time.second);
    if (gui_settings.clock_12h)
        (void)text_append(out, time.hour < 12 ? " AM" : " PM");
}

/* "Monday, 19 October 2026" for the label over the clock */
static void long_date(char *out, unsigned capacity)
{
    rtc_time_t time;
    out[0] = '\0';
    if (capacity < 40 || !region_now(&time) || time.month < 1 || time.month > 12)
        return;
    char *end = text_append(text_append(out, gui_day_name((unsigned)week_day(time.year, time.month, time.day), false)), ", ");
    end = text_append(text_append_number(end, time.day), " ");
    (void)text_append_number(text_append(text_append(end, gui_month_name(time.month, false)), " "), time.year);
}

/* Programs: the pins, then the other running programs */

static void build_items(void)
{
    item_count = 0;
    for (int i = 0; i < pin_count; ++i)
        items[item_count++] = (item_t){.pin = i, .program = pins[i].target, .first = -1};
    for (int t = 0; t < task_count; ++t)
    {
        int found = -1;
        for (int i = 0; i < item_count && found < 0; ++i)
            if (text_same_nocase(items[i].program, tasks[t].program))
                found = i;
        if (found < 0)
        {
            if (item_count >= ITEM_LIMIT)
                continue;
            found = item_count++;
            items[found] = (item_t){.pin = -1, .program = tasks[t].program, .first = -1, .hidden = true};
        }
        item_t *item = &items[found];
        bool minimized = (tasks[t].flags & WINDOW_HIDDEN) != 0;
        if (item->first < 0)
        {
            item->first = t;
            item->hidden = true;
        }
        ++item->windows;
        item->hidden &= minimized;
        if ((tasks[t].flags & WINDOW_FOCUSED) && !minimized)
            item->focused = true;
    }
}

static const app_info_t *item_info(int index)
{
    const item_t *item = &items[index];
    return item->pin >= 0 ? &pins[item->pin].info : icon_for(item->program);
}

static void item_name(int index, char *out, unsigned capacity)
{
    const item_t *item = &items[index];
    const char *name = item_info(index)->name;
    if (item->windows == 1)
        name = tasks[item->first].title;
    text_copy(out, name[0] ? name : path_name(item->program), capacity);
}

/* Layout */

static bool volume_shown(void)
{
    return gui_settings.volume_icon && sound_here;
}

static bool battery_shown(void)
{
    return gui_settings.battery_icon && battery_here;
}

static void arrange(void)
{
    if (drag_item >= item_count)
        drag_item = -1;
    int count = 0;
    for (int i = 0; i < item_count; ++i)
        if (i != drag_item)
            order[count++] = i;
    if (drag_item >= 0)
    {
        int slot = drag_slot < 0 ? 0 : drag_slot >= item_count ? item_count - 1 : drag_slot;
        for (int i = count; i > slot; --i)
            order[i] = order[i - 1];
        order[slot] = drag_item;
    }
    for (int i = 0; i < item_count; ++i)
        slot_of[order[i]] = i;
}

static void layout(void)
{
    int width = gui_width();
    clock_read();
    build_items();
    arrange();
    pill = gui_panel_pill();
    icon_size = gui_panel_icon();
    bool flat = gui_panel_flat();
    int gap = gui_panel_gap(), space = flat ? 0 : PANEL_SPACE;
    cell = flat ? pill + 8 : icon_size + (pill - icon_size) / 2 + 4;
    gui_panel_parts(width, &start_rect, &search_rect, &right_rect);
    show_date = gui_settings.clock_date && date_text[0];
    /* The right part: the time over the date, then Show the desktop; always as wide. The round
       speaker stands left of it while a sound driver runs. */
    int desktop_width = pill - 8;
    clock_rect = (rect_t){right_rect.x + 4, gap + 4, time_text[0] ? right_rect.w - 8 - desktop_width : 0,
                          pill - 8};
    desktop_rect = (rect_t){right_rect.x + right_rect.w - 4 - desktop_width, gap + 4, desktop_width, pill - 8};
    if (flat) /* the clock fills its part; Show the desktop is a thin strip at the very end */
    {
        clock_rect = (rect_t){right_rect.x, 0, time_text[0] ? right_rect.w - PANEL_FLAT_STRIP : 0, pill};
        desktop_rect = (rect_t){right_rect.x + right_rect.w - PANEL_FLAT_STRIP, 0, PANEL_FLAT_STRIP, pill};
    }
    int speaker = flat ? pill * 4 / 5 : pill;
    volume_rect = volume_shown() ? (rect_t){right_rect.x - space - speaker, gap, speaker, pill}
                                 : (rect_t){0, 0, 0, 0};
    /* The battery stands left of them: its icon and the charge in percent */
    int battery_width = 2 * PAD + 26 + gfx_text_width(battery_text);
    int battery_right = volume_rect.w ? volume_rect.x : right_rect.x;
    battery_rect = battery_shown() ? (rect_t){battery_right - space - battery_width, gap, battery_width, pill}
                                   : (rect_t){0, 0, 0, 0};
    /* The programs take all the room between the search and the battery, the speaker or the
       clock, from the left; those that do not fit are behind a "more" button at the end. */
    int left = search_rect.x + search_rect.w + space;
    int right = (battery_rect.w ? battery_rect.x : volume_rect.w ? volume_rect.x : right_rect.x) - space;
    apps_rect = (rect_t){left, gap, right > left ? right - left : 0, pill};
    items_left = left + (flat ? 2 : PAD);
    int room = apps_rect.w - (flat ? 4 : 2 * PAD);
    shown_items = item_count;
    if (item_count * cell > room)
    {
        shown_items = (room - MORE_WIDTH) / cell;
        shown_items = shown_items < 0 ? 0 : shown_items;
    }
    more_rect = shown_items < item_count
                    ? (rect_t){items_left + shown_items * cell, gap, MORE_WIDTH, pill}
                    : (rect_t){0, 0, 0, 0};
}

static rect_t slot_rect(int slot)
{
    return (rect_t){items_left + slot * cell, gui_panel_gap(), cell, pill};
}

static rect_t item_rect(int index)
{
    return slot_rect(index >= 0 && index < item_count ? slot_of[index] : index);
}

static target_t target_at(int x, int y)
{
    int gap = gui_panel_gap();
    if (y < gap - 2 || y >= gap + pill + 2)
        return (target_t){TARGET_NONE, 0};
    if (x >= start_rect.x - 2 && x < start_rect.x + start_rect.w + 2)
        return (target_t){TARGET_START, 0};
    if (rect_contains(&search_rect, x, y))
        return (target_t){TARGET_SEARCH, 0};
    for (int slot = 0; slot < shown_items; ++slot)
        if (x >= items_left + slot * cell && x < items_left + (slot + 1) * cell)
            return (target_t){TARGET_ITEM, order[slot]};
    if (more_rect.w && x >= more_rect.x && x < more_rect.x + more_rect.w)
        return (target_t){TARGET_MORE, 0};
    if (volume_rect.w && x >= volume_rect.x - 2 && x < volume_rect.x + volume_rect.w + 2)
        return (target_t){TARGET_VOLUME, 0};
    if (battery_rect.w && x >= battery_rect.x - 2 && x < battery_rect.x + battery_rect.w + 2)
        return (target_t){TARGET_BATTERY, 0};
    if (x >= right_rect.x && x < right_rect.x + right_rect.w)
        return (target_t){x >= desktop_rect.x || !clock_rect.w ? TARGET_DESKTOP : TARGET_CLOCK, 0};
    return (target_t){TARGET_NONE, 0};
}

static bool same_target(target_t a, target_t b)
{
    return a.kind == b.kind && a.index == b.index;
}

static rect_t target_rect(target_t target)
{
    switch (target.kind)
    {
    case TARGET_START:
        return start_rect;
    case TARGET_SEARCH:
        return search_rect;
    case TARGET_ITEM:
        return item_rect(target.index);
    case TARGET_MORE:
        return more_rect;
    case TARGET_VOLUME:
        return volume_rect;
    case TARGET_BATTERY:
        return battery_rect;
    case TARGET_CLOCK:
        return clock_rect;
    case TARGET_DESKTOP:
        return desktop_rect;
    default:
        return (rect_t){0, 0, 0, 0};
    }
}

/* Labels: they name programs at once, the rest a moment after the pointer stops. */

static void tip_text(target_t target, char *text, unsigned capacity)
{
    text[0] = '\0';
    switch (target.kind)
    {
    case TARGET_START:
        text_copy(text, "Start", capacity);
        break;
    case TARGET_SEARCH:
        text_copy(text, "Search programs, settings and files (Win+S)", capacity);
        break;
    case TARGET_ITEM:
        item_name(target.index, text, capacity);
        break;
    case TARGET_MORE:
        (void)text_append(text_append_number(text, (uint32_t)(item_count - shown_items)), " more");
        break;
    case TARGET_CLOCK:
        long_date(text, capacity);
        break;
    case TARGET_VOLUME:
        if (sound_muted)
            text_copy(text, "Sound off", capacity);
        else
            (void)text_append(text_append_number(text_append(text, "Volume "), sound_master), "%");
        break;
    case TARGET_BATTERY:
    {
        char *at = text_append(text_append_number(text_append(text, "Battery "), battery_percent), "%");
        if (battery_flags & POWER_CHARGING)
            at = text_append(at, ", charging");
        else if (battery_flags & POWER_AC_ONLINE)
            at = text_append(at, ", plugged in");
        if (battery_minutes != POWER_UNKNOWN)
        {
            at = text_append(text_append_number(text_append(at, ", "), battery_minutes / 60u), " h ");
            at = text_append(text_append_number(at, battery_minutes % 60u),
                             battery_flags & POWER_CHARGING ? " min to full" : " min left");
        }
        break;
    }
    case TARGET_DESKTOP:
        text_copy(text, "Show the desktop", capacity);
        break;
    default:
        break;
    }
}

static void show_tip(void)
{
    char text[64];
    tip_text(tip, text, sizeof(text));
    rect_t area = target_rect(tip);
    gui_tooltip(&area, text);
    tip_shown = text[0] != '\0';
}

static void hide_tip(void)
{
    if (tip_shown)
        gui_tooltip(0, 0);
    tip_shown = false;
}

static void set_tip(target_t target)
{
    if (same_target(target, tip))
        return;
    tip = target;
    tip_since = app_api->milliseconds();
    tip_quiet = false;
    if (target.kind == TARGET_NONE || pressed.kind != TARGET_NONE)
        hide_tip();
    else if (target.kind == TARGET_ITEM || tip_shown)
        show_tip();
}

static void set_hover(target_t target)
{
    set_tip(target);
    if (same_target(target, hover))
        return;
    rect_t old = target_rect(hover);
    gui_refresh_rect(&old);
    hover = target;
    rect_t area = target_rect(hover);
    gui_refresh_rect(&area);
}

/* Drawing */

static bool lit_target(target_t target)
{
    return same_target(hover, target) || same_target(drag_hover, target) ||
           (moving && same_target(pressed, target));
}

/* A part of glass: a soft shadow, the tinted glass and a light line along its edge */
static void glass(rect_t area)
{
    if (gui_panel_flat())
        return; /* flat_glass is under all the parts */
    int radius = area.h / 2;
    /* held down, the lens bulges under the pointer (README: Wygląd szkła) */
    bool held = (pressed.kind == TARGET_ITEM || pressed.kind == TARGET_START || pressed.kind == TARGET_SEARCH) && !moving &&
                rect_contains(&area, press_x, press_y);
    gui_lens_add(area.x, area.y, area.w, area.h, radius, theme->bar, GLASS, GUI_LENS_TONE | (held ? GUI_LENS_PRESSED : 0u),
                 held ? 255u : 0u); /* liquid glass (README: Wygląd szkła) */
    gfx_soft_shadow(area.x, area.y + 2, area.w, area.h, radius, 6, 60);
    gfx_soft_round(area.x, area.y, area.w, area.h, radius, theme->bar, GLASS);
    gfx_soft_edge(area.x, area.y, area.w, area.h, radius, theme->bar_edge, 150);
}

/* The light over what is under the pointer: always fully rounded */
static void light(rect_t area)
{
    if (gui_panel_flat()) /* the whole height of the bar, square */
    {
        gfx_soft_round(area.x, 0, area.w, pill, 0, theme->task_hover, 255);
        return;
    }
    gfx_soft_round(area.x, area.y, area.w, area.h, (area.w < area.h ? area.w : area.h) / 2, theme->task_hover, 255);
}

/* The flat taskbar: one bar of liquid glass, with no lines anywhere (all flat) */
static void flat_glass(void)
{
    int width = gui_width();
    gui_lens_add(0, 0, width, pill, 0, theme->bar, GLASS, GUI_LENS_TONE, 0);
    gfx_soft_round(0, 0, width, pill, 0, theme->bar, GLASS);
}

/* The inside of a part, a little smaller than it */
static rect_t inset(rect_t area, int by)
{
    return (rect_t){area.x + by, area.y + by, area.w - 2 * by, area.h - 2 * by};
}

/* Start: the sign of SYtem on glass, or on the accent while Start is open */
static void paint_start(void)
{
    rect_t area = start_rect;
    bool open = start_pid > 0;
    bool lit = lit_target((target_t){TARGET_START, 0});
    bool flat = gui_panel_flat();
    if (flat) /* square: the accent while Start is open, the light under the pointer */
    {
        if (open)
            gfx_soft_round(area.x, area.y, area.w, area.h, 0, theme->accent, 255);
        else if (lit)
            light(area);
    }
    else
    {
        gfx_soft_shadow(area.x, area.y + 2, area.w, area.h, area.w / 2, 6, 60);
        if (open || lit)
            gfx_soft_round(area.x, area.y, area.w, area.h, area.w / 2, open ? theme->accent : theme->accent_hover, 255);
        else
            glass(area);
    }
    /* the sign of SYtem (icons/logo.svg): three rounded squares going down to the right, the
       two behind see-through (30% and 60%), in the theme's accent; on the accent (open, or lit
       on the round button) in its text color, so it follows every theme and accent */
    int span = pill / 2;
    int square = span * 35 / 51, step = (span - square) / 2;
    int left = area.x + (area.w - span) / 2, top = area.y + (area.h - span) / 2;
    uint32_t color = open || (lit && !flat) ? theme->on_accent : theme->accent;
    static const uint32_t alpha[3] = {77, 153, 255};
    for (int i = 0; i < 3; ++i)
        gfx_soft_round(left + i * step, top + i * step, square, square, flat ? 1 : square / 5, color, alpha[i]);
}

/* A magnifier and the word Search */
static void paint_search(void)
{
    rect_t area = search_rect;
    glass(area);
    bool lit_search = lit_target((target_t){TARGET_SEARCH, 0}) || search_pid > 0;
    if (gui_panel_flat())
    {
        /* a field across the bar's height, tinted with the bar's ink so it shows on a light and
           on a dark bar alike, more under the pointer; no outline */
        gfx_soft_round(area.x, area.y, area.w, area.h, 0, theme->bar_text, lit_search ? 46u : 28u);
    }
    else if (lit_search)
        light(inset(area, 3));
    int size = 13;
    int x = area.x + area.h / 2 - 4, y = area.y + (area.h - size) / 2 - 1;
    gfx_soft_round(x, y, 11, 11, 6, theme->bar_text, 255);
    gfx_soft_round(x + 2, y + 2, 7, 7, 4, theme->bar, 255);
    for (int i = 0; i < 4; ++i)
        gfx_soft_round(x + 8 + i, y + 8 + i, 3, 3, 1, theme->bar_text, 255);
    /* on glass over a busy picture the dim text gets a quarter of the bar's ink, to stay readable
       (3:1 at least in the contrast test of README: Wygląd szkła) */
    uint32_t dim = theme->bar_dim, ink = theme->bar_text, hint = 0;
    for (int shift = 0; shift < 24; shift += 8)
        hint |= (((dim >> shift & 255u) * 3u + (ink >> shift & 255u)) / 4u) << shift;
    gfx_text_fit(x + size + 10, area.y + (area.h - FONT_HEIGHT) / 2, tr("Search"), area.x + area.w - x - size - 20, hint);
}

static void draw_icon(int x, int y, const app_info_t *info, int size, bool dimmed)
{
    if (size == APP_ICON_SIZE / 2)
        gfx_icon_small(x, y, info, dimmed);
    else
        gfx_icon_sized(x, y, info, size, dimmed);
}

static void paint_item(int index)
{
    rect_t area = item_rect(index);
    if (!gfx_visible(&area))
        return;
    const item_t *item = &items[index];
    bool flat = gui_panel_flat();
    if (lit_target((target_t){TARGET_ITEM, index}))
        light((rect_t){area.x + 2, area.y + 4, area.w - 4, area.h - 8});
    else if (flat && item->focused) /* the window in front: a lit cell */
        gfx_soft_round(area.x + 1, 0, area.w - 2, pill, 0, theme->bar_text, 30);
    bool missing = item->pin >= 0 && !pins[item->pin].runs;
    int top = area.y + (area.h - icon_size) / 2 - (flat ? 1 : pill >= 44 ? 2 : 1);
    draw_icon(area.x + (area.w - icon_size) / 2, top, item_info(index), icon_size, missing);
    /* A line under a running program: long in the accent color for the window in front */
    if (!item->windows)
        return;
    if (flat) /* across the cell at the bottom (at the top under a taskbar at the top) */
    {
        int inner = item->focused ? area.w - 2 : area.w - 14;
        int line_y = gui_settings.taskbar_top ? 0 : pill - 2;
        gfx_soft_round(area.x + (area.w - inner) / 2, line_y, inner, 2, 0, item->hidden ? theme->bar_dim : theme->accent,
                       255);
        return;
    }
    int length = item->focused ? icon_size * 3 / 5 : 6;
    uint32_t color = item->focused ? theme->accent : item->hidden ? theme->bar_dim : theme->bar_text;
    gfx_soft_round(area.x + (area.w - length) / 2, area.y + area.h - 6, length, 3, 1, color, 255);
}

static void paint_apps(void)
{
    if (apps_rect.w < pill)
        return;
    glass(apps_rect);
    for (int slot = 0; slot < shown_items; ++slot)
        paint_item(order[slot]);
    if (more_rect.w)
    {
        if (lit_target((target_t){TARGET_MORE, 0}))
            light((rect_t){more_rect.x, more_rect.y + 4, more_rect.w - 2, more_rect.h - 8});
        for (int i = 0; i < 3; ++i)
            gfx_soft_round(more_rect.x + more_rect.w / 2 - 9 + i * 7, more_rect.y + more_rect.h / 2 - 2, 4, 4, 2,
                           theme->bar_text, 255);
    }
}

/* A speaker with up to three waves for the volume, crossed out when the sound is off */
static void paint_volume(void)
{
    if (!volume_rect.w)
        return;
    glass(volume_rect);
    if (lit_target((target_t){TARGET_VOLUME, 0}) || volume_pid > 0)
        light(inset(volume_rect, 3));
    int middle = volume_rect.y + volume_rect.h / 2;
    int left = volume_rect.x + volume_rect.w / 2 - 9;
    uint32_t color = theme->bar_text;
    gfx_soft_round(left, middle - 3, 5, 6, 1, color, 255);
    for (int i = 0; i < 6; ++i)
        gfx_fill(left + 4 + i, middle - 3 - i, 1, 6 + 2 * i, color);
    int waves_x = left + 12;
    if (sound_muted)
    {
        for (int i = 0; i < 6; ++i)
        {
            gfx_fill(waves_x + i, middle - 3 + i, 1, 1, color);
            gfx_fill(waves_x + 5 - i, middle - 3 + i, 1, 1, color);
        }
        return;
    }
    int waves = sound_master == 0 ? 0 : sound_master < 34 ? 1 : sound_master < 67 ? 2 : 3;
    for (int w = 0; w < waves; ++w)
    {
        int x = waves_x + w * 3;
        int height = 4 + w * 4;
        gfx_fill(x, middle - height / 2 + 1, 1, height - 2, color);
        gfx_fill(x - 1, middle - height / 2, 1, 1, color);
        gfx_fill(x - 1, middle + height / 2 - 1, 1, 1, color);
    }
}

/* A battery filled as far as it is charged, red when nearly empty, with a bolt on the mains */
static void paint_battery(void)
{
    if (!battery_rect.w)
        return;
    glass(battery_rect);
    if (lit_target((target_t){TARGET_BATTERY, 0}))
        light(inset(battery_rect, 3));
    uint32_t color = theme->bar_text;
    int x = battery_rect.x + PAD + 2, y = battery_rect.y + battery_rect.h / 2 - 5;
    gfx_soft_edge(x, y, 18, 11, 2, color, 255);
    gfx_fill(x + 18, y + 3, 2, 5, color);
    uint32_t percent = battery_percent > 100 ? 100 : battery_percent;
    int inner = (int)(percent * 14u + 50u) / 100;
    bool low = percent <= BATTERY_LOW && !(battery_flags & (POWER_CHARGING | POWER_AC_ONLINE));
    if (inner > 0)
        gfx_soft_round(x + 2, y + 2, inner, 7, 1, low ? 0xE5484Du : color, 255);
    if (battery_flags & (POWER_CHARGING | POWER_AC_ONLINE))
    {
        /* the bolt, cut out of the glass colour so it shows on the fill too */
        static const char *const bolt[] = {"..##", ".##.", "####", ".##.", "##..", };
        for (int row = 0; row < 5; ++row)
            for (int column = 0; column < 4; ++column)
                if (bolt[row][column] == '#')
                    gfx_fill(x + 7 + column, y + 3 + row, 1, 1, percent > 45 ? theme->bar : color);
    }
    gfx_text(x + 24, battery_rect.y + (battery_rect.h - FONT_HEIGHT) / 2, battery_text, color);
}

static bool recording; /* Record.bin runs: a red dot beside the clock */
static uint32_t recording_checked;

static void paint_right(void)
{
    glass(right_rect);
    if (clock_rect.w)
    {
        if (lit_target((target_t){TARGET_CLOCK, 0}))
            light(clock_rect);
        if (recording)
            gfx_round_box(clock_rect.x + 4, clock_rect.y + clock_rect.h / 2 - 4, 8, 8, 4, 0xE5484Du, 0xE5484Du);
        int lines = show_date ? 2 : 1;
        int top = clock_rect.y + (clock_rect.h - lines * FONT_HEIGHT) / 2;
        gfx_text(clock_rect.x + (clock_rect.w - gfx_text_width(time_text)) / 2, top, time_text, theme->bar_text);
        if (show_date)
            gfx_text(clock_rect.x + (clock_rect.w - gfx_text_width(date_text)) / 2, top + FONT_HEIGHT, date_text,
                     theme->bar_dim);
    }
    /* Show the desktop: a small screen, or on the flat taskbar a plain strip that lights up */
    if (lit_target((target_t){TARGET_DESKTOP, 0}))
        light(desktop_rect);
    if (gui_panel_flat())
        return;
    int x = desktop_rect.x + desktop_rect.w / 2 - 8, y = desktop_rect.y + desktop_rect.h / 2 - 7;
    gfx_soft_edge(x, y, 16, 11, 2, theme->bar_text, 255);
    gfx_soft_edge(x + 1, y + 1, 14, 9, 2, theme->bar_text, 120);
    gfx_fill(x + 6, y + 12, 4, 1, theme->bar_text);
    gfx_fill(x + 4, y + 13, 8, 1, theme->bar_text);
}

static void paint(void)
{
    layout();
    gfx_fill(0, 0, gui_width(), gui_height(), PANEL_CLEAR);
    if (gui_panel_flat())
        flat_glass();
    paint_start();
    paint_search();
    paint_apps();
    paint_volume();
    paint_battery();
    paint_right();
}

/* The kernel reads the battery at most every 5 s; the taskbar asks every 10 s */
static void battery_ask(uint32_t now, bool force)
{
    if (app_api->version < 17 || (!force && battery_asked_once && now - battery_asked < BATTERY_ASK_MS))
        return;
    battery_asked = now;
    battery_asked_once = true;
    power_status_t status;
    bool here = gui_settings.battery_icon && app_api->power(POWER_STATUS, (uintptr_t)&status) == 0 &&
                (status.flags & POWER_BATTERY) && status.percent != POWER_UNKNOWN;
    uint32_t percent = here ? (status.percent > 100 ? 100 : status.percent) : 0;
    uint32_t flags = here ? status.flags : 0;
    uint32_t minutes = here ? status.minutes : POWER_UNKNOWN;
    bool changed = here != battery_here || percent != battery_percent ||
                   (flags & (POWER_CHARGING | POWER_AC_ONLINE)) != (battery_flags & (POWER_CHARGING | POWER_AC_ONLINE));
    battery_here = here;
    battery_percent = percent;
    battery_flags = flags;
    battery_minutes = minutes;
    (void)text_append(text_append_number(battery_text, percent), "%");
    if (!changed)
        return;
    layout();
    gui_refresh();
}

/* Whether a sound driver runs, and its master volume; the speaker comes and goes with it */
static void volume_ask(uint32_t now, bool force)
{
    if (!gui_settings.volume_icon || (!force && now - sound_asked < VOLUME_ASK_MS))
        return;
    sound_asked = now;
    static sound_status_t status;
    bool here = sound_driver() > 0 && sound_status(&status, gui_defer) == 0;
    bool changed = here != sound_here || (here && (status.master != sound_master || (status.muted != 0) != sound_muted));
    sound_here = here;
    if (here)
    {
        sound_master = status.master;
        sound_muted = status.muted != 0;
    }
    if (!changed)
        return;
    rect_t old = volume_rect;
    layout();
    if (old.x != volume_rect.x || old.w != volume_rect.w)
        gui_refresh();
    else
        gui_refresh_rect(&volume_rect);
}

static void volume_set(uint32_t what, uint32_t value)
{
    static sound_status_t status;
    if (sound_set(what, value, "", &status, gui_defer) != 0)
        return;
    sound_master = status.master;
    sound_muted = status.muted != 0;
    gui_refresh_rect(&volume_rect);
    if (tip.kind == TARGET_VOLUME)
        show_tip();
}

/* Start, the search and the volume open above their parts; a click on the part while one is
   open closes it. */

static bool close_child(int32_t *pid)
{
    if (*pid <= 0)
        return false;
    gui_header_t request = {.type = GUI_MSG_CLOSE};
    bool sent = app_api->msg_send((uint32_t)*pid, &request, sizeof(request)) == 0;
    if (!sent)
        *pid = 0;
    return sent;
}

static void open_child(int32_t *pid, const char *path, int anchor, const rect_t *part)
{
    hide_tip();
    if (close_child(pid))
        return;
    char command[64];
    char *end = text_append(command, path);
    if (anchor >= 0)
        (void)text_append_number(text_append(end, " "), (uint32_t)anchor);
    *pid = app_api->spawn(path, command, SPAWN_NOTIFY);
    if (*pid < 0)
        *pid = 0;
    gui_refresh_rect(part);
}

static void toggle_menu(void)
{
    open_child(&start_pid, START_PATH, -1, &start_rect);
}

static void open_search(void)
{
    open_child(&search_pid, SEARCH_PATH, -1, &search_rect);
}

static void open_volume(void)
{
    open_child(&volume_pid, VOLUME_PATH, volume_rect.x + volume_rect.w / 2, &volume_rect);
}

static void child(uint32_t pid, int32_t code)
{
    int32_t status = code;
    (void)app_api->wait((int32_t)pid, &status);
    if ((int32_t)pid == start_pid)
    {
        start_pid = 0;
        gui_refresh_rect(&start_rect);
    }
    if ((int32_t)pid == search_pid)
    {
        search_pid = 0;
        gui_refresh_rect(&search_rect);
    }
    if ((int32_t)pid == quick_pid)
    {
        quick_pid = 0;
        gui_refresh_rect(&clock_rect);
    }
    if ((int32_t)pid == volume_pid)
    {
        volume_pid = 0;
        volume_ask(app_api->milliseconds(), true);
        gui_refresh_rect(&volume_rect);
    }
}

/* Windows */

static void windows(const gui_entry_t *entries, unsigned count, unsigned popups)
{
    static gui_entry_t next[TASK_LIMIT];
    (void)popups;
    int kept = 0;
    /* Buttons keep the order they were given or dragged into; new windows go last. */
    for (int i = 0; i < task_count; ++i)
        for (unsigned j = 0; j < count; ++j)
            if (entries[j].id == tasks[i].id && kept < TASK_LIMIT)
            {
                next[kept++] = entries[j];
                break;
            }
    for (unsigned j = 0; j < count; ++j)
    {
        bool known = false;
        for (int i = 0; i < kept && !known; ++i)
            known = next[i].id == entries[j].id;
        if (!known && kept < TASK_LIMIT)
            next[kept++] = entries[j];
    }
    for (int i = 0; i < kept; ++i)
        tasks[i] = next[i];
    task_count = kept;
    layout();
    if (hover.kind == TARGET_ITEM && hover.index >= item_count)
        hover.kind = TARGET_NONE;
    if (pressed.kind == TARGET_ITEM && pressed.index >= item_count)
        pressed.kind = TARGET_NONE;
    if (tip.kind == TARGET_ITEM && tip.index >= item_count)
        set_tip((target_t){TARGET_NONE, 0});
    gui_refresh();
}

static void toggle_task(int index)
{
    const gui_entry_t *task = &tasks[index];
    bool shown = (task->flags & WINDOW_FOCUSED) && !(task->flags & WINDOW_HIDDEN);
    gui_command(task->id, shown ? WINDOW_MINIMIZE : WINDOW_ACTIVATE);
}

static int focused_task(void)
{
    for (int i = 0; i < task_count; ++i)
        if ((tasks[i].flags & WINDOW_FOCUSED) && !(tasks[i].flags & WINDOW_HIDDEN))
            return i;
    return -1;
}

/* Menus open above the bar, or below it at the top of the screen. */
static int menu_y(unsigned rows, unsigned separators)
{
    int gap = gui_panel_gap(), space = gui_panel_flat() ? 0 : 4;
    return gui_settings.taskbar_top ? gap + pill + space
                                    : gap - (int)(rows * 24 + separators * 9 + 8) - space - 2;
}

static void launch(const char *target, const char *args)
{
    int32_t result = gui_launch(target, args[0] ? args : 0);
    if (result < 0)
        gui_alert("Taskbar", gui_error_text(result));
}

/* A click on a program starts it, brings up or hides its only window, or lists its windows. */
static void open_item(int index, int x)
{
    const item_t *item = &items[index];
    if (!item->windows)
    {
        if (item->pin >= 0)
            launch(pins[item->pin].target, pins[item->pin].args);
        return;
    }
    if (item->windows == 1)
    {
        toggle_task(item->first);
        return;
    }
    gui_menu_item_t entries[TASK_LIMIT];
    uint32_t ids[TASK_LIMIT];
    unsigned count = 0;
    for (int t = 0; t < task_count && count < TASK_LIMIT; ++t)
        if (text_same_nocase(tasks[t].program, item->program))
        {
            ids[count] = tasks[t].id;
            entries[count++] = (gui_menu_item_t){tasks[t].title, tasks[t].flags & WINDOW_FOCUSED ? MENU_CHECKED : 0};
        }
    int choice = gui_menu(x, menu_y(count, 0), entries, count);
    if (choice >= 0)
        gui_command(ids[choice], WINDOW_ACTIVATE);
}

static void more_menu(void)
{
    gui_menu_item_t entries[ITEM_LIMIT];
    char names[ITEM_LIMIT][32];
    int count = 0;
    for (int i = shown_items; i < item_count && count < ITEM_LIMIT; ++i)
    {
        item_name(i, names[count], sizeof(names[count]));
        entries[count] = (gui_menu_item_t){names[count], items[i].focused ? MENU_CHECKED : 0};
        ++count;
    }
    int choice = gui_menu(more_rect.x, menu_y((unsigned)count, 0), entries, (unsigned)count);
    if (choice >= 0 && shown_items + choice < item_count)
        open_item(shown_items + choice, more_rect.x);
}

/* Context menus */

static void save_settings(void)
{
    if (settings_save())
        gui_notify_settings();
}

static void bar_menu(int x)
{
    gui_menu_item_t entries[] = {
        {"Taskbar at the top", gui_settings.taskbar_top ? MENU_CHECKED : 0},
        {"Hide automatically", gui_settings.taskbar_autohide ? MENU_CHECKED : 0},
        {"Clock", MENU_SEPARATOR | (gui_settings.clock ? MENU_CHECKED : 0)},
        {"Seconds", gui_settings.clock_seconds ? MENU_CHECKED : 0},
        {"Date", gui_settings.clock_date ? MENU_CHECKED : 0},
        {"Volume", gui_settings.volume_icon ? MENU_CHECKED : 0},
        {"Battery", gui_settings.battery_icon ? MENU_CHECKED : 0},
        {"Show the desktop", MENU_SEPARATOR},
        {"Tasks", 0},
        {"Settings...", 0},
    };
    bool *flags[] = {&gui_settings.taskbar_top, &gui_settings.taskbar_autohide, &gui_settings.clock,
                     &gui_settings.clock_seconds, &gui_settings.clock_date, &gui_settings.volume_icon,
                     &gui_settings.battery_icon};
    int choice = gui_menu(x, menu_y(10, 2), entries, 10);
    if (choice >= 0 && choice < 7)
    {
        *flags[choice] = !*flags[choice];
        save_settings();
    }
    else if (choice == 7)
        gui_command(0, WINDOW_SHOW_DESKTOP);
    else if (choice == 8)
        launch(GUI_TASKS, "");
    else if (choice == 9)
        launch(GUI_SETUP, "taskbar");
}

/* The windows of a program, then what can be done with it */
static void item_menu(int index, int x)
{
    item_t item = items[index];
    char program[GUI_PROGRAM_CAPACITY];
    text_copy(program, item.program, sizeof(program));
    gui_menu_item_t entries[16];
    uint32_t ids[8];
    unsigned listed = 0;
    for (int t = 0; t < task_count && listed < 8; ++t)
        if (text_same_nocase(tasks[t].program, program))
        {
            ids[listed] = tasks[t].id;
            entries[listed++] =
                (gui_menu_item_t){tasks[t].title, tasks[t].flags & WINDOW_FOCUSED ? MENU_CHECKED : 0};
        }
    unsigned count = listed;
    unsigned separators = listed ? 1 : 0;
    bool startable = item.pin >= 0 ? pins[item.pin].runs : can_start(program);
    entries[count++] = (gui_menu_item_t){item.windows ? "New window" : "Open",
                                         (listed ? MENU_SEPARATOR : 0) | (startable ? 0 : MENU_DISABLED)};
    entries[count++] = (gui_menu_item_t){item.pin >= 0 ? "Unpin from taskbar" : "Pin to taskbar",
                                         item.pin >= 0 || can_start(program) ? 0 : MENU_DISABLED};
    unsigned move_at = count;
    if (item.pin >= 0)
    {
        entries[count++] = (gui_menu_item_t){"Move left", item.pin > 0 ? 0 : MENU_DISABLED};
        entries[count++] = (gui_menu_item_t){"Move right", item.pin + 1 < pin_count ? 0 : MENU_DISABLED};
    }
    unsigned close_at = count;
    if (item.windows)
    {
        entries[count++] = (gui_menu_item_t){item.windows > 1 ? "Close all windows" : "Close window", MENU_SEPARATOR};
        ++separators;
    }
    int choice = gui_menu(x, menu_y(count, separators), entries, count);
    if (choice < 0)
        return;
    if ((unsigned)choice < listed)
        gui_command(ids[choice], WINDOW_ACTIVATE);
    else if ((unsigned)choice == listed)
    {
        if (item.pin >= 0)
            launch(pins[item.pin].target, pins[item.pin].args);
        else
            launch(program, "");
    }
    else if ((unsigned)choice == listed + 1)
    {
        if (item.pin >= 0)
            pin_remove(item.pin);
        else
            (void)pin_add(program, "", -1);
        pins_save();
        layout();
        gui_refresh();
    }
    else if ((unsigned)choice < close_at)
    {
        int other = item.pin + ((unsigned)choice == move_at ? -1 : 1);
        pin_t swap = pins[item.pin];
        pins[item.pin] = pins[other];
        pins[other] = swap;
        pins_save();
        layout();
        gui_refresh();
    }
    else
        for (int t = 0; t < task_count; ++t)
            if (text_same_nocase(tasks[t].program, program))
                gui_command(tasks[t].id, WINDOW_CLOSE);
}

static void context(int x, int y)
{
    target_t target = target_at(x, y);
    set_hover((target_t){TARGET_NONE, 0});
    if (target.kind == TARGET_ITEM)
        item_menu(target.index, item_rect(target.index).x);
    else if (target.kind == TARGET_START)
    {
        gui_menu_item_t entries[] = {{"Files", 0}, {"Terminal", 0}, {"Tasks", 0}, {"Settings...", MENU_SEPARATOR}};
        static const char *const paths[] = {GUI_FILES, "/GUI/Apps/Terminal.bin", "/GUI/Apps/Tasks.bin", GUI_SETUP};
        int choice = gui_menu(start_rect.x, menu_y(4, 1), entries, 4);
        if (choice >= 0)
            launch(paths[choice], choice == 3 ? "start" : "");
    }
    else
        bar_menu(x);
}

/* Mouse */

static void press(int x, int y, bool twice)
{
    (void)twice;
    hide_tip();
    tip_quiet = true;
    pressed = target_at(x, y);
    press_x = x;
    press_y = y;
    moving = false;
    exported = false;
    /* Start and Search act when they are let go; a panel open now is closed then, even when it
       went away meanwhile because the click took its focus */
    open_at_press = (pressed.kind == TARGET_START && start_pid > 0) || (pressed.kind == TARGET_SEARCH && search_pid > 0);
    if (pressed.kind == TARGET_ITEM || pressed.kind == TARGET_START || pressed.kind == TARGET_SEARCH)
        gui_refresh(); /* the lens of the part bulges while held */
}

static void move_pin(int from, int to)
{
    pin_t swap = pins[from];
    if (to < from)
        for (int i = from; i > to; --i)
            pins[i] = pins[i - 1];
    else
        for (int i = from; i < to; ++i)
            pins[i] = pins[i + 1];
    pins[to] = swap;
}

/* Icons move to the place under the pointer: pins among the pins, other running programs
   anywhere, and among the pins they become pins. Pins dragged off the bar become shortcuts. */
static void drag(int x, int y)
{
    if (pressed.kind != TARGET_ITEM || pressed.index >= item_count)
        return;
    int pin = items[pressed.index].pin;
    int dx = x - press_x;
    int dy = y - press_y;
    if (!moving && dx * dx + dy * dy < DRAG_DISTANCE * DRAG_DISTANCE)
        return;
    bool outside = y < gui_panel_gap() - cell / 2 || y > gui_panel_gap() + pill + cell / 2;
    if (pin >= 0 && outside && !exported)
    {
        const pin_t *source = &pins[pin];
        char data[GUI_PAYLOAD_CAPACITY];
        char *out = text_append(text_append(text_append(data, source->info.name), "\t"), source->target);
        text_append(text_append(text_append(out, "\t"), source->args), "\n");
        exported = true;
        moving = false;
        drag_item = -1;
        gui_drag(GUI_ITEMS_LINKS, 1, source->info.name, data);
        pressed.kind = TARGET_NONE;
        layout();
        gui_refresh();
        return;
    }
    moving = true;
    hide_tip();
    int slot = x < items_left ? 0 : (x - items_left) / cell;
    int last = pin >= 0 ? pin_count - 1 : item_count - 1;
    slot = slot > last ? last : slot;
    if (drag_item != pressed.index || slot != drag_slot)
    {
        drag_item = pressed.index;
        drag_slot = slot;
        arrange();
        gui_refresh_rect(&apps_rect);
    }
}

/* Running programs that are not pinned keep the order of their windows, so moving one moves
   its windows in the list. */
static void order_windows(void)
{
    static gui_entry_t sorted[TASK_LIMIT];
    int count = 0;
    for (int slot = 0; slot <= item_count; ++slot)
        for (int t = 0; t < task_count; ++t)
        {
            /* slot item_count: windows of pinned programs and anything left */
            const char *program = slot < item_count && items[order[slot]].pin < 0 ? items[order[slot]].program : 0;
            bool unpinned_program = false;
            for (int i = 0; i < item_count && !unpinned_program; ++i)
                unpinned_program = items[i].pin < 0 && text_same_nocase(items[i].program, tasks[t].program);
            if (program ? text_same_nocase(tasks[t].program, program) : slot == item_count && !unpinned_program)
                sorted[count++] = tasks[t];
        }
    for (int t = 0; t < count && t < TASK_LIMIT; ++t)
        tasks[t] = sorted[t];
}

static void finish_move(void)
{
    int item = drag_item;
    int slot = drag_slot;
    drag_item = -1;
    if (item < 0 || item >= item_count)
        return;
    int pin = items[item].pin;
    if (pin >= 0)
    {
        move_pin(pin, slot < pin_count ? slot : pin_count - 1);
        pins_save();
    }
    else if (slot < pin_count && can_start(items[item].program))
    {
        char program[GUI_PROGRAM_CAPACITY];
        text_copy(program, items[item].program, sizeof(program));
        if (pin_add(program, "", slot))
            pins_save();
    }
    else
        order_windows();
}

static void release(int x, int y)
{
    target_t target = target_at(x, y);
    target_t was = pressed;
    pressed.kind = TARGET_NONE;
    if (was.kind == TARGET_ITEM || was.kind == TARGET_START || was.kind == TARGET_SEARCH)
        gui_refresh();
    if (moving)
    {
        moving = false;
        arrange();
        finish_move();
        layout();
        gui_refresh();
        return;
    }
    if (!same_target(target, was))
        return;
    if (was.kind == TARGET_START || was.kind == TARGET_SEARCH)
    {
        int32_t *pid = was.kind == TARGET_START ? &start_pid : &search_pid;
        if (open_at_press)
            (void)close_child(pid);
        else if (was.kind == TARGET_START)
            toggle_menu();
        else
            open_search();
    }
    else if (was.kind == TARGET_ITEM)
        open_item(was.index, item_rect(was.index).x);
    else if (was.kind == TARGET_MORE)
        more_menu();
    else if (was.kind == TARGET_CLOCK)
        open_child(&quick_pid, QUICK_PATH, clock_rect.x + clock_rect.w / 2, &clock_rect);
    else if (was.kind == TARGET_VOLUME)
        open_volume();
    else if (was.kind == TARGET_BATTERY)
        launch(GUI_SETUP, "taskbar");
    else if (was.kind == TARGET_DESKTOP)
        gui_command(0, WINDOW_SHOW_DESKTOP);
}

static void move(int x, int y)
{
    set_hover(target_at(x, y));
}

static void leave(void)
{
    set_hover((target_t){TARGET_NONE, 0});
    tip_shown = false;
}

/* The middle button mutes the speaker; on a program it opens another window, or closes its
   windows when Setup says so and it runs. */
static void middle(int x, int y)
{
    target_t target = target_at(x, y);
    if (target.kind == TARGET_VOLUME)
        volume_set(SOUND_SET_MUTE, !sound_muted);
    else if (target.kind == TARGET_ITEM)
    {
        const item_t *item = &items[target.index];
        if (item->windows && gui_settings.task_middle != MIDDLE_NEW)
        {
            for (int t = 0; t < task_count; ++t)
                if (text_same_nocase(tasks[t].program, item->program))
                    gui_command(tasks[t].id, WINDOW_CLOSE);
        }
        else if (item->pin >= 0)
            launch(pins[item->pin].target, pins[item->pin].args);
        else if (can_start(item->program))
            launch(item->program, "");
    }
}

/* Win+1 to Win+9: a pinned program comes up, its next window when one has the focus, or it
   starts when it has no windows. With Shift it always starts. A program that has one window,
   which has the focus, is minimized. */
static void key(uint8_t key, uint8_t mods)
{
    static const char shifted[] = "!@#$%^&*(";
    int number = key >= '1' && key <= '9' ? key - '1' : -1;
    for (int i = 0; number < 0 && shifted[i]; ++i)
        if (key == (uint8_t)shifted[i])
            number = i;
    if ((mods & KEY_MOD_WIN) && (key == 's' || key == 'S'))
    {
        open_search();
        return;
    }
    if (!(mods & KEY_MOD_WIN) || number < 0 || number >= pin_count)
        return;
    const pin_t *pin = &pins[number];
    int focused = focused_task();
    int first = -1;
    int next = -1;
    for (int i = 0; i < task_count && !(mods & KEY_MOD_SHIFT); ++i)
    {
        if (!text_same_nocase(tasks[i].program, pin->target))
            continue;
        if (first < 0)
            first = i;
        if (next < 0 && focused >= 0 && i > focused)
            next = i;
    }
    bool own_focus = focused >= 0 && text_same_nocase(tasks[focused].program, pin->target);
    if (first < 0)
        launch(pin->target, pin->args);
    else if (!own_focus)
        gui_command(tasks[first].id, WINDOW_ACTIVATE);
    else if (next >= 0 || first != focused)
        gui_command(tasks[next >= 0 ? next : first].id, WINDOW_ACTIVATE);
    else
        gui_command(tasks[focused].id, WINDOW_MINIMIZE);
}

/* The wheel brings up the next or the previous window, or turns the volume over the speaker. */
static void wheel(int steps)
{
    if (hover.kind == TARGET_VOLUME)
    {
        int value = (int)sound_master - steps * (int)VOLUME_STEP;
        volume_set(SOUND_SET_MASTER, (uint32_t)(value < 0 ? 0 : value > 100 ? 100 : value));
        return;
    }
    if (!task_count)
        return;
    int current = focused_task();
    int next = current < 0 ? 0 : (current + (steps > 0 ? 1 : -1) + task_count) % task_count;
    gui_command(tasks[next].id, WINDOW_ACTIVATE);
}

/* Dragging over the bar */

static bool brings_up(target_t target)
{
    return target.kind == TARGET_START || (target.kind == TARGET_ITEM && items[target.index].windows);
}

static void drag_over(int x, int y)
{
    target_t target = x < 0 ? (target_t){TARGET_NONE, 0} : target_at(x, y);
    if (!brings_up(target))
        target.kind = TARGET_NONE;
    if (same_target(target, drag_hover))
        return;
    rect_t old = target_rect(drag_hover);
    gui_refresh_rect(&old);
    drag_hover = target;
    drag_since = app_api->milliseconds();
    rect_t area = target_rect(drag_hover);
    gui_refresh_rect(&area);
}

/* Where dropped programs are pinned: before the pin whose middle is right of the drop */
static int drop_position(int x)
{
    for (int i = 0; i < pin_count; ++i)
    {
        rect_t area = item_rect(i);
        if (x < area.x + area.w / 2)
            return i;
    }
    return pin_count;
}

static void drop(const gui_drop_t *dropped)
{
    target_t target = target_at(dropped->x, dropped->y);
    drag_over(-1, -1);
    if (target.kind == TARGET_START)
    {
        static start_menu_t menu;
        start_load(&menu);
        unsigned added = start_add_items(&menu, 0, dropped);
        if (added && !start_save(&menu))
            gui_alert("Start menu", "The Start menu cannot be saved.");
        return;
    }
    int position = drop_position(dropped->x);
    unsigned added = 0;
    char line[PATH_CAPACITY + 128];
    const char *next = dropped->data;
    if (dropped->kind == GUI_ITEMS_LINKS)
    {
        while ((next = items_next(next, line, sizeof(line))) != 0)
        {
            char *fields[3] = {line, 0, 0};
            unsigned count = 1;
            for (char *c = line; *c && count < 3; ++c)
                if (*c == '\t')
                {
                    *c = '\0';
                    fields[count++] = c + 1;
                }
            if (fields[1] && pin_add(fields[1], fields[2] ? fields[2] : "", position + (int)added))
                ++added;
        }
    }
    else if ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char folder[PATH_CAPACITY];
        text_copy(folder, line, sizeof(folder));
        while ((next = items_next(next, line, sizeof(line))) != 0)
        {
            char path[PATH_CAPACITY];
            if (!path_child(path, folder, line))
                continue;
            if (file_kind(line, false) == KIND_LINK)
            {
                gui_link_t link;
                if (link_read(path, &link) && pin_add(link.target, link.args, position + (int)added))
                    ++added;
            }
            else if (pin_add(path, "", position + (int)added))
                ++added;
        }
    }
    if (added)
    {
        pins_save();
        layout();
        gui_refresh();
    }
}

static void tick(uint32_t now)
{
    if (drag_hover.kind != TARGET_NONE && now - drag_since >= HOVER_OPEN_MS)
    {
        if (drag_hover.kind == TARGET_START && start_pid <= 0)
            toggle_menu();
        else if (drag_hover.kind == TARGET_ITEM && drag_hover.index < item_count && items[drag_hover.index].first >= 0)
            gui_command(tasks[items[drag_hover.index].first].id, WINDOW_ACTIVATE);
        drag_since = now + 0x40000000u; /* once per hover */
    }
    if (tip.kind != TARGET_NONE && !tip_shown && !tip_quiet && pressed.kind == TARGET_NONE && now - tip_since >= TIP_MS)
        show_tip();
    volume_ask(now, false);
    battery_ask(now, false);
    if (now - recording_checked >= 1000u)
    {
        recording_checked = now;
        bool was = recording;
        recording = gui_recording();
        if (was != recording)
            gui_refresh_rect(&clock_rect);
    }
    char old[sizeof(time_text) + sizeof(date_text)];
    (void)text_append(text_append(old, time_text), date_text);
    clock_read();
    char now_text[sizeof(old)];
    (void)text_append(text_append(now_text, time_text), date_text);
    if (!text_same(old, now_text))
    {
        rect_t old_rect = right_rect;
        layout();
        if (old_rect.x != right_rect.x || old_rect.w != right_rect.w)
            gui_refresh();
        else
            gui_refresh_rect(&clock_rect);
    }
}

static void settings(void)
{
    hide_tip();
    recording = gui_recording(); /* the compositor tells when a recording starts or ends */
    volume_ask(app_api->milliseconds(), true);
    battery_ask(app_api->milliseconds(), true);
    if (gui_width() && gui_height() != gui_panel_height())
        gui_geometry(GUI_PLACE, GUI_PLACE, gui_width(), gui_panel_height());
    layout();
    gui_refresh();
}

/* The Start menu and other programs pin programs by writing /GUI/PINS.CFG. */
static void files(const char *path)
{
    if (text_same_nocase(path, GUI_PINS_FILE) && !moving)
    {
        pins_load();
        layout();
        gui_refresh();
    }
}

static void ignore_close(void)
{
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    gui_info_t info;
    api->gui_info(&info);
    pins_load();
    clock_read();
    volume_ask(app_api->milliseconds(), true);
    gui_spec_t spec = {.title = "Taskbar",
                       .width = (int)info.width,
                       .height = gui_panel_height(),
                       .role = WINDOW_PANEL,
                       .flags = WINDOW_FIXED};
    if (!gui_open(&spec))
        return 1;
    layout();
    gui_run(&(gui_handlers_t){.paint = paint,
                              .press = press,
                              .drag = drag,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .context = context,
                              .middle = middle,
                              .key = key,
                              .close = ignore_close,
                              .menu = toggle_menu,
                              .windows = windows,
                              .resize = layout,
                              .drop = drop,
                              .drag_over = drag_over,
                              .settings = settings,
                              .files = files,
                              .child = child,
                              .tick = tick,
                              .tick_ms = 250});
    return 0;
}
