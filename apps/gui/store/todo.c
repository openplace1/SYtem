#include "lib/region.h"
#include "ui.h"

/* TODO.BIN, a sample program of SYStore (/Store/TODO): a list of things to do. Type a task and
   press Enter; a click on its circle marks it done, the cross at its right removes it, and a
   double click takes it back into the field to change it. All, Active and Done choose what is
   shown; Clear done removes the finished ones. The list is TODO.TXT of the home folder, a line
   "[ ] task" or "[x] task" each, so it can be changed in Notepad too. Keys: Up and Down choose
   a task, Space marks it, Delete removes it. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "To-do",
    .keys = "bwlgd",
    .colors = {0x3E63DDu, 0xFFFFFFu, 0xC6D2F7u, 0x30A46Cu, 0x1F2D5Cu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "     bbbbbbbbbbbbbbbbbbbbbb     ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbwwwwwbbbbbbbbbbbbbbbbb    ",
        "    bbwwwwgbbwwwwwwwwwwwwbbb    ",
        "    bbwwwggbbbbbbbbbbbbbbbbb    ",
        "    bbgwggwbbllllllllllbbbbb    ",
        "    bbwggwwbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbwwwwwbbbbbbbbbbbbbbbbb    ",
        "    bbwwwwgbbwwwwwwwwwwwbbbb    ",
        "    bbwwwggbbbbbbbbbbbbbbbbb    ",
        "    bbgwggwbbllllllllbbbbbbb    ",
        "    bbwggwwbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbwwwwwbbbbbbbbbbbbbbbbb    ",
        "    bbwbbbwbbwwwwwwwwwwwwwbb    ",
        "    bbwbbbwbbbbbbbbbbbbbbbbb    ",
        "    bbwbbbwbblllllllllllbbbb    ",
        "    bbwwwwwbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "     dddddddddddddddddddddd     ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define TASK_LIMIT 200
#define TASK_CAPACITY 120
#define ROW_H 40

typedef struct
{
    char text[TASK_CAPACITY];
    bool done;
} task_t;

static task_t tasks[TASK_LIMIT];
static int task_count;
static int chosen = -1;  /* index in tasks */
static int hovered = -1; /* index in tasks */
static bool hover_cross;
static int show;         /* 0 all, 1 active, 2 done */
static scroll_t scroll;
static char typed[TASK_CAPACITY];
static char path[PATH_CAPACITY];
static char status_text[64];
static ui_widget_t widgets[16];
static ui_widget_t *field, *list, *bar, *status_bar, *show_tabs;
static const char *const show_names[] = {"All", "Active", "Done"};

static void task_line(char *line)
{
    if (task_count >= TASK_LIMIT || !line[0])
        return;
    task_t *t = &tasks[task_count];
    t->done = false;
    if (line[0] == '[' && line[1] && line[2] == ']')
    {
        t->done = line[1] == 'x' || line[1] == 'X';
        line += 3;
        while (*line == ' ')
            ++line;
    }
    if (!line[0])
        return;
    text_copy(t->text, line, sizeof(t->text));
    ++task_count;
}

static void save(void)
{
    static char data[TASK_LIMIT * (TASK_CAPACITY + 6)];
    char *end = data;
    for (int i = 0; i < task_count; ++i)
        end = text_append(text_append(text_append(end, tasks[i].done ? "[x] " : "[ ] "), tasks[i].text), "\n");
    (void)app_api->write_file(path, (const uint8_t *)data, (uint32_t)(end - data));
}

static bool shown(int index)
{
    return show == 0 || (show == 1) == !tasks[index].done;
}

/* The tasks shown, in order: their indexes */
static int shown_tasks(int *out)
{
    int count = 0;
    for (int i = 0; i < task_count; ++i)
        if (shown(i))
            out[count++] = i;
    return count;
}

static void say(void)
{
    int left = 0;
    for (int i = 0; i < task_count; ++i)
        left += !tasks[i].done;
    char *end = text_append_number(status_text, (uint32_t)left);
    end = text_append(end, tr(left == 1 ? " task left" : " tasks left"));
    if (task_count - left)
        text_append(text_append_number(text_append(end, ", "), (uint32_t)(task_count - left)), tr(" done"));
    ui_set_text(status_bar, status_text);
}

static void changed(void)
{
    int order[TASK_LIMIT];
    int count = shown_tasks(order);
    scroll.total = count * ROW_H + 8;
    scroll.visible = list->area.h;
    scroll_clamp(&scroll);
    save();
    say();
    ui_refresh(list);
    ui_refresh(bar);
}

static void add(ui_widget_t *widget)
{
    (void)widget;
    char *text = typed;
    while (*text == ' ')
        ++text;
    if (!text[0] || task_count >= TASK_LIMIT)
        return;
    tasks[task_count].done = false;
    text_copy(tasks[task_count].text, text, sizeof(tasks[task_count].text));
    chosen = task_count++;
    typed[0] = '\0';
    field->caret = field->anchor = field->offset = 0;
    ui_set_text(field, typed);
    if (show == 2)
        ui_set_value(show_tabs, show = 0);
    changed();
    scroll.first = scroll.total; /* the new task is at the bottom */
    scroll_clamp(&scroll);
    ui_focus(field);
}

static void remove_task(int index)
{
    if (index < 0 || index >= task_count)
        return;
    for (int i = index; i + 1 < task_count; ++i)
        tasks[i] = tasks[i + 1];
    --task_count;
    if (chosen >= task_count)
        chosen = task_count - 1;
    hovered = -1;
    changed();
}

static void toggle(int index)
{
    if (index >= 0 && index < task_count)
    {
        tasks[index].done = !tasks[index].done;
        changed();
    }
}

static void clear_done(ui_widget_t *widget)
{
    (void)widget;
    int kept = 0;
    for (int i = 0; i < task_count; ++i)
        if (!tasks[i].done)
            tasks[kept++] = tasks[i];
    task_count = kept;
    chosen = -1;
    changed();
}

static void show_changed(ui_widget_t *widget)
{
    show = widget->value;
    scroll.first = 0;
    changed();
}

static int row_at(int y)
{
    int order[TASK_LIMIT];
    int count = shown_tasks(order);
    int row = (y + scroll.first - 4) / ROW_H; /* y is in the list (canvas events are local) */
    return y >= 0 && row >= 0 && row < count ? order[row] : -1;
}

static void paint_list(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    int order[TASK_LIMIT];
    int count = shown_tasks(order);
    if (!count)
    {
        const char *empty = tr(task_count ? "Nothing here." : "Nothing to do. Type a task above and press Enter.");
        gfx_text(a.x + (a.w - gfx_text_width(empty)) / 2, a.y + a.h / 3, empty, theme->muted);
        return;
    }
    rect_t clip = gfx_get_clip();
    rect_t inside = rect_intersection(&clip, &a);
    gfx_set_clip(&inside);
    for (int row = 0; row < count; ++row)
    {
        int y = a.y + 4 + row * ROW_H - scroll.first;
        if (y + ROW_H < a.y || y > a.y + a.h)
            continue;
        const task_t *t = &tasks[order[row]];
        bool over = order[row] == hovered, picked = order[row] == chosen;
        if (picked || over)
            gfx_soft_round(a.x + 4, y + 2, a.w - 8, ROW_H - 4, 10, picked ? theme->accent : theme->panel, picked ? 46u : 160u);
        /* the circle: hollow, or filled with a tick when done */
        int cx = a.x + 14, cy = y + (ROW_H - 20) / 2;
        if (t->done)
        {
            gfx_soft_round(cx, cy, 20, 20, 10, 0x30A46Cu, 255);
            gfx_soft_line(16 * (cx + 5), 16 * (cy + 10), 16 * (cx + 9), 16 * (cy + 14), 2 * 16, 0xFFFFFFu, 255);
            gfx_soft_line(16 * (cx + 9), 16 * (cy + 14), 16 * (cx + 15), 16 * (cy + 6), 2 * 16, 0xFFFFFFu, 255);
        }
        else
            gfx_soft_edge(cx, cy, 20, 20, 10, theme->muted, 255);
        int tx = cx + 32, room = a.w - (tx - a.x) - 44;
        gfx_text_fit(tx, y + (ROW_H - FONT_HEIGHT) / 2, t->text, room, t->done ? theme->muted : theme->text);
        int width = gfx_text_width(t->text);
        if (t->done)
            gfx_fill(tx, y + ROW_H / 2, width < room ? width : room, 1, theme->muted);
        if (over)
        {
            int kx = a.x + a.w - 30, ky = y + (ROW_H - 12) / 2;
            uint32_t cross = hover_cross ? theme->error : theme->muted;
            gfx_soft_line(16 * (kx), 16 * (ky), 16 * (kx + 12), 16 * (ky + 12), 2 * 16, cross, 255);
            gfx_soft_line(16 * (kx + 12), 16 * (ky), 16 * (kx), 16 * (ky + 12), 2 * 16, cross, 255);
        }
    }
    gfx_set_clip(&clip);
}

static void list_mouse(ui_widget_t *widget, int event, int x, int y)
{
    rect_t a = widget->area;
    if (event == UI_MOUSE_WHEEL)
    {
        scroll.first += x * ROW_H;
        scroll_clamp(&scroll);
        ui_refresh(list);
        ui_refresh(bar);
        return;
    }
    int row = row_at(y);
    bool cross = row >= 0 && x >= a.w - 40;
    if (event == UI_MOUSE_MOVE || event == UI_MOUSE_LEAVE)
    {
        if (event == UI_MOUSE_LEAVE)
            row = -1;
        if (row != hovered || cross != hover_cross)
        {
            hovered = row;
            hover_cross = cross;
            ui_refresh(list);
        }
        return;
    }
    if (event == UI_MOUSE_PRESS && row >= 0)
    {
        chosen = row;
        if (cross)
            remove_task(row);
        else if (x < 44)
            toggle(row);
        else
            ui_refresh(list);
    }
    else if (event == UI_MOUSE_DOUBLE && row >= 0 && !cross)
    {
        /* back into the field to be changed: Enter adds it again */
        text_copy(typed, tasks[row].text, sizeof(typed));
        remove_task(row);
        field->caret = field->anchor = (int)text_length(typed);
        field->offset = 0;
        ui_set_text(field, typed);
        ui_focus(field);
    }
}

static bool list_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    (void)mods;
    int order[TASK_LIMIT];
    int count = shown_tasks(order);
    int at = -1;
    for (int i = 0; i < count; ++i)
        if (order[i] == chosen)
            at = i;
    if ((key == KEY_DOWN || key == KEY_UP) && count)
    {
        at = key == KEY_DOWN ? (at + 1 < count ? at + 1 : count - 1) : (at > 0 ? at - 1 : 0);
        chosen = order[at];
        int top = at * ROW_H;
        if (top < scroll.first)
            scroll.first = top;
        if (top + ROW_H + 8 > scroll.first + scroll.visible)
            scroll.first = top + ROW_H + 8 - scroll.visible;
        scroll_clamp(&scroll);
        ui_refresh(list);
        ui_refresh(bar);
        return true;
    }
    if (key == ' ' && at >= 0)
    {
        toggle(chosen);
        return true;
    }
    if (key == KEY_DELETE && at >= 0)
    {
        remove_task(chosen);
        return true;
    }
    return false;
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(list);
}

static void resized(void)
{
    changed();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    const char *home = app_api->env_get("HOME");
    text_append(text_append(path, home && home[0] && !(home[0] == '/' && !home[1]) ? home : ""), "/TODO.TXT");
    (void)text_file_lines(path, task_line);
    gui_spec_t spec = {.title = "To-do", .width = 460, .height = 520, .min_width = 360, .min_height = 320,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    field = ui_field(14, 14, -94, typed, sizeof(typed), 0);
    ui_button(-86, 14, 72, "Add", add)->flags |= UI_DEFAULT;
    show_tabs = ui_tabs(14, 52, 240, show_names, 3, show_changed);
    ui_button(-124, 52, 110, "Clear done", clear_done);
    list = ui_canvas(8, 92, -(SCROLLBAR_WIDTH + 4), -(UI_STATUS_HEIGHT + 4), paint_list, list_mouse);
    list->flags |= UI_FOCUSABLE | UI_OPAQUE;
    list->key = list_key;
    bar = ui_scrollbar(-(SCROLLBAR_WIDTH + 4), 92, SCROLLBAR_WIDTH, -(UI_STATUS_HEIGHT + 4), &scroll, false, scrolled);
    status_bar = ui_status("");
    ui_layout();
    changed();
    ui_focus(field);
    ui_run(&(gui_handlers_t){.resize = resized});
    return 0;
}
