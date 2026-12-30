#include "lib/region.h"
#include "ui.h"

/* SPACE.BIN, a sample program of SYStore (/Store/SPACE): shows what takes the room of a folder.
   Each file and folder in it stands in a row with its size (a folder's is all that is inside
   it) and a bar as long as its share, the biggest first. A click on a folder goes into it, Up
   (or Backspace) goes back, Open shows the chosen item in Files. Links and other volumes are not
   counted inside a folder. Store.bin's argument, a path, is the folder to start in (/ else). */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Disk Space",
    .keys = "bopgw",
    .colors = {0x0090FFu, 0xFFC53Du, 0x8E4EC6u, 0x30A46Cu, 0xFFFFFFu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "            bbbbbbbb            ",
        "         bbbbbbbbbbbbbb         ",
        "       bbbbbbbbbbbbbbbbbb       ",
        "      bbbbbbbbbbbbbbbbbbbb      ",
        "     bbbbbbbbbbbbbbbbbbbbbb     ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbboooooooooooo   ",
        "   bbbbbbbbbbbbbboooooooooooo   ",
        "   bbbbbbbbbbbbbbooooooooooo    ",
        "   pppppppppppppppoooooooooo    ",
        "   pppppppppppppppppoooooooo    ",
        "   ppppppppppppppppppgggggg     ",
        "    pppppppppppppppgggggggg     ",
        "    ppppppppppppppgggggggggg    ",
        "     pppppppppppppggggggggg     ",
        "      pppppppppppggggggggg      ",
        "       pppppppppgggggggggg      ",
        "         pppppppggggggg         ",
        "            pppggggg            ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define ITEM_LIMIT 256
#define DEPTH_LIMIT 16
#define ROW_H 38

typedef struct
{
    char name[64];
    uint64_t size;
    uint32_t files; /* files inside a folder */
    bool folder;
} item_t;

static item_t items[ITEM_LIMIT];
static int item_count;
static uint64_t total;
static uint32_t total_files;
static bool more_items; /* the folder has more than ITEM_LIMIT */
static char folder[PATH_CAPACITY] = "/";
static char status_text[128];
static scroll_t scroll;
static int chosen = -1, hovered = -1;
static ui_widget_t widgets[12];
static ui_widget_t *path_label, *list, *bar, *status_bar, *up_button;
static const uint32_t bar_colors[] = {0x0090FFu, 0x8E4EC6u, 0x30A46Cu, 0xFFC53Du, 0xE5484Du, 0x12A594u};

static char *join(char *out, const char *base, const char *name)
{
    char *end = text_append(out, base);
    if (end > out && end[-1] != '/')
        end = text_append(end, "/");
    return text_append(end, name);
}

/* All that is inside path, without links and other volumes */
static uint64_t measure(const char *path, int depth, uint32_t *files)
{
    if (depth > DEPTH_LIMIT)
        return 0;
    uint64_t sum = 0;
    fs_entry_t part[16];
    char inner[PATH_CAPACITY];
    for (uint32_t skip = 0;; skip += 16)
    {
        uint32_t count = 0;
        if (app_api->list_long(path, skip, part, 16, &count) != FAT32_OK || !count)
            break;
        for (uint32_t i = 0; i < count; ++i)
        {
            const fs_entry_t *e = &part[i];
            if (text_same(e->name, ".") || text_same(e->name, "..") || (e->flags & (FS_ENTRY_LINK | FS_ENTRY_VOLUME)))
                continue;
            if (e->flags & FS_ENTRY_DIRECTORY)
            {
                if (text_length(path) + text_length(e->name) + 2 < sizeof(inner))
                {
                    join(inner, path, e->name);
                    sum += measure(inner, depth + 1, files);
                }
            }
            else
            {
                sum += (uint64_t)e->size_high << 32 | e->size;
                ++*files;
            }
        }
        if (count < 16)
            break;
    }
    return sum;
}

static void say(void)
{
    char size[24];
    char *end = text_append_number(status_text, total_files);
    end = text_append(end, tr(total_files == 1 ? " file, " : " files, "));
    text_append_size(size, total > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)total);
    end = text_append(end, total > 0xFFFFFFFFull ? tr("over 4 GB") : size);
    if (more_items)
        text_append(end, tr("; only the biggest are listed"));
    ui_set_text(status_bar, status_text);
}

static void sort_items(void)
{
    for (int i = 1; i < item_count; ++i)
        for (int j = i; j > 0 && items[j].size > items[j - 1].size; --j)
        {
            item_t swap = items[j];
            items[j] = items[j - 1];
            items[j - 1] = swap;
        }
}

static void layout_scroll(void)
{
    scroll.total = item_count * ROW_H + 8;
    scroll.visible = list->area.h;
    scroll_clamp(&scroll);
    ui_refresh(list);
    ui_refresh(bar);
}

static void open_folder(const char *path)
{
    text_copy(folder, path, sizeof(folder));
    ui_set_text(path_label, folder);
    ui_set_text(status_bar, tr("Measuring..."));
    gui_refresh();
    item_count = 0;
    total = 0;
    total_files = 0;
    more_items = false;
    chosen = hovered = -1;
    scroll.first = 0;
    fs_entry_t part[16];
    char inner[PATH_CAPACITY];
    for (uint32_t skip = 0;; skip += 16)
    {
        uint32_t count = 0;
        if (app_api->list_long(folder, skip, part, 16, &count) != FAT32_OK || !count)
            break;
        for (uint32_t i = 0; i < count; ++i)
        {
            const fs_entry_t *e = &part[i];
            if (text_same(e->name, ".") || text_same(e->name, "..") || (e->flags & FS_ENTRY_LINK))
                continue;
            item_t item = {.folder = (e->flags & FS_ENTRY_DIRECTORY) != 0};
            text_copy(item.name, e->name, sizeof(item.name));
            if (item.folder && !(e->flags & FS_ENTRY_VOLUME) &&
                text_length(folder) + text_length(e->name) + 2 < sizeof(inner))
            {
                join(inner, folder, e->name);
                item.size = measure(inner, 1, &item.files);
            }
            else if (!item.folder)
            {
                item.size = (uint64_t)e->size_high << 32 | e->size;
                item.files = 1;
            }
            total += item.size;
            total_files += item.files;
            if (item_count < ITEM_LIMIT)
                items[item_count++] = item;
            else
            {
                /* keep the biggest: the smallest kept makes room */
                more_items = true;
                sort_items();
                if (item.size > items[ITEM_LIMIT - 1].size)
                    items[ITEM_LIMIT - 1] = item;
            }
        }
        if (count < 16)
            break;
    }
    sort_items();
    ui_enable(up_button, !text_same(folder, "/"));
    say();
    layout_scroll();
}

static void go_up(ui_widget_t *widget)
{
    (void)widget;
    char path[PATH_CAPACITY];
    text_copy(path, folder, sizeof(path));
    unsigned length = text_length(path);
    while (length > 1 && path[length - 1] == '/')
        path[--length] = '\0';
    while (length > 1 && path[length - 1] != '/')
        path[--length] = '\0';
    if (length > 1)
        path[--length] = '\0';
    open_folder(path[0] ? path : "/");
}

static void enter(int index)
{
    if (index < 0 || index >= item_count || !items[index].folder)
        return;
    char path[PATH_CAPACITY];
    if (text_length(folder) + text_length(items[index].name) + 2 < sizeof(path))
    {
        join(path, folder, items[index].name);
        open_folder(path);
    }
}

static void open_in_files(ui_widget_t *widget)
{
    (void)widget;
    char path[PATH_CAPACITY];
    if (chosen >= 0 && chosen < item_count && items[chosen].folder &&
        text_length(folder) + text_length(items[chosen].name) + 2 < sizeof(path))
        join(path, folder, items[chosen].name);
    else
        text_copy(path, folder, sizeof(path));
    (void)gui_open_path(path);
}

static void refresh(ui_widget_t *widget)
{
    (void)widget;
    char path[PATH_CAPACITY];
    text_copy(path, folder, sizeof(path));
    open_folder(path);
}

static void paint_list(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    if (!item_count)
    {
        const char *empty = tr("This folder is empty.");
        gfx_text(a.x + (a.w - gfx_text_width(empty)) / 2, a.y + a.h / 3, empty, theme->muted);
        return;
    }
    rect_t clip = gfx_get_clip();
    rect_t inside = rect_intersection(&clip, &a);
    gfx_set_clip(&inside);
    uint64_t biggest = items[0].size ? items[0].size : 1;
    int size_w = 90, name_w = a.w / 3;
    for (int i = 0; i < item_count; ++i)
    {
        int y = a.y + 4 + i * ROW_H - scroll.first;
        if (y + ROW_H < a.y || y > a.y + a.h)
            continue;
        const item_t *it = &items[i];
        if (i == chosen || i == hovered)
            gfx_soft_round(a.x + 4, y + 1, a.w - 8, ROW_H - 2, 10, i == chosen ? theme->accent : theme->panel,
                           i == chosen ? 46u : 160u);
        gfx_file_icon(a.x + 12, y + (ROW_H - 16) / 2, it->folder ? KIND_FOLDER : KIND_FILE, true);
        gfx_text_fit(a.x + 36, y + (ROW_H - FONT_HEIGHT) / 2, it->name, name_w - 40, theme->text);
        /* the bar: its length is the share of the biggest, its label the share of all */
        int bx = a.x + name_w, bw = a.w - name_w - size_w - 70;
        if (bw > 20)
        {
            int fill = (int)((uint64_t)bw * it->size / biggest);
            gfx_soft_round(bx, y + ROW_H / 2 - 6, bw, 12, 6, theme->line, 120);
            if (fill > 1)
                gfx_soft_round(bx, y + ROW_H / 2 - 6, fill < 12 ? 12 : fill, 12, 6, bar_colors[i % 6], 255);
            char share[8];
            uint32_t percent = total ? (uint32_t)(it->size * 100 / total) : 0;
            text_append(text_append_number(share, percent), "%");
            gfx_text(bx + bw + 10, y + (ROW_H - FONT_HEIGHT) / 2, share, theme->muted);
        }
        char size[24];
        text_append_size(size, it->size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)it->size);
        gfx_text(a.x + a.w - 12 - gfx_text_width(size), y + (ROW_H - FONT_HEIGHT) / 2, size, theme->text);
    }
    gfx_set_clip(&clip);
}

static int row_at(int y)
{
    int row = (y + scroll.first - 4) / ROW_H; /* y is in the list (canvas events are local) */
    return y >= 0 && row >= 0 && row < item_count ? row : -1;
}

static void list_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_WHEEL)
    {
        scroll.first += x * ROW_H;
        layout_scroll();
        return;
    }
    int row = event == UI_MOUSE_LEAVE ? -1 : row_at(y);
    if (event == UI_MOUSE_MOVE || event == UI_MOUSE_LEAVE)
    {
        if (row != hovered)
        {
            hovered = row;
            ui_refresh(list);
        }
        return;
    }
    if (event == UI_MOUSE_PRESS && row >= 0)
    {
        chosen = row;
        if (items[row].folder)
            enter(row);
        else
            ui_refresh(list);
    }
}

static bool list_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    (void)mods;
    if ((key == KEY_DOWN || key == KEY_UP) && item_count)
    {
        chosen = key == KEY_DOWN ? (chosen + 1 < item_count ? chosen + 1 : item_count - 1) : (chosen > 0 ? chosen - 1 : 0);
        int top = chosen * ROW_H;
        if (top < scroll.first)
            scroll.first = top;
        if (top + ROW_H + 8 > scroll.first + scroll.visible)
            scroll.first = top + ROW_H + 8 - scroll.visible;
        layout_scroll();
        return true;
    }
    if (key == '\n' || key == '\r')
    {
        enter(chosen);
        return true;
    }
    if (key == '\b' && !text_same(folder, "/"))
    {
        go_up(0);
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
    layout_scroll();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 13)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = "Disk Space", .width = 620, .height = 500, .min_width = 480, .min_height = 320,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    up_button = ui_button(14, 14, 60, "Up", go_up);
    path_label = ui_label(84, 18, -220, folder);
    path_label->flags |= UI_BOLD;
    ui_button(-206, 14, 94, "Measure", refresh);
    ui_button(-104, 14, 90, "Open", open_in_files);
    list = ui_canvas(8, 52, -(SCROLLBAR_WIDTH + 4), -(UI_STATUS_HEIGHT + 4), paint_list, list_mouse);
    list->flags |= UI_FOCUSABLE | UI_OPAQUE;
    list->key = list_key;
    bar = ui_scrollbar(-(SCROLLBAR_WIDTH + 4), 52, SCROLLBAR_WIDTH, -(UI_STATUS_HEIGHT + 4), &scroll, false, scrolled);
    status_bar = ui_status("");
    ui_layout();
    const char *argument = text_arguments();
    open_folder(argument && argument[0] == '/' ? argument : "/");
    ui_focus(list);
    ui_run(&(gui_handlers_t){.resize = resized});
    return 0;
}
