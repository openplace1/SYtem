#include "ui.h"

/* /GUI/Apps/Tasks.bin: processes with their share of the processor and memory, and graphs of
   the last minute for the whole system. End task stops one process and End process tree the
   programs it started too, with the rules of kill: system and kl processes stay. Any program
   may lower a priority; only system programs raise it again. */

#define CONFIG "/GUI/TASKS.CFG"
#define MAX_PROCESSES 128
#define HISTORY 128 /* points; at the fast speed they cover a minute */
#define GRAPH_MS 60000u
#define HUNG_MS 5000u /* as in the compositor: messages unread this long */
#define TICK_MS 250u
#define HEADER_HEIGHT 22
#define BOTTOM_ROW (-(UI_STATUS_HEIGHT + 8 + UI_ROW))

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Tasks",
    .keys = "btwmgyr",
    .colors = {0x57606Au, 0x2F81F7u, 0xFFFFFFu, 0x8C959Fu, 0x3FB950u, 0xD29922u, 0xF85149u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "  bttttttttttttttttttttttttttb  ",
        "  bttttttttttttttttttttttttttb  ",
        "  bttttttttttttttttttttttttttb  ",
        "  bttttttttttttttttttttttttttb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwmmmwggggggggggggggwwwwwwb  ",
        "  bwwmmmwggggggggggggggwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwmmmwyyyyyyywwwwwwwwwwwwwb  ",
        "  bwwmmmwyyyyyyywwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwmmmwrrrrrrrrrrrrrrrrrrwwb  ",
        "  bwwmmmwrrrrrrrrrrrrrrrrrrwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwmmmwggggggggggwwwwwwwwwwb  ",
        "  bwwmmmwggggggggggwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "  bwwwwwwwwwwwwwwwwwwwwwwwwwwb  ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    COLUMN_NAME,
    COLUMN_PID,
    COLUMN_STATUS,
    COLUMN_CPU,
    COLUMN_MEMORY
};

enum
{
    SPEED_FAST,
    SPEED_NORMAL,
    SPEED_SLOW,
    SPEED_PAUSED
};

static const uint32_t speed_ms[] = {500, 1000, 3000, 0};
static const char *const speed_keys[] = {"FAST", "NORMAL", "SLOW", "PAUSED"};

typedef struct
{
    process_stats_t stats;
    uint32_t cpu; /* percent of the processor since the sample before */
    bool hung;
} row_t;

typedef struct
{
    uint32_t ms;
    uint32_t cpu;    /* percent */
    uint32_t memory; /* percent in use */
    uint32_t disk;   /* KiB read and written per second */
} point_t;

static row_t rows[MAX_PROCESSES]; /* in PID order */
static row_t old_rows[MAX_PROCESSES];
static int row_count;
static row_t *shown[MAX_PROCESSES]; /* what the list shows, sorted */
static uint32_t selected_pid;
static int sort_column = COLUMN_PID;
static bool sort_reverse;
static bool hide_system;
static int speed = SPEED_NORMAL;
static bool sample_soon = true;
static uint32_t sampled_ms;
static system_stats_t system_now;
static point_t history[HISTORY];
static int history_count;
static int history_end;

static ui_widget_t widgets[16];
static ui_widget_t *list;
static ui_widget_t *header;
static ui_widget_t *graphs;
static ui_widget_t *status;
static ui_widget_t *hide_check;
static char status_text[96];
static char status_parts[3][32];
static const char *status_items[3] = {status_parts[0], status_parts[1], status_parts[2]};

static gui_menu_item_t process_items[] = {{"End task\tDel", 0},
                                          {"End process tree\tShift+Del", 0},
                                          {"Low priority", MENU_SEPARATOR},
                                          {"Properties\tEnter", MENU_SEPARATOR}};
static gui_menu_item_t view_items[] = {{"Refresh now\tF5", 0},       {"Update fast", MENU_SEPARATOR},
                                       {"Update normally", 0},       {"Update slowly", 0},
                                       {"Paused", 0},                {"Hide system processes", MENU_SEPARATOR}};
static const ui_menu_t menus[] = {{"Process", process_items, 4}, {"View", view_items, 6}};

/* Text */

static char *append_grouped(char *out, uint32_t value)
{
    if (value >= 1000)
    {
        out = append_grouped(out, value / 1000);
        *out++ = ',';
        uint32_t rest = value % 1000;
        *out++ = (char)('0' + rest / 100);
        *out++ = (char)('0' + rest / 10 % 10);
        *out++ = (char)('0' + rest % 10);
        *out = '\0';
        return out;
    }
    return text_append_number(out, value);
}

static char *append_duration(char *out, uint32_t ms)
{
    uint32_t seconds = ms / 1000;
    if (seconds >= 3600)
    {
        out = text_append(text_append_number(out, seconds / 3600), ":");
        if (seconds / 60 % 60 < 10)
            out = text_append(out, "0");
    }
    out = text_append(text_append_number(out, seconds / 60 % 60), ":");
    if (seconds % 60 < 10)
        out = text_append(out, "0");
    return text_append_number(out, seconds % 60);
}

static const char *base_name(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == '/')
            name = path + 1;
    return name;
}

static const char *state_name(const row_t *row)
{
    if (row->hung)
        return "Not responding";
    switch (row->stats.state)
    {
    case PROCESS_STATE_READY:
        return "Ready";
    case PROCESS_STATE_RUNNING:
        return "Running";
    case PROCESS_STATE_WAITING:
        return "Waiting";
    default:
        return "Exited";
    }
}

static const char *type_name(uint32_t flags)
{
    if (flags & PROCESS_INFO_KL)
        return "kl (Ring 0)";
    if (flags & PROCESS_INFO_CORE)
        return "desktop";
    if (flags & PROCESS_INFO_DRIVER)
        return "driver";
    if (flags & (PROCESS_INFO_SYSTEM | PROCESS_INFO_SHELL))
        return "system";
    return "app";
}

/* Settings */

static void save_settings(void)
{
    char text[96];
    char *end = text_append(text_append(text, "SPEED="), speed_keys[speed]);
    end = text_append(text_append(end, "\nHIDESYSTEM="), hide_system ? "1" : "0");
    end = text_append_number(text_append(end, "\nSORT="), (uint32_t)sort_column);
    end = text_append(text_append(end, "\nREVERSE="), sort_reverse ? "1\n" : "0\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)text, (uint32_t)(end - text));
}

static void load_settings(void)
{
    static char text[128];
    uint32_t count = 0;
    if (app_api->read_file(CONFIG, (uint8_t *)text, sizeof(text) - 1, &count) != FAT32_OK)
        return;
    text[count] = '\0';
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        bool more = *end != '\0';
        *end = '\0';
        uint32_t number = 0;
        for (int i = 0; i <= SPEED_PAUSED; ++i)
            if (text_starts_with(line, "SPEED=") && text_same(line + 6, speed_keys[i]))
                speed = i;
        if (text_starts_with(line, "HIDESYSTEM="))
            hide_system = line[11] == '1';
        else if (text_starts_with(line, "SORT=") && text_parse_number(line + 5, &number) &&
                 number <= COLUMN_MEMORY)
            sort_column = (int)number;
        else if (text_starts_with(line, "REVERSE="))
            sort_reverse = line[8] == '1';
        line = more ? end + 1 : end;
    }
}

/* Samples */

static const row_t *selected(void)
{
    for (int i = 0; i < row_count; ++i)
        if (rows[i].stats.pid == selected_pid)
            return &rows[i];
    return 0;
}

static int compare(const row_t *a, const row_t *b)
{
    int order = 0;
    if (sort_column == COLUMN_NAME)
        order = text_compare_nocase(base_name(a->stats.path), base_name(b->stats.path));
    else if (sort_column == COLUMN_STATUS)
        order = text_compare(state_name(a), state_name(b));
    else if (sort_column == COLUMN_CPU)
        order = a->cpu < b->cpu ? -1 : a->cpu > b->cpu;
    else if (sort_column == COLUMN_MEMORY)
        order = a->stats.memory_kib < b->stats.memory_kib ? -1 : a->stats.memory_kib > b->stats.memory_kib;
    if (!order)
        order = a->stats.pid < b->stats.pid ? -1 : a->stats.pid > b->stats.pid;
    return sort_reverse ? -order : order;
}

static void update_menus(void)
{
    const row_t *row = selected();
    for (int i = 0; i < 4; ++i)
        process_items[i].flags = (uint8_t)((process_items[i].flags & MENU_SEPARATOR) | (row ? 0 : MENU_DISABLED));
    if (row && row->stats.priority == PROCESS_PRIORITY_LOW)
        process_items[2].flags |= MENU_CHECKED;
    for (int i = 0; i <= SPEED_PAUSED; ++i)
        view_items[1 + i].flags = (uint8_t)((i ? 0 : MENU_SEPARATOR) | (i == speed ? MENU_CHECKED : 0));
    view_items[5].flags = (uint8_t)(MENU_SEPARATOR | (hide_system ? MENU_CHECKED : 0));
}

/* Fills the list from the rows: filtered, sorted, with the selection kept. */
static void arrange(void)
{
    int count = 0;
    for (int i = 0; i < row_count; ++i)
        if (!hide_system || !(rows[i].stats.flags & (PROCESS_INFO_SYSTEM | PROCESS_INFO_CORE)))
            shown[count++] = &rows[i];
    for (int i = 1; i < count; ++i)
        for (int j = i; j > 0 && compare(shown[j - 1], shown[j]) > 0; --j)
        {
            row_t *swap = shown[j];
            shown[j] = shown[j - 1];
            shown[j - 1] = swap;
        }
    list->value = -1;
    for (int i = 0; i < count; ++i)
        if (shown[i]->stats.pid == selected_pid)
            list->value = i;
    if (list->value < 0)
        selected_pid = 0;
    ui_set_items(list, 0, count);
    ui_refresh(header);
    update_menus();
}

static void set_status(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_refresh(status);
}

static void sample(void)
{
    uint32_t now = app_api->milliseconds();
    uint32_t elapsed = now - sampled_ms;
    int old_count = row_count;
    for (int i = 0; i < row_count; ++i)
        old_rows[i] = rows[i];
    system_stats_t before = system_now;
    (void)app_api->system_stats(&system_now);
    process_info_t info;
    uint32_t after = 0;
    row_count = 0;
    while (row_count < MAX_PROCESSES && app_api->process_next(after, &info))
    {
        after = info.pid;
        row_t *row = &rows[row_count];
        if (!app_api->process_stats(info.pid, &row->stats))
            continue;
        uint32_t used = 0;
        for (int i = 0; i < old_count; ++i)
            if (old_rows[i].stats.pid == info.pid && sampled_ms)
                used = row->stats.cpu_ms - old_rows[i].stats.cpu_ms;
        row->cpu = elapsed && used < elapsed ? used * 100u / elapsed : used ? 100u : 0u;
        row->hung = row->stats.inbox_wait_ms >= HUNG_MS;
        ++row_count;
    }
    if (sampled_ms && elapsed)
    {
        point_t *point = &history[history_end];
        history_end = (history_end + 1) % HISTORY;
        if (history_count < HISTORY)
            ++history_count;
        uint32_t busy = system_now.busy_ms - before.busy_ms;
        uint32_t moved = system_now.disk_read_kib - before.disk_read_kib + system_now.disk_written_kib -
                         before.disk_written_kib;
        uint32_t total = system_now.total_kib ? system_now.total_kib : 1;
        *point = (point_t){.ms = now,
                           .cpu = busy >= elapsed ? 100u : busy * 100u / elapsed,
                           .memory = (total - system_now.free_kib) / (total / 100u ? total / 100u : 1u),
                           .disk = moved < 4000000u ? moved * 1000u / elapsed : moved / elapsed * 1000u};
    }
    sampled_ms = now;
    sample_soon = false;
    const point_t *last = history_count ? &history[(history_end + HISTORY - 1) % HISTORY] : 0;
    text_append(text_append_number(status_parts[0], system_now.processes), " processes");
    text_append(text_append_number(text_append(status_parts[1], "CPU "), last ? last->cpu : 0), "%");
    text_append(text_append_number(text_append(status_parts[2], "Memory "), last ? last->memory : 0), "%");
    arrange();
    ui_refresh(status);
    ui_refresh(graphs);
}

/* Actions */

static void end_selected(bool tree)
{
    const row_t *row = selected();
    if (!row)
    {
        set_status("Select a process first.");
        return;
    }
    uint32_t pid = row->stats.pid;
    int32_t result = tree ? app_api->kill((int32_t)pid) : app_api->kill_one((int32_t)pid);
    char text[96];
    char *end = text_append_number(text_append(text, "PID "), pid);
    if (result == 0)
        text_append(end, tree ? " and its programs stopped." : " stopped.");
    else if (result == PROCESS_DENIED)
        text_append(end, " is a protected process.");
    else
        text_append(end, " is no longer running.");
    set_status(text);
    sample_soon = true;
}

static void toggle_priority(void)
{
    const row_t *row = selected();
    if (!row)
        return;
    bool low = row->stats.priority != PROCESS_PRIORITY_LOW;
    uint32_t pid = row->stats.pid;
    int32_t result = app_api->set_priority((int32_t)pid, low ? PROCESS_PRIORITY_LOW : PROCESS_PRIORITY_NORMAL);
    char text[96];
    char *end = text_append_number(text_append(text, "PID "), pid);
    if (result == 0)
        text_append(end, low ? " has low priority." : " has normal priority.");
    else if (result == PROCESS_DENIED && !low)
        text_copy(text, "Only system programs raise priority.", sizeof(text));
    else if (result == PROCESS_DENIED)
        text_append(end, " is a protected process.");
    else
        text_append(end, " is no longer running.");
    set_status(text);
    sample_soon = true;
}

static process_stats_t details;
static char detail_text[15][72];

static void close_details(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(1);
}

static void build_details(void)
{
    static const char *const names[] = {"Program",   "Arguments",     "PID",        "Parent",
                                        "Type",      "Priority",      "State",      "Running for",
                                        "CPU time",  "Processor turns", "Memory",   "Pages on first use",
                                        "Disk read", "Disk written",  "Messages waiting"};
    for (int i = 0; i < 15; ++i)
    {
        ui_label(16, 38 + i * 18, 150, names[i])->flags |= UI_MUTED;
        ui_label(172, 38 + i * 18, -16, detail_text[i]);
    }
    ui_button(-96, -40, 80, "Close", close_details)->flags |= UI_DEFAULT | UI_CANCEL;
}

static void show_details(void)
{
    const row_t *row = selected();
    if (!row)
    {
        set_status("Select a process first.");
        return;
    }
    details = row->stats;
    char(*t)[72] = detail_text;
    text_copy(t[0], details.path, sizeof(t[0]));
    text_copy(t[1], details.args, sizeof(t[1]));
    text_append_number(t[2], details.pid);
    text_append_number(t[3], details.parent);
    text_copy(t[4], type_name(details.flags), sizeof(t[4]));
    text_copy(t[5], details.priority == PROCESS_PRIORITY_LOW ? "Low" : "Normal", sizeof(t[5]));
    text_copy(t[6], state_name(row), sizeof(t[6]));
    append_duration(t[7], app_api->milliseconds() - details.started_ms);
    char *end = text_append(append_grouped(t[8], details.cpu_ms / 1000), ".");
    text_append(text_append_number(end, details.cpu_ms / 100 % 10), " s");
    append_grouped(t[9], details.switches);
    text_append(append_grouped(t[10], details.memory_kib), " KiB");
    append_grouped(t[11], details.page_faults);
    text_append(append_grouped(t[12], details.disk_read_kib), " KiB");
    text_append(append_grouped(t[13], details.disk_written_kib), " KiB");
    append_grouped(t[14], details.inbox);
    static ui_widget_t dialog[34];
    (void)ui_dialog("Properties", 460, 368, dialog, 34, build_details);
}

static void choose_speed(int chosen)
{
    speed = chosen;
    sample_soon = speed != SPEED_PAUSED;
    update_menus();
    save_settings();
    set_status(speed == SPEED_PAUSED ? "Paused; F5 refreshes once." : "");
}

static void set_hidden(bool hidden)
{
    hide_system = hidden;
    ui_set_value(hide_check, hidden);
    arrange();
    save_settings();
}

static void hide_changed(ui_widget_t *widget)
{
    set_hidden(widget->value != 0);
}

static void process_command(int item)
{
    if (item == 0 || item == 1)
        end_selected(item == 1);
    else if (item == 2)
        toggle_priority();
    else if (item == 3)
        show_details();
}

static void menu_chosen(ui_widget_t *widget)
{
    if (widget->value == 0)
        process_command(widget->id);
    else if (widget->id == 0)
        sample();
    else if (widget->id <= 4)
        choose_speed(widget->id - 1);
    else
        set_hidden(!hide_system);
}

static void end_pressed(ui_widget_t *widget)
{
    (void)widget;
    end_selected(false);
}

static void details_pressed(ui_widget_t *widget)
{
    (void)widget;
    show_details();
}

/* The process list */

typedef struct
{
    int name;
    int pid;     /* right edge */
    int state;   /* left edge, 0 when the list is narrow */
    int cpu;     /* right edge */
    int memory;  /* right edge */
} columns_t;

/* The rows have the same columns whether the scroll bar shows or not, so the header fits. */
static columns_t columns(void)
{
    int w = list->area.w - 2 - SCROLLBAR_WIDTH;
    columns_t c = {.name = 8, .memory = w - 8, .cpu = w - 104};
    c.state = w >= 480 ? w - 152 - 15 * FONT_WIDTH : 0;
    c.pid = (c.state ? c.state : c.cpu - 5 * FONT_WIDTH) - 16;
    return c;
}

static void right_text(int right, int y, const char *text, uint32_t color)
{
    gfx_text(right - gfx_text_width(text), y, text, color);
}

static void draw_row(ui_widget_t *widget, int index, const rect_t *area, uint32_t color)
{
    (void)widget;
    const row_t *row = shown[index];
    columns_t c = columns();
    int x = area->x;
    int y = area->y + (area->h - FONT_HEIGHT) / 2;
    bool chosen = index == list->value;
    uint32_t quiet = chosen ? color : theme->muted;
    char text[32];
    gfx_text_fit(x + c.name, y, base_name(row->stats.path), c.pid - 5 * FONT_WIDTH - c.name - 8, color);
    text_append_number(text, row->stats.pid);
    right_text(x + c.pid, y, text, quiet);
    if (c.state)
    {
        char *end = text_append(text, state_name(row));
        if (row->stats.priority == PROCESS_PRIORITY_LOW)
            text_append(end, ", low");
        gfx_text(x + c.state, y, text, row->hung && !chosen ? theme->error : color);
    }
    text_append(text_append_number(text, row->cpu), "%");
    right_text(x + c.cpu, y, text, row->cpu ? color : quiet);
    text_append(append_grouped(text, row->stats.memory_kib), " KiB");
    right_text(x + c.memory, y, text, color);
}

static const char *row_name(ui_widget_t *widget, int index)
{
    (void)widget;
    return base_name(shown[index]->stats.path);
}

static void list_action(ui_widget_t *widget)
{
    selected_pid = widget->value >= 0 ? shown[widget->value]->stats.pid : 0;
    update_menus();
    if (widget->id)
        show_details();
}

static void paint_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    columns_t c = columns();
    int x = a.x + 1;
    int y = a.y + (a.h - FONT_HEIGHT) / 2;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    gfx_fill(a.x, a.y + a.h - 1, a.w, 1, theme->line);
    static const char *const titles[] = {"Name", "PID", "Status", "CPU", "Memory"};
    const char *arrow = sort_reverse ? "\x1F" : "\x1E";
    for (int i = 0; i < 5; ++i)
    {
        if (i == COLUMN_STATUS && !c.state)
            continue;
        uint32_t color = sort_column == i ? theme->text : theme->muted;
        int left = i == COLUMN_NAME     ? c.name
                   : i == COLUMN_STATUS ? c.state
                   : i == COLUMN_PID    ? c.pid - gfx_text_width(titles[i])
                   : i == COLUMN_CPU    ? c.cpu - gfx_text_width(titles[i])
                                        : c.memory - gfx_text_width(titles[i]);
        int end = gfx_text(x + left, y, titles[i], color);
        if (sort_column == i)
        {
            bool numeric = i == COLUMN_PID || i == COLUMN_CPU || i == COLUMN_MEMORY;
            gfx_text(numeric ? x + left - 2 * FONT_WIDTH : end + FONT_WIDTH, y, arrow, color);
        }
    }
}

static void header_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    (void)y;
    if (event != UI_MOUSE_PRESS)
        return;
    columns_t c = columns();
    int column = x < c.pid + 4 && x >= c.pid - 7 * FONT_WIDTH ? COLUMN_PID
                 : x < c.pid - 7 * FONT_WIDTH                 ? COLUMN_NAME
                 : c.state && x >= c.state - 8 && x < c.cpu - 6 * FONT_WIDTH ? COLUMN_STATUS
                 : x < c.cpu + 4                                              ? COLUMN_CPU
                                                                              : COLUMN_MEMORY;
    if (column == sort_column)
        sort_reverse = !sort_reverse;
    else
    {
        sort_column = column;
        sort_reverse = column == COLUMN_CPU || column == COLUMN_MEMORY;
    }
    arrange();
    save_settings();
}

static void context(int x, int y)
{
    rect_t a = list->area;
    if (ui_main.page != 1 || x < a.x || x >= a.x + a.w || y < a.y + 1 || y >= a.y + a.h - 1)
        return;
    int index = list->scroll.first + (y - a.y - 1) / UI_LIST_ROW;
    if (index >= list->count)
        return;
    ui_set_value(list, index);
    selected_pid = shown[index]->stats.pid;
    update_menus();
    int item = gui_menu(x, y, process_items, 4);
    if (item >= 0)
        process_command(item);
}

/* The graphs */

static void graph(rect_t area, const char *title, const char *value, int which, uint32_t scale, uint32_t color)
{
    int y = area.y;
    gfx_text(area.x, y, title, theme->text);
    gfx_text_fit(area.x + area.w - gfx_text_width(value), y, value, area.w, theme->muted);
    int top = y + FONT_HEIGHT + 4;
    int height = area.h - FONT_HEIGHT - 4;
    int width = area.w;
    if (height < 8 || width < 16)
        return;
    gfx_fill(area.x, top, width, height, theme->field);
    for (int i = 1; i < 4; ++i)
        gfx_fill(area.x + 1, top + height * i / 4, width - 2, 1, theme->line);
    for (int i = 1; i < 6; ++i)
        gfx_fill(area.x + width * i / 6, top + 1, 1, height - 2, theme->line);
    for (int k = 1; k < history_count; ++k)
    {
        const point_t *before = &history[(history_end + HISTORY - history_count + k - 1) % HISTORY];
        const point_t *point = &history[(history_end + HISTORY - history_count + k) % HISTORY];
        uint32_t from = sampled_ms - before->ms < GRAPH_MS ? sampled_ms - before->ms : GRAPH_MS;
        uint32_t to = sampled_ms - point->ms < GRAPH_MS ? sampled_ms - point->ms : GRAPH_MS;
        int x0 = area.x + width - 1 - (int)(from * (uint32_t)(width - 2) / GRAPH_MS);
        int x1 = area.x + width - 1 - (int)(to * (uint32_t)(width - 2) / GRAPH_MS);
        uint32_t v = which == 0 ? point->cpu : which == 1 ? point->memory : point->disk;
        if (v > scale)
            v = scale;
        int bar = (int)(v * (uint32_t)(height - 2) / scale);
        if (x1 <= x0 || !bar)
            continue;
        gfx_blend(x0, top + height - 1 - bar, x1 - x0, bar, color, 80);
        gfx_fill(x0, top + height - 1 - bar, x1 - x0, 2, color);
    }
    gfx_frame(area.x, top, width, height, theme->line);
}

static void paint_graphs(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    const point_t *last = history_count ? &history[(history_end + HISTORY - 1) % HISTORY] : 0;
    uint32_t disk_scale = 64;
    for (int k = 0; k < history_count; ++k)
    {
        const point_t *point = &history[(history_end + HISTORY - history_count + k) % HISTORY];
        if (sampled_ms - point->ms < GRAPH_MS && point->disk > disk_scale)
            disk_scale = point->disk;
    }
    disk_scale = (disk_scale + disk_scale / 4 + 63) / 64 * 64;
    int footer = FONT_HEIGHT + 8;
    int each = (a.h - footer - 16) / 3;
    char text[64];
    text_append(text_append_number(text, last ? last->cpu : 0), "%");
    graph((rect_t){a.x, a.y, a.w, each}, "CPU", text, 0, 100, theme->accent);
    uint32_t used = system_now.total_kib - system_now.free_kib;
    char *end = text_append(append_grouped(text, used / 1024), " of ");
    end = text_append(append_grouped(end, system_now.total_kib / 1024), " MiB (");
    text_append(text_append_number(end, last ? last->memory : 0), "%)");
    graph((rect_t){a.x, a.y + each + 8, a.w, each}, "Memory", text, 1, 100, 0x8250DFu);
    end = text_append(append_grouped(text, last ? last->disk : 0), " KiB/s, top of graph ");
    text_append(append_grouped(end, disk_scale), " KiB/s");
    graph((rect_t){a.x, a.y + 2 * each + 16, a.w, each}, "Disk", text, 2, disk_scale, 0x1A7F37u);
    end = text_append(append_duration(text_append(text, "Up "), system_now.uptime_ms), "   Switches ");
    end = text_append(append_grouped(end, system_now.switches), "   Pages on first use ");
    append_grouped(end, system_now.page_faults);
    gfx_text_fit(a.x, a.y + a.h - FONT_HEIGHT - 2, text, a.w, theme->muted);
}

/* Window */

static void key(uint8_t key, uint8_t mods)
{
    if (key == KEY_DELETE)
        end_selected((mods & KEY_MOD_SHIFT) != 0);
    else if (key == KEY_F5)
        sample();
    else if (key == 27)
        gui_quit();
}

static void tick(uint32_t now)
{
    if (sample_soon || (speed_ms[speed] && now - sampled_ms >= speed_ms[speed]))
        sample();
}

/* Below the top row, or below the tabs when they had to leave it */
static void place_parts(void)
{
    int top = ui_top() + 6;
    if (header->y == top)
        return;
    header->y = (int16_t)top;
    graphs->y = (int16_t)top;
    list->y = (int16_t)(top + HEADER_HEIGHT);
    ui_layout();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 9)
        return -1;
    app_bind(api);
    load_settings();
    gui_spec_t spec = {.title = app_info.name,
                       .width = 600,
                       .height = 440,
                       .min_width = 440,
                       .min_height = 320,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    static const char *const tab_names[] = {"Processes", "Performance"};
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 2, menu_chosen);
    ui_widget_t *tabs = ui_tabs(0, 0, 1, tab_names, 2, 0);
    header = ui_canvas(8, 0, -8, HEADER_HEIGHT, paint_header, header_mouse);
    header->page = 1;
    list = ui_list(8, 0, -8, BOTTOM_ROW - 8, 0, 0, list_action);
    list->page = 1;
    list->item = row_name;
    list->draw = draw_row;
    list->value = -1;
    hide_check = ui_check(8, BOTTOM_ROW, 200, "Hide system processes", hide_system, hide_changed);
    hide_check->page = 1;
    ui_button(-208, BOTTOM_ROW, 96, "Properties", details_pressed)->page = 1;
    ui_button(-104, BOTTOM_ROW, 96, "End task", end_pressed)->page = 1;
    graphs = ui_canvas(8, 0, -8, -(UI_STATUS_HEIGHT + 8), paint_graphs, 0);
    graphs->page = 2;
    status = ui_status(status_text);
    status->items = status_items;
    status->count = 3;
    /* The tabs stand in the middle of the top row when it has room */
    ui_top_widget(tabs);
    place_parts();
    sample();
    ui_focus(list);
    ui_run(&(gui_handlers_t){.key = key, .context = context, .tick = tick, .tick_ms = TICK_MS, .resize = place_parts});
    return 0;
}
