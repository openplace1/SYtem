#include "lib/region.h"
#include "ui.h"

/* /GUI/Apps/Calendar.bin: one month at a time with today marked, ISO week numbers and a note
   for any day. Notes and the three options are kept in /GUI/CALENDAR.CFG; a note is a line
   YYYYMMDD=text, and the desktop shows today's once a day unless REMIND=0. Arrow keys move between days, Page Up and Page Down between months, Home
   goes back to today and Enter to the note. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Calendar",
    .keys = "abcde",
    .colors = {0x4A5568u, 0xE53935u, 0xFFFFFFu, 0xB8C0CCu, 0x2F81F7u},
    .pixels = {
        "                                ",
        "                                ",
        "        aa            aa        ",
        "        aa            aa        ",
        "        aa            aa        ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "   abbbbaabbbbbbbbbbbbaabbbba   ",
        "   abbbbaabbbbbbbbbbbbaabbbba   ",
        "   abbbbbbbbbbbbbbbbbbbbbbbba   ",
        "   abbbbbbbbbbbbbbbbbbbbbbbba   ",
        "   abbbbbbbbbbbbbbbbbbbbbbbba   ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "   acccccccccccccccccccccccca   ",
        "   acccccccccccccccccccccccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   acccccccccccccccccccccccca   ",
        "   accdddcdddceeecdddcdddccca   ",
        "   accdddcdddceeecdddcdddccca   ",
        "   accdddcdddceeecdddcdddccca   ",
        "   acccccccccccccccccccccccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   acccccccccccccccccccccccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   accdddcdddcdddcdddcdddccca   ",
        "   aaadddadddadddadddadddaaaa   ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define CONFIG "/GUI/CALENDAR.CFG"
#define NOTE_LIMIT 240
#define NOTE_CAPACITY 100
#define CELL_W 52
#define CELL_H 36
#define WEEK_W 34
#define MARGIN 16
#define GRID_Y (UI_MENUBAR_HEIGHT + 52)
#define HEAD_H 22
#define SAVE_DELAY_MS 1500u

typedef struct
{
    uint32_t date; /* year * 10000 + month * 100 + day */
    char text[NOTE_CAPACITY];
} note_t;


static note_t notes[NOTE_LIMIT];
static unsigned note_count;
static int year = 2026;
static int month = 1;
static int day = 1;
static int today_year;
static int today_month;
static int today_day;
static bool monday_first = true;
static bool week_numbers = true;
static bool remind = true; /* the desktop shows today's note (REMIND=, composit.c) */
static bool dirty;
static uint32_t edited_at;
static char note_text[NOTE_CAPACITY];
static char title_text[32];
static char label_text[64];
static char status_text[96];
static ui_widget_t widgets[16];
static ui_widget_t *title;
static ui_widget_t *grid;
static ui_widget_t *label;
static ui_widget_t *field;
static ui_widget_t *status;

/* Dates */

static bool leap(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

static int month_days(int y, int m)
{
    static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : days[m - 1];
}

/* 0 is Sunday. */
static int week_day(int y, int m, int d)
{
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3)
        --y;
    return (y + y / 4 - y / 100 + y / 400 + offsets[m - 1] + d) % 7;
}

static int year_day(int y, int m, int d)
{
    int total = d;
    for (int i = 1; i < m; ++i)
        total += month_days(y, i);
    return total;
}

static int year_weeks(int y)
{
    int first = week_day(y, 1, 1);
    return first == 4 || (first == 3 && leap(y)) ? 53 : 52;
}

static int iso_week(int y, int m, int d)
{
    int monday_based = (week_day(y, m, d) + 6) % 7 + 1;
    int week = (year_day(y, m, d) - monday_based + 10) / 7;
    if (week < 1)
        return year_weeks(y - 1);
    return week > year_weeks(y) ? 1 : week;
}

static uint32_t date_key(int y, int m, int d)
{
    return (uint32_t)(y * 10000 + m * 100 + d);
}

static void add_days(int count)
{
    while (count > 0)
    {
        if (++day > month_days(year, month))
        {
            day = 1;
            if (++month > 12)
                month = 1, ++year;
        }
        --count;
    }
    while (count < 0)
    {
        if (--day < 1)
        {
            if (--month < 1)
                month = 12, --year;
            day = month_days(year, month);
        }
        ++count;
    }
}

static void add_months(int count)
{
    month += count;
    while (month > 12)
        month -= 12, ++year;
    while (month < 1)
        month += 12, --year;
    year = year < 1601 ? 1601 : (year > 9999 ? 9999 : year);
    if (day > month_days(year, month))
        day = month_days(year, month);
}

/* Notes */

static int note_find(uint32_t date)
{
    for (unsigned i = 0; i < note_count; ++i)
        if (notes[i].date == date)
            return (int)i;
    return -1;
}

static void note_set(uint32_t date, const char *text)
{
    int index = note_find(date);
    if (!text[0])
    {
        if (index >= 0)
            notes[index] = notes[--note_count];
        return;
    }
    if (index < 0)
    {
        if (note_count >= NOTE_LIMIT)
            return;
        index = (int)note_count++;
        notes[index].date = date;
    }
    text_copy(notes[index].text, text, NOTE_CAPACITY);
}

static void save(void)
{
    static char data[NOTE_LIMIT * (NOTE_CAPACITY + 12) + 64];
    char *out = text_append(data, monday_first ? "MONDAY=1\n" : "MONDAY=0\n");
    out = text_append(out, week_numbers ? "WEEKS=1\n" : "WEEKS=0\n");
    out = text_append(out, remind ? "REMIND=1\n" : "REMIND=0\n");
    for (unsigned i = 0; i < note_count; ++i)
        out = text_append(text_append(text_append(text_append_number(out, notes[i].date), "="), notes[i].text), "\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)data, (uint32_t)(out - data));
    dirty = false;
}

static void load(void)
{
    static char data[NOTE_LIMIT * (NOTE_CAPACITY + 12) + 64];
    uint32_t size = 0;
    if (app_api->read_file(CONFIG, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char *line = data;
    while (*line)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char next = *end;
        *end = '\0';
        uint32_t date = 0;
        if (text_starts_with(line, "MONDAY="))
            monday_first = line[7] == '1';
        else if (text_starts_with(line, "WEEKS="))
            week_numbers = line[6] == '1';
        else if (text_starts_with(line, "REMIND="))
            remind = line[7] != '0';
        else if (line[8] == '=' && note_count < NOTE_LIMIT)
        {
            line[8] = '\0';
            if (text_parse_number(line, &date) && date >= 16010101u && date <= 99991231u)
                note_set(date, line + 9);
        }
        line = next ? end + 1 : end;
    }
}

/* What the window shows */

static void read_today(void)
{
    rtc_time_t now;
    if (!region_now(&now) || now.month < 1 || now.month > 12 || now.day < 1)
        return;
    today_year = now.year;
    today_month = now.month;
    today_day = now.day;
}

static void update(void)
{
    char *out = text_append(title_text, gui_month_name((unsigned)month, false));
    (void)text_append_number(text_append(out, " "), (uint32_t)year);
    ui_set_text(title, title_text);
    out = text_append(label_text, "Note for ");
    out = text_append(text_append(out, gui_day_name((unsigned)week_day(year, month, day), false)), ", ");
    out = text_append(text_append_number(out, (uint32_t)day), " ");
    out = text_append(text_append(out, gui_month_name((unsigned)month, false)), " ");
    out = text_append(text_append_number(out, (uint32_t)year), ":");
    ui_set_text(label, label_text);
    int with_notes = 0;
    for (unsigned i = 0; i < note_count; ++i)
        with_notes += notes[i].date / 100 == (uint32_t)(year * 100 + month);
    out = text_append_number(text_append(status_text, "Day "), (uint32_t)year_day(year, month, day));
    out = text_append_number(text_append(out, " of the year, week "), (uint32_t)iso_week(year, month, day));
    out = text_append_number(text_append(out, ".  Notes this month: "), (uint32_t)with_notes);
    ui_set_text(status, status_text);
    ui_refresh(grid);
}

/* Moving to another day keeps the note typed for the one left. */
static void select_day(int y, int m, int d)
{
    if (y == year && m == month && d == day)
        return;
    year = y;
    month = m;
    day = d;
    int index = note_find(date_key(year, month, day));
    text_copy(note_text, index >= 0 ? notes[index].text : "", sizeof(note_text));
    field->caret = field->anchor = (int)text_length(note_text);
    field->offset = 0;
    ui_refresh(field);
    update();
}

static void move_days(int count)
{
    int y = year;
    int m = month;
    int d = day;
    add_days(count);
    int ny = year;
    int nm = month;
    int nd = day;
    year = y;
    month = m;
    day = d;
    select_day(ny, nm, nd);
}

static void move_months(int count)
{
    int y = year;
    int m = month;
    int d = day;
    add_months(count);
    int ny = year;
    int nm = month;
    int nd = day;
    year = y;
    month = m;
    day = d;
    select_day(ny, nm, nd);
}

static void go_today(void)
{
    read_today();
    if (today_year)
        select_day(today_year, today_month, today_day);
}

/* The grid */

static int first_column(void)
{
    return (week_day(year, month, 1) - (monday_first ? 1 : 0) + 7) % 7;
}

static int left_edge(const rect_t *a)
{
    return a->x + (week_numbers ? WEEK_W : 0);
}

static void cell_date(int row, int column, int *y, int *m, int *d)
{
    *y = year;
    *m = month;
    *d = row * 7 + column - first_column() + 1;
    if (*d < 1)
    {
        if (--*m < 1)
            *m = 12, --*y;
        *d += month_days(*y, *m);
    }
    else if (*d > month_days(year, month))
    {
        *d -= month_days(year, month);
        if (++*m > 12)
            *m = 1, ++*y;
    }
}

static void round_rect(int x, int y, int w, int h, int r, uint32_t color)
{
    for (int i = 0; i < r; ++i)
    {
        int dy = r - i;
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r + r)
            ++dx;
        gfx_fill(x + r - dx, y + i, w - 2 * (r - dx), 1, color);
        gfx_fill(x + r - dx, y + h - 1 - i, w - 2 * (r - dx), 1, color);
    }
    gfx_fill(x, y + r, w, h - 2 * r, color);
}

static void paint_grid(ui_widget_t *widget)
{
    rect_t a = widget->area;
    int left = left_edge(&a);
    gfx_fill(a.x, a.y, a.w, a.h, theme->field);
    gfx_frame(a.x, a.y, a.w, a.h, theme->line);
    gfx_fill(a.x + 1, a.y + 1, a.w - 2, HEAD_H - 1, theme->panel);
    if (week_numbers)
        gfx_text(a.x + (WEEK_W - gfx_text_width("Wk")) / 2, a.y + 3, "Wk", theme->muted);
    for (int column = 0; column < 7; ++column)
    {
        const char *name = gui_day_name((unsigned)(column + (monday_first ? 1 : 0)) % 7, true);
        gfx_text(left + column * CELL_W + (CELL_W - gfx_text_width(name)) / 2, a.y + 3, name, theme->muted);
    }
    gfx_fill(a.x + 1, a.y + HEAD_H, a.w - 2, 1, theme->line);
    for (int row = 0; row < 6; ++row)
    {
        int top = a.y + HEAD_H + row * CELL_H;
        if (row)
            gfx_fill(a.x + 1, top, a.w - 2, 1, theme->line);
        int y, m, d;
        if (week_numbers)
        {
            cell_date(row, monday_first ? 0 : 1, &y, &m, &d);
            char digits[4];
            text_append_number(digits, (uint32_t)iso_week(y, m, d));
            gfx_text(a.x + (WEEK_W - gfx_text_width(digits)) / 2, top + (CELL_H - FONT_HEIGHT) / 2, digits,
                     theme->muted);
        }
        for (int column = 0; column < 7; ++column)
        {
            cell_date(row, column, &y, &m, &d);
            int x = left + column * CELL_W;
            bool inside = m == month;
            bool today = y == today_year && m == today_month && d == today_day;
            bool chosen = y == year && m == month && d == day;
            if (chosen)
                gfx_fill(x + 1, top + 1, CELL_W - 1, CELL_H - 1, theme->selection);
            char digits[4];
            text_append_number(digits, (uint32_t)d);
            int width = gfx_text_width(digits);
            int tx = x + (CELL_W - width) / 2;
            int ty = top + (CELL_H - FONT_HEIGHT) / 2;
            uint32_t color = !inside ? theme->muted : week_day(y, m, d) == 0 ? theme->error : theme->text;
            if (chosen)
                color = theme->on_accent;
            if (today)
            {
                round_rect(x + (CELL_W - 30) / 2, top + (CELL_H - 26) / 2, 30, 26, 8, theme->accent);
                color = theme->on_accent;
            }
            gfx_text(tx, ty, digits, color);
            if (note_find(date_key(y, m, d)) >= 0)
                gfx_fill(x + CELL_W - 9, top + CELL_H - 9, 5, 5, chosen ? theme->on_accent : theme->accent);
        }
    }
    if (week_numbers)
        gfx_fill(a.x + WEEK_W, a.y + 1, 1, a.h - 2, theme->line);
    if (ui_focused(widget))
        gfx_frame(a.x + 1, a.y + 1, a.w - 2, a.h - 2, theme->accent);
}

static void grid_mouse(ui_widget_t *widget, int event, int x, int y)
{
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    int column = (x - (week_numbers ? WEEK_W : 0)) / CELL_W;
    int row = (y - HEAD_H) / CELL_H;
    if (x < (week_numbers ? WEEK_W : 0) || y < HEAD_H || column > 6 || row > 5)
        return;
    int cy, cm, cd;
    cell_date(row, column, &cy, &cm, &cd);
    ui_focus(widget);
    select_day(cy, cm, cd);
    if (event == UI_MOUSE_DOUBLE)
        ui_focus(field);
}

static bool grid_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    if (mods & (KEY_MOD_ALT | KEY_MOD_CTRL))
        return false;
    switch (key)
    {
    case KEY_LEFT: move_days(-1); return true;
    case KEY_RIGHT: move_days(1); return true;
    case KEY_UP: move_days(-7); return true;
    case KEY_DOWN: move_days(7); return true;
    case '\n': ui_focus(field); return true;
    default: return false;
    }
}

/* Commands */

static void note_changed(ui_widget_t *widget)
{
    (void)widget;
    note_set(date_key(year, month, day), note_text);
    dirty = true;
    edited_at = app_api->milliseconds();
    update();
}

static void go_to_date(void)
{
    char text[16];
    char *out = text_append_number(text, (uint32_t)year);
    out = text_append_two_digits(text_append(out, "-"), (unsigned)month);
    (void)text_append_two_digits(text_append(out, "-"), (unsigned)day);
    if (!gui_prompt("Go to date", "Date as YYYY-MM-DD:", text, sizeof(text)))
        return;
    uint32_t parts[3] = {0, 0, 0};
    int part = 0;
    bool digits = false;
    for (const char *c = text; *c && part < 3; ++c)
    {
        if (*c >= '0' && *c <= '9')
        {
            parts[part] = parts[part] * 10 + (uint32_t)(*c - '0');
            digits = true;
        }
        else if (digits)
        {
            ++part;
            digits = false;
        }
    }
    if (parts[0] < 1601 || parts[0] > 9999 || parts[1] < 1 || parts[1] > 12 || parts[2] < 1 ||
        parts[2] > (uint32_t)month_days((int)parts[0], (int)parts[1]))
    {
        gui_alert("Go to date", "That date does not exist. Write it as 2026-10-19.");
        return;
    }
    select_day((int)parts[0], (int)parts[1], (int)parts[2]);
}

static void previous_clicked(ui_widget_t *widget)
{
    (void)widget;
    move_months(-1);
}

static void next_clicked(ui_widget_t *widget)
{
    (void)widget;
    move_months(1);
}

static void today_clicked(ui_widget_t *widget)
{
    (void)widget;
    go_today();
}

static gui_menu_item_t calendar_items[] = {{"Today\tHome", 0},         {"Go to date...\tCtrl+G", 0},
                                           {"Previous month\tPage Up", MENU_SEPARATOR},
                                           {"Next month\tPage Down", 0}, {"Week starts on Monday", MENU_SEPARATOR},
                                           {"Week numbers", 0},          {"Remind me of today's note", 0},
                                           {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t help_items[] = {{"Keys", 0}};
static const ui_menu_t menus[] = {{"Calendar", calendar_items, 8}, {"Help", help_items, 1}};

/* The options' check marks, also before anything was chosen */
static void mark_options(void)
{
    calendar_items[4].flags = MENU_SEPARATOR | (monday_first ? MENU_CHECKED : 0);
    calendar_items[5].flags = week_numbers ? MENU_CHECKED : 0;
    calendar_items[6].flags = remind ? MENU_CHECKED : 0;
}

static void menu_chosen(ui_widget_t *widget)
{
    switch (widget->value * 100 + widget->id)
    {
    case 0: go_today(); break;
    case 1: go_to_date(); break;
    case 2: move_months(-1); break;
    case 3: move_months(1); break;
    case 4:
        monday_first = !monday_first;
        save();
        update();
        break;
    case 5:
        week_numbers = !week_numbers;
        save();
        update();
        break;
    case 6:
        remind = !remind;
        save();
        break;
    case 7:
        if (dirty)
            save();
        gui_quit();
        break;
    case 100:
        gui_alert("Keys", "Arrow keys move between days and Page Up and Page Down between months; Home goes "
                          "to today and Ctrl+G to any date. Enter or a double click writes a note for the day; "
                          "days with notes have a dot. Notes are saved by themselves; the desktop shows today's note once "
                          "a day.");
        break;
    default:
        break;
    }
    mark_options();
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'g' || key == 'G' || key == 7))
        go_to_date();
    else if (key == KEY_PAGE_UP)
        move_months(-1);
    else if (key == KEY_PAGE_DOWN)
        move_months(1);
    else if (key == KEY_HOME && !ui_focused(field))
        go_today();
    else if (key == 27 && ui_focused(field))
        ui_focus(grid);
}

static void tick(uint32_t now)
{
    if (dirty && now - edited_at >= SAVE_DELAY_MS)
        save();
    int old_day = today_day;
    read_today();
    if (today_day != old_day)
        ui_refresh(grid);
}

static void close_window(void)
{
    if (dirty)
        save();
    gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load();
    mark_options();
    read_today();
    if (today_year)
    {
        year = today_year;
        month = today_month;
        day = today_day;
    }
    int grid_w = WEEK_W + 7 * CELL_W + 1;
    int grid_h = HEAD_H + 6 * CELL_H + 1;
    int below = GRID_Y + grid_h + 10;
    gui_spec_t spec = {.title = "Calendar", .width = grid_w + 2 * MARGIN,
                       .height = below + 20 + UI_ROW + 12 + UI_STATUS_HEIGHT, .flags = WINDOW_FIXED,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 2, menu_chosen);
    int top = UI_MENUBAR_HEIGHT + 12;
    ui_button(MARGIN, top, 32, "\x11", previous_clicked)->flags |= UI_NO_FOCUS;
    title = ui_label(MARGIN + 40, top + 4, grid_w - 160, "");
    title->flags |= UI_BOLD | UI_ALIGN_CENTER;
    ui_button(MARGIN + grid_w - 112, top, 32, "\x10", next_clicked)->flags |= UI_NO_FOCUS;
    ui_button(MARGIN + grid_w - 72, top, 72, "Today", today_clicked)->flags |= UI_NO_FOCUS;
    grid = ui_canvas(MARGIN, GRID_Y, grid_w, grid_h, paint_grid, grid_mouse);
    grid->flags |= UI_FOCUSABLE;
    grid->key = grid_key;
    label = ui_label(MARGIN, below, -MARGIN, "");
    field = ui_field(MARGIN, below + 20, -MARGIN, note_text, sizeof(note_text), note_changed);
    status = ui_status("");
    menu_chosen(&(ui_widget_t){.value = -1});
    int index = note_find(date_key(year, month, day));
    text_copy(note_text, index >= 0 ? notes[index].text : "", sizeof(note_text));
    update();
    ui_focus(grid);
    ui_run(&(gui_handlers_t){.key = key, .close = close_window, .tick = tick, .tick_ms = 500});
    if (dirty)
        save();
    return 0;
}
