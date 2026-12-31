#include "lib/region.h"
#include "gui.h"
#include "vivid.h"

/* /GUI/Core/Wallpaper.bin: the desktop. It draws the wallpaper and shows everything in
   /GUI/Desktop as icons that can be opened, moved (onto the grid or freely, with the mouse
   or Ctrl+arrows), selected with a frame, renamed, deleted and dragged to other programs.
   Programs dropped here become shortcuts (.LNK), other files and folders move here; Ctrl
   copies. Icons can be kept arranged or locked, and Ctrl+Z takes moves back. Icon places
   are kept in /GUI/ICONS.CFG for each screen size. */

#define ITEM_LIMIT 96
#define PENDING_LIMIT 16
#define NOTICE_MS 4000u
#define FOLDER_CHECK_MS 3000u
#define DRAG_DISTANCE 5
#define GRID_LEFT 12
#define GRID_TOP 14
#define GRID_GAP 8
#define LABEL_TOP 46
#define BAD_NAME "A name cannot hold \" * / : < > ? | nor end with a dot or a space."

typedef struct
{
    char name[NAME_CAPACITY]; /* file in /GUI/Desktop */
    char label[GUI_TITLE_CAPACITY];
    char target[PATH_CAPACITY]; /* shortcut target, otherwise the file itself */
    int kind;                   /* of the file */
    int shows;                  /* kind of the target, for the icon */
    bool runs;                  /* a program, or a shortcut to one, that starts here */
    bool program_icon;
    bool selected;
    int x;
    int y;
    uint32_t size;
    app_info_t info;
} item_t;

static item_t items[ITEM_LIMIT];
static unsigned item_count;
static int cursor_item = -1;
static int cell_w = 104;
static int cell_h = 84;

static bool pressing;
static int press_item = -1;
static int press_x;
static int press_y;
static bool drag_sent;
static bool banding;
static rect_t band;
static int drop_item = -1;

static struct
{
    char name[NAME_CAPACITY];
    int x;
    int y;
} pending[PENDING_LIMIT];
static unsigned pending_count;

static char notice[96];
static uint32_t notice_time;
static uint32_t folder_time;
static uint32_t folder_signature;
static bool paste_pending;
static int paste_x;
static int paste_y;

static uint32_t *image;
static uint32_t image_shm;
static int image_w;
static int image_h;
static char image_source[96];
static uint8_t image_fit;
static uint32_t image_color; /* beside pictures that do not cover the screen */
/* The picture shown, which the slideshow moves on through its folder. */
static char slide_path[PATH_CAPACITY];
static uint32_t slide_time;
static uint32_t slide_seed;

/* Layout: grid places run down the columns from the left edge; Setup can start them at the
   right edge or fill the rows first. */

static int top_edge(void)
{
    return gui_settings.taskbar_top ? gui_panel_band() : 0;
}

/* The first screen, where the icons, the name and the clock are: with an extended desktop the
   window spans both screens (gui_screens_t). With the monitor at the left the first screen
   starts desk_x pixels in: the icons keep their places counted from it, and only drawing and
   the pointer move by desk_x (paint, the handlers below). */
static int desk_x;

static void find_first_screen(void)
{
    gui_screens_t screens = {0};
    if (app_api->version >= 20 && app_api->gui_screens)
        app_api->gui_screens(&screens);
    desk_x = screens.count >= 1 && screens.count <= GUI_SCREENS_LIMIT && (int)screens.width == gui_width() &&
                     screens.screens[0].x > 0 && screens.screens[0].x < gui_width()
                 ? screens.screens[0].x
                 : 0;
}

static void refresh_first(rect_t area)
{
    gui_refresh_area(area.x + desk_x, area.y, area.w, area.h);
}

static int first_width(void)
{
    gui_info_t info;
    app_api->gui_info(&info);
    return info.width && (int)info.width < gui_width() ? (int)info.width : gui_width();
}

static int first_height(void)
{
    gui_info_t info;
    app_api->gui_info(&info);
    return info.height && (int)info.height < gui_height() ? (int)info.height : gui_height();
}

static int bottom_edge(void)
{
    return first_height() - (gui_settings.taskbar_top ? 0 : gui_panel_band());
}

static void set_spacing(void)
{
    static const int widths[] = {84, 104, 124};
    static const int heights[] = {76, 84, 96};
    unsigned spacing = gui_settings.icon_spacing < 3 ? gui_settings.icon_spacing : 1;
    cell_w = widths[spacing];
    cell_h = heights[spacing];
}

static int grid_rows(void)
{
    int rows = (bottom_edge() - top_edge() - GRID_TOP) / (cell_h + GRID_GAP);
    return rows > 0 ? rows : 1;
}

static int grid_columns(void)
{
    int columns = (first_width() - GRID_LEFT) / (cell_w + GRID_GAP);
    return columns > 0 ? columns : 1;
}

static int column_x(int column, bool right)
{
    int x = GRID_LEFT + column * (cell_w + GRID_GAP);
    return right ? first_width() - x - cell_w : x;
}

static int row_y(int row)
{
    return top_edge() + GRID_TOP + row * (cell_h + GRID_GAP);
}

static void slot_position(int slot, int *x, int *y)
{
    int slots = grid_rows() * grid_columns();
    slot = slot < slots ? slot : slots - 1;
    int column = gui_settings.icon_rows ? slot % grid_columns() : slot / grid_rows();
    int row = gui_settings.icon_rows ? slot / grid_columns() : slot % grid_rows();
    *x = column_x(column, gui_settings.icon_right);
    *y = row_y(row);
}

/* The grid column and row nearest to a position, counted from the edge the grid starts at. */
static void grid_cell(int x, int y, bool right, int *column, int *row)
{
    int offset = right ? first_width() - cell_w - x : x;
    int c = (offset - GRID_LEFT + (cell_w + GRID_GAP) / 2) / (cell_w + GRID_GAP);
    int r = (y - top_edge() - GRID_TOP + (cell_h + GRID_GAP) / 2) / (cell_h + GRID_GAP);
    *column = c < 0 ? 0 : (c >= grid_columns() ? grid_columns() - 1 : c);
    *row = r < 0 ? 0 : (r >= grid_rows() ? grid_rows() - 1 : r);
}

/* The grid place nearest to a position. */
static void snap_position(int *x, int *y)
{
    int column;
    int row;
    grid_cell(*x, *y, gui_settings.icon_right, &column, &row);
    *x = column_x(column, gui_settings.icon_right);
    *y = row_y(row);
}

/* Where a position comes in a grid that starts at the given edge and runs the given way. */
static int slot_of(int x, int y, bool right, bool rows)
{
    int column;
    int row;
    grid_cell(x, y, right, &column, &row);
    return rows ? row * grid_columns() + column : column * grid_rows() + row;
}

static void clamp_position(int *x, int *y)
{
    int right = first_width() - cell_w;
    int bottom = bottom_edge() - cell_h;
    *x = *x < 0 ? 0 : (*x > right ? right : *x);
    *y = *y < top_edge() ? top_edge() : (*y > bottom ? bottom : *y);
}

static rect_t cell(int index)
{
    return (rect_t){items[index].x, items[index].y, cell_w, cell_h};
}

static bool cells_overlap(int a, int b)
{
    rect_t first = cell(a);
    rect_t second = cell(b);
    rect_t common = rect_intersection(&first, &second);
    return common.w > cell_w / 3 && common.h > cell_h / 3;
}

static bool cell_taken(int x, int y, int except)
{
    rect_t probe = {x, y, cell_w, cell_h};
    for (unsigned i = 0; i < item_count; ++i)
    {
        if ((int)i == except || items[i].x < -1000)
            continue;
        rect_t other = cell((int)i);
        rect_t common = rect_intersection(&probe, &other);
        if (common.w > cell_w / 3 && common.h > cell_h / 3)
            return true;
    }
    return false;
}

static void free_place(int *x, int *y, int except)
{
    int slots = grid_rows() * grid_columns();
    for (int slot = 0; slot < slots; ++slot)
    {
        slot_position(slot, x, y);
        if (!cell_taken(*x, *y, except))
            return;
    }
    slot_position(slots - 1, x, y);
}

/* The nearest free grid place to a wanted one, or the wanted place itself without the grid. */
static void place_near(int index, int x, int y)
{
    clamp_position(&x, &y);
    if (gui_settings.icon_grid)
        snap_position(&x, &y);
    if (cell_taken(x, y, index))
    {
        int best_x = x;
        int best_y = y;
        int best = -1;
        int slots = grid_rows() * grid_columns();
        for (int slot = 0; slot < slots; ++slot)
        {
            int sx;
            int sy;
            slot_position(slot, &sx, &sy);
            if (cell_taken(sx, sy, index))
                continue;
            int distance = (sx - x) * (sx - x) + (sy - y) * (sy - y);
            if (best < 0 || distance < best)
            {
                best = distance;
                best_x = sx;
                best_y = sy;
            }
        }
        x = best_x;
        y = best_y;
    }
    items[index].x = x;
    items[index].y = y;
}

/* Icon places: /GUI/ICONS.CFG has a section for each screen size, such as [1024x768], the
   last saved first. Its NAME=x,y lines count from the top left corner of the area beside the
   taskbar. A screen size seen for the first time starts from the places shown before it, so
   going back to a size brings its own places back. */

#define LAYOUT_LIMIT 8

/* Lines NAME=X,Y; long names are rare, so most icons take far less than this */
#define PLACE_LINE (NAME_CAPACITY + 24)
static char places_data[ITEM_LIMIT * 40 * LAYOUT_LIMIT + 4 * PLACE_LINE];
static char shown_layout[16];

static bool parse_pair(const char *text, int *x, int *y)
{
    int values[2];
    for (int i = 0; i < 2; ++i)
    {
        bool negative = *text == '-';
        if (negative)
            ++text;
        if (*text < '0' || *text > '9')
            return false;
        int value = 0;
        while (*text >= '0' && *text <= '9')
            value = value * 10 + (*text++ - '0');
        values[i] = negative ? -value : value;
        if (i == 0 && *text++ != ',')
            return false;
    }
    *x = values[0];
    *y = values[1];
    return true;
}

static void layout_name(char *name)
{
    char *out = text_append_number(text_append(name, "["), (uint32_t)first_width());
    out = text_append_number(text_append(out, "x"), (uint32_t)first_height());
    text_append(out, "]");
}

static void read_places(void)
{
    uint32_t size = 0;
    if (app_api->read_file(GUI_ICONS_FILE, (uint8_t *)places_data, sizeof(places_data) - 1, &size) != FAT32_OK)
        size = 0;
    places_data[size] = '\0';
}

static const char *next_line(const char *next, char *line, unsigned capacity)
{
    next = items_next(next, line, capacity);
    unsigned length = next ? text_length(line) : 0;
    if (length && line[length - 1] == '\r')
        line[length - 1] = '\0';
    return next;
}

/* The '=' between a name and its place: the last one, as names may hold '=' too */
static char *place_equals(char *line)
{
    char *equals = 0;
    for (char *c = line; *c; ++c)
        if (*c == '=')
            equals = c;
    return equals;
}

static int find_item(const char *name)
{
    for (unsigned i = 0; i < item_count; ++i)
        if (text_same_nocase(items[i].name, name))
            return (int)i;
    return -1;
}

/* Gives the icons the places of one section. "" names the lines before any section, which
   older versions wrote with places counted from the screen corner. */
static bool apply_layout(const char *section)
{
    const char *next = places_data;
    char line[PLACE_LINE];
    char current[16] = "";
    bool found = false;
    while ((next = next_line(next, line, sizeof(line))) != 0)
    {
        if (line[0] == '[')
        {
            text_copy(current, line, sizeof(current));
            continue;
        }
        char *equals = place_equals(line);
        if (!equals || !text_same_nocase(current, section))
            continue;
        *equals = '\0';
        int index = find_item(line);
        int x;
        int y;
        if (index < 0 || !parse_pair(equals + 1, &x, &y))
            continue;
        items[index].x = x;
        items[index].y = section[0] ? y + top_edge() : y;
        found = true;
    }
    return found;
}

static bool first_layout(char *section)
{
    const char *next = places_data;
    char line[PLACE_LINE];
    while ((next = next_line(next, line, sizeof(line))) != 0)
        if (line[0] == '[')
        {
            text_copy(section, line, 16);
            return true;
        }
    return false;
}

/* False when this screen size had no places yet. */
static bool load_places(void)
{
    char name[16];
    char other[16];
    layout_name(name);
    read_places();
    bool known = apply_layout(name);
    if (!known && !(shown_layout[0] && apply_layout(shown_layout)) &&
        !(first_layout(other) && apply_layout(other)))
        (void)apply_layout("");
    text_copy(shown_layout, name, sizeof(shown_layout));
    return known;
}

static void save_places(void)
{
    static char data[sizeof(places_data)];
    if (!item_count)
        return;
    char name[16];
    layout_name(name);
    read_places();
    char *out = text_append(text_append(data, name), "\n");
    for (unsigned i = 0; i < item_count; ++i)
    {
        int x = items[i].x > 0 ? items[i].x : 0;
        int y = items[i].y > top_edge() ? items[i].y - top_edge() : 0;
        out = text_append(text_append(out, items[i].name), "=");
        out = text_append(text_append_number(out, (uint32_t)x), ",");
        out = text_append(text_append_number(out, (uint32_t)y), "\n");
    }
    /* Other screen sizes keep their places for the icons still here. */
    const char *next = places_data;
    char line[PLACE_LINE];
    bool keep = false;
    unsigned layouts = 1;
    while ((next = next_line(next, line, sizeof(line))) != 0)
    {
        if ((unsigned)(out - data) + text_length(line) + 2 > sizeof(data))
            break;
        if (line[0] == '[')
        {
            keep = !text_same_nocase(line, name) && layouts < LAYOUT_LIMIT;
            if (keep)
            {
                ++layouts;
                out = text_append(text_append(out, line), "\n");
            }
            continue;
        }
        char *equals = place_equals(line);
        if (!keep || !equals)
            continue;
        *equals = '\0';
        bool present = find_item(line) >= 0;
        *equals = '=';
        if (present)
            out = text_append(text_append(out, line), "\n");
    }
    (void)app_api->write_file(GUI_ICONS_FILE, (const uint8_t *)data, (uint32_t)(out - data));
}

/* Undo keeps the places from before the last moves and arrangements of this screen size. */

#define UNDO_LIMIT 8
#define NUDGE_GROUP_MS 1500u

/* An icon by a hash of its name: a long name in every step would take too much room */
typedef struct
{
    uint32_t name;
    int16_t x;
    int16_t y;
} spot_t;

static uint32_t name_hash(const char *name)
{
    uint32_t hash = 2166136261u;
    for (; *name; ++name)
        hash = (hash ^ (uint8_t)text_upper(*name)) * 16777619u;
    return hash;
}

static spot_t undo_spots[UNDO_LIMIT][ITEM_LIMIT];
static uint8_t undo_counts[UNDO_LIMIT];
static unsigned undo_depth;
static uint32_t nudge_time; /* key moves in a row of the same icons share one undo step */
static uint32_t nudge_set[(ITEM_LIMIT + 31) / 32];

static void remember_layout(void)
{
    if (undo_depth == UNDO_LIMIT)
    {
        for (unsigned level = 1; level < UNDO_LIMIT; ++level)
        {
            for (unsigned i = 0; i < undo_counts[level]; ++i)
                undo_spots[level - 1][i] = undo_spots[level][i];
            undo_counts[level - 1] = undo_counts[level];
        }
        --undo_depth;
    }
    spot_t *spots = undo_spots[undo_depth];
    for (unsigned i = 0; i < item_count; ++i)
    {
        spots[i].name = name_hash(items[i].name);
        spots[i].x = (int16_t)items[i].x;
        spots[i].y = (int16_t)items[i].y;
    }
    undo_counts[undo_depth++] = (uint8_t)item_count;
}

static void forget_layouts(void)
{
    undo_depth = 0;
    nudge_time = 0;
}

/* Items */

static uint32_t folder_hash;
static unsigned folder_entries;

static void hash_visit(const file_entry_t *entry)
{
    ++folder_entries;
    for (const char *c = entry->name; *c; ++c)
        folder_hash = folder_hash * 31u + (uint8_t)*c;
    folder_hash = folder_hash * 31u + entry->size + (entry->directory ? 7u : 0u);
}

static uint32_t signature(void)
{
    folder_hash = 17;
    folder_entries = 0;
    if (file_list(GUI_DESKTOP_FOLDER, hash_visit) != FAT32_OK)
        return 0;
    return folder_hash ^ folder_entries;
}

static void collect(const file_entry_t *entry)
{
    if (item_count >= ITEM_LIMIT)
        return;
    item_t *item = &items[item_count++];
    *item = (item_t){.x = -10000, .y = -10000, .size = entry->size};
    text_copy(item->name, entry->name, sizeof(item->name));
    item->kind = file_kind(entry->name, entry->directory);
}

static void describe(item_t *item)
{
    char path[PATH_CAPACITY];
    (void)path_child(path, GUI_DESKTOP_FOLDER, item->name);
    text_copy(item->target, path, sizeof(item->target));
    text_copy(item->label, item->name, sizeof(item->label));
    item->shows = item->kind;
    if (item->kind == KIND_LINK)
    {
        gui_link_t link;
        if (link_read(path, &link))
        {
            /* shortcuts to programs and to the disk carry the program's English name: it is
               shown in the language of the system */
            bool system_target = text_same(link.target, "/") || text_starts_with(link.target, "/GUI/");
            text_copy(item->label, system_target ? tr(link.name) : link.name, sizeof(item->label));
            text_copy(item->target, link.target, sizeof(item->target));
            bool directory = false;
            bool exists = text_same(link.target, "/") || file_exists(link.target, &directory);
            item->shows = text_same(link.target, "/") || directory ? KIND_FOLDER
                          : exists ? file_kind(path_name(link.target), false)
                                   : KIND_FILE;
        }
    }
    if (item->shows == KIND_PROGRAM)
    {
        item->runs = gui_program_info(item->target, &item->info);
        item->program_icon = true;
        if (item->kind == KIND_PROGRAM)
            text_copy(item->label, tr(item->info.name), sizeof(item->label));
    }
}

static void notify(const char *text)
{
    text_copy(notice, text, sizeof(notice));
    notice_time = app_api->milliseconds();
    gui_refresh();
}

/* The folder starts with shortcuts to the programs in /GUI/Apps and the disk. */
static void create_folder(void)
{
    static gui_program_t programs[GUI_PROGRAM_LIMIT];
    if (file_exists(GUI_DESKTOP_FOLDER, 0) || app_api->make_directory(GUI_DESKTOP_FOLDER) != FAT32_OK)
        return;
    gui_link_t link = {.name = "Disk", .target = "/"};
    (void)link_create(GUI_DESKTOP_FOLDER, &link, 0);
    unsigned count = gui_programs(programs, GUI_PROGRAM_LIMIT);
    for (unsigned i = 0; i < count; ++i)
    {
        if (programs[i].info.flags & APP_INFO_MENU)
            continue;
        link_describe(programs[i].path, &link);
        (void)link_create(GUI_DESKTOP_FOLDER, &link, 0);
    }
}

static int compare_items(const item_t *a, const item_t *b, bool by_type)
{
    bool folder_a = a->shows == KIND_FOLDER;
    bool folder_b = b->shows == KIND_FOLDER;
    if (by_type && a->shows != b->shows)
        return a->shows - b->shows;
    if (!by_type && folder_a != folder_b && (a->kind == KIND_FOLDER || b->kind == KIND_FOLDER))
        return folder_a ? -1 : 1;
    return text_compare_nocase(a->label, b->label);
}

/* Puts the icons on the grid places in the order of the list; true when one moved. */
static bool place_in_order(const int *index)
{
    bool moved = false;
    for (unsigned i = 0; i < item_count; ++i)
    {
        item_t *item = &items[index[i]];
        int x;
        int y;
        slot_position((int)i, &x, &y);
        moved |= item->x != x || item->y != y;
        item->x = x;
        item->y = y;
    }
    return moved;
}

static bool sort_icons(uint8_t order)
{
    int index[ITEM_LIMIT];
    for (unsigned i = 0; i < item_count; ++i)
        index[i] = (int)i;
    for (unsigned i = 1; i < item_count; ++i)
        for (unsigned j = i; j > 0 && compare_items(&items[index[j]], &items[index[j - 1]], order == ORDER_TYPE) < 0; --j)
        {
            int swap = index[j];
            index[j] = index[j - 1];
            index[j - 1] = swap;
        }
    return place_in_order(index);
}

/* After the grid changes its starting edge or direction, the icons keep their order. */
static void follow_grid(bool was_right, bool was_rows)
{
    int index[ITEM_LIMIT];
    int slot[ITEM_LIMIT];
    for (unsigned i = 0; i < item_count; ++i)
    {
        index[i] = (int)i;
        slot[i] = slot_of(items[i].x, items[i].y, was_right, was_rows);
    }
    for (unsigned i = 1; i < item_count; ++i)
        for (unsigned j = i; j > 0 && slot[index[j]] < slot[index[j - 1]]; --j)
        {
            int swap = index[j];
            index[j] = index[j - 1];
            index[j - 1] = swap;
        }
    if (place_in_order(index))
        save_places();
}

static void load(void)
{
    uint32_t selected_names[ITEM_LIMIT];
    unsigned selected_count = 0;
    for (unsigned i = 0; i < item_count; ++i)
        if (items[i].selected && selected_count < ITEM_LIMIT)
            selected_names[selected_count++] = name_hash(items[i].name);
    item_count = 0;
    create_folder();
    (void)file_list(GUI_DESKTOP_FOLDER, collect);
    for (unsigned i = 1; i < item_count; ++i)
        for (unsigned j = i; j > 0 && text_compare(items[j].name, items[j - 1].name) < 0; --j)
        {
            item_t swap = items[j];
            items[j] = items[j - 1];
            items[j - 1] = swap;
        }
    for (unsigned i = 0; i < item_count; ++i)
    {
        describe(&items[i]);
        for (unsigned s = 0; s < selected_count; ++s)
            if (selected_names[s] == name_hash(items[i].name))
                items[i].selected = true;
    }
    bool changed = !load_places();
    for (unsigned p = 0; p < pending_count; ++p)
        for (unsigned i = 0; i < item_count; ++i)
            if (text_same_nocase(items[i].name, pending[p].name))
            {
                items[i].x = -10000;
                int x = pending[p].x;
                int y = pending[p].y;
                place_near((int)i, x, y);
                changed = true;
            }
    pending_count = 0;
    for (unsigned i = 0; i < item_count; ++i)
    {
        if (items[i].x < -1000)
        {
            int x;
            int y;
            free_place(&x, &y, (int)i);
            items[i].x = x;
            items[i].y = y;
            changed = true;
        }
        else
        {
            int x = items[i].x;
            int y = items[i].y;
            clamp_position(&x, &y);
            if (gui_settings.icon_grid)
                snap_position(&x, &y);
            if (x != items[i].x || y != items[i].y)
            {
                items[i].x = -10000;
                place_near((int)i, x, y);
                changed = true;
            }
        }
    }
    if (gui_settings.icon_keep && sort_icons(gui_settings.icon_order))
        changed = true;
    if (changed)
        save_places();
    if (cursor_item >= (int)item_count)
        cursor_item = item_count ? 0 : -1;
    folder_signature = signature();
    folder_time = app_api->milliseconds();
    gui_refresh();
}

/* Wallpaper pictures, fitted to the screen in one of five ways. */

static void release_image(void)
{
    if (image_shm)
        (void)app_api->shm_unmap(image_shm);
    image_shm = 0;
    image = 0;
}

/* The picture fitted into w x h pixels at out (rows stride apart), as image_fit says */
static void fit_part(const gui_image_t *picture, uint32_t *out, int w, int h, int stride)
{
    int width = picture->width;
    int height = picture->height;
    bool wider = width * h > height * w;
    if (image_fit == FIT_STRETCH)
        image_scale(picture, out, w, h, stride);
    else if (image_fit == FIT_FILL)
    {
        rect_t part = {0, 0, width, height};
        if (wider)
        {
            part.w = height * w / h;
            part.x = (width - part.w) / 2;
        }
        else
        {
            part.h = width * h / w;
            part.y = (height - part.h) / 2;
        }
        image_scale_part(picture, &part, out, w, h, stride);
    }
    else if (image_fit == FIT_FIT)
    {
        int fit_w = wider ? w : width * h / height;
        int fit_h = wider ? height * w / width : h;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                out[y * stride + x] = image_color;
        image_scale(picture, out + (h - fit_h) / 2 * stride + (w - fit_w) / 2, fit_w, fit_h, stride);
    }
    else
        for (int y = 0; y < h; ++y)
        {
            uint32_t *row = out + y * stride;
            int sy = image_fit == FIT_TILE ? y % height : y - (h - height) / 2;
            const uint32_t *source = sy >= 0 && sy < height ? picture->pixels + sy * width : 0;
            for (int x = 0; x < w; ++x)
            {
                int sx = image_fit == FIT_TILE ? x % width : x - (w - width) / 2;
                row[x] = source && sx >= 0 && sx < width ? source[sx] : image_color;
            }
        }
}

/* With two screens (an extended desktop) each gets the picture fitted to its own shape */
static void fit_picture(const gui_image_t *picture)
{
    gui_screens_t screens = {0};
    if (app_api->version >= 20 && app_api->gui_screens)
        app_api->gui_screens(&screens);
    if (screens.count < 2 || screens.count > GUI_SCREENS_LIMIT || (int)screens.width != image_w ||
        (int)screens.height != image_h)
    {
        fit_part(picture, image, image_w, image_h, image_w);
        return;
    }
    for (int i = 0; i < image_w * image_h; ++i)
        image[i] = image_color;
    for (uint32_t i = 0; i < screens.count; ++i)
    {
        const gui_screen_t *one = &screens.screens[i];
        if (one->x >= 0 && one->y >= 0 && one->width > 0 && one->height > 0 &&
            one->x + one->width <= image_w && one->y + one->height <= image_h)
            fit_part(picture, image + one->y * image_w + one->x, one->width, one->height, image_w);
    }
}

static void load_image(void)
{
    release_image();
    if (!slide_path[0] || !text_same(image_source, gui_settings.image))
        text_copy(slide_path, gui_settings.image, sizeof(slide_path));
    text_copy(image_source, gui_settings.image, sizeof(image_source));
    image_fit = gui_settings.fit;
    image_color = wallpaper_bottom();
    image_w = gui_width();
    image_h = gui_height();
    slide_time = app_api->milliseconds();
    if (gui_settings.wallpaper != WALLPAPER_IMAGE)
        return;
    gui_image_t picture;
    const char *error = image_load(slide_path, &picture);
    if (error)
    {
        /* a system without the pictures (the CD alone) shows the theme's gradient quietly */
        if (!text_same_nocase(slide_path, GUI_DEFAULT_WALLPAPER))
            notify(error);
        return;
    }
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(image_w * image_h) * 4u, 0, &address);
    if (shm < 0)
    {
        image_free(&picture);
        notify("Not enough RAM for the wallpaper picture.");
        return;
    }
    image_shm = (uint32_t)shm;
    image = (uint32_t *)(uintptr_t)address;
    fit_picture(&picture);
    image_free(&picture);
}

/* ACCENT=WALLPAPER: the accent color is the wallpaper's own (vivid.h), found again whenever
   the wallpaper changes, the slideshow's pictures too. A new color goes into the settings,
   which every program then reloads; a wallpaper without one gives the theme's accent. */
static void update_accent(void)
{
    if (!gui_settings.accent_wallpaper)
        return;
    uint32_t color = 0;
    bool found;
    if (gui_settings.wallpaper == WALLPAPER_IMAGE && image)
        found = vivid_color(image, image_w, image_h, image_w, &color);
    else
    {
        const uint32_t colors[2] = {wallpaper_top(), wallpaper_bottom()};
        found = vivid_color(colors, 1, 2, 1, &color);
    }
    if (found == gui_settings.wall_accent_known && (!found || color == gui_settings.wall_accent))
        return;
    gui_settings.wall_accent_known = found;
    gui_settings.wall_accent = found ? color : 0u;
    if (settings_save())
        gui_notify_settings();
}

/* The slideshow: the next picture of the folder by name, or one at random. */
#define SLIDE_LIMIT 64
static char slide_names[SLIDE_LIMIT][NAME_CAPACITY];
static unsigned slide_count;

static void slide_visit(const file_entry_t *entry)
{
    if (!entry->directory && slide_count < SLIDE_LIMIT && file_kind(entry->name, false) == KIND_IMAGE)
        text_copy(slide_names[slide_count++], entry->name, sizeof(slide_names[0]));
}

static bool next_picture(char *path)
{
    char folder[PATH_CAPACITY];
    text_copy(folder, slide_path, sizeof(folder));
    path_parent(folder);
    const char *current = path_name(slide_path);
    slide_count = 0;
    if (file_list(folder, slide_visit) != FAT32_OK || slide_count < 2)
        return false;
    for (unsigned i = 1; i < slide_count; ++i)
        for (unsigned j = i; j > 0 && text_compare_nocase(slide_names[j - 1], slide_names[j]) > 0; --j)
        {
            char swap[NAME_CAPACITY];
            text_copy(swap, slide_names[j], sizeof(swap));
            text_copy(slide_names[j], slide_names[j - 1], sizeof(swap));
            text_copy(slide_names[j - 1], swap, sizeof(swap));
        }
    unsigned at = slide_count - 1;
    for (unsigned i = 0; i < slide_count; ++i)
        if (text_same_nocase(slide_names[i], current))
            at = i;
    unsigned next = (at + 1) % slide_count;
    if (gui_settings.shuffle)
    {
        slide_seed = slide_seed * 1103515245u + 12345u + app_api->milliseconds();
        next = (at + 1 + (slide_seed >> 16) % (slide_count - 1)) % slide_count;
    }
    return path_child(path, folder, slide_names[next]);
}

/* With keep, the picture becomes the wallpaper in the settings too. */
static void show_next_picture(bool keep)
{
    char path[PATH_CAPACITY];
    if (!next_picture(path))
    {
        slide_time = app_api->milliseconds();
        return;
    }
    if (keep)
    {
        text_copy(gui_settings.image, path, sizeof(gui_settings.image));
        if (settings_save())
            gui_notify_settings();
        return;
    }
    text_copy(slide_path, path, sizeof(slide_path));
    load_image();
    update_accent();
    gui_refresh();
}

/* Drawing */

static void wrap_label(const char *label, int room, char first[48], char second[48])
{
    unsigned fit = text_bytes_of_width(label, ~0u, room);
    unsigned length = text_length(label);
    first[0] = second[0] = '\0';
    if (length <= fit)
    {
        text_copy(first, label, 48);
        return;
    }
    unsigned cut = 0;
    for (unsigned i = 0; i <= fit && i < length; ++i)
        if (label[i] == ' ')
            cut = i;
    if (!cut)
        cut = fit;
    text_copy(first, label, cut + 1 < 48 ? cut + 1 : 48);
    const char *rest = label + cut;
    while (*rest == ' ')
        ++rest;
    text_copy(second, rest, 48);
}

static void draw_label_line(int x, int y, int room, const char *text, bool selected, bool bright)
{
    int width = gfx_text_width(text);
    if (width > room)
        width = room;
    int left = x + (cell_w - width) / 2;
    if (selected)
        gfx_fill(left - 4, y - 2, width + 8, FONT_HEIGHT + 4, theme->accent);
    else
        gfx_text_fit(left + 1, y + 1, text, room, 0x000000u);
    gfx_text_fit(left, y, text, room, bright || selected ? 0xFFFFFFu : 0xC9D1D9u);
}

static void draw_item(int index)
{
    const item_t *item = &items[index];
    rect_t area = cell(index);
    if (!gfx_visible(&area))
        return;
    int icon_x = area.x + (cell_w - APP_ICON_SIZE) / 2;
    int icon_y = area.y + 8;
    bool highlight = item->selected || index == drop_item;
    if (highlight)
        gfx_fill(icon_x - 6, icon_y - 6, APP_ICON_SIZE + 12, APP_ICON_SIZE + 12, theme->selection);
    if (index == cursor_item && !item->selected)
        gfx_frame(icon_x - 6, icon_y - 6, APP_ICON_SIZE + 12, APP_ICON_SIZE + 12, theme->selection);
    if (item->program_icon)
        gfx_icon(icon_x, icon_y, &item->info, !item->runs);
    else
        gfx_file_icon(icon_x, icon_y, item->shows, false);
    if (item->kind == KIND_LINK)
    {
        gfx_fill(icon_x, icon_y + 22, 10, 10, 0x1F2328u);
        gfx_fill(icon_x + 1, icon_y + 23, 8, 8, 0xFFFFFFu);
        gfx_fill(icon_x + 3, icon_y + 25, 5, 2, 0x2F81F7u);
        gfx_fill(icon_x + 6, icon_y + 25, 2, 5, 0x2F81F7u);
        gfx_fill(icon_x + 2, icon_y + 28, 2, 2, 0x2F81F7u);
    }
    char first[48];
    char second[48];
    int room = cell_w - 8;
    wrap_label(item->label, room, first, second);
    int y = area.y + LABEL_TOP;
    bool bright = item->shows != KIND_PROGRAM || item->runs;
    draw_label_line(area.x, y, room, first, highlight, bright);
    if (second[0] && y + 2 * FONT_HEIGHT <= area.y + cell_h + 2)
        draw_label_line(area.x, y + FONT_HEIGHT + 2, room, second, highlight, bright);
}

/* The large clock keeps to the top corner away from the icons. */
static char clock_shown[16];


static rect_t clock_area(void)
{
    int width = 5 * FONT_WIDTH * 4 + (gui_settings.clock_12h ? 2 * FONT_WIDTH * 2 + 8 : 0) + 4;
    int height = FONT_HEIGHT * 4 + 6 + FONT_HEIGHT * 2 + 4;
    int x = gui_settings.icon_right && gui_settings.icons_shown ? 24 : first_width() - width - 24;
    return (rect_t){x, (gui_settings.taskbar_top ? gui_panel_band() : 0) + 20, width, height};
}

static void draw_clock(void)
{
    char time_text[8];
    char suffix[4];
    char date_text[16];
    if (!gui_clock_texts(time_text, suffix, date_text))
        return;
    text_copy(clock_shown, time_text, sizeof(clock_shown));
    rect_t a = clock_area();
    int time_w = gfx_text_width(time_text) * 4;
    int suffix_w = suffix[0] ? gfx_text_width(suffix) * 2 + 8 : 0;
    int x = a.x + a.w - 4 - time_w - suffix_w;
    /* A dark copy under the light one keeps the text readable on any picture. */
    for (int pass = 0; pass < 2; ++pass)
    {
        int shift = pass ? 0 : 2;
        uint32_t color = pass ? 0xFFFFFFu : 0x000000u;
        gfx_text_scaled(x + shift, a.y + shift, time_text, 4, color);
        if (suffix[0])
            gfx_text_scaled(x + time_w + 8 + shift, a.y + FONT_HEIGHT * 2 + shift, suffix, 2, color);
        int date_w = gfx_text_width(date_text) * 2;
        gfx_text_scaled(a.x + a.w - 4 - date_w + shift, a.y + FONT_HEIGHT * 4 + 6 + shift, date_text, 2,
                        pass ? 0xE6EDF3u : 0x000000u);
    }
}

static rect_t notice_area(void)
{
    int width = gfx_text_width(notice) + 24;
    return (rect_t){(first_width() - width) / 2, bottom_edge() - 48, width, 28};
}

static void paint(void)
{
    int width = gui_width();
    int height = gui_height();
    if (image)
        gfx_blit(0, 0, image, image_w < width ? image_w : width, image_h < height ? image_h : height, image_w);
    else if (gui_settings.wallpaper == WALLPAPER_SOLID)
        gfx_fill(0, 0, width, height, wallpaper_bottom());
    else
        gfx_gradient(0, 0, width, height, wallpaper_top(), wallpaper_bottom());
    /* the rest on the first screen: drawn shifted by desk_x, clipped to that screen */
    int target_w = 0, target_h = 0;
    uint32_t *target = 0;
    rect_t clip = gfx_get_clip();
    if (desk_x)
    {
        target = gfx_target(&target_w, &target_h);
        gfx_draw_into(target + desk_x, target_w, target_h);
        rect_t moved = {clip.x - desk_x, clip.y, clip.w, clip.h};
        rect_t first = {0, 0, first_width(), target_h};
        moved = rect_intersection(&moved, &first);
        if (moved.w <= 0 || moved.h <= 0)
            moved = (rect_t){0, 0, 0, 0};
        gfx_set_clip(&moved);
    }
    if (gui_settings.watermark)
    {
        /* The name keeps to the corner away from the icons. */
        int x = gui_settings.icon_right && gui_settings.icons_shown ? 24 : first_width() - 5 * 3 * FONT_WIDTH - 24;
        gfx_text_scaled(x, bottom_edge() - 3 * FONT_HEIGHT - 16, "SYtem", 3, theme->watermark);
    }
    if (gui_settings.desk_clock)
        draw_clock();
    for (unsigned i = 0; gui_settings.icons_shown && i < item_count; ++i)
        draw_item((int)i);
    if (banding && band.w > 0 && band.h > 0)
    {
        gfx_blend(band.x, band.y, band.w, band.h, theme->accent, 64);
        gfx_frame(band.x, band.y, band.w, band.h, theme->accent_hover);
    }
    if (notice[0])
    {
        rect_t area = notice_area();
        gfx_fill(area.x, area.y, area.w, area.h, 0x1B1F24u);
        gfx_frame(area.x, area.y, area.w, area.h, 0x444C56u);
        gfx_text(area.x + 12, area.y + 6, notice, 0xE6EDF3u);
    }
    if (target)
    {
        gfx_draw_into(target, target_w, target_h);
        gfx_set_clip(&clip);
    }
}

/* Actions */

static int item_at(int x, int y)
{
    for (int i = gui_settings.icons_shown ? (int)item_count - 1 : -1; i >= 0; --i)
    {
        rect_t area = cell(i);
        rect_t icon = {area.x + (cell_w - APP_ICON_SIZE) / 2 - 6, area.y + 2, APP_ICON_SIZE + 12,
                       APP_ICON_SIZE + 12};
        rect_t label = {area.x + 2, area.y + LABEL_TOP - 1, cell_w - 4, 2 * FONT_HEIGHT + 2};
        if (rect_contains(&icon, x, y) || rect_contains(&label, x, y))
            return i;
    }
    return -1;
}

static unsigned selected_count(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < item_count; ++i)
        count += items[i].selected;
    return count;
}

static void select_only(int index)
{
    for (unsigned i = 0; i < item_count; ++i)
        items[i].selected = (int)i == index;
    cursor_item = index;
    gui_refresh();
}

static void item_path(int index, char *path)
{
    (void)path_child(path, GUI_DESKTOP_FOLDER, items[index].name);
}

static void open_item(int index)
{
    const item_t *item = &items[index];
    if (item->shows == KIND_PROGRAM && !item->runs && file_exists(item->target, 0))
    {
        char text[96];
        text_append(text_append(text, item->label), " runs only in text mode.");
        notify(text);
        return;
    }
    char path[PATH_CAPACITY];
    item_path(index, path);
    int32_t result = gui_open_path(path);
    if (result < 0)
        notify(gui_error_text(result));
}

static void open_selected(void)
{
    for (unsigned i = 0; i < item_count; ++i)
        if (items[i].selected)
            open_item((int)i);
}

/* Selected items as a payload: the folder, then one name per line. */
static unsigned selection_payload(char *data, unsigned capacity, char *label)
{
    unsigned count = 0;
    char *out = text_append(data, GUI_DESKTOP_FOLDER "\n");
    for (unsigned i = 0; i < item_count; ++i)
    {
        if (!items[i].selected || (unsigned)(out - data) + 14 >= capacity)
            continue;
        out = text_append(text_append(out, items[i].name), "\n");
        if (!count)
            text_copy(label, items[i].label, GUI_TITLE_CAPACITY);
        ++count;
    }
    if (count > 1)
        text_append(text_append_number(label, count), " items");
    return count;
}

static void copy_selection(bool cut)
{
    char data[GUI_PAYLOAD_CAPACITY];
    char label[GUI_TITLE_CAPACITY];
    unsigned count = selection_payload(data, sizeof(data), label);
    if (count)
        gui_clip_set(cut ? GUI_CLIP_CUT : GUI_CLIP_COPY, GUI_ITEMS_FILES, count, data);
}

static void remember_place(const char *name, int x, int y)
{
    if (pending_count == PENDING_LIMIT)
        return;
    text_copy(pending[pending_count].name, path_name(name), sizeof(pending[0].name));
    pending[pending_count].x = x;
    pending[pending_count].y = y;
    ++pending_count;
}

/* Brings files into a folder: programs dropped on the desktop become shortcuts. */
static unsigned bring(const char *folder, uint32_t kind, const char *data, bool copy, int x, int y,
                      bool shortcuts, char *source_folder)
{
    unsigned done = 0;
    char line[PATH_CAPACITY + 128];
    const char *next = data;
    source_folder[0] = '\0';
    if (kind == GUI_ITEMS_LINKS)
    {
        while ((next = items_next(next, line, sizeof(line))) != 0)
        {
            gui_link_t link = {.name = ""};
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
            text_copy(link.name, fields[0], sizeof(link.name));
            text_copy(link.target, fields[1], sizeof(link.target));
            if (fields[2])
                text_copy(link.args, fields[2], sizeof(link.args));
            char final_path[PATH_CAPACITY];
            if (link_create(folder, &link, final_path))
            {
                remember_place(final_path, x + (int)done * (cell_w + GRID_GAP), y);
                ++done;
            }
        }
        return done;
    }
    next = items_next(next, line, sizeof(line));
    if (!next)
        return 0;
    text_copy(source_folder, line, PATH_CAPACITY);
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        char path[PATH_CAPACITY];
        char final_path[PATH_CAPACITY];
        if (!path_child(path, source_folder, line))
            continue;
        bool made = false;
        if (shortcuts && file_kind(line, false) == KIND_PROGRAM && !path_inside(path, GUI_DESKTOP_FOLDER))
        {
            gui_link_t link;
            link_describe(path, &link);
            made = link_create(folder, &link, final_path);
        }
        else
        {
            fat32_result_t result = file_transfer(path, folder, copy, final_path);
            made = result == FAT32_OK;
            if (!made)
            {
                char text[96];
                text_append(text_append(text_append(text, line), ": "), text_fs_error(result));
                notify(text);
            }
        }
        if (made)
        {
            remember_place(final_path, x + (int)(done % 4) * (cell_w + GRID_GAP),
                           y + (int)(done / 4) * (cell_h + GRID_GAP));
            ++done;
        }
    }
    return done;
}

/* Moves by hand are refused while icons are locked or kept arranged. */
static bool can_move(void)
{
    if (gui_settings.icon_lock)
        notify("Icons are locked. Unlock them in the desktop menu.");
    else if (gui_settings.icon_keep)
        notify("Icons are kept arranged. The desktop menu turns this off.");
    return !gui_settings.icon_lock && !gui_settings.icon_keep;
}

static void undo_move(void)
{
    if (!undo_depth)
    {
        notify("There is no icon move to undo.");
        return;
    }
    if (!can_move())
        return;
    --undo_depth;
    const spot_t *spots = undo_spots[undo_depth];
    for (unsigned s = 0; s < undo_counts[undo_depth]; ++s)
    {
        for (unsigned i = 0; i < item_count; ++i)
            if (name_hash(items[i].name) == spots[s].name)
            {
                items[i].x = spots[s].x;
                items[i].y = spots[s].y;
                break;
            }
    }
    nudge_time = 0;
    save_places();
    gui_refresh();
}

/* Ctrl+arrows move the selected icons by one grid place, or without the grid by 8 pixels
   (with Shift by 1). An icon in the way takes the place left behind or the nearest free one. */
static void nudge(uint8_t key, bool fine)
{
    if (!gui_settings.icons_shown || !selected_count() || !can_move())
        return;
    bool grid = gui_settings.icon_grid;
    int dx = (key == KEY_RIGHT) - (key == KEY_LEFT);
    int dy = (key == KEY_DOWN) - (key == KEY_UP);
    dx *= grid ? cell_w + GRID_GAP : (fine ? 1 : 8);
    dy *= grid ? cell_h + GRID_GAP : (fine ? 1 : 8);
    int moved = -1;
    unsigned count = 0;
    for (unsigned i = 0; i < item_count; ++i)
    {
        if (!items[i].selected)
            continue;
        int x = items[i].x + dx;
        int y = items[i].y + dy;
        int fixed_x = x;
        int fixed_y = y;
        clamp_position(&fixed_x, &fixed_y);
        if (grid)
            snap_position(&fixed_x, &fixed_y);
        if (fixed_x != x || fixed_y != y)
            return;
        moved = (int)i;
        ++count;
    }
    uint32_t set[(ITEM_LIMIT + 31) / 32] = {0};
    bool same = true;
    for (unsigned i = 0; i < item_count; ++i)
        if (items[i].selected)
            set[i / 32] |= 1u << (i % 32);
    for (unsigned word = 0; word < (ITEM_LIMIT + 31) / 32; ++word)
    {
        same = same && set[word] == nudge_set[word];
        nudge_set[word] = set[word];
    }
    uint32_t now = app_api->milliseconds();
    if (!same || !nudge_time || now - nudge_time > NUDGE_GROUP_MS)
        remember_layout();
    nudge_time = now;
    for (unsigned i = 0; i < item_count; ++i)
        if (items[i].selected)
        {
            items[i].x += dx;
            items[i].y += dy;
        }
    for (unsigned i = 0; i < item_count; ++i)
    {
        bool blocked = false;
        for (unsigned j = 0; !items[i].selected && j < item_count && !blocked; ++j)
            blocked = items[j].selected && cells_overlap((int)i, (int)j);
        if (!blocked)
            continue;
        if (grid && count == 1)
        {
            items[i].x = items[moved].x - dx;
            items[i].y = items[moved].y - dy;
        }
        else
        {
            int x = items[i].x;
            int y = items[i].y;
            items[i].x = -10000;
            place_near((int)i, x, y);
        }
    }
    save_places();
    gui_refresh();
}

static void move_icons(int dx, int dy)
{
    int order_list[ITEM_LIMIT];
    if (!can_move())
        return;
    remember_layout();
    nudge_time = 0;
    unsigned count = 0;
    for (unsigned i = 0; i < item_count; ++i)
        if (items[i].selected)
        {
            order_list[count++] = (int)i;
            items[i].x += dx;
            items[i].y += dy;
        }
    for (unsigned n = 0; n < count; ++n)
    {
        int i = order_list[n];
        int x = items[i].x;
        int y = items[i].y;
        items[i].x = -10000;
        place_near(i, x, y);
    }
    save_places();
    gui_refresh();
}

static void drop(const gui_drop_t *dropped)
{
    drop_item = -1;
    int target = item_at(dropped->x, dropped->y);
    bool own = dropped->source == app_api->get_pid() && dropped->kind == GUI_ITEMS_FILES &&
               text_starts_with(dropped->data, GUI_DESKTOP_FOLDER "\n");
    bool copy = (dropped->mods & KEY_MOD_CTRL) != 0;
    if (own && !copy && (target < 0 || items[target].selected))
    {
        move_icons(dropped->x - press_x, dropped->y - press_y);
        return;
    }
    char source[PATH_CAPACITY];
    if (target >= 0 && !(own && items[target].selected))
    {
        const item_t *item = &items[target];
        if (item->shows == KIND_FOLDER)
        {
            char folder[PATH_CAPACITY];
            if (item->kind == KIND_LINK)
                text_copy(folder, item->target, sizeof(folder));
            else
                item_path(target, folder);
            unsigned done = bring(folder, dropped->kind, dropped->data, copy, 0, 0, false, source);
            if (done)
            {
                gui_notify_files(folder);
                if (source[0])
                    gui_notify_files(source);
                load();
            }
            return;
        }
        if (item->shows == KIND_PROGRAM && item->runs && dropped->kind == GUI_ITEMS_FILES)
        {
            char line[PATH_CAPACITY];
            char path[PATH_CAPACITY];
            const char *next = items_next(dropped->data, line, sizeof(line));
            text_copy(source, line, sizeof(source));
            if (next && items_next(next, line, sizeof(line)) && path_child(path, source, line))
            {
                int32_t result = gui_launch(item->target, path);
                if (result < 0)
                    notify(gui_error_text(result));
            }
            return;
        }
    }
    int x = dropped->x - cell_w / 2;
    int y = dropped->y - 20;
    unsigned done = bring(GUI_DESKTOP_FOLDER, dropped->kind, dropped->data, copy, x, y, true, source);
    if (done)
    {
        gui_notify_files(GUI_DESKTOP_FOLDER);
        if (source[0] && !text_same_nocase(source, GUI_DESKTOP_FOLDER))
            gui_notify_files(source);
        load();
        if (!gui_settings.icons_shown)
            notify("Added to " GUI_DESKTOP_FOLDER "; desktop icons are hidden.");
    }
}

static void drag_over(int x, int y)
{
    int target = x < 0 ? -1 : item_at(x, y);
    if (target >= 0 && items[target].selected)
        target = -1;
    if (target >= 0 && items[target].shows != KIND_FOLDER && !(items[target].shows == KIND_PROGRAM && items[target].runs))
        target = -1;
    if (target != drop_item)
    {
        drop_item = target;
        gui_refresh();
    }
}

static void clipboard(const gui_clip_t *clip)
{
    if (!paste_pending)
        return;
    paste_pending = false;
    if (clip->mode == GUI_CLIP_EMPTY || !clip->count)
    {
        notify("The clipboard is empty.");
        return;
    }
    if (clip->kind != GUI_ITEMS_FILES && clip->kind != GUI_ITEMS_LINKS)
    {
        notify("The clipboard holds text, not files.");
        return;
    }
    char source[PATH_CAPACITY];
    unsigned done = bring(GUI_DESKTOP_FOLDER, clip->kind, clip->data, clip->mode == GUI_CLIP_COPY,
                          paste_x, paste_y, clip->mode == GUI_CLIP_COPY, source);
    if (clip->mode == GUI_CLIP_CUT && done)
        gui_clip_set(GUI_CLIP_EMPTY, 0, 0, "");
    if (done)
    {
        gui_notify_files(GUI_DESKTOP_FOLDER);
        if (source[0])
            gui_notify_files(source);
        load();
    }
}

static void paste(int x, int y)
{
    paste_pending = true;
    paste_x = x;
    paste_y = y;
    gui_clip_request();
}

static void rename_item(int index)
{
    item_t *item = &items[index];
    char path[PATH_CAPACITY];
    item_path(index, path);
    if (item->kind == KIND_LINK)
    {
        gui_link_t link;
        char name[GUI_TITLE_CAPACITY];
        if (!link_read(path, &link))
            return;
        text_copy(name, link.name, sizeof(name));
        if (!gui_prompt("Rename", "New name for the shortcut:", name, sizeof(name)) || !name[0])
            return;
        text_copy(link.name, name, sizeof(link.name));
        if (!link_write(path, &link))
            notify("The shortcut cannot be changed.");
        load();
        return;
    }
    char name[NAME_CAPACITY];
    text_copy(name, item->name, sizeof(name));
    if (!gui_prompt("Rename", "New name:", name, sizeof(name)) || !name[0] || text_same(name, item->name))
        return;
    char target[PATH_CAPACITY];
    if (!file_name_valid(name))
    {
        gui_alert("Rename", BAD_NAME);
        return;
    }
    if (!path_child(target, GUI_DESKTOP_FOLDER, name))
        return;
    fat32_result_t result = app_api->move(path, target);
    if (result != FAT32_OK)
    {
        gui_alert("Rename", text_fs_error(result));
        return;
    }
    remember_place(target, item->x, item->y);
    gui_notify_files(GUI_DESKTOP_FOLDER);
    load();
}

static void delete_selected(void)
{
    unsigned count = selected_count();
    if (!count)
        return;
    char text[96];
    if (count == 1)
    {
        for (unsigned i = 0; i < item_count; ++i)
            if (items[i].selected)
                text_append(text_append(text_append(text, "Delete \""), items[i].label), "\"?");
    }
    else
        text_append(text_append_number(text_append(text, "Delete "), count), " items?");
    if (!gui_confirm("Delete", text))
        return;
    for (unsigned i = 0; i < item_count; ++i)
    {
        if (!items[i].selected)
            continue;
        char path[PATH_CAPACITY];
        item_path((int)i, path);
        fat32_result_t result = file_remove_tree(path);
        if (result != FAT32_OK)
        {
            char error[96];
            text_append(text_append(text_append(error, items[i].name), ": "), text_fs_error(result));
            notify(error);
        }
    }
    gui_notify_files(GUI_DESKTOP_FOLDER);
    load();
}

static void create_new(bool folder, int x, int y)
{
    char name[NAME_CAPACITY];
    text_copy(name, folder ? tr("New folder") : tr("Notes.txt"), sizeof(name));
    if (!gui_prompt(folder ? "New folder" : "New text file", "Name:", name, sizeof(name)) || !name[0])
        return;
    if (!file_name_valid(name))
    {
        gui_alert(folder ? "New folder" : "New text file", BAD_NAME);
        return;
    }
    char free_name[NAME_CAPACITY];
    char path[PATH_CAPACITY];
    if (!file_free_long_name(GUI_DESKTOP_FOLDER, name, free_name) ||
        !path_child(path, GUI_DESKTOP_FOLDER, free_name))
        return;
    fat32_result_t result = folder ? app_api->make_directory(path) : app_api->create_file(path);
    if (result != FAT32_OK)
    {
        gui_alert(folder ? "New folder" : "New text file", text_fs_error(result));
        return;
    }
    remember_place(path, x - cell_w / 2, y - 20);
    gui_notify_files(GUI_DESKTOP_FOLDER);
    load();
}

static void properties(int index)
{
    const item_t *item = &items[index];
    static char text[320];
    char *out = text_append(text_append(text_append(text, "Name: "), item->label), "\n");
    out = text_append(text_append(text_append(out, "File: " GUI_DESKTOP_FOLDER "/"), item->name), "\n");
    out = text_append(text_append(text_append(out, "Type: "), file_kind_text(item->kind)), "\n");
    if (item->kind == KIND_LINK)
        out = text_append(text_append(text_append(out, "Target: "), item->target), "\n");
    if (item->kind != KIND_FOLDER)
        out = text_append(text_append_size(text_append(out, "Size: "), item->size), "\n");
    gui_alert("Properties", text);
}

static void add_to_start(void)
{
    /* The whole menu takes some 74 KiB: it is mapped only while it changes, so the desktop
       stays within the memory of a program. */
    start_menu_t *menu = (start_menu_t *)app_api->mmap(0, sizeof(start_menu_t), MMAP_WRITE, 0, 0);
    if (!menu)
    {
        notify("The Start menu cannot be saved.");
        return;
    }
    static gui_drop_t request;
    char label[GUI_TITLE_CAPACITY];
    request = (gui_drop_t){.kind = GUI_ITEMS_FILES};
    request.count = selection_payload(request.data, sizeof(request.data), label);
    start_load(menu);
    unsigned added = start_add_items(menu, 0, &request);
    if (!added)
        notify("Already in the Start menu.");
    else if (!start_save(menu))
        notify("The Start menu cannot be saved.");
    else
        notify("Added to the Start menu.");
    (void)app_api->munmap((uintptr_t)menu, sizeof(start_menu_t));
}

static void set_wallpaper(int index)
{
    char path[PATH_CAPACITY];
    item_path(index, path);
    text_copy(gui_settings.image, items[index].kind == KIND_LINK ? items[index].target : path,
              sizeof(gui_settings.image));
    gui_settings.wallpaper = WALLPAPER_IMAGE;
    if (settings_save())
        gui_notify_settings();
}

static void item_menu(int index, int x, int y)
{
    if (!items[index].selected)
        select_only(index);
    bool single = selected_count() == 1;
    bool picture = items[index].shows == KIND_IMAGE;
    gui_menu_item_t entries[] = {
        {"Open", 0},
        {"Cut", MENU_SEPARATOR},
        {"Copy", 0},
        {"Add to Start menu", MENU_SEPARATOR},
        {"Use as wallpaper", picture && single ? 0 : MENU_DISABLED},
        {"Rename", MENU_SEPARATOR | (single ? 0 : MENU_DISABLED)},
        {"Delete", 0},
        {"Properties", MENU_SEPARATOR | (single ? 0 : MENU_DISABLED)},
    };
    switch (gui_menu(x + desk_x, y, entries, sizeof(entries) / sizeof(entries[0])))
    {
    case 0:
        open_selected();
        break;
    case 1:
        copy_selection(true);
        break;
    case 2:
        copy_selection(false);
        break;
    case 3:
        add_to_start();
        break;
    case 4:
        set_wallpaper(index);
        break;
    case 5:
        rename_item(index);
        break;
    case 6:
        delete_selected();
        break;
    case 7:
        properties(index);
        break;
    default:
        break;
    }
}

static void save_settings(void)
{
    if (settings_save())
        gui_notify_settings();
    else
        notify("The settings cannot be saved.");
}

/* Arranging also chooses the order that Keep arranged follows. */
static void arrange(uint8_t order)
{
    remember_layout();
    nudge_time = 0;
    if (sort_icons(order))
        save_places();
    else
        --undo_depth;
    gui_refresh();
    if (gui_settings.icon_order != order)
    {
        gui_settings.icon_order = order;
        save_settings();
    }
}

static void desktop_menu(int x, int y)
{
    bool shown = gui_settings.icons_shown;
    uint8_t movable = shown && !gui_settings.icon_lock ? 0 : MENU_DISABLED;
    gui_menu_item_t entries[] = {
        {"New folder", 0},
        {"New text file", 0},
        {"Paste", MENU_SEPARATOR},
        {"Undo move", undo_depth && !gui_settings.icon_keep ? movable : MENU_DISABLED},
        {"Arrange by name", MENU_SEPARATOR | movable},
        {"Arrange by type", movable},
        {"Keep arranged", (gui_settings.icon_keep ? MENU_CHECKED : 0) | movable},
        {"Snap to grid", MENU_SEPARATOR | (gui_settings.icon_grid ? MENU_CHECKED : 0)},
        {"Lock icons", gui_settings.icon_lock ? MENU_CHECKED : 0},
        {"Show icons", shown ? MENU_CHECKED : 0},
        {"Refresh", MENU_SEPARATOR},
        {"Next picture", 0},
        {"Settings...", 0},
    };
    /* Next picture is there only for a picture wallpaper; the cases below name the entries
       by their place in the full list (11 Next picture, 12 Settings) */
    bool picture = gui_settings.wallpaper == WALLPAPER_IMAGE;
    unsigned count = sizeof(entries) / sizeof(entries[0]);
    if (!picture)
        entries[count - 2] = entries[count - 1];
    int choice = gui_menu(x + desk_x, y, entries, picture ? count : count - 1);
    if (!picture && choice == (int)count - 2)
        choice = (int)count - 1;
    switch (choice)
    {
    case 0:
        create_new(true, x, y);
        break;
    case 1:
        create_new(false, x, y);
        break;
    case 2:
        paste(x - cell_w / 2, y - 20);
        break;
    case 3:
        undo_move();
        break;
    case 4:
        arrange(ORDER_NAME);
        break;
    case 5:
        arrange(ORDER_TYPE);
        break;
    case 6:
        if (!gui_settings.icon_keep)
            remember_layout();
        gui_settings.icon_keep = !gui_settings.icon_keep;
        save_settings();
        break;
    case 7:
        gui_settings.icon_grid = !gui_settings.icon_grid;
        save_settings();
        break;
    case 8:
        gui_settings.icon_lock = !gui_settings.icon_lock;
        save_settings();
        break;
    case 9:
        gui_settings.icons_shown = !gui_settings.icons_shown;
        if (!gui_settings.icons_shown)
            select_only(-1);
        save_settings();
        break;
    case 10:
        load();
        break;
    case 11:
        show_next_picture(true);
        break;
    case 12:
    {
        int32_t result = gui_launch(GUI_SETUP, "desktop");
        if (result < 0)
            notify(gui_error_text(result));
        break;
    }
    default:
        break;
    }
}

/* Input */

static void update_band(int x, int y)
{
    int left = x < press_x ? x : press_x;
    int top = y < press_y ? y : press_y;
    band = (rect_t){left, top, (x > press_x ? x : press_x) - left, (y > press_y ? y : press_y) - top};
    for (unsigned i = 0; i < item_count; ++i)
    {
        rect_t area = cell((int)i);
        rect_t icon = {area.x + 16, area.y + 4, cell_w - 32, cell_h - 8};
        rect_t common = rect_intersection(&band, &icon);
        bool inside = common.w > 0 && common.h > 0;
        if (!(gui_mods() & KEY_MOD_CTRL))
            items[i].selected = inside;
        else if (inside)
            items[i].selected = true;
    }
    gui_refresh();
}

static void press(int x, int y, bool twice)
{
    int index = item_at(x, y);
    press_x = x;
    press_y = y;
    press_item = index;
    drag_sent = false;
    if (index < 0)
    {
        if (!(gui_mods() & KEY_MOD_CTRL))
            select_only(-1);
        banding = gui_settings.icons_shown;
        band = (rect_t){x, y, 0, 0};
        return;
    }
    cursor_item = index;
    if (twice)
    {
        /* With single clicks the first click has opened it already. */
        select_only(index);
        if (!gui_settings.single_click)
            open_item(index);
        return;
    }
    if (gui_mods() & KEY_MOD_CTRL)
        items[index].selected = !items[index].selected;
    else if (!items[index].selected)
        select_only(index);
    pressing = true;
    gui_refresh();
}

static void drag(int x, int y)
{
    if (banding)
    {
        update_band(x, y);
        return;
    }
    if (!pressing || press_item < 0 || drag_sent)
        return;
    int dx = x - press_x;
    int dy = y - press_y;
    if (dx * dx + dy * dy < DRAG_DISTANCE * DRAG_DISTANCE || !items[press_item].selected)
        return;
    char data[GUI_PAYLOAD_CAPACITY];
    char label[GUI_TITLE_CAPACITY];
    unsigned count = selection_payload(data, sizeof(data), label);
    if (!count)
        return;
    drag_sent = true;
    pressing = false;
    gui_drag(GUI_ITEMS_FILES, count, label, data);
}

static void release(int x, int y)
{
    if (banding)
    {
        banding = false;
        gui_refresh();
        return;
    }
    if (pressing && !drag_sent && !(gui_mods() & KEY_MOD_CTRL) && item_at(x, y) == press_item)
    {
        select_only(press_item);
        if (gui_settings.single_click && !(gui_mods() & KEY_MOD_SHIFT))
            open_item(press_item);
    }
    pressing = false;
}

static void context(int x, int y)
{
    int index = item_at(x, y);
    if (index >= 0)
        item_menu(index, x, y);
    else
        desktop_menu(x, y);
}

/* Arrow keys go to the nearest icon in that direction. */
static void step(uint8_t key)
{
    if (!item_count)
        return;
    if (cursor_item < 0)
    {
        select_only(0);
        return;
    }
    int best = -1;
    int best_score = 0;
    const item_t *from = &items[cursor_item];
    for (unsigned i = 0; i < item_count; ++i)
    {
        if ((int)i == cursor_item)
            continue;
        int dx = items[i].x - from->x;
        int dy = items[i].y - from->y;
        bool ahead = key == KEY_UP ? dy < 0 && (dx < 0 ? -dx : dx) <= -dy
                     : key == KEY_DOWN ? dy > 0 && (dx < 0 ? -dx : dx) <= dy
                     : key == KEY_LEFT ? dx < 0 && (dy < 0 ? -dy : dy) <= -dx
                                       : dx > 0 && (dy < 0 ? -dy : dy) <= dx;
        if (!ahead)
            continue;
        int score = dx * dx + dy * dy;
        if (best < 0 || score < best_score)
        {
            best = (int)i;
            best_score = score;
        }
    }
    if (best >= 0)
        select_only(best);
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && key == 'v')
        paste(GRID_LEFT, top_edge() + GRID_TOP);
    if (key == KEY_F5)
        load();
    if (!gui_settings.icons_shown)
        return;
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'a')
        {
            for (unsigned i = 0; i < item_count; ++i)
                items[i].selected = true;
            gui_refresh();
        }
        else if (key == 'c' || key == 'x')
            copy_selection(key == 'x');
        else if (key == 'z')
            undo_move();
        else if (key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT)
            nudge(key, (mods & KEY_MOD_SHIFT) != 0);
        return;
    }
    if (key == '\n')
        open_selected();
    else if (key == KEY_UP || key == KEY_DOWN || key == KEY_LEFT || key == KEY_RIGHT)
        step(key);
    else if (key == KEY_DELETE)
        delete_selected();
    else if (key == KEY_F2 && cursor_item >= 0)
        rename_item(cursor_item);
    else if (key == KEY_HOME && item_count)
        select_only(0);
    else if (key == KEY_END && item_count)
        select_only((int)item_count - 1);
    else if (key > ' ' && key < 127)
    {
        /* Typing a letter goes to the next icon whose name starts with it. */
        for (unsigned n = 1; n <= item_count; ++n)
        {
            unsigned i = ((unsigned)(cursor_item < 0 ? 0 : cursor_item) + n) % item_count;
            if (text_upper(items[i].label[0]) == text_upper((char)key))
            {
                select_only((int)i);
                break;
            }
        }
    }
}

static void tick(uint32_t now)
{
    if (now - folder_time >= FOLDER_CHECK_MS && !pressing && !banding)
    {
        folder_time = now;
        if (signature() != folder_signature)
            load();
    }
    uint32_t interval = gui_settings.slideshow * 60000u;
    if (gui_settings.wallpaper == WALLPAPER_IMAGE && interval && now - slide_time >= interval && !pressing &&
        !banding)
        show_next_picture(false);
    if (notice[0] && now - notice_time >= NOTICE_MS)
    {
        rect_t area = notice_area();
        notice[0] = '\0';
        refresh_first(area);
    }
    char time_text[8];
    char suffix[4];
    char date_text[16];
    if (gui_settings.desk_clock && gui_clock_texts(time_text, suffix, date_text) && !text_same(time_text, clock_shown))
    {
        rect_t area = clock_area();
        refresh_first((rect_t){area.x, area.y, area.w + 2, area.h + 2});
    }
}

static void files(const char *folder)
{
    if (text_same_nocase(folder, GUI_DESKTOP_FOLDER) || path_inside(GUI_DESKTOP_FOLDER, folder))
        load();
}

static bool laid_right;
static bool laid_rows;

static void settings(void)
{
    set_spacing();
    if (laid_right != gui_settings.icon_right || laid_rows != gui_settings.icon_rows)
    {
        follow_grid(laid_right, laid_rows);
        laid_right = gui_settings.icon_right;
        laid_rows = gui_settings.icon_rows;
        forget_layouts();
    }
    if (!gui_settings.icons_shown)
        select_only(-1);
    if (gui_settings.wallpaper == WALLPAPER_IMAGE
            ? !image || !text_same(image_source, gui_settings.image) || image_fit != gui_settings.fit ||
                  image_color != wallpaper_bottom()
            : image != 0)
        load_image();
    update_accent();
    load();
}

static void resized(void)
{
    find_first_screen();
    forget_layouts();
    load_image();
    load();
}

static void ignore_close(void)
{
}

/* The pointer, counted from the first screen (desk_x) */
static void press_first(int x, int y, bool twice)
{
    press(x - desk_x, y, twice);
}

static void drag_first(int x, int y)
{
    drag(x - desk_x, y);
}

static void release_first(int x, int y)
{
    release(x - desk_x, y);
}

static void context_first(int x, int y)
{
    context(x - desk_x, y);
}

static void drop_first(const gui_drop_t *dropped)
{
    static gui_drop_t moved;
    moved = *dropped;
    moved.x = (int16_t)(dropped->x - desk_x);
    drop(&moved);
}

static void drag_over_first(int x, int y)
{
    drag_over(x < 0 ? x : x - desk_x, y);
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
    gui_spec_t spec = {.title = "Desktop",
                       .width = (int)info.width,
                       .height = (int)info.height,
                       .role = WINDOW_DESKTOP,
                       .flags = WINDOW_FIXED};
    if (!gui_open(&spec))
        return 1;
    find_first_screen();
    set_spacing();
    laid_right = gui_settings.icon_right;
    laid_rows = gui_settings.icon_rows;
    load_image();
    update_accent();
    load();
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press_first,
                              .drag = drag_first,
                              .release = release_first,
                              .context = context_first,
                              .close = ignore_close,
                              .resize = resized,
                              .drop = drop_first,
                              .drag_over = drag_over_first,
                              .settings = settings,
                              .files = files,
                              .clipboard = clipboard,
                              .tick = tick,
                              .tick_ms = 500});
    return 0;
}
