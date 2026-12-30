#include "lib/region.h"
#include "gui.h"

/* /GUI/Apps/Files.bin: browses folders. It keeps a history (Back, Forward, Up), shows the
   path as parts to click (a click beside them types a path), lists places on the left, sorts
   by name, size or type, searches from the field in the bar as you type, switches between the
   list and the icons with the button at the right end of the bar, and shows small copies of
   BMP pictures among the icons. Several items can be
   selected with Ctrl and Shift, copied, cut and pasted, dragged to other folders and
   programs, renamed and deleted. Programs start with a double click, shortcuts follow their
   target and other files open in the Viewer. Narrow windows drop the places and columns.
   The sort order, the column widths and which columns show are kept in /GUI/FILES.CFG for
   every Files window. */

#define WIDTH 600
#define HEIGHT 400
#define ENTRY_LIMIT 256
#define BAR_HEIGHT 26 /* the floating glass bar of the buttons and the address */
#define HEADER_HEIGHT 22
#define STATUS_PILL 24
#define ROW_HEIGHT 20
#define CELL_WIDTH 104 /* the least width of a cell in the icon view */
#define CELL_HEIGHT 70
#define SORT_LABEL_STEP 80
#define SIDEBAR_WIDTH 132
#define PLACE_HEIGHT 22
#define PLACE_LIMIT 16
#define HISTORY_LIMIT 16
#define SIZE_COLUMN 84
#define TYPE_COLUMN 112
#define SIZE_LEAST 56
#define SIZE_MOST 200
#define TYPE_LEAST 64
#define TYPE_MOST 260
#define NAME_NARROW 146 /* the name column beside the size column alone */
#define NAME_WIDE 184   /* and beside both columns */
#define DIVIDER_GRAB 4
#define OPTIONS_FILE "/GUI/FILES.CFG"
#define BUTTON_SIZE 26
#define PLACES_FILE "/GUI/PLACES.CFG"
#define ICON_CACHE 24
#define DRAG_DISTANCE 5
#define TYPE_AHEAD_MS 900u
#define SPRING_MS 1000u
#define MEASURE_DEPTH 8
#define TRASH_FOLDER "/TRASH"
#define TRASH_FILE "/GUI/TRASH.CFG" /* NAME<TAB>ORIGINAL PATH, one line per item in the trash */
#define SEARCH_DEPTH 8
#define SEARCH_WIDTH 140
#define SEARCH_WAIT_MS 300u /* after the last key the field searches */
#define CRUMB_LIMIT 16
#define THUMB_W 52
#define THUMB_H 36
#define THUMB_LIMIT 40
#define THUMB_BUDGET_MS 60u /* pictures made in one tick */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Files",
    .keys = "dlhe",
    .colors = {0xD4A72Cu, 0xF2CC60u, 0xF8E3A1u, 0xB08800u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "   dddddddddd                   ",
        "  dddddddddddd                  ",
        "  dddddddddddd                  ",
        "   dddddddddddddddddddddddddd   ",
        "  dddddddddddddddddddddddddddd  ",
        "  dddddddddddddddddddddddddddd  ",
        "  hhhhhhhhhhhhhhhhhhhhhhhhhhhh  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "  llllllllllllllllllllllllllll  ",
        "   eeeeeeeeeeeeeeeeeeeeeeeeee   ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    SORT_NAME,
    SORT_SIZE,
    SORT_TYPE
};

enum
{
    HOT_NONE,
    HOT_BACK,
    HOT_FORWARD,
    HOT_UP,
    HOT_TOGGLE,
    HOT_CLEAR,  /* the x of the search field */
    HOT_CRUMB   /* + the part of the path */
};

/* A folder entry with its long name (the 8.3 alias is not shown) */
typedef struct
{
    char name[NAME_CAPACITY];
    uint32_t size;
    uint32_t modified;
    bool directory;
} folder_entry_t;

typedef struct
{
    folder_entry_t entry;
    uint8_t kind;
    bool selected;
} item_t;

typedef struct
{
    char name[24];
    char path[PATH_CAPACITY];
    bool fixed; /* built in; cannot be removed */
} place_t;

static char folder[PATH_CAPACITY] = "/";
/* While searching, the items are the matches below folder, named by their relative paths */
static bool searching;
static char search_text[64];
static item_t items[ENTRY_LIMIT];
static int item_count;
static bool truncated;
static int cursor;
static int anchor;
static scroll_t scroll = {.grab = -1};
static char error[96];
static int sort_key = SORT_NAME;
static bool sort_reverse;
static int column_grab; /* 1 or 2 while the left edge of the size or type column is dragged */

typedef struct
{
    bool folders_first;
    bool size_column;
    bool type_column;
    int size_width; /* 0: SIZE_COLUMN */
    int type_width; /* 0: TYPE_COLUMN, a little wider when there is room */
    bool icons;     /* large icons in a grid instead of the columns */
} options_t;

static const options_t default_options = {.folders_first = true, .size_column = true, .type_column = true};
static options_t options = default_options;
static bool focused = true;
static int hot = HOT_NONE;

static char back_list[HISTORY_LIMIT][PATH_CAPACITY];
static int back_count;
static char forward_list[HISTORY_LIMIT][PATH_CAPACITY];
static int forward_count;

static bool editing;
static char address[PATH_CAPACITY];

static place_t places[PLACE_LIMIT];
static int place_count;

static struct
{
    char path[PATH_CAPACITY];
    app_info_t info;
    bool runs;
} icons[ICON_CACHE];
static unsigned icon_next;

static int pressed_row = -1;
static int press_x;
static int press_y;
static bool press_selected;
static bool banding;
static int band_row;
/* The icon view selects by a rectangle; its corners are in list coordinates, with the
   scrolled lines counted, and the items selected before it stay selected. */
static int band_x;
static int band_y;
static int band_to_x;
static int band_to_y;
static bool band_base[ENTRY_LIMIT];
static int drop_row = -1;
static int drop_place = -1;
static uint32_t drop_since;
static char typed[16];
static uint32_t typed_time;
static bool paste_pending;
static char paste_folder[PATH_CAPACITY];

static int title_width; /* of the title capsule, which keeps its room beside the bar */

static struct
{
    int sidebar;  /* where the list starts: the floating places card stands left of it */
    int top;      /* below the floating parts at the top */
    rect_t bar;   /* the glass bar of the buttons and the address */
    rect_t card;  /* the glass card of the places */
    rect_t status; /* the glass pill of the status */
    rect_t list;
    int scroll_x;
    bool size;
    bool type;
    int size_x;
    int size_w;
    int type_x;
    int type_w;
    int columns; /* cells in a line of the icon view */
    int cell_w;
    rect_t address;
    rect_t back;
    rect_t forward;
    rect_t up;
    rect_t search; /* w 0 when the bar is too narrow: Ctrl+F asks instead */
    rect_t toggle; /* list or icons */
} view = {.columns = 1, .cell_w = CELL_WIDTH};

/* The parts of the path drawn in the address: each opens the folder up to its end */
static struct
{
    rect_t area;
    unsigned length; /* of the folder's path up to this part */
} crumbs[CRUMB_LIMIT];
static int crumb_count;

/* The search field: keys go to it while it has the focus; it searches a moment after the
   last key */
static bool search_focus;
static uint32_t search_due; /* 0: nothing to search */

/* Layout */

/* The window has no title bar: the buttons and the address float on glass in the middle of the
   top row between the title capsule and the window buttons when there is room, else just below
   it; the places float on a glass card at the left and the status on a pill at the bottom. */
static void layout(void)
{
    int width = gui_width();
    int height = gui_height();
    int side = title_width > GUI_BUTTONS_WIDTH ? title_width : GUI_BUTTONS_WIDTH;
    int half = width / 2 - side - 4;
    half = half < 240 ? half : 240; /* the row keeps room to hold the window by */
    bool in_row = half >= 150;
    gui_set_center(in_row ? half : 0);
    view.bar = in_row ? (rect_t){width / 2 - half, 2, 2 * half, BAR_HEIGHT}
                      : (rect_t){8, GUI_TOP_ROW + 2, width - 16, BAR_HEIGHT};
    view.top = in_row ? GUI_TOP_ROW + 2 : view.bar.y + view.bar.h + 6;
    int x = view.bar.x + 3;
    view.back = (rect_t){x, view.bar.y + 2, BUTTON_SIZE, BAR_HEIGHT - 4};
    view.forward = (rect_t){x + BUTTON_SIZE, view.bar.y + 2, BUTTON_SIZE, BAR_HEIGHT - 4};
    view.up = (rect_t){x + 2 * BUTTON_SIZE, view.bar.y + 2, BUTTON_SIZE, BAR_HEIGHT - 4};
    int address_x = view.up.x + BUTTON_SIZE + 6;
    int bar_end = view.bar.x + view.bar.w - 3;
    view.toggle = (rect_t){bar_end - BUTTON_SIZE, view.bar.y + 2, BUTTON_SIZE, BAR_HEIGHT - 4};
    bar_end = view.toggle.x - 4;
    int search_w = view.bar.w >= 460 ? SEARCH_WIDTH : view.bar.w >= 330 ? 96 : 0;
    view.search = (rect_t){bar_end - search_w, view.bar.y + 3, search_w, BAR_HEIGHT - 6};
    if (search_w)
        bar_end = view.search.x - 6;
    view.address = (rect_t){address_x, view.bar.y + 3, bar_end - address_x, BAR_HEIGHT - 6};
    view.sidebar = width >= 440 ? SIDEBAR_WIDTH : 0;
    view.card = (rect_t){8, view.top + 2, SIDEBAR_WIDTH - 14, height - view.top - 10};
    view.status = (rect_t){view.sidebar + 4, height - STATUS_PILL - 6, width - view.sidebar - 12, STATUS_PILL};
    rect_t glass[3] = {view.bar, view.status, view.card};
    gui_set_glass(glass, view.sidebar ? 3 : 2);
    int top = view.top + HEADER_HEIGHT;
    view.list = (rect_t){view.sidebar, top, width - view.sidebar - SCROLLBAR_WIDTH,
                         height - top - STATUS_PILL - 10};
    if (view.list.h < ROW_HEIGHT)
        view.list.h = ROW_HEIGHT;
    view.scroll_x = width - SCROLLBAR_WIDTH;
    /* "Text document" fits whole once the list has room for it. */
    view.size_w = options.size_width ? options.size_width : SIZE_COLUMN;
    view.type_w = options.type_width ? options.type_width : view.list.w >= 460 ? TYPE_COLUMN + 12 : TYPE_COLUMN;
    view.size = options.size_column && view.list.w >= NAME_NARROW + view.size_w;
    view.type = options.type_column && view.list.w >= NAME_WIDE + view.type_w + (view.size ? view.size_w : 0);
    int right = view.list.x + view.list.w;
    view.type_x = view.type ? right - view.type_w : right;
    view.size_x = view.size ? view.type_x - view.size_w : view.type_x;
    /* The icon view scrolls by lines of cells, which share out the width. */
    view.columns = view.list.w / CELL_WIDTH > 1 ? view.list.w / CELL_WIDTH : 1;
    view.cell_w = view.list.w / view.columns;
    if (options.icons)
    {
        scroll.visible = view.list.h / CELL_HEIGHT > 1 ? view.list.h / CELL_HEIGHT : 1;
        scroll.total = (item_count + view.columns - 1) / view.columns;
    }
    else
    {
        scroll.visible = view.list.h / ROW_HEIGHT;
        scroll.total = item_count;
    }
    scroll_clamp(&scroll);
}

/* A row of the list, or a cell of the icon view. */
static rect_t row_rect(int row)
{
    if (options.icons)
        return (rect_t){view.list.x + row % view.columns * view.cell_w,
                        view.list.y + (row / view.columns - scroll.first) * CELL_HEIGHT, view.cell_w, CELL_HEIGHT};
    return (rect_t){view.list.x, view.list.y + (row - scroll.first) * ROW_HEIGHT, view.list.w, ROW_HEIGHT};
}

static int row_at(int x, int y)
{
    if (x < view.list.x || x >= view.list.x + view.list.w || y < view.list.y ||
        y >= view.list.y + view.list.h)
        return -1;
    if (options.icons)
    {
        int column = (x - view.list.x) / view.cell_w;
        int line = (y - view.list.y) / CELL_HEIGHT;
        int row = (scroll.first + line) * view.columns + column;
        return column < view.columns && line < scroll.visible && row < item_count ? row : -1;
    }
    int row = scroll.first + (y - view.list.y) / ROW_HEIGHT;
    return row < item_count ? row : -1;
}

static void reveal_row(int row)
{
    scroll_reveal(&scroll, options.icons ? row / view.columns : row);
}

static rect_t place_rect(int index)
{
    return (rect_t){view.card.x + 4, view.card.y + 26 + index * PLACE_HEIGHT, view.card.w - 8, PLACE_HEIGHT};
}

static int place_at(int x, int y)
{
    if (!view.sidebar || x < view.card.x || x >= view.card.x + view.card.w || y < view.card.y + 26)
        return -1;
    int index = (y - view.card.y - 26) / PLACE_HEIGHT;
    return index < place_count ? index : -1;
}

static void refresh_list(void)
{
    gui_refresh_area(view.list.x, view.list.y, view.list.w + SCROLLBAR_WIDTH, view.list.h);
    gui_refresh_rect(&view.status);
}

static void set_error(const char *text)
{
    text_copy(error, text ? text : "", sizeof(error));
    gui_refresh_rect(&view.status);
}

static void set_error_about(const char *name, fat32_result_t result)
{
    char text[96];
    text_append(text_append(text_append(text, name), ": "), text_fs_error(result));
    set_error(text);
}

/* Places: the built-in ones, then "Name=/path" lines of /GUI/PLACES.CFG. */

static void add_place(const char *name, const char *path, bool fixed)
{
    if (place_count >= PLACE_LIMIT)
        return;
    place_t *place = &places[place_count++];
    text_copy(place->name, name, sizeof(place->name));
    text_copy(place->path, path, sizeof(place->path));
    place->fixed = fixed;
}

static void places_read(void)
{
    static char data[PLACE_LIMIT * 160];
    place_count = 0;
    add_place("Disk", "/", true);
    add_place("Desktop", GUI_DESKTOP_FOLDER, true);
    add_place("Programs", GUI_APPS, true);
    add_place("System", "/GUI", true);
    uint32_t size = 0;
    if (app_api->read_file(PLACES_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    const char *next = data;
    char line[160];
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char *equals = line;
        while (*equals && *equals != '=')
            ++equals;
        if (*equals != '=' || equals[1] != '/')
            continue;
        *equals = '\0';
        add_place(line, equals + 1, false);
    }
}

static void places_load(void)
{
    places_read();
    add_place("Trash", TRASH_FOLDER, true);
}

/* View options */

static const char *const sort_names[] = {"NAME", "SIZE", "TYPE"};

/* The low end wins when the range is empty. */
static int clamp_int(int value, int low, int high)
{
    value = value > high ? high : value;
    return value < low ? low : value;
}

/* Reads /GUI/FILES.CFG; true when something changed, and *sorted when the order did. */
static bool options_load(bool *sorted)
{
    static char data[256];
    uint32_t size = 0;
    if (app_api->read_file(OPTIONS_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        size = 0;
    data[size] = '\0';
    options_t next = default_options;
    int key = SORT_NAME;
    bool reverse = false;
    const char *at = data;
    char line[48];
    while ((at = items_next(at, line, sizeof(line))) != 0)
    {
        char *value = line;
        while (*value && *value != '=')
            ++value;
        if (!*value)
            continue;
        *value++ = '\0';
        unsigned length = text_length(value);
        if (length && value[length - 1] == '\r')
            value[length - 1] = '\0';
        uint32_t number = 0;
        bool numeric = text_parse_number(value, &number);
        bool on = numeric && number;
        if (text_same_nocase(line, "SORT"))
        {
            for (int i = 0; i < 3; ++i)
                if (text_same_nocase(value, sort_names[i]))
                    key = i;
        }
        else if (text_same_nocase(line, "REVERSE"))
            reverse = on;
        else if (text_same_nocase(line, "FOLDERSFIRST"))
            next.folders_first = on;
        else if (text_same_nocase(line, "SIZECOLUMN"))
            next.size_column = on;
        else if (text_same_nocase(line, "TYPECOLUMN"))
            next.type_column = on;
        else if (text_same_nocase(line, "SIZEWIDTH") && numeric)
            next.size_width = number ? clamp_int(number > 1000 ? 1000 : (int)number, SIZE_LEAST, SIZE_MOST) : 0;
        else if (text_same_nocase(line, "TYPEWIDTH") && numeric)
            next.type_width = number ? clamp_int(number > 1000 ? 1000 : (int)number, TYPE_LEAST, TYPE_MOST) : 0;
        else if (text_same_nocase(line, "VIEW"))
            next.icons = text_same_nocase(value, "ICONS");
    }
    *sorted = key != sort_key || reverse != sort_reverse || next.folders_first != options.folders_first;
    bool changed = *sorted || next.size_column != options.size_column ||
                   next.type_column != options.type_column || next.size_width != options.size_width ||
                   next.type_width != options.type_width || next.icons != options.icons;
    sort_key = key;
    sort_reverse = reverse;
    options = next;
    return changed;
}

static char *put_option(char *out, const char *key, uint32_t value)
{
    return text_append(text_append_number(text_append(text_append(out, key), "="), value), "\n");
}

/* Other Files windows hear of the change and take the new options. */
static void options_save(void)
{
    char data[192];
    char *out = text_append(text_append(text_append(data, "SORT="), sort_names[sort_key]), "\n");
    out = put_option(out, "REVERSE", sort_reverse);
    out = put_option(out, "FOLDERSFIRST", options.folders_first);
    out = put_option(out, "SIZECOLUMN", options.size_column);
    out = put_option(out, "TYPECOLUMN", options.type_column);
    out = put_option(out, "SIZEWIDTH", (uint32_t)options.size_width);
    out = put_option(out, "TYPEWIDTH", (uint32_t)options.type_width);
    out = text_append(text_append(text_append(out, "VIEW="), options.icons ? "ICONS" : "DETAILS"), "\n");
    if (app_api->write_file(OPTIONS_FILE, (const uint8_t *)data, (uint32_t)(out - data)) == FAT32_OK)
        gui_notify_files(OPTIONS_FILE);
}

static void places_save(void)
{
    static char data[PLACE_LIMIT * 160];
    char *out = data;
    *out = '\0';
    for (int i = 0; i < place_count; ++i)
        if (!places[i].fixed)
            out = text_append(text_append(text_append(text_append(out, places[i].name), "="), places[i].path),
                              "\n");
    if (app_api->write_file(PLACES_FILE, (const uint8_t *)data, text_length(data)) != FAT32_OK)
        set_error("The places cannot be saved.");
}

static void add_to_places(const char *path)
{
    for (int i = 0; i < place_count; ++i)
        if (text_same_nocase(places[i].path, path))
            return;
    if (place_count >= PLACE_LIMIT)
    {
        set_error("There is no room for more places.");
        return;
    }
    char name[24];
    text_copy(name, text_same(path, "/") ? "Disk" : path_name(path), sizeof(name));
    add_place(name, path, false);
    places_save();
    gui_refresh_rect(&view.card);
}

/* Listing */

static const app_info_t *program_icon(const char *path, bool *runs)
{
    for (unsigned i = 0; i < ICON_CACHE; ++i)
        if (icons[i].path[0] && text_same_nocase(icons[i].path, path))
        {
            *runs = icons[i].runs;
            return &icons[i].info;
        }
    unsigned slot = icon_next++ % ICON_CACHE;
    text_copy(icons[slot].path, path, sizeof(icons[slot].path));
    icons[slot].runs = gui_program_info(path, &icons[slot].info);
    *runs = icons[slot].runs;
    return &icons[slot].info;
}

static void collect(const fs_entry_t *entry, const char *shown)
{
    if (text_same(entry->name, ".") || text_same(entry->name, ".."))
        return;
    if (item_count >= ENTRY_LIMIT)
    {
        truncated = true;
        return;
    }
    item_t *item = &items[item_count++];
    text_copy(item->entry.name, shown ? shown : entry->name, sizeof(item->entry.name));
    item->entry.size = entry->size_high ? 0xFFFFFFFFu : entry->size;
    item->entry.modified = entry->modified;
    item->entry.directory = (entry->flags & FS_ENTRY_DIRECTORY) != 0;
    item->kind = (uint8_t)file_kind(entry->name, item->entry.directory);
    item->selected = false;
}

/* Every entry of a folder, in parts */
static fat32_result_t list_folder(const char *path)
{
    static fs_entry_t part[16];
    for (uint32_t skip = 0;; skip += 16)
    {
        uint32_t count = 0;
        fat32_result_t result = app_api->list_long(path, skip, part, 16, &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count; ++i)
            collect(&part[i], 0);
        if (count < 16 || truncated)
            return FAT32_OK;
    }
}

static bool is_parent(int row)
{
    return row >= 0 && row < item_count && text_same(items[row].entry.name, "..");
}

static int compare(const item_t *a, const item_t *b)
{
    if (a->entry.directory != b->entry.directory && options.folders_first)
        return a->entry.directory ? -1 : 1;
    int result = 0;
    uint32_t size_a = a->entry.directory ? 0 : a->entry.size;
    uint32_t size_b = b->entry.directory ? 0 : b->entry.size;
    if (sort_key == SORT_SIZE)
        result = size_a < size_b ? -1 : size_a > size_b ? 1 : 0;
    else if (sort_key == SORT_TYPE)
        result = text_compare(file_kind_text(a->kind), file_kind_text(b->kind));
    if (!result)
        result = text_compare_nocase(a->entry.name, b->entry.name);
    return sort_reverse ? -result : result;
}

static void sort_items(void)
{
    int first = is_parent(0) ? 1 : 0;
    for (int i = first + 1; i < item_count; ++i)
    {
        item_t item = items[i];
        int j = i;
        for (; j > first && compare(&item, &items[j - 1]) < 0; --j)
            items[j] = items[j - 1];
        items[j] = item;
    }
}

static void update_title(void)
{
    char title[GUI_TITLE_CAPACITY];
    char *out = text_append(title, "Files - ");
    if (searching)
        out = text_append(text_append(text_append(title, "Files - Search: "), search_text), "");
    else
        text_copy(out, text_same(folder, "/") ? "Disk" : path_name(folder), sizeof(title) - 8);
    gui_set_title(title);
    int width = GUI_CAPSULE_ICON + gfx_text_width(title) + 24;
    width = width < 190 ? width : 190;
    if (width != title_width)
    {
        title_width = width;
        gui_refresh();
    }
}

static int find_row(const char *name)
{
    for (int i = 0; i < item_count; ++i)
        if (text_same_nocase(items[i].entry.name, name))
            return i;
    return -1;
}

static void select_only(int row)
{
    for (int i = 0; i < item_count; ++i)
        items[i].selected = i == row && !is_parent(i);
    if (row >= 0)
    {
        cursor = row;
        anchor = row;
        reveal_row(row);
    }
    refresh_list();
}

/* Lists the folder again; the same items stay selected, or the one called select. */
static bool name_matches(const char *name)
{
    for (const char *start = name; *start; ++start)
    {
        unsigned i = 0;
        while (search_text[i] && start[i] && text_upper(start[i]) == text_upper(search_text[i]))
            ++i;
        if (!search_text[i])
            return true;
    }
    return false;
}

static void search_in(const char *path, const char *relative, int depth)
{
    static fs_entry_t entry;
    for (uint32_t index = 0; !truncated; ++index)
    {
        uint32_t count = 0;
        if (app_api->list_long(path, index, &entry, 1, &count) != FAT32_OK || !count)
            return;
        if (text_same(entry.name, ".") || text_same(entry.name, "..") ||
            (entry.flags & FS_ENTRY_VOLUME))
            continue;
        char shown[NAME_CAPACITY];
        char child[PATH_CAPACITY];
        if (text_length(relative) + text_length(entry.name) + 2 > sizeof(shown) || !path_child(child, path, entry.name))
            continue;
        if (relative[0])
            text_append(text_append(text_append(shown, relative), "/"), entry.name);
        else
            text_copy(shown, entry.name, sizeof(shown));
        bool directory = (entry.flags & FS_ENTRY_DIRECTORY) != 0;
        if (name_matches(entry.name))
            collect(&entry, shown);
        if (directory && depth < SEARCH_DEPTH)
            search_in(child, shown, depth + 1);
    }
}

static void load(const char *select)
{
    static char kept[ENTRY_LIMIT][NAME_CAPACITY];
    int kept_count = 0;
    static char cursor_name[NAME_CAPACITY];
    cursor_name[0] = '\0';
    if (cursor >= 0 && cursor < item_count)
        text_copy(cursor_name, items[cursor].entry.name, sizeof(cursor_name));
    for (int i = 0; i < item_count; ++i)
        if (items[i].selected && kept_count < ENTRY_LIMIT)
            text_copy(kept[kept_count++], items[i].entry.name, NAME_CAPACITY);
    item_count = 0;
    truncated = false;
    error[0] = '\0';
    if (folder[1])
        items[item_count++] = (item_t){.entry = {.name = "..", .directory = true}, .kind = KIND_FOLDER};
    fat32_result_t result = FAT32_OK;
    if (searching)
    {
        item_count = 0; /* no ".." among matches */
        search_in(folder, "", 0);
        if (!item_count)
            set_error("Nothing found.");
    }
    else
        result = list_folder(folder);
    if (result != FAT32_OK)
        set_error(text_fs_error(result));
    sort_items();
    cursor = 0;
    anchor = 0;
    if (select)
    {
        int row = find_row(select);
        for (int i = 0; i < item_count; ++i)
            items[i].selected = i == row;
        cursor = row >= 0 ? row : 0;
    }
    else
    {
        for (int k = 0; k < kept_count; ++k)
        {
            int row = find_row(kept[k]);
            if (row >= 0)
                items[row].selected = true;
        }
        int row = cursor_name[0] ? find_row(cursor_name) : -1;
        cursor = row >= 0 ? row : 0;
    }
    anchor = cursor;
    layout();
    reveal_row(cursor);
    gui_refresh();
}

static void go(const char *path, const char *select, bool record)
{
    searching = false;
    search_text[0] = '\0';
    search_focus = false;
    search_due = 0;
    bool directory = true;
    if (!text_same(path, "/") && (!file_exists(path, &directory) || !directory))
    {
        set_error(directory ? "The folder cannot be found." : "That is a file, not a folder.");
        return;
    }
    if (record && !text_same_nocase(path, folder))
    {
        if (back_count == HISTORY_LIMIT)
        {
            for (int i = 1; i < HISTORY_LIMIT; ++i)
                text_copy(back_list[i - 1], back_list[i], PATH_CAPACITY);
            --back_count;
        }
        text_copy(back_list[back_count++], folder, PATH_CAPACITY);
        forward_count = 0;
    }
    text_copy(folder, path, sizeof(folder));
    for (int i = 0; i < item_count; ++i)
        items[i].selected = false;
    item_count = 0;
    scroll.first = 0;
    load(select);
    update_title();
}

static void go_back(void)
{
    if (!back_count)
        return;
    if (forward_count < HISTORY_LIMIT)
        text_copy(forward_list[forward_count++], folder, PATH_CAPACITY);
    char path[PATH_CAPACITY];
    text_copy(path, back_list[--back_count], sizeof(path));
    go(path, 0, false);
}

static void go_forward(void)
{
    if (!forward_count)
        return;
    if (back_count < HISTORY_LIMIT)
        text_copy(back_list[back_count++], folder, PATH_CAPACITY);
    char path[PATH_CAPACITY];
    text_copy(path, forward_list[--forward_count], sizeof(path));
    go(path, 0, false);
}

static void go_up(void)
{
    if (searching)
    {
        searching = false;
        load(0);
        update_title();
        return;
    }
    if (!folder[1])
        return;
    char child[NAME_CAPACITY];
    char parent[PATH_CAPACITY];
    text_copy(child, path_name(folder), sizeof(child));
    text_copy(parent, folder, sizeof(parent));
    path_parent(parent);
    go(parent, child, true);
}

static bool item_path(int row, char *path)
{
    return path_child(path, folder, items[row].entry.name);
}

/* Opening */

static void open_row(int row, bool new_window)
{
    if (row < 0 || row >= item_count)
        return;
    if (is_parent(row))
    {
        go_up();
        return;
    }
    char path[PATH_CAPACITY];
    if (!item_path(row, path))
    {
        set_error("The path is too long.");
        return;
    }
    const item_t *item = &items[row];
    if (item->entry.directory && !new_window)
    {
        go(path, 0, true);
        return;
    }
    if (item->kind == KIND_LINK && !new_window)
    {
        gui_link_t link;
        bool directory = false;
        if (link_read(path, &link) && (text_same(link.target, "/") ||
                                       (file_exists(link.target, &directory) && directory)))
        {
            go(link.target, 0, true);
            return;
        }
    }
    int32_t result = new_window && item->entry.directory ? gui_launch(GUI_FILES, path) : gui_open_path(path);
    if (result < 0)
        set_error(gui_error_text(result));
}

static void open_selected(void)
{
    unsigned opened = 0;
    for (int i = 0; i < item_count && opened < 8; ++i)
        if (items[i].selected && !items[i].entry.directory)
        {
            open_row(i, false);
            ++opened;
        }
    for (int i = 0; i < item_count; ++i)
        if (items[i].selected && items[i].entry.directory)
        {
            open_row(i, false);
            return;
        }
    if (!opened && cursor < item_count)
        open_row(cursor, false);
}

/* Payloads of selected items: the folder, then one name per line. */
static unsigned payload(char *data, unsigned capacity, char *label)
{
    unsigned count = 0;
    char *out = text_append(text_append(data, folder), "\n");
    label[0] = '\0';
    for (int i = 0; i < item_count; ++i)
    {
        if (!items[i].selected || is_parent(i) ||
            (unsigned)(out - data) + text_length(items[i].entry.name) + 2 >= capacity)
            continue;
        out = text_append(text_append(out, items[i].entry.name), "\n");
        if (!count)
            text_copy(label, items[i].entry.name, GUI_TITLE_CAPACITY);
        ++count;
    }
    if (count > 1)
        text_append(text_append_number(label, count), " items");
    return count;
}

static unsigned selected_count(void)
{
    unsigned count = 0;
    for (int i = 0; i < item_count; ++i)
        count += items[i].selected && !is_parent(i);
    return count;
}

/* Undo (Ctrl+Z): the last changes of this window, newest last, each a step of pairs. A
   rename or a move goes back with move; a copy or a new item goes to the Trash (never deleted
   at once); an item moved to the Trash comes back and its line of TRASH.CFG goes. */
#define UNDO_STEPS 16
#define UNDO_PAIRS 48

enum
{
    UNDO_MOVE,
    UNDO_TRASH,
    UNDO_MADE
};

typedef struct
{
    uint8_t kind;
    uint8_t first;
    uint8_t count;
} undo_step_t;

typedef struct
{
    char from[PATH_CAPACITY]; /* where it was; empty for an item that was made */
    char to[PATH_CAPACITY];   /* where it is now */
} undo_pair_t;

static undo_step_t undo_steps[UNDO_STEPS];
static unsigned undo_step_count;
static undo_pair_t undo_pairs[UNDO_PAIRS];
static unsigned undo_pair_count;

static void undo_drop_oldest(void)
{
    unsigned count = undo_steps[0].count;
    memmove(undo_pairs, undo_pairs + count, (undo_pair_count - count) * sizeof(undo_pair_t));
    undo_pair_count -= count;
    memmove(undo_steps, undo_steps + 1, (undo_step_count - 1) * sizeof(undo_step_t));
    --undo_step_count;
    for (unsigned i = 0; i < undo_step_count; ++i)
        undo_steps[i].first = (uint8_t)(undo_steps[i].first - count);
}

static void undo_begin(uint8_t kind)
{
    if (undo_step_count == UNDO_STEPS)
        undo_drop_oldest();
    undo_steps[undo_step_count++] = (undo_step_t){kind, (uint8_t)undo_pair_count, 0};
}

static void undo_note(const char *from, const char *to)
{
    if (!undo_step_count)
        return;
    while (undo_pair_count == UNDO_PAIRS && undo_step_count > 1)
        undo_drop_oldest();
    if (undo_pair_count == UNDO_PAIRS)
        return; /* a step larger than the record: its last items are not undone */
    text_copy(undo_pairs[undo_pair_count].from, from ? from : "", PATH_CAPACITY);
    text_copy(undo_pairs[undo_pair_count].to, to, PATH_CAPACITY);
    ++undo_pair_count;
    ++undo_steps[undo_step_count - 1].count;
}

/* A step that changed nothing is no step */
static void undo_end(void)
{
    if (undo_step_count && !undo_steps[undo_step_count - 1].count)
        --undo_step_count;
}

/* Bringing items into a folder: moved or copied, or shortcuts for Start menu entries. */
static unsigned bring(const char *target, uint32_t kind, const char *data, bool copy, char *source)
{
    unsigned done = 0;
    char line[PATH_CAPACITY + 128];
    const char *next = data;
    source[0] = '\0';
    if (kind == GUI_ITEMS_LINKS)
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
            if (!fields[1])
                continue;
            gui_link_t link = {.name = ""};
            text_copy(link.name, fields[0], sizeof(link.name));
            text_copy(link.target, fields[1], sizeof(link.target));
            if (fields[2])
                text_copy(link.args, fields[2], sizeof(link.args));
            done += link_create(target, &link, 0);
        }
        return done;
    }
    if (!(next = items_next(next, line, sizeof(line))))
        return 0;
    text_copy(source, line, PATH_CAPACITY);
    undo_begin(copy ? UNDO_MADE : UNDO_MOVE);
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char path[PATH_CAPACITY];
        char final_path[PATH_CAPACITY];
        if (!path_child(path, source, line))
            continue;
        if (!copy && path_inside(target, path))
        {
            set_error("A folder cannot go into itself.");
            continue;
        }
        fat32_result_t result = file_transfer(path, target, copy, final_path);
        if (result == FAT32_OK)
        {
            ++done;
            if (copy || !text_same_nocase(path, final_path))
                undo_note(copy ? 0 : path, final_path);
        }
        else
            set_error_about(line, result);
    }
    undo_end();
    return done;
}

static void after_change(const char *target, const char *source)
{
    gui_notify_files(target);
    if (source && source[0] && !text_same_nocase(source, target))
        gui_notify_files(source);
    if (!text_same_nocase(target, folder) && (!source || !text_same_nocase(source, folder)))
        return;
    load(0);
}

/* Commands */

static void copy_selection(bool cut)
{
    char data[GUI_PAYLOAD_CAPACITY];
    char label[GUI_TITLE_CAPACITY];
    unsigned count = payload(data, sizeof(data), label);
    if (!count)
        return;
    gui_clip_set(cut ? GUI_CLIP_CUT : GUI_CLIP_COPY, GUI_ITEMS_FILES, count, data);
    char text[64];
    text_append(text_append(text_append_number(text, count), count == 1 ? " item " : " items "),
                cut ? "cut." : "copied.");
    set_error(text);
}

static void paste_into(const char *target)
{
    text_copy(paste_folder, target, sizeof(paste_folder));
    paste_pending = true;
    gui_clip_request();
}

static void clipboard(const gui_clip_t *clip)
{
    if (!paste_pending)
        return;
    paste_pending = false;
    if (clip->mode == GUI_CLIP_EMPTY || !clip->count)
    {
        set_error("The clipboard is empty.");
        return;
    }
    if (clip->kind != GUI_ITEMS_FILES && clip->kind != GUI_ITEMS_LINKS)
    {
        set_error("The clipboard holds text, not files.");
        return;
    }
    char source[PATH_CAPACITY];
    unsigned done = bring(paste_folder, clip->kind, clip->data, clip->mode == GUI_CLIP_COPY, source);
    if (clip->mode == GUI_CLIP_CUT && done)
        gui_clip_set(GUI_CLIP_EMPTY, 0, 0, "");
    if (done)
        after_change(paste_folder, clip->mode == GUI_CLIP_CUT ? source : 0);
}

static void rename_row(int row)
{
    if (row < 0 || row >= item_count || is_parent(row) || searching)
        return;
    char name[NAME_CAPACITY];
    text_copy(name, items[row].entry.name, sizeof(name));
    if (!gui_prompt("Rename", "New name:", name, sizeof(name)) || !name[0] ||
        text_same(name, items[row].entry.name))
        return;
    char from[PATH_CAPACITY];
    char to[PATH_CAPACITY];
    if (!item_path(row, from) || !path_child(to, folder, name))
        return;
    fat32_result_t result = app_api->move(from, to);
    if (result != FAT32_OK)
    {
        gui_alert("Rename", text_fs_error(result));
        return;
    }
    undo_begin(UNDO_MOVE);
    undo_note(from, to);
    gui_notify_files(folder);
    load(name);
}

static void delete_forever(void);

/* The trash takes items of the system volume; items of other volumes and of the trash itself
   are deleted for good. */
static bool trash_takes(const char *path)
{
    if (path_inside(path, TRASH_FOLDER) || path_inside(path, "/CD"))
        return false;
    if (path[0] == '/' && path[1] && (path[2] == '/' || !path[2]))
    {
        fs_volume_t volume;
        for (uint32_t i = 0; app_api->volume(i, &volume); ++i)
            if (volume.letter != '/' && text_upper(volume.letter) == text_upper(path[1]))
                return false;
    }
    return true;
}

static bool trash_record(const char *name, const char *original)
{
    static char data[8192];
    uint32_t size = 0;
    if (app_api->read_file(TRASH_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        size = 0;
    if (size + text_length(name) + text_length(original) + 3 >= sizeof(data))
        return false;
    data[size] = '\0';
    text_append(text_append(text_append(text_append(data + size, name), "\t"), original), "\n");
    return app_api->write_file(TRASH_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}

/* Finds the original path of an item of the trash and, with forget, drops its line */
static bool trash_original(const char *name, char *original, bool forget)
{
    static char data[8192];
    static char kept[8192];
    uint32_t size = 0;
    if (app_api->read_file(TRASH_FILE, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return false;
    data[size] = '\0';
    bool found = false;
    char *out = kept;
    *out = '\0';
    const char *next = data;
    char line[NAME_CAPACITY + PATH_CAPACITY + 4];
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char *tab = line;
        while (*tab && *tab != '\t')
            ++tab;
        if (*tab == '\t' && !found)
        {
            *tab = '\0';
            if (text_same_nocase(line, name))
            {
                found = true;
                text_copy(original, tab + 1, PATH_CAPACITY);
                continue;
            }
            *tab = '\t';
        }
        if (line[0])
            out = text_append(text_append(out, line), "\n");
    }
    if (found && forget)
        (void)app_api->write_file(TRASH_FILE, (const uint8_t *)kept, text_length(kept));
    return found;
}

static void restore_selection(void)
{
    unsigned done = 0;
    for (int i = 0; i < item_count; ++i)
    {
        char path[PATH_CAPACITY];
        char original[PATH_CAPACITY];
        if (!items[i].selected || is_parent(i) || !item_path(i, path))
            continue;
        if (!trash_original(items[i].entry.name, original, false))
        {
            set_error_about(items[i].entry.name, FAT32_NOT_FOUND);
            continue;
        }
        char parent[PATH_CAPACITY];
        text_copy(parent, original, sizeof(parent));
        path_parent(parent);
        fat32_result_t result = file_transfer(path, parent, false, 0);
        if (result != FAT32_OK)
        {
            set_error_about(items[i].entry.name, result);
            continue;
        }
        (void)trash_original(items[i].entry.name, original, true);
        gui_notify_files(parent);
        ++done;
    }
    if (done)
    {
        gui_notify_files(TRASH_FOLDER);
        load(0);
    }
}

static void empty_trash(void)
{
    if (!gui_confirm("Empty Trash", "Delete everything in the Trash for good?"))
        return;
    static fs_entry_t entry;
    uint32_t index = 0;
    for (;;)
    {
        uint32_t count = 0;
        if (app_api->list_long(TRASH_FOLDER, index, &entry, 1, &count) != FAT32_OK || !count)
            break;
        char path[PATH_CAPACITY];
        if (text_same(entry.name, ".") || text_same(entry.name, "..") || !path_child(path, TRASH_FOLDER, entry.name) ||
            file_remove_tree(path) != FAT32_OK)
            ++index;
    }
    (void)app_api->write_file(TRASH_FILE, (const uint8_t *)"", 0);
    gui_notify_files(TRASH_FOLDER);
    load(0);
}

static bool move_to_trash(void)
{
    if (!trash_takes(folder))
        return false;
    bool directory = false;
    if (!file_exists(TRASH_FOLDER, &directory) && app_api->make_directory(TRASH_FOLDER) != FAT32_OK)
        return false;
    unsigned done = 0;
    undo_begin(UNDO_TRASH);
    for (int i = 0; i < item_count; ++i)
    {
        char path[PATH_CAPACITY];
        char final_path[PATH_CAPACITY];
        if (!items[i].selected || is_parent(i) || !item_path(i, path))
            continue;
        fat32_result_t result = file_transfer(path, TRASH_FOLDER, false, final_path);
        if (result != FAT32_OK)
        {
            set_error_about(items[i].entry.name, result);
            continue;
        }
        (void)trash_record(path_name(final_path), path);
        undo_note(path, final_path);
        ++done;
    }
    undo_end();
    if (done)
    {
        gui_notify_files(folder);
        gui_notify_files(TRASH_FOLDER);
        char keep[sizeof(error)];
        text_copy(keep, error, sizeof(keep));
        load(0);
        set_error(keep[0] ? keep : done == 1 ? "Moved to the Trash." : "Moved to the Trash.");
    }
    return true;
}

/* Ctrl+Z: the newest step back, its pairs in the other order */
static void undo_last(void)
{
    if (!undo_step_count)
    {
        set_error("Nothing to undo.");
        return;
    }
    undo_step_t step = undo_steps[--undo_step_count];
    unsigned done = 0;
    char select[NAME_CAPACITY] = "";
    error[0] = '\0';
    for (unsigned i = (unsigned)step.first + step.count; i-- > step.first;)
    {
        const undo_pair_t *pair = &undo_pairs[i];
        fat32_result_t result;
        char back[PATH_CAPACITY];
        if (step.kind == UNDO_MADE)
        {
            bool directory = false;
            if (!file_exists(TRASH_FOLDER, &directory))
                (void)app_api->make_directory(TRASH_FOLDER);
            result = file_transfer(pair->to, TRASH_FOLDER, false, back);
            if (result == FAT32_OK)
                (void)trash_record(path_name(back), pair->to);
        }
        else
        {
            result = file_exists(pair->from, 0) ? FAT32_EXISTS : app_api->move(pair->to, pair->from);
            if (result == FAT32_OK && step.kind == UNDO_TRASH)
            {
                char original[PATH_CAPACITY];
                (void)trash_original(path_name(pair->to), original, true);
            }
            text_copy(back, pair->from, sizeof(back));
        }
        if (result != FAT32_OK)
        {
            set_error_about(path_name(pair->to), result);
            continue;
        }
        ++done;
        char parent[PATH_CAPACITY];
        text_copy(parent, pair->to, sizeof(parent));
        path_parent(parent);
        gui_notify_files(parent);
        text_copy(parent, back, sizeof(parent));
        path_parent(parent);
        gui_notify_files(parent);
        if (!select[0] && step.kind != UNDO_MADE && text_same_nocase(parent, folder))
            text_copy(select, path_name(back), sizeof(select));
    }
    undo_pair_count = step.first;
    if (step.kind == UNDO_TRASH)
        gui_notify_files(TRASH_FOLDER);
    char keep[sizeof(error)];
    text_copy(keep, error, sizeof(keep));
    load(select[0] ? select : 0);
    set_error(keep[0] ? keep : done ? "Undone." : "Nothing to undo.");
}

static void delete_selection(bool permanent)
{
    if (!selected_count())
        return;
    if (!permanent && move_to_trash())
        return;
    delete_forever();
}

static void delete_forever(void)
{
    unsigned count = selected_count();
    if (!count)
        return;
    char text[NAME_CAPACITY + 64];
    if (count == 1)
    {
        for (int i = 0; i < item_count; ++i)
            if (items[i].selected && !is_parent(i))
                text_append(text_append(text_append(text, "Delete "), items[i].entry.name),
                            items[i].entry.directory ? " and everything in it?" : "?");
    }
    else
        text_append(text_append_number(text_append(text, "Delete "), count), " items?");
    if (!gui_confirm("Delete", text))
        return;
    for (int i = 0; i < item_count; ++i)
    {
        char path[PATH_CAPACITY];
        if (!items[i].selected || is_parent(i) || !item_path(i, path))
            continue;
        fat32_result_t result = file_remove_tree(path);
        if (result != FAT32_OK)
            set_error_about(items[i].entry.name, result);
    }
    gui_notify_files(folder);
    char keep[sizeof(error)];
    text_copy(keep, error, sizeof(keep));
    load(0);
    if (keep[0])
        set_error(keep);
}

static void create(bool directory)
{
    char name[NAME_CAPACITY];
    text_copy(name, directory ? tr("New folder") : tr("Notes.txt"), sizeof(name));
    if (!gui_prompt(directory ? "New folder" : "New text file", "Name:", name, sizeof(name)) || !name[0])
        return;
    if (!file_name_valid(name))
    {
        set_error("A name cannot hold \" * / : < > ? | nor end with a dot or a space.");
        return;
    }
    char free_name[NAME_CAPACITY];
    char path[PATH_CAPACITY];
    if (!file_free_long_name(folder, name, free_name) || !path_child(path, folder, free_name))
    {
        set_error("The name cannot be used.");
        return;
    }
    fat32_result_t result = directory ? app_api->make_directory(path) : app_api->create_file(path);
    if (result != FAT32_OK)
    {
        gui_alert(directory ? "New folder" : "New text file", text_fs_error(result));
        return;
    }
    undo_begin(UNDO_MADE);
    undo_note(0, path);
    gui_notify_files(folder);
    load(free_name);
}

static void shortcut_on_desktop(void)
{
    unsigned made = 0;
    for (int i = 0; i < item_count; ++i)
    {
        char path[PATH_CAPACITY];
        if (!items[i].selected || is_parent(i) || !item_path(i, path))
            continue;
        gui_link_t link;
        link_describe(path, &link);
        made += link_create(GUI_DESKTOP_FOLDER, &link, 0);
    }
    if (made)
    {
        gui_notify_files(GUI_DESKTOP_FOLDER);
        set_error(made == 1 ? "A shortcut is on the desktop." : "The shortcuts are on the desktop.");
    }
}

static void add_to_start(void)
{
    static start_menu_t menu;
    static gui_drop_t request;
    char label[GUI_TITLE_CAPACITY];
    request = (gui_drop_t){.kind = GUI_ITEMS_FILES};
    request.count = payload(request.data, sizeof(request.data), label);
    if (!request.count)
        return;
    start_load(&menu);
    unsigned added = start_add_items(&menu, 0, &request);
    if (!added)
        set_error("It is in the Start menu already.");
    else if (!start_save(&menu))
        set_error("The Start menu cannot be saved.");
    else
    {
        gui_notify_files(GUI_START_FILE);
        set_error("Added to the Start menu.");
    }
}

static void pin_selection(void)
{
    static char data[PIN_FILE_BYTES + 1024]; /* the taskbar's whole file and room for more */
    uint32_t size = 0;
    fat32_result_t got = app_api->read_file(GUI_PINS_FILE, (uint8_t *)data, sizeof(data) - 1024, &size);
    if (got != FAT32_OK && got != FAT32_NOT_FOUND)
    {
        set_error("The taskbar's pins cannot be read, so nothing is pinned.");
        return;
    }
    if (got != FAT32_OK)
        size = 0;
    data[size] = '\0';
    char *out = data + size;
    if (size && data[size - 1] != '\n')
        out = text_append(out, "\n");
    unsigned added = 0;
    for (int i = 0; i < item_count; ++i)
    {
        char path[PATH_CAPACITY];
        if (!items[i].selected || items[i].kind != KIND_PROGRAM || !item_path(i, path))
            continue;
        bool known = false;
        const char *next = data;
        char line[PATH_CAPACITY + 100];
        while (!known && (next = items_next(next, line, sizeof(line))) != 0)
            known = text_same_nocase(line, path);
        if (!known && (unsigned)(out - data) + PATH_CAPACITY + 2 < sizeof(data))
        {
            out = text_append(text_append(out, path), "\n");
            ++added;
        }
    }
    if (added && app_api->write_file(GUI_PINS_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK)
        gui_notify_files(GUI_PINS_FILE);
}

static void use_as_wallpaper(int row)
{
    char path[PATH_CAPACITY];
    if (!item_path(row, path))
        return;
    text_copy(gui_settings.image, path, sizeof(gui_settings.image));
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    if (settings_save())
        gui_notify_settings();
    else
        set_error("The settings cannot be saved.");
}

/* Properties */

static fat32_entry_t *measure_entries;
static unsigned measure_count;

static void measure_visit(const fat32_entry_t *entry)
{
    if (!text_same(entry->name, ".") && !text_same(entry->name, "..") && measure_count < 64)
        measure_entries[measure_count++] = *entry;
}

static void measure(const char *path, int depth, uint32_t *bytes, unsigned *files, unsigned *folders)
{
    fat32_entry_t entries[64];
    measure_entries = entries;
    measure_count = 0;
    if (app_api->list(path, measure_visit) != FAT32_OK)
        return;
    unsigned count = measure_count;
    for (unsigned i = 0; i < count; ++i)
    {
        if (!entries[i].directory)
        {
            *bytes += entries[i].size;
            ++*files;
            continue;
        }
        ++*folders;
        char child[PATH_CAPACITY];
        if (depth < MEASURE_DEPTH && path_child(child, path, entries[i].name))
            measure(child, depth + 1, bytes, files, folders);
    }
}

static void properties(int row)
{
    static char text[400];
    char path[PATH_CAPACITY];
    bool whole = row < 0 || is_parent(row);
    if (whole)
        text_copy(path, folder, sizeof(path));
    else if (!item_path(row, path))
        return;
    bool directory = whole || items[row].entry.directory;
    int kind = whole ? KIND_FOLDER : items[row].kind;
    char *out = text_append(text_append(text_append(text, "Name: "), text_same(path, "/") ? "Disk" : path_name(path)), "\n");
    out = text_append(text_append(text_append(out, "Path: "), path), "\n");
    out = text_append(text_append(text_append(out, "Type: "), file_kind_text(kind)), "\n");
    if (directory)
    {
        uint32_t bytes = 0;
        unsigned files = 0;
        unsigned folders = 0;
        measure(path, 0, &bytes, &files, &folders);
        out = text_append(text_append_size(text_append(out, "Size: "), bytes), "\n");
        out = text_append(text_append_number(text_append(out, "Contains: "), files), files == 1 ? " file, " : " files, ");
        out = text_append(text_append_number(out, folders), folders == 1 ? " folder\n" : " folders\n");
    }
    else
    {
        out = text_append(text_append_size(text_append(out, "Size: "), items[row].entry.size), "\n");
        if (kind == KIND_LINK)
        {
            gui_link_t link;
            if (link_read(path, &link))
                out = text_append(text_append(text_append(out, "Target: "), link.target), "\n");
        }
        else if (kind == KIND_PROGRAM)
        {
            app_info_t info;
            bool runs = gui_program_info(path, &info);
            out = text_append(text_append(text_append(out, "Program: "), info.name), "\n");
            out = text_append(out, runs ? "Starts on the desktop.\n" : "Runs only in text mode.\n");
        }
    }
    gui_alert("Properties", text);
}

/* Menus */

static void start_search(void)
{
    if (view.search.w)
    {
        search_focus = true;
        gui_refresh_rect(&view.bar);
        return;
    }
    char text[sizeof(search_text)];
    text_copy(text, searching ? search_text : "", sizeof(text));
    if (!gui_prompt("Search", "Find names that contain:", text, sizeof(text)) || !text[0])
        return;
    text_copy(search_text, text, sizeof(search_text));
    searching = true;
    load(0);
    update_title();
}

/* Runs zip or unzip and waits for it; the words are quoted */
static bool run_tool(const char *program, const char *const *words, unsigned count)
{
    static char line[1024];
    char *out = text_append(line, program);
    for (unsigned i = 0; i < count; ++i)
    {
        if ((unsigned)(out - line) + text_length(words[i]) + 4 >= sizeof(line))
            return false;
        out = text_append(text_append(text_append(out, " \""), words[i]), "\"");
    }
    int32_t pid = app_api->spawn(program, line, 0);
    if (pid < 0)
        return false;
    int32_t code = -1;
    (void)app_api->wait(pid, &code);
    return code == 0;
}

static bool is_zip(int row)
{
    const char *name = items[row].entry.name;
    unsigned n = text_length(name);
    return !items[row].entry.directory && n > 4 && text_same_nocase(name + n - 4, ".ZIP");
}

static void compress_selection(int row)
{
    static char paths[16][PATH_CAPACITY];
    const char *words[17];
    unsigned count = 0;
    char archive[PATH_CAPACITY];
    char wanted[NAME_CAPACITY];
    char name[NAME_CAPACITY];
    text_copy(wanted, selected_count() == 1 ? items[row].entry.name : "Archive", sizeof(wanted) - 4);
    if (selected_count() == 1 && !items[row].entry.directory)
    {
        char *dot = 0;
        for (char *c = wanted + 1; *c; ++c)
            if (*c == '.')
                dot = c;
        if (dot)
            *dot = '\0';
    }
    text_append(wanted + text_length(wanted), ".zip");
    if (!file_free_long_name(folder, wanted, name) || !path_child(archive, folder, name))
        return;
    words[count++] = archive;
    for (int i = 0; i < item_count && count < 17; ++i)
        if (items[i].selected && !is_parent(i) && item_path(i, paths[count - 1]))
        {
            words[count] = paths[count - 1];
            ++count;
        }
    set_error("Compressing...");
    gui_refresh();
    bool ok = run_tool("/BIN/ZIP.BIN", words, count);
    gui_notify_files(folder);
    load(name);
    set_error(ok ? "Compressed." : "The ZIP archive could not be made (8 MiB at most).");
}

static void extract_row(int row)
{
    char archive[PATH_CAPACITY];
    char wanted[NAME_CAPACITY];
    char name[NAME_CAPACITY];
    char target[PATH_CAPACITY];
    if (!item_path(row, archive))
        return;
    text_copy(wanted, items[row].entry.name, sizeof(wanted));
    wanted[text_length(wanted) - 4] = '\0';
    if (!file_free_long_name(folder, wanted, name) || !path_child(target, folder, name))
        return;
    const char *words[2] = {archive, target};
    set_error("Extracting...");
    gui_refresh();
    bool ok = run_tool("/BIN/UNZIP.BIN", words, 2);
    gui_notify_files(folder);
    load(name);
    set_error(ok ? "Extracted." : "Some files could not be extracted.");
}

static void item_menu(int row, int x, int y)
{
    if (!items[row].selected)
        select_only(row);
    const item_t *item = &items[row];
    bool single = selected_count() == 1;
    bool directory = item->entry.directory;
    bool program = item->kind == KIND_PROGRAM;
    /* The second way to open a file is the program that Open does not use (Setup's Programs page). */
    bool picture = item->kind == KIND_IMAGE;
    bool text = item->kind == KIND_TEXT;
    bool paint = picture && !gui_settings.pictures_in_paint;
    bool notepad = text ? gui_settings.text_in_viewer : !picture && !gui_settings.others_in_notepad;
    const char *other = paint ? GUI_PAINT : notepad ? GUI_NOTEPAD : GUI_VIEWER;
    const char *other_label = paint ? "Edit in Paint" : notepad ? "Edit in Notepad" : "Open with Viewer";
    gui_menu_item_t entries[] = {
        {"Open", 0},
        {"Open in new window", directory ? 0 : MENU_DISABLED},
        {other_label, directory || program ? MENU_DISABLED : 0},
        {"Cut", MENU_SEPARATOR},
        {"Copy", 0},
        {"Paste into folder", directory && single ? 0 : MENU_DISABLED},
        {"Rename", MENU_SEPARATOR | (single ? 0 : MENU_DISABLED)},
        {"Delete", 0},
        {"Desktop shortcut", MENU_SEPARATOR},
        {"Add to Start menu", 0},
        {"Pin to taskbar", program ? 0 : MENU_DISABLED},
        {"Use as wallpaper", item->kind == KIND_IMAGE && single ? 0 : MENU_DISABLED},
        {"Add to places", directory && single ? 0 : MENU_DISABLED},
        {"Properties", MENU_SEPARATOR | (single ? 0 : MENU_DISABLED)},
        {"Compress to ZIP", MENU_SEPARATOR},
        {"Extract here", single && is_zip(row) ? 0 : MENU_DISABLED},
        {"Restore from Trash", path_inside(folder, TRASH_FOLDER) && !searching ? 0 : MENU_DISABLED},
        {"Delete for good", 0},
    };
    char path[PATH_CAPACITY];
    switch (gui_menu(x, y, entries, sizeof(entries) / sizeof(entries[0])))
    {
    case 0:
        open_selected();
        break;
    case 1:
        open_row(row, true);
        break;
    case 2:
        if (item_path(row, path))
        {
            int32_t result = gui_launch(other, path);
            if (result < 0)
                set_error(gui_error_text(result));
        }
        break;
    case 3:
        copy_selection(true);
        break;
    case 4:
        copy_selection(false);
        break;
    case 5:
        if (item_path(row, path))
            paste_into(path);
        break;
    case 6:
        rename_row(row);
        break;
    case 7:
        delete_selection(false);
        break;
    case 8:
        shortcut_on_desktop();
        break;
    case 9:
        add_to_start();
        break;
    case 10:
        pin_selection();
        break;
    case 11:
        use_as_wallpaper(row);
        break;
    case 12:
        if (item_path(row, path))
            add_to_places(path);
        break;
    case 13:
        properties(row);
        break;
    case 14:
        compress_selection(row);
        break;
    case 15:
        extract_row(row);
        break;
    case 16:
        restore_selection();
        break;
    case 17:
        delete_selection(true);
        break;
    default:
        break;
    }
}

static void sort_by(int key)
{
    if (sort_key == key)
        sort_reverse = !sort_reverse;
    else
    {
        sort_key = key;
        sort_reverse = false;
    }
    options_save();
    load(0);
}

static void options_changed(bool sorted)
{
    options_save();
    layout();
    reveal_row(cursor);
    if (sorted)
        load(0);
    else
        gui_refresh();
}

/* Columns: the left edge of the size or type column sets its width when dragged; the name
   column keeps its least width. */
static int divider_at(int x, int y)
{
    if (y < view.top || y >= view.list.y)
        return 0;
    if (view.type && x >= view.type_x - DIVIDER_GRAB && x <= view.type_x + DIVIDER_GRAB)
        return 2;
    if (view.size && x >= view.size_x - DIVIDER_GRAB && x <= view.size_x + DIVIDER_GRAB)
        return 1;
    return 0;
}

static void drag_divider(int x)
{
    int width;
    if (column_grab == 2)
    {
        int room = view.list.w - NAME_WIDE - (view.size ? view.size_w : 0);
        width = clamp_int(view.list.x + view.list.w - x, TYPE_LEAST, room < TYPE_MOST ? room : TYPE_MOST);
        if (width == view.type_w)
            return;
        options.type_width = width;
    }
    else
    {
        int room = view.list.w - (view.type ? NAME_WIDE + view.type_w : NAME_NARROW);
        width = clamp_int(view.type_x - x, SIZE_LEAST, room < SIZE_MOST ? room : SIZE_MOST);
        if (width == view.size_w)
            return;
        options.size_width = width;
    }
    layout();
    gui_refresh();
}

static void folder_menu(int x, int y)
{
    gui_menu_item_t entries[] = {
        {"Paste", 0},
        {"New folder", MENU_SEPARATOR},
        {"New text file", 0},
        {"Sort by name", MENU_SEPARATOR | (sort_key == SORT_NAME ? MENU_CHECKED : 0)},
        {"Sort by size", sort_key == SORT_SIZE ? MENU_CHECKED : 0},
        {"Sort by type", sort_key == SORT_TYPE ? MENU_CHECKED : 0},
        {"View as icons", options.icons ? MENU_CHECKED : 0},
        {"Select all", MENU_SEPARATOR},
        {"Refresh", 0},
        {"Add to places", MENU_SEPARATOR},
        {"Properties", 0},
        {"Search...", MENU_SEPARATOR},
        {"Empty Trash", text_same_nocase(folder, TRASH_FOLDER) ? 0 : MENU_DISABLED},
        {"Undo\tCtrl+Z", MENU_SEPARATOR | (undo_step_count ? 0 : MENU_DISABLED)},
    };
    int choice = gui_menu(x, y, entries, sizeof(entries) / sizeof(entries[0]));
    switch (choice)
    {
    case 0:
        paste_into(folder);
        break;
    case 1:
        create(true);
        break;
    case 2:
        create(false);
        break;
    case 3:
    case 4:
    case 5:
        sort_key = choice - 3;
        sort_reverse = false;
        options_save();
        load(0);
        break;
    case 6:
        options.icons = !options.icons;
        options_changed(false);
        break;
    case 7:
        for (int i = 0; i < item_count; ++i)
            items[i].selected = !is_parent(i);
        refresh_list();
        break;
    case 8:
        load(0);
        break;
    case 9:
        add_to_places(folder);
        break;
    case 10:
        properties(-1);
        break;
    case 11:
        start_search();
        break;
    case 12:
        empty_trash();
        break;
    default:
        break;
    case 13:
        undo_last();
        break;
    }
}

static void place_menu(int index, int x, int y)
{
    place_t *place = &places[index];
    gui_menu_item_t entries[] = {
        {"Open", 0},
        {"Open in new window", 0},
        {"Rename", MENU_SEPARATOR | (place->fixed ? MENU_DISABLED : 0)},
        {"Remove from places", place->fixed ? MENU_DISABLED : 0},
        {"Move up", MENU_SEPARATOR | (index > 0 && !places[index - 1].fixed && !place->fixed ? 0 : MENU_DISABLED)},
        {"Move down", index + 1 < place_count && !place->fixed ? 0 : MENU_DISABLED},
    };
    int choice = gui_menu(x, y, entries, sizeof(entries) / sizeof(entries[0]));
    if (choice == 0)
        go(place->path, 0, true);
    else if (choice == 1)
    {
        int32_t result = gui_launch(GUI_FILES, place->path);
        if (result < 0)
            set_error(gui_error_text(result));
    }
    else if (choice == 2)
    {
        char name[24];
        text_copy(name, place->name, sizeof(name));
        if (gui_prompt("Rename place", "Name:", name, sizeof(name)) && name[0])
        {
            for (char *c = name; *c; ++c)
                if (*c == '=')
                    *c = '-';
            text_copy(place->name, name, sizeof(place->name));
            places_save();
        }
    }
    else if (choice == 3)
    {
        for (int i = index; i + 1 < place_count; ++i)
            places[i] = places[i + 1];
        --place_count;
        places_save();
    }
    else if (choice == 4 || choice == 5)
    {
        int other = choice == 4 ? index - 1 : index + 1;
        place_t swap = places[index];
        places[index] = places[other];
        places[other] = swap;
        places_save();
    }
    gui_refresh();
}

static void context(int x, int y)
{
    if (editing)
        return;
    int place = place_at(x, y);
    if (place >= 0)
    {
        place_menu(place, x, y);
        return;
    }
    if (y >= view.top && y < view.list.y && x >= view.list.x)
    {
        gui_menu_item_t entries[] = {
            {"Sort by name", sort_key == SORT_NAME ? MENU_CHECKED : 0},
            {"Sort by size", sort_key == SORT_SIZE ? MENU_CHECKED : 0},
            {"Sort by type", sort_key == SORT_TYPE ? MENU_CHECKED : 0},
            {"Reverse order", MENU_SEPARATOR | (sort_reverse ? MENU_CHECKED : 0)},
            {"Folders first", options.folders_first ? MENU_CHECKED : 0},
            {"Size column", MENU_SEPARATOR | (options.icons ? MENU_DISABLED : 0) | (options.size_column ? MENU_CHECKED : 0)},
            {"Type column", (options.icons ? MENU_DISABLED : 0) | (options.type_column ? MENU_CHECKED : 0)},
            {"Default columns", options.icons ? MENU_DISABLED : 0},
            {"View as icons", MENU_SEPARATOR | (options.icons ? MENU_CHECKED : 0)},
        };
        int choice = gui_menu(x, y, entries, sizeof(entries) / sizeof(entries[0]));
        if (choice >= 0 && choice < 3)
            sort_key = choice;
        else if (choice == 3)
            sort_reverse = !sort_reverse;
        else if (choice == 4)
            options.folders_first = !options.folders_first;
        else if (choice == 5)
            options.size_column = !options.size_column;
        else if (choice == 6)
            options.type_column = !options.type_column;
        else if (choice == 7)
        {
            options_t kept = options;
            options = default_options;
            options.folders_first = kept.folders_first;
            options.icons = kept.icons;
        }
        else if (choice == 8)
            options.icons = !options.icons;
        if (choice >= 0)
            options_changed(choice <= 4);
        return;
    }
    int row = row_at(x, y);
    if (row >= 0 && !is_parent(row))
        item_menu(row, x, y);
    else if (y >= view.list.y && x >= view.list.x)
        folder_menu(x, y);
}

/* Drawing */

/* Round buttons on the glass with a smooth arrow (dx, dy: where it points), lit under the pointer */
static void draw_tool_button(const rect_t *area, int dx, int dy, bool enabled, bool lit)
{
    if (lit && enabled && !gfx_lens(area->x, area->y, area->w, area->h, area->h / 2, theme->text, 24u, 0))
        gfx_soft_round(area->x, area->y, area->w, area->h, area->h / 2, theme->text, 24);
    uint32_t ink = enabled ? theme->text : theme->muted;
    int cx = area->x * 16 + area->w * 8, cy = area->y * 16 + area->h * 8;
    int tip_x = cx + dx * 72, tip_y = cy + dy * 72;
    int back_x = cx - dx * 72, back_y = cy - dy * 72;
    gfx_soft_line(back_x, back_y, tip_x, tip_y, 26, ink, 255);
    /* the two sides of the head */
    gfx_soft_line(tip_x, tip_y, tip_x - dx * 64 - dy * 64, tip_y - dy * 64 + dx * 64, 26, ink, 255);
    gfx_soft_line(tip_x, tip_y, tip_x - dx * 64 + dy * 64, tip_y - dy * 64 - dx * 64, 26, ink, 255);
}

/* The end of a long path stays readable. */
static const char *path_tail(const char *path, int room)
{
    while (*path && gfx_text_width(path) > room)
        ++path;
    return path;
}

/* The folder's path as parts with › between them; the first ones give way to … when the
   field is too short. Each part is remembered for a click. */
static void paint_crumbs(const rect_t *field)
{
    static const char separator[] = " \xE2\x80\xBA ", ellipsis[] = "\xE2\x80\xA6 \xE2\x80\xBA ";
    unsigned starts[CRUMB_LIMIT], ends[CRUMB_LIMIT];
    int count = 0;
    starts[count] = 0;
    ends[count++] = 1; /* the disk */
    for (unsigned i = 1; folder[i] && count < CRUMB_LIMIT;)
    {
        unsigned end = i;
        while (folder[end] && folder[end] != '/')
            ++end;
        starts[count] = i;
        ends[count++] = end;
        i = folder[end] ? end + 1 : end;
    }
    char names[CRUMB_LIMIT][NAME_CAPACITY];
    int widths[CRUMB_LIMIT], total = 0;
    int plain = gfx_font(GFX_FONT_BOLD); /* the font in use, given back after each bold part */
    (void)gfx_font(plain);
    for (int i = 0; i < count; ++i)
    {
        if (i == 0)
            text_copy(names[0], tr("Disk"), sizeof(names[0]));
        else
        {
            unsigned n = ends[i] - starts[i];
            n = n < NAME_CAPACITY - 1 ? n : NAME_CAPACITY - 1;
            for (unsigned k = 0; k < n; ++k)
                names[i][k] = folder[starts[i] + k];
            names[i][n] = '\0';
        }
        if (i == count - 1)
            (void)gfx_font(GFX_FONT_BOLD);
        widths[i] = gfx_text_width(names[i]);
        if (i == count - 1)
            (void)gfx_font(plain);
        total += widths[i] + (i ? gfx_text_width(separator) : 0);
    }
    int room = field->w - 20, first = 0;
    while (first < count - 1 && total > room)
    {
        total -= widths[first] + gfx_text_width(separator);
        if (first == 0)
            total += gfx_text_width(ellipsis) - gfx_text_width(separator);
        ++first;
    }
    int x = field->x + 10, y = field->y + (field->h - FONT_HEIGHT) / 2;
    crumb_count = 0;
    if (first)
        x = gfx_text(x, y, ellipsis, theme->muted);
    for (int i = first; i < count; ++i)
    {
        if (i > first)
            x = gfx_text(x, y, separator, theme->muted);
        bool last = i == count - 1, lit = hot == HOT_CRUMB + crumb_count;
        if (lit && !last)
            gfx_soft_round(x - 4, field->y + 2, widths[i] + 8, field->h - 4, (field->h - 4) / 2, theme->text, 26);
        if (last)
            (void)gfx_font(GFX_FONT_BOLD);
        int end = gfx_text_fit(x, y, names[i], field->x + field->w - 10 - x, theme->text);
        if (last)
            (void)gfx_font(plain);
        crumbs[crumb_count].area = (rect_t){x - 4, field->y, end - x + 8, field->h};
        crumbs[crumb_count++].length = ends[i] > 1 || i ? ends[i] : 1;
        x = end;
    }
}

static int crumb_at(int x, int y)
{
    for (int i = 0; i < crumb_count; ++i)
        if (rect_contains(&crumbs[i].area, x, y))
            return i;
    return -1;
}

/* The search field: a magnifier, the words or a hint, a caret with the focus and an x */
static void paint_search(void)
{
    rect_t f = view.search;
    gfx_soft_round(f.x, f.y, f.w, f.h, f.h / 2, search_focus ? theme->field : theme->text, search_focus ? 255u : 16u);
    if (search_focus)
        gfx_soft_edge(f.x, f.y, f.w, f.h, f.h / 2, theme->accent, 255);
    int cx = f.x + 12, cy = f.y + f.h / 2 - 1;
    uint32_t ink = search_text[0] || search_focus ? theme->text : theme->muted;
    gfx_soft_edge(cx - 5, cy - 5, 10, 10, 5, ink, 255);
    gfx_soft_edge(cx - 4, cy - 4, 8, 8, 4, ink, 255);
    gfx_soft_line((cx + 3) * 16, (cy + 3) * 16, (cx + 6) * 16, (cy + 6) * 16, 24, ink, 255);
    int tx = f.x + 22, room = f.w - 22 - (search_text[0] ? 22 : 8), y = f.y + (f.h - FONT_HEIGHT) / 2;
    if (search_text[0])
    {
        const char *shown = path_tail(search_text, room - 4);
        int end = gfx_text(tx, y, shown, theme->text);
        if (search_focus)
            gfx_fill(end + 1, f.y + 3, 2, f.h - 6, theme->text);
        /* the x clears it */
        int xx = f.x + f.w - 14, xy = f.y + f.h / 2;
        if (hot == HOT_CLEAR)
            gfx_soft_round(xx - 8, xy - 8, 16, 16, 8, theme->text, 30);
        gfx_soft_line((xx - 4) * 16, (xy - 4) * 16, (xx + 4) * 16, (xy + 4) * 16, 20, theme->muted, 255);
        gfx_soft_line((xx + 4) * 16, (xy - 4) * 16, (xx - 4) * 16, (xy + 4) * 16, 20, theme->muted, 255);
    }
    else
    {
        if (search_focus)
            gfx_fill(tx - 1, f.y + 3, 2, f.h - 6, theme->text);
        gfx_text_fit(tx + 2, y, tr("Search"), room, theme->muted);
    }
}

static bool over_clear(int x, int y)
{
    return view.search.w && search_text[0] && x >= view.search.x + view.search.w - 24 &&
           rect_contains(&view.search, x, y);
}

static void paint_toolbar(void)
{
    gfx_glass(view.bar.x, view.bar.y, view.bar.w, view.bar.h, view.bar.h / 2);
    draw_tool_button(&view.back, -1, 0, back_count > 0, hot == HOT_BACK);
    draw_tool_button(&view.forward, 1, 0, forward_count > 0, hot == HOT_FORWARD);
    draw_tool_button(&view.up, 0, -1, folder[1] != '\0', hot == HOT_UP);
    rect_t field = view.address;
    if (editing)
    {
        const char *shown = path_tail(address, field.w - 20);
        gfx_soft_round(field.x, field.y, field.w, field.h, field.h / 2, theme->field, 255);
        gfx_soft_edge(field.x, field.y, field.w, field.h, field.h / 2, theme->accent, 255);
        int end = gfx_text(field.x + 10, field.y + (field.h - FONT_HEIGHT) / 2, shown, theme->text);
        gfx_fill(end + 1, field.y + 3, 2, field.h - 6, theme->text);
    }
    else
    {
        gfx_soft_round(field.x, field.y, field.w, field.h, field.h / 2, theme->text, 16);
        paint_crumbs(&field);
    }
    if (view.search.w)
        paint_search();
    /* the view button: the other view's sign */
    rect_t t = view.toggle;
    if (hot == HOT_TOGGLE && !gfx_lens(t.x, t.y, t.w, t.h, t.h / 2, theme->text, 24u, 0))
        gfx_soft_round(t.x, t.y, t.w, t.h, t.h / 2, theme->text, 24);
    int cx = t.x + t.w / 2, cy = t.y + t.h / 2;
    if (options.icons)
        for (int i = -1; i <= 1; ++i)
        {
            gfx_soft_round(cx - 7, cy + i * 5 - 1, 3, 3, 1, theme->text, 255);
            gfx_soft_round(cx - 2, cy + i * 5 - 1, 10, 3, 1, theme->text, 255);
        }
    else
        for (int i = 0; i < 4; ++i)
            gfx_soft_round(cx - 7 + (i & 1) * 8, cy - 7 + (i >> 1) * 8, 6, 6, 2, theme->text, 255);
}

static void paint_sidebar(void)
{
    if (!view.sidebar)
        return;
    rect_t card = view.card;
    gfx_glass(card.x, card.y, card.w, card.h, 14);
    gfx_text(card.x + 12, card.y + 6, "Places", theme->muted);
    for (int i = 0; i < place_count; ++i)
    {
        rect_t area = place_rect(i);
        if (area.y + area.h > card.y + card.h - 4)
            break;
        bool current = text_same_nocase(places[i].path, folder);
        if (current)
            gfx_soft_round(area.x, area.y, area.w, area.h, 8, theme->accent, 60);
        if (i == drop_place)
            gfx_soft_edge(area.x, area.y, area.w, area.h, 8, theme->accent, 255);
        gfx_file_icon(area.x + 8, area.y + 3, KIND_FOLDER, true);
        gfx_text_fit(area.x + 30, area.y + 3, places[i].name, area.w - 36, theme->text);
    }
}

/* The icon view has no columns; its header keeps the three ways of sorting side by side. */
static int sort_label_x(int key)
{
    return view.list.x + 30 + key * SORT_LABEL_STEP;
}

static int sort_label_at(int x)
{
    for (int key = SORT_NAME; key <= SORT_TYPE; ++key)
        if (x >= sort_label_x(key) - 8 && x < sort_label_x(key) + SORT_LABEL_STEP - 16)
            return key;
    return -1;
}

static void paint_header(void)
{
    int y = view.top;
    gfx_fill(view.list.x, y, gui_width() - view.list.x, HEADER_HEIGHT - 1, theme->field);
    gfx_fill(view.list.x, view.list.y - 1, gui_width() - view.list.x, 1, theme->line);
    const char *arrow = sort_reverse ? "\x1F" : "\x1E";
    if (options.icons)
    {
        static const char *const labels[] = {"Name", "Size", "Type"};
        for (int key = SORT_NAME; key <= SORT_TYPE; ++key)
        {
            int x = gfx_text(sort_label_x(key), y + 3, labels[key], sort_key == key ? theme->text : theme->muted);
            if (sort_key == key)
                gfx_text(x + FONT_WIDTH, y + 3, arrow, theme->text);
        }
        return;
    }
    gfx_text(view.list.x + 30, y + 3, "Name", theme->muted);
    if (sort_key == SORT_NAME)
        gfx_text(view.list.x + 30 + 5 * FONT_WIDTH, y + 3, arrow, theme->muted);
    if (view.size)
    {
        gfx_text(view.size_x + view.size_w - 12 - gfx_text_width("Size"), y + 3, "Size", theme->muted);
        if (sort_key == SORT_SIZE)
            gfx_text(view.size_x + 4, y + 3, arrow, theme->muted);
        gfx_fill(view.size_x, y + 3, 1, HEADER_HEIGHT - 6, theme->line);
    }
    if (view.type)
    {
        gfx_text(view.type_x + 10, y + 3, "Type", theme->muted);
        if (sort_key == SORT_TYPE)
            gfx_text(view.type_x + 10 + 5 * FONT_WIDTH, y + 3, arrow, theme->muted);
        gfx_fill(view.type_x, y + 3, 1, HEADER_HEIGHT - 6, theme->line);
    }
}

static void paint_row(int row)
{
    rect_t area = row_rect(row);
    if (!gfx_visible(&area))
        return;
    const item_t *item = &items[row];
    bool chosen = item->selected;
    uint32_t back = chosen ? (focused ? theme->accent : theme->line) : theme->field;
    if (row == drop_row)
        back = theme->accent_hover;
    gfx_fill(area.x, area.y, area.w, area.h, theme->field);
    if (back != theme->field)
        gfx_soft_round(area.x + 2, area.y, area.w - 4, area.h, 7, back, 255);
    if (row == cursor && focused && !chosen)
        gfx_soft_edge(area.x + 2, area.y, area.w - 4, area.h, 7, theme->line, 255);
    uint32_t text = chosen && focused ? theme->on_accent : theme->text;
    uint32_t muted = chosen && focused ? theme->on_accent : theme->muted;
    if (item->kind == KIND_PROGRAM)
    {
        char path[PATH_CAPACITY];
        bool runs = false;
        const app_info_t *info = item_path(row, path) ? program_icon(path, &runs) : gui_default_icon();
        gfx_icon_small(area.x + 8, area.y + 2, info, !runs);
    }
    else
        gfx_file_icon(area.x + 8, area.y + 2, item->kind, true);
    gfx_text_fit(area.x + 30, area.y + 2, item->entry.name, view.size_x - area.x - 36, text);
    if (view.size && !item->entry.directory)
    {
        char size[24];
        text_append_size(size, item->entry.size);
        int width = gfx_text_width(size);
        gfx_text(view.size_x + view.size_w - 12 - width, area.y + 2, size, muted);
    }
    if (view.type && !is_parent(row))
        gfx_text_fit(view.type_x + 10, area.y + 2, file_kind_text(item->kind), view.type_w - 16, muted);
}

/* Small copies of BMP pictures for the icon view. They live in shared memory made at the first
   one (the program's own memory has no room); a cell asks for one, and the tick makes them a
   few at a time, so a folder of large pictures opens at once and fills in. */
typedef struct
{
    char path[PATH_CAPACITY];
    uint32_t size, modified;
    uint8_t state; /* THUMB_WAITING, THUMB_READY, THUMB_NONE */
    uint8_t w, h;
} thumb_t;

enum
{
    THUMB_WAITING,
    THUMB_READY,
    THUMB_NONE
};

static thumb_t thumbs[THUMB_LIMIT];
static unsigned thumb_count, thumb_next;
static uint32_t *thumb_pixels;
static bool thumb_failed;

static bool picture_name(const char *name)
{
    static const char *const kinds[] = {".BMP", ".PNG", ".JPG", ".JPEG", ".GIF", ".WEBP"};
    unsigned length = text_length(name);
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i)
    {
        unsigned size = text_length(kinds[i]);
        if (length > size && text_same_nocase(name + length - size, kinds[i]))
            return true;
    }
    return false;
}

/* A thumbnail of a PNG, JPEG, GIF or WebP picture: the whole picture is decoded, then made
   small; false when it cannot be */
static bool decoded_thumbnail(thumb_t *thumb, uint32_t *target)
{
    gui_image_t picture;
    if (image_load(thumb->path, &picture))
        return false;
    int w = picture.width, h = picture.height;
    int tw = THUMB_W, th = (int)((int64_t)h * THUMB_W / w);
    if (th > THUMB_H)
    {
        th = THUMB_H;
        tw = (int)((int64_t)w * THUMB_H / h);
    }
    tw = tw < 1 ? 1 : tw > w ? w : tw;
    th = th < 1 ? 1 : th > h ? h : th;
    image_scale(&picture, target, tw, th, tw);
    image_free(&picture);
    thumb->w = (uint8_t)tw;
    thumb->h = (uint8_t)th;
    thumb->state = THUMB_READY;
    return true;
}

static const thumb_t *thumb_for(int row)
{
    const item_t *item = &items[row];
    char path[PATH_CAPACITY];
    if (thumb_failed || item->kind != KIND_IMAGE || !picture_name(item->entry.name) || !item_path(row, path))
        return 0;
    for (unsigned i = 0; i < thumb_count; ++i)
        if (thumbs[i].size == item->entry.size && thumbs[i].modified == item->entry.modified &&
            text_same(thumbs[i].path, path))
            return &thumbs[i];
    if (!thumb_pixels)
    {
        uintptr_t address = 0;
        if (app_api->shm_create(THUMB_LIMIT * THUMB_W * THUMB_H * 4u, 0, &address) < 0)
        {
            thumb_failed = true;
            return 0;
        }
        thumb_pixels = (uint32_t *)address;
    }
    /* when all are taken the oldest goes */
    unsigned index = thumb_count < THUMB_LIMIT ? thumb_count++ : thumb_next++ % THUMB_LIMIT;
    thumb_t *thumb = &thumbs[index];
    text_copy(thumb->path, path, sizeof(thumb->path));
    thumb->size = item->entry.size;
    thumb->modified = item->entry.modified;
    thumb->state = THUMB_WAITING;
    return thumb;
}

static void make_thumbnails(void)
{
    uint32_t start = app_api->milliseconds();
    bool made = false;
    for (unsigned i = 0; i < thumb_count && app_api->milliseconds() - start < THUMB_BUDGET_MS; ++i)
    {
        thumb_t *thumb = &thumbs[i];
        if (thumb->state != THUMB_WAITING)
            continue;
        /* the size from the BMP header, so the picture keeps its shape */
        uint8_t header[26];
        uint32_t count = 0;
        thumb->state = THUMB_NONE;
        made = true;
        if (app_api->read_at(thumb->path, 0, header, sizeof(header), &count) != FAT32_OK || count < 4)
            continue;
        if (header[0] != 'B' || header[1] != 'M' || count != sizeof(header))
        {
            (void)decoded_thumbnail(thumb, thumb_pixels + i * THUMB_W * THUMB_H);
            continue;
        }
        int32_t w = (int32_t)((uint32_t)header[18] | (uint32_t)header[19] << 8 | (uint32_t)header[20] << 16 | (uint32_t)header[21] << 24);
        int32_t h = (int32_t)((uint32_t)header[22] | (uint32_t)header[23] << 8 | (uint32_t)header[24] << 16 | (uint32_t)header[25] << 24);
        h = h < 0 ? -h : h;
        if (w <= 0 || h <= 0)
            continue;
        int tw = THUMB_W, th = (int)((int64_t)h * THUMB_W / w);
        if (th > THUMB_H)
        {
            th = THUMB_H;
            tw = (int)((int64_t)w * THUMB_H / h);
        }
        tw = tw < 1 ? 1 : tw > w ? (int)w : tw;
        th = th < 1 ? 1 : th > h ? (int)h : th;
        uint32_t *target = thumb_pixels + i * THUMB_W * THUMB_H;
        if (image_thumbnail(thumb->path, target, tw, th, tw))
        {
            thumb->w = (uint8_t)tw;
            thumb->h = (uint8_t)th;
            thumb->state = THUMB_READY;
        }
    }
    if (made && options.icons)
        refresh_list();
}

static void paint_cell(int row)
{
    rect_t area = row_rect(row);
    if (!gfx_visible(&area))
        return;
    const item_t *item = &items[row];
    rect_t box = {area.x + 3, area.y + 3, area.w - 6, area.h - 6};
    if (row == drop_row)
    {
        gfx_soft_round(box.x, box.y, box.w, box.h, 10, theme->accent_hover, 96);
        gfx_soft_edge(box.x, box.y, box.w, box.h, 10, theme->accent_hover, 255);
    }
    else if (item->selected)
    {
        uint32_t tint = focused ? theme->accent : theme->muted;
        gfx_soft_round(box.x, box.y, box.w, box.h, 10, tint, 48);
        gfx_soft_edge(box.x, box.y, box.w, box.h, 10, tint, 255);
    }
    else if (row == cursor && focused)
        gfx_soft_edge(box.x, box.y, box.w, box.h, 10, theme->line, 255);
    int icon_x = area.x + (area.w - 32) / 2;
    int icon_y = area.y + 8;
    const thumb_t *thumb = thumb_for(row);
    if (thumb && thumb->state == THUMB_READY)
    {
        int tx = area.x + (area.w - thumb->w) / 2, ty = area.y + 6 + (THUMB_H - thumb->h) / 2;
        gfx_soft_shadow(tx, ty + 1, thumb->w, thumb->h, 3, 4, 60);
        gfx_blit(tx, ty, thumb_pixels + (thumb - thumbs) * THUMB_W * THUMB_H, thumb->w, thumb->h, thumb->w);
        gfx_soft_edge(tx, ty, thumb->w, thumb->h, 2, theme->line, 200);
    }
    else if (item->kind == KIND_PROGRAM)
    {
        char path[PATH_CAPACITY];
        bool runs = false;
        const app_info_t *info = item_path(row, path) ? program_icon(path, &runs) : gui_default_icon();
        gfx_icon(icon_x, icon_y, info, !runs);
    }
    else
        gfx_file_icon(icon_x, icon_y, item->kind, false);
    int room = area.w - 10;
    int width = gfx_text_width(item->entry.name);
    width = width < room ? width : room;
    gfx_text_fit(area.x + (area.w - width) / 2, icon_y + 38, item->entry.name, room, theme->text);
}

/* The rectangle between the corners, in list coordinates with the scrolled lines counted. */
static rect_t band_area(void)
{
    int left = band_x < band_to_x ? band_x : band_to_x;
    int upper = band_y < band_to_y ? band_y : band_to_y;
    int right = band_x < band_to_x ? band_to_x : band_x;
    int lower = band_y < band_to_y ? band_to_y : band_y;
    return (rect_t){left, upper, right - left + 1, lower - upper + 1};
}

/* The part of it on the screen. */
static rect_t band_rect(void)
{
    rect_t band = band_area();
    band.x += view.list.x;
    band.y += view.list.y - scroll.first * CELL_HEIGHT;
    return rect_intersection(&band, &view.list);
}

static void paint_status(void)
{
    rect_t pill = view.status;
    gfx_glass(pill.x, pill.y, pill.w, pill.h, pill.h / 2);
    int x = pill.x + 12, y = pill.y + (pill.h - FONT_HEIGHT) / 2, width = pill.w - 24;
    char text[96];
    if (error[0])
    {
        gfx_text_fit(x, y, error, width, theme->error);
        return;
    }
    int total = item_count - (folder[1] && !searching ? 1 : 0); /* .. is no item; results have none */
    unsigned count = selected_count();
    char *out = text_append(text_append_number(text, (uint32_t)total), total == 1 ? " item" : " items");
    if (count)
    {
        uint32_t bytes = 0;
        for (int i = 0; i < item_count; ++i)
            if (items[i].selected && !items[i].entry.directory)
                bytes += items[i].entry.size;
        out = text_append(text_append_number(text_append(out, ", "), count), " selected");
        if (bytes)
            text_append_size(text_append(out, ", "), bytes);
    }
    if (truncated)
        text_append(out, " (the first 256 are shown)");
    gfx_text_fit(x, y, text, width, theme->muted);
}

static void paint(void)
{
    layout();
    /* What floats is drawn last, on glass over the rest */
    rect_t clip = gfx_get_clip();
    gfx_fill(clip.x, clip.y, clip.w, clip.h, theme->field);
    paint_header();
    if (options.icons)
    {
        for (int row = scroll.first * view.columns;
             row < (scroll.first + scroll.visible) * view.columns && row < item_count; ++row)
            paint_cell(row);
        rect_t band = band_rect();
        if (banding && band.w > 0 && band.h > 0)
        {
            gfx_blend(band.x, band.y, band.w, band.h, theme->accent, 40);
            gfx_frame(band.x, band.y, band.w, band.h, theme->accent);
        }
    }
    else
        for (int row = scroll.first; row < scroll.first + scroll.visible && row < item_count; ++row)
            paint_row(row);
    scroll_draw(&scroll, view.scroll_x, view.list.y, view.list.h);
    paint_sidebar();
    paint_toolbar();
    paint_status();
}

/* Mouse */

static void finish_editing(bool accept)
{
    if (!editing)
        return;
    editing = false;
    gui_refresh_rect(&view.bar);
    if (!accept)
        return;
    char path[PATH_CAPACITY];
    if (!path_normalize(folder, address, path))
    {
        set_error("The path is too long.");
        return;
    }
    bool directory = false;
    if (text_same(path, "/") || (file_exists(path, &directory) && directory))
        go(path, 0, true);
    else if (file_exists(path, 0))
    {
        /* A file: its folder opens with the file selected. */
        char parent[PATH_CAPACITY];
        text_copy(parent, path, sizeof(parent));
        path_parent(parent);
        go(parent, path_name(path), true);
    }
    else
        set_error("The path cannot be found.");
}

static void start_editing(void)
{
    editing = true;
    text_copy(address, folder, sizeof(address));
    gui_refresh_rect(&view.bar);
}

static void select_range(int from, int to)
{
    if (from > to)
    {
        int swap = from;
        from = to;
        to = swap;
    }
    for (int i = 0; i < item_count; ++i)
        items[i].selected = i >= from && i <= to && !is_parent(i);
}

/* The buttons of Files (back, forward, up, the places, the sort labels and headers) act when
   they are let go over the one they were pressed on: this names which one is at x, y */
enum
{
    PUSH_NONE,
    PUSH_BACK,
    PUSH_FORWARD,
    PUSH_UP,
    PUSH_SORT = 10,  /* + the sort */
    PUSH_PLACE = 100 /* + the place */
};
static int pushed = PUSH_NONE;

static int push_at(int x, int y)
{
    if (rect_contains(&view.bar, x, y))
        return rect_contains(&view.back, x, y)      ? PUSH_BACK
               : rect_contains(&view.forward, x, y) ? PUSH_FORWARD
               : rect_contains(&view.up, x, y)      ? PUSH_UP
                                                    : PUSH_NONE;
    int place = place_at(x, y);
    if (place >= 0)
        return PUSH_PLACE + place;
    if (y < view.list.y && options.icons)
        return sort_label_at(x) >= 0 ? PUSH_SORT + sort_label_at(x) : PUSH_NONE;
    if (y < view.list.y && x >= view.list.x && !divider_at(x, y))
        return PUSH_SORT + (view.type && x >= view.type_x ? SORT_TYPE : view.size && x >= view.size_x ? SORT_SIZE : SORT_NAME);
    return PUSH_NONE;
}

static void push(int which)
{
    if (which == PUSH_BACK)
        go_back();
    else if (which == PUSH_FORWARD)
        go_forward();
    else if (which == PUSH_UP)
        go_up();
    else if (which >= PUSH_PLACE)
        go(places[which - PUSH_PLACE].path, 0, true);
    else if (which >= PUSH_SORT)
        sort_by(which - PUSH_SORT);
}

/* The search field searches the folder and the ones below it; empty, it shows the folder */
static void run_search(void)
{
    search_due = 0;
    searching = search_text[0] != '\0';
    scroll.first = 0;
    load(0);
    update_title();
    gui_refresh_rect(&view.bar);
}

static void clear_search(void)
{
    bool was = searching;
    search_text[0] = '\0';
    search_due = 0;
    if (was)
        run_search();
    gui_refresh_rect(&view.bar);
}

static void press(int x, int y, bool twice)
{
    scroll.grab = -1;
    pressed_row = -1;
    banding = false;
    pushed = push_at(x, y);
    bool in_search = view.search.w && rect_contains(&view.search, x, y);
    if (search_focus && !in_search)
    {
        search_focus = false;
        gui_refresh_rect(&view.bar);
    }
    if (rect_contains(&view.bar, x, y))
    {
        if (rect_contains(&view.toggle, x, y))
        {
            finish_editing(false);
            options.icons = !options.icons;
            options_changed(false);
            return;
        }
        if (in_search)
        {
            finish_editing(false);
            if (over_clear(x, y))
                clear_search();
            search_focus = true;
            gui_refresh_rect(&view.bar);
            return;
        }
        if (rect_contains(&view.address, x, y))
        {
            /* a part of the path opens its folder; the last part or beside them: typing */
            int crumb = editing ? -1 : crumb_at(x, y);
            if (crumb >= 0 && crumb < crumb_count - 1)
            {
                char path[PATH_CAPACITY];
                unsigned length = crumbs[crumb].length < sizeof(path) - 1 ? crumbs[crumb].length : sizeof(path) - 1;
                for (unsigned i = 0; i < length; ++i)
                    path[i] = folder[i];
                path[length] = '\0';
                /* the folder it came through is chosen in it */
                const char *next = folder + crumbs[crumb + 1].length;
                while (next > folder && next[-1] != '/')
                    --next;
                char child[NAME_CAPACITY];
                unsigned n = 0;
                while (next[n] && next[n] != '/' && n + 1 < sizeof(child))
                {
                    child[n] = next[n];
                    ++n;
                }
                child[n] = '\0';
                go(path, child, true);
                return;
            }
            if (!editing)
                start_editing();
            return;
        }
        finish_editing(false);
        return;
    }
    finish_editing(false);
    if (pushed != PUSH_NONE)
        return;
    if (y < view.list.y)
    {
        if (!options.icons)
            column_grab = divider_at(x, y);
        return;
    }
    if (y >= view.list.y + view.list.h)
        return;
    if (x >= view.scroll_x)
    {
        if (scroll_press(&scroll, y - view.list.y, view.list.h))
            refresh_list();
        return;
    }
    int row = row_at(x, y);
    uint8_t mods = gui_mods();
    if (row < 0)
    {
        if (!(mods & KEY_MOD_CTRL))
            select_only(-1);
        banding = x >= view.list.x;
        band_row = scroll.first + (y - view.list.y) / ROW_HEIGHT;
        band_x = band_to_x = x - view.list.x;
        band_y = band_to_y = y - view.list.y + scroll.first * CELL_HEIGHT;
        for (int i = 0; i < item_count; ++i)
            band_base[i] = items[i].selected;
        press_y = y;
        return;
    }
    press_x = x;
    press_y = y;
    pressed_row = row;
    press_selected = items[row].selected;
    if (twice && !(mods & (KEY_MOD_CTRL | KEY_MOD_SHIFT)))
    {
        select_only(row);
        open_row(row, false);
        pressed_row = -1;
        return;
    }
    if (mods & KEY_MOD_SHIFT)
    {
        select_range(anchor, row);
        cursor = row;
    }
    else if (mods & KEY_MOD_CTRL)
    {
        items[row].selected = !items[row].selected && !is_parent(row);
        cursor = row;
        anchor = row;
    }
    else if (!items[row].selected)
        select_only(row);
    else
        cursor = row;
    refresh_list();
}

static void drag(int x, int y)
{
    if (column_grab)
    {
        drag_divider(x);
        return;
    }
    if (scroll.grab >= 0)
    {
        if (scroll_drag(&scroll, y - view.list.y, view.list.h))
            refresh_list();
        return;
    }
    if (banding && options.icons)
    {
        if (y < view.list.y)
            scroll_by(&scroll, -1);
        else if (y >= view.list.y + view.list.h)
            scroll_by(&scroll, 1);
        band_to_x = clamp_int(x - view.list.x, 0, view.list.w - 1);
        band_to_y = clamp_int(y - view.list.y, 0, view.list.h - 1) + scroll.first * CELL_HEIGHT;
        rect_t band = band_area();
        for (int i = 0; i < item_count; ++i)
        {
            rect_t cell = {i % view.columns * view.cell_w + 3, i / view.columns * CELL_HEIGHT + 3, view.cell_w - 6,
                           CELL_HEIGHT - 6};
            rect_t common = rect_intersection(&cell, &band);
            bool inside = common.w > 0 && common.h > 0;
            items[i].selected = (band_base[i] || inside) && !is_parent(i);
            if (inside)
                cursor = i;
        }
        refresh_list();
        return;
    }
    if (banding)
    {
        int row = scroll.first + (y - view.list.y) / ROW_HEIGHT;
        if (y < view.list.y && scroll.first > 0)
            scroll_by(&scroll, -1);
        else if (y >= view.list.y + view.list.h)
            scroll_by(&scroll, 1);
        row = row < 0 ? 0 : (row >= item_count ? item_count - 1 : row);
        int start = band_row >= item_count ? item_count - 1 : band_row;
        if (item_count && !(gui_mods() & KEY_MOD_CTRL))
            select_range(start, row);
        cursor = row;
        refresh_list();
        return;
    }
    if (pressed_row < 0)
        return;
    int dx = x - press_x;
    int dy = y - press_y;
    if (dx * dx + dy * dy < DRAG_DISTANCE * DRAG_DISTANCE)
        return;
    pressed_row = -1;
    char data[GUI_PAYLOAD_CAPACITY];
    char label[GUI_TITLE_CAPACITY];
    unsigned count = payload(data, sizeof(data), label);
    if (count)
        gui_drag(GUI_ITEMS_FILES, count, label, data);
}

static void release(int x, int y)
{
    int which = pushed;
    pushed = PUSH_NONE;
    if (which != PUSH_NONE)
    {
        if (push_at(x, y) == which)
            push(which);
        return;
    }
    if (column_grab)
    {
        column_grab = 0;
        options_save();
        return;
    }
    scroll.grab = -1;
    if (banding && options.icons)
        refresh_list();
    banding = false;
    /* A click on one of several selected items selects only it. */
    if (pressed_row >= 0 && press_selected && !(gui_mods() & (KEY_MOD_CTRL | KEY_MOD_SHIFT)))
        select_only(pressed_row);
    pressed_row = -1;
}

static void move(int x, int y)
{
    int target = HOT_NONE;
    if (rect_contains(&view.back, x, y))
        target = HOT_BACK;
    else if (rect_contains(&view.forward, x, y))
        target = HOT_FORWARD;
    else if (rect_contains(&view.up, x, y))
        target = HOT_UP;
    else if (rect_contains(&view.toggle, x, y))
        target = HOT_TOGGLE;
    else if (over_clear(x, y))
        target = HOT_CLEAR;
    else if (!editing && crumb_at(x, y) >= 0 && crumb_at(x, y) < crumb_count - 1)
        target = HOT_CRUMB + crumb_at(x, y);
    if (target != hot)
    {
        hot = target;
        gui_refresh_rect(&view.bar);
    }
}

static void leave(void)
{
    move(-1, -1);
}

static void wheel(int steps)
{
    if (scroll_by(&scroll, options.icons ? steps : steps * 3))
        refresh_list();
}

/* Dragging into the window */

static void drag_over(int x, int y)
{
    int row = x < 0 ? -1 : row_at(x, y);
    int place = x < 0 ? -1 : place_at(x, y);
    if (row >= 0 && (!items[row].entry.directory || items[row].selected))
        row = -1;
    if (row != drop_row || place != drop_place)
    {
        drop_row = row;
        drop_place = place;
        drop_since = app_api->milliseconds();
        gui_refresh();
    }
}

static void drop(const gui_drop_t *dropped)
{
    char target[PATH_CAPACITY];
    text_copy(target, folder, sizeof(target));
    int row = drop_row;
    int place = drop_place;
    drop_row = -1;
    drop_place = -1;
    if (place >= 0)
        text_copy(target, places[place].path, sizeof(target));
    else if (row >= 0 && is_parent(row))
        path_parent(target);
    else if (row >= 0 && !item_path(row, target))
        return;
    else if (view.sidebar && dropped->x < view.sidebar && dropped->kind == GUI_ITEMS_FILES)
    {
        /* Folders dropped below the places become places. */
        char line[PATH_CAPACITY];
        const char *next = items_next(dropped->data, line, sizeof(line));
        char base[PATH_CAPACITY];
        text_copy(base, line, sizeof(base));
        while (next && (next = items_next(next, line, sizeof(line))) != 0)
        {
            char path[PATH_CAPACITY];
            bool directory = false;
            if (path_child(path, base, line) && file_exists(path, &directory) && directory)
                add_to_places(path);
        }
        gui_refresh();
        return;
    }
    bool own_folder = dropped->kind == GUI_ITEMS_FILES && text_starts_with(dropped->data, target) &&
                      dropped->data[text_length(target)] == '\n';
    bool copy = (dropped->mods & KEY_MOD_CTRL) != 0;
    if (own_folder && !copy)
    {
        gui_refresh();
        return;
    }
    char source[PATH_CAPACITY];
    unsigned done = bring(target, dropped->kind, dropped->data, copy, source);
    if (done)
        after_change(target, copy ? 0 : source);
    else
        gui_refresh();
}

static void make_thumbnails(void);

static void tick(uint32_t now)
{
    if (search_due && (int32_t)(now - search_due) >= 0)
        run_search();
    make_thumbnails();
    /* Items held over a folder open it, so they can go deeper. */
    if (drop_row >= 0 && now - drop_since >= SPRING_MS && items[drop_row].entry.directory)
    {
        int row = drop_row;
        drop_row = -1;
        open_row(row, false);
    }
}

/* Keyboard */

static void type_ahead(char c)
{
    uint32_t now = app_api->milliseconds();
    unsigned length = now - typed_time > TYPE_AHEAD_MS ? 0 : text_length(typed);
    typed_time = now;
    if (length + 1 < sizeof(typed))
    {
        typed[length] = text_upper(c);
        typed[length + 1] = '\0';
    }
    int start = length ? cursor : cursor + 1;
    for (int n = 0; n < item_count; ++n)
    {
        int row = (start + n) % item_count;
        if (!is_parent(row) && text_starts_with(items[row].entry.name, typed))
        {
            select_only(row);
            return;
        }
    }
}

static void edit_key(uint8_t key)
{
    unsigned length = text_length(address);
    if (key == '\n')
        finish_editing(true);
    else if (key == 27)
        finish_editing(false);
    else if (key == '\b' && length)
        address[length - 1] = '\0';
    else if (key >= 32 && key < 127 && length + 1 < sizeof(address))
    {
        address[length] = (char)key;
        address[length + 1] = '\0';
    }
    gui_refresh_rect(&view.address);
}

static void move_cursor(int row, uint8_t mods)
{
    if (!item_count)
        return;
    row = row < 0 ? 0 : (row >= item_count ? item_count - 1 : row);
    if (mods & KEY_MOD_SHIFT)
    {
        select_range(anchor, row);
        cursor = row;
        reveal_row(row);
        refresh_list();
    }
    else
        select_only(row);
}

/* Keys of the search field */
static void search_key(uint8_t key)
{
    unsigned length = text_length(search_text);
    if (key == '\n')
        run_search();
    else if (key == 27)
    {
        search_focus = false;
        clear_search();
    }
    else if (key == '\t' || key == KEY_DOWN)
    {
        search_focus = false;
        if (item_count)
            select_only(0);
    }
    else if (key == '\b' && length)
    {
        /* a whole UTF-8 character */
        while (length > 1 && (search_text[length - 1] & 0xC0) == 0x80)
            --length;
        search_text[length - 1] = '\0';
        search_due = app_api->milliseconds() + SEARCH_WAIT_MS;
    }
    else if (key >= 32 && key < 127 && length + 1 < sizeof(search_text))
    {
        search_text[length] = (char)key;
        search_text[length + 1] = '\0';
        search_due = app_api->milliseconds() + SEARCH_WAIT_MS;
        if (!search_due)
            search_due = 1;
    }
    gui_refresh_rect(&view.bar);
}

static void key(uint8_t key, uint8_t mods)
{
    if (editing)
    {
        edit_key(key);
        return;
    }
    if (search_focus && !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT)))
    {
        search_key(key);
        return;
    }
    if (mods & KEY_MOD_ALT)
    {
        if (key == KEY_LEFT)
            go_back();
        else if (key == KEY_RIGHT)
            go_forward();
        else if (key == KEY_UP)
            go_up();
        return;
    }
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'a')
        {
            for (int i = 0; i < item_count; ++i)
                items[i].selected = !is_parent(i);
            refresh_list();
        }
        else if (key == 'c' || key == 'x')
            copy_selection(key == 'x');
        else if (key == 'v')
            paste_into(folder);
        else if (key == 'l')
            start_editing();
        else if (key == 'n')
            create(true);
        else if (key == 'f')
            start_search();
        else if (key == 'z')
            undo_last();
        return;
    }
    int page = scroll.visible > 1 ? scroll.visible - 1 : 1;
    int line = options.icons ? view.columns : 1;
    page *= line;
    switch (key)
    {
    case KEY_UP:
        if (!options.icons || cursor - line >= 0)
            move_cursor(cursor - line, mods);
        break;
    case KEY_DOWN:
        /* Down from the line above a short last line of icons goes to its last item. */
        if (!options.icons || cursor + line < item_count || cursor / line < (item_count - 1) / line)
            move_cursor(cursor + line, mods);
        break;
    case KEY_LEFT:
    case KEY_RIGHT:
        if (options.icons)
            move_cursor(cursor + (key == KEY_LEFT ? -1 : 1), mods);
        break;
    case KEY_PAGE_UP:
        move_cursor(cursor - page, mods);
        break;
    case KEY_PAGE_DOWN:
        move_cursor(cursor + page, mods);
        break;
    case KEY_HOME:
        move_cursor(0, mods);
        break;
    case KEY_END:
        move_cursor(item_count - 1, mods);
        break;
    case '\n':
        open_selected();
        break;
    case '\b':
        go_up();
        break;
    case KEY_DELETE:
        delete_selection((mods & KEY_MOD_SHIFT) != 0);
        break;
    case KEY_F2:
        rename_row(cursor);
        break;
    case KEY_F4:
        start_editing();
        break;
    case KEY_F5:
        load(0);
        break;
    case 27:
        gui_quit();
        break;
    default:
        if (key > ' ' && key < 127)
            type_ahead((char)key);
        break;
    }
}

/* Other events */

static void files(const char *changed)
{
    bool sorted = false;
    if (text_same_nocase(changed, OPTIONS_FILE))
    {
        /* Another Files window changed the options; the ones this window saved are the same. */
        if (options_load(&sorted))
        {
            layout();
            if (sorted)
                load(0);
            else
                gui_refresh();
        }
        return;
    }
    if (text_same_nocase(changed, folder) || text_same_nocase(changed, PLACES_FILE))
    {
        if (text_same_nocase(changed, PLACES_FILE))
            places_load();
        load(0);
        return;
    }
    /* The open folder may be gone. */
    if (path_inside(folder, changed) && !text_same(folder, "/"))
    {
        bool directory = false;
        if (!file_exists(folder, &directory) || !directory)
        {
            char parent[PATH_CAPACITY];
            text_copy(parent, folder, sizeof(parent));
            while (parent[1] && !(file_exists(parent, &directory) && directory))
                path_parent(parent);
            go(parent, 0, false);
        }
    }
}

static void focus(bool on)
{
    focused = on;
    if (!on)
        finish_editing(false);
    refresh_list();
}

static void resized(void)
{
    layout();
    reveal_row(cursor);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    places_load();
    const char *start = text_arguments();
    char path[PATH_CAPACITY] = "/";
    char select[NAME_CAPACITY] = "";
    if (start[0] && path_normalize("/", start, path))
    {
        bool directory = false;
        if (!text_same(path, "/") && file_exists(path, &directory) && !directory)
        {
            text_copy(select, path_name(path), sizeof(select));
            path_parent(path);
        }
        else if (!text_same(path, "/") && !directory)
            text_copy(path, "/", sizeof(path));
    }
    bool sorted = false;
    (void)options_load(&sorted);
    gui_spec_t spec = {.title = "Files",
                       .width = WIDTH,
                       .height = HEIGHT,
                       .min_width = 260,
                       .min_height = 180,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    go(path, select[0] ? select : 0, false);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .drag = drag,
                              .release = release,
                              .move = move,
                              .leave = leave,
                              .wheel = wheel,
                              .context = context,
                              .resize = resized,
                              .focus = focus,
                              .drop = drop,
                              .drag_over = drag_over,
                              .files = files,
                              .clipboard = clipboard,
                              .tick = tick,
                              .tick_ms = 250});
    return 0;
}
