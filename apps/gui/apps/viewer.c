#include "gui.h"

/* /GUI/Apps/Viewer.bin [file]: shows text files of up to 1 MiB, wrapped at the width of the
   window, and pictures, made smaller when they do not fit. Ctrl+F finds text, F3 finds it
   again; files dropped on the window open in it. With a picture: Left and Right (Page Up and
   Down, Home, End) go through the pictures of its folder, + and - or the wheel zoom (0 fits
   the window, 1 shows every pixel, a double click switches between them), a larger picture
   is dragged around, R turns it right and Shift+R left, F5 starts a slideshow. */

#define WIDTH 600
#define HEIGHT 400
#define BAR_HEIGHT 26 /* the floating glass bar of the field and Open */
#define TEXT_LIMIT (1024u * 1024u)
#define LINE_LIMIT 65536u
#define TEXT_LEFT 8
#define BUTTON_WIDTH 64
#define CARET_MS 500u
#define NOTICE_MS 3000u

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Viewer",
    .keys = "gwfl",
    .colors = {0x8C959Fu, 0xFFFFFFu, 0xD0D7DEu, 0x6E7781u},
    .pixels = {
        "                                ",
        "                                ",
        "      ggggggggggggggg           ",
        "      gwwwwwwwwwwwwwgg          ",
        "      gwwwwwwwwwwwwwgfg         ",
        "      gwwwwwwwwwwwwwgffg        ",
        "      gwwwwwwwwwwwwwgfffg       ",
        "      gwwwwwwwwwwwwwgggggg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllllllwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllllllwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllllllwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllllllwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllllllwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwlllllllllwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gwwwwwwwwwwwwwwwwwwg      ",
        "      gggggggggggggggggggg      ",
        "                                ",
        "                                ",
    },
};

static char field[PATH_CAPACITY] = "/Docs/ReadMe.txt";
static char shown_path[PATH_CAPACITY];
static uint8_t *text;
static uint32_t text_shm;
static uint32_t text_size;
static uint32_t *line_start;
static uint32_t line_shm;
static int line_count;
static int columns = 70;
static bool truncated;
static const char *message;
static scroll_t scroll = {.grab = -1};
static bool caret_visible = true;
static bool field_focus;
static uint32_t caret_time;
static gui_image_t picture;
static uint32_t *scaled;
static uint32_t scaled_shm;
static int scaled_w;
static int scaled_h;
/* the picture's view: zoom in percent (0 fits the window), the part of a larger one shown */
#define ZOOM_LEAST 10
#define ZOOM_MOST 1600
static int zoom;
static int view_x, view_y; /* the picture's top left corner in the window */
static int shown_w, shown_h; /* its size at this zoom */
static bool panning;
static int pan_from_x, pan_from_y, pan_view_x, pan_view_y;
/* the pictures of the shown one's folder, by name, for Left and Right */
#define FOLDER_PICTURES 512
static char folder_names[FOLDER_PICTURES][NAME_CAPACITY];
static int folder_count, folder_at = -1;
static char find_text[40];
static uint32_t find_at; /* offset of the last match, or the start */
static uint32_t found_at = 0xFFFFFFFFu;
static char notice[64];
static uint32_t notice_time;

/* The field and Open float on glass in the middle of the top row when it has room, else just
   below it; the picture or the text fills the window under them. */
static rect_t bar_area, field_area, open_area;
static int top_y; /* below what floats at the top */

static void place_bar(void)
{
    int width = gui_width();
    int half = width / 2 - 150;
    bool in_row = half >= 130;
    gui_set_center(in_row ? half : 0);
    bar_area = in_row ? (rect_t){width / 2 - half, 2, 2 * half, BAR_HEIGHT}
                      : (rect_t){8, GUI_TOP_ROW + 2, width - 16, BAR_HEIGHT};
    top_y = in_row ? GUI_TOP_ROW : bar_area.y + bar_area.h + 4;
    open_area = (rect_t){bar_area.x + bar_area.w - 3 - BUTTON_WIDTH, bar_area.y + 3, BUTTON_WIDTH, BAR_HEIGHT - 6};
    field_area = (rect_t){bar_area.x + 3, bar_area.y + 3, open_area.x - 4 - bar_area.x - 3, BAR_HEIGHT - 6};
    gui_set_glass(&bar_area, 1);
}

static int text_top(void)
{
    return top_y + 6;
}

static int text_height(void)
{
    return gui_height() - top_y;
}

static void show_notice(const char *text_line)
{
    text_copy(notice, text_line, sizeof(notice));
    notice_time = app_api->milliseconds();
    gui_refresh();
}

/* The slideshow (F5): the next picture of the folder every SLIDE_MS, round to the first after
   the last; another key or a click ends it */
#define SLIDE_MS 4000u
static bool slideshow;
static uint32_t slide_time;

static void set_slideshow(bool on)
{
    if (slideshow == on)
        return;
    slideshow = on;
    slide_time = app_api->milliseconds();
    show_notice(on ? "Slideshow: the next picture every 4 seconds. A key or a click ends it." : "Slideshow ended.");
}

/* Text */

static void release(void)
{
    if (text_shm)
        (void)app_api->shm_unmap(text_shm);
    if (line_shm)
        (void)app_api->shm_unmap(line_shm);
    if (scaled_shm)
        (void)app_api->shm_unmap(scaled_shm);
    image_free(&picture);
    text_shm = line_shm = scaled_shm = 0;
    text = 0;
    line_start = 0;
    scaled = 0;
    text_size = 0;
    line_count = 0;
    scaled_w = scaled_h = 0;
}

/* Splits the text into screen lines; long lines wrap at the window width. */
static void build_lines(void)
{
    columns = (gui_width() - SCROLLBAR_WIDTH - 2 * TEXT_LEFT) / FONT_WIDTH;
    if (columns < 8)
        columns = 8;
    uint32_t position = 0;
    line_count = 0;
    while (position < text_size && line_start && (uint32_t)line_count < LINE_LIMIT)
    {
        line_start[line_count++] = position;
        int column = 0;
        while (position < text_size && text[position] != '\n' && column < columns)
        {
            uint8_t c = text[position++];
            if (c == '\t')
                column = (column / 8 + 1) * 8;
            else if (c != '\r')
                ++column;
        }
        while (position < text_size && text[position] == '\r')
            ++position;
        if (position < text_size && text[position] == '\n')
            ++position;
    }
    truncated = position < text_size;
    scroll.total = line_count;
    scroll.visible = (text_height() - 12) / FONT_HEIGHT;
    scroll_clamp(&scroll);
}

static int line_of(uint32_t offset)
{
    int low = 0;
    int high = line_count - 1;
    while (low < high)
    {
        int middle = (low + high + 1) / 2;
        if (line_start[middle] <= offset)
            low = middle;
        else
            high = middle - 1;
    }
    return low;
}

/* Pictures */

/* The zoom that fits the window: smaller pictures stay at their size */
static int fit_zoom(void)
{
    int room_w = gui_width() - 16, room_h = text_height() - 16;
    if (!picture.pixels || room_w < 1 || room_h < 1)
        return 100;
    int zw = room_w * 100 / picture.width, zh = room_h * 100 / picture.height;
    int z = zw < zh ? zw : zh;
    return z > 100 ? 100 : z < 1 ? 1 : z;
}

/* Draws the part of the picture the window shows at the zoom into scaled: smoothly when it
   is smaller than its pixels, each pixel a square when larger. A picture that is smaller than
   the window stands in its middle; a larger one keeps view_x and view_y inside it. */
static void scale_picture(void)
{
    int room_x = 0, room_y = top_y, room_w = gui_width(), room_h = text_height();
    if (!picture.pixels || room_w < 1 || room_h < 1)
        return;
    int z = zoom ? zoom : fit_zoom();
    if (!zoom)
        room_x += 8, room_y += 8, room_w -= 16, room_h -= 16;
    int64_t want_w = (int64_t)picture.width * z / 100, want_h = (int64_t)picture.height * z / 100;
    shown_w = want_w < 1 ? 1 : want_w > 1000000 ? 1000000 : (int)want_w;
    shown_h = want_h < 1 ? 1 : want_h > 1000000 ? 1000000 : (int)want_h;
    if (shown_w <= room_w)
        view_x = room_x + (room_w - shown_w) / 2;
    else
        view_x = view_x > room_x ? room_x : view_x < room_x + room_w - shown_w ? room_x + room_w - shown_w : view_x;
    if (shown_h <= room_h)
        view_y = room_y + (room_h - shown_h) / 2;
    else
        view_y = view_y > room_y ? room_y : view_y < room_y + room_h - shown_h ? room_y + room_h - shown_h : view_y;
    /* the part of the window the picture covers */
    int x0 = view_x > room_x ? view_x : room_x, y0 = view_y > room_y ? view_y : room_y;
    int x1 = view_x + shown_w < room_x + room_w ? view_x + shown_w : room_x + room_w;
    int y1 = view_y + shown_h < room_y + room_h ? view_y + shown_h : room_y + room_h;
    int width = x1 - x0 < 1 ? 1 : x1 - x0, height = y1 - y0 < 1 ? 1 : y1 - y0;
    if (width != scaled_w || height != scaled_h || !scaled)
    {
        if (scaled_shm)
            (void)app_api->shm_unmap(scaled_shm);
        scaled_shm = 0;
        scaled = 0;
        uintptr_t address = 0;
        int32_t shm = app_api->shm_create((uint32_t)(width * height) * 4u, 0, &address);
        if (shm < 0)
            return;
        scaled_shm = (uint32_t)shm;
        scaled = (uint32_t *)(uintptr_t)address;
        scaled_w = width;
        scaled_h = height;
    }
    if (shown_w <= picture.width)
    {
        /* smaller: the source rectangle of what shows, scaled smoothly */
        rect_t part = {(int)((int64_t)(x0 - view_x) * picture.width / shown_w),
                       (int)((int64_t)(y0 - view_y) * picture.height / shown_h), 0, 0};
        part.w = (int)((int64_t)width * picture.width / shown_w);
        part.h = (int)((int64_t)height * picture.height / shown_h);
        part.w = part.w < 1 ? 1 : part.x + part.w > picture.width ? picture.width - part.x : part.w;
        part.h = part.h < 1 ? 1 : part.y + part.h > picture.height ? picture.height - part.y : part.h;
        image_scale_part(&picture, &part, scaled, width, height, width);
        return;
    }
    for (int y = 0; y < height; ++y)
    {
        int sy = (int)((int64_t)(y0 - view_y + y) * picture.height / shown_h);
        const uint32_t *row = picture.pixels + (sy < picture.height ? sy : picture.height - 1) * picture.width;
        uint32_t *out = scaled + y * width;
        for (int x = 0; x < width; ++x)
        {
            int sx = (int)((int64_t)(x0 - view_x + x) * picture.width / shown_w);
            out[x] = row[sx < picture.width ? sx : picture.width - 1];
        }
    }
}

/* Where scaled stands in the window */
static int scaled_x(void)
{
    return view_x > 0 ? view_x : 0;
}

static int scaled_y(void)
{
    return view_y > top_y ? view_y : top_y;
}

static void set_title(void)
{
    char title[GUI_TITLE_CAPACITY];
    char *out = text_append(text_append(title, "Viewer - "), path_name(shown_path));
    if (picture.pixels && text_length(title) + 40 < sizeof(title))
    {
        out = text_append_number(text_append(out, " ("), (uint32_t)picture.width);
        out = text_append_number(text_append(out, " x "), (uint32_t)picture.height);
        if (zoom)
            out = text_append(text_append_number(text_append(out, ", "), (uint32_t)zoom), "%");
        if (folder_count > 1 && folder_at >= 0)
        {
            out = text_append_number(text_append(out, ", "), (uint32_t)folder_at + 1u);
            out = text_append_number(text_append(out, " / "), (uint32_t)folder_count);
        }
        text_append(out, ")");
    }
    gui_set_title(shown_path[0] ? title : app_info.name);
}

/* The pictures of the shown one's folder, sorted by name, and where it stands among them */
static void folder_visit(const file_entry_t *entry)
{
    if (!entry->directory && folder_count < FOLDER_PICTURES && file_kind(entry->name, false) == KIND_IMAGE)
        text_copy(folder_names[folder_count++], entry->name, sizeof(folder_names[0]));
}

static void list_folder(void)
{
    char folder[PATH_CAPACITY];
    text_copy(folder, shown_path, sizeof(folder));
    path_parent(folder);
    folder_count = 0;
    folder_at = -1;
    if (file_list(folder, folder_visit) != FAT32_OK)
        return;
    for (int i = 1; i < folder_count; ++i)
        for (int j = i; j > 0 && text_compare_nocase(folder_names[j - 1], folder_names[j]) > 0; --j)
        {
            char swap[NAME_CAPACITY];
            text_copy(swap, folder_names[j], sizeof(swap));
            text_copy(folder_names[j], folder_names[j - 1], sizeof(swap));
            text_copy(folder_names[j - 1], swap, sizeof(swap));
        }
    for (int i = 0; i < folder_count; ++i)
        if (text_same_nocase(folder_names[i], path_name(shown_path)))
            folder_at = i;
}

static void load(void);

/* The picture step places on in its folder (wrapping around); to_end: the first or last */
static void step_picture(int step, bool to_end)
{
    if (!picture.pixels && !(shown_path[0] && file_kind(shown_path, false) == KIND_IMAGE))
        return;
    list_folder(); /* the folder may have changed */
    if (folder_count < 1)
        return;
    int next = to_end ? (step < 0 ? 0 : folder_count - 1)
                      : ((folder_at < 0 ? 0 : folder_at) + step + folder_count) % folder_count;
    char folder[PATH_CAPACITY], path[PATH_CAPACITY];
    text_copy(folder, shown_path, sizeof(folder));
    path_parent(folder);
    if (next == folder_at || !path_child(path, folder, folder_names[next]))
        return;
    text_copy(field, path, sizeof(field));
    load();
}

/* Turns the picture a quarter right (or left) */
static void turn(bool right)
{
    if (!picture.pixels)
        return;
    int w = picture.width, h = picture.height;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)(w * h) * 4u, 0, &address);
    if (shm < 0)
    {
        show_notice("Not enough RAM to turn the picture.");
        return;
    }
    uint32_t *turned = (uint32_t *)(uintptr_t)address;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            /* turned right, the top row becomes the right column */
            int tx = right ? h - 1 - y : y, ty = right ? x : w - 1 - x;
            turned[ty * h + tx] = picture.pixels[y * w + x];
        }
    image_free(&picture);
    picture = (gui_image_t){.shm = (uint32_t)shm, .pixels = turned, .width = h, .height = w};
    scale_picture();
    set_title();
    gui_refresh();
}

/* Zooms to percent (0 fits), keeping the point at (x, y) of the window where it is */
static void zoom_to(int percent, int x, int y)
{
    if (!picture.pixels)
        return;
    int before = zoom ? zoom : fit_zoom();
    if (percent && percent < ZOOM_LEAST)
        percent = ZOOM_LEAST;
    if (percent > ZOOM_MOST)
        percent = ZOOM_MOST;
    int after = percent ? percent : fit_zoom();
    view_x = x - (int)((int64_t)(x - view_x) * after / before);
    view_y = y - (int)((int64_t)(y - view_y) * after / before);
    zoom = percent;
    scale_picture();
    set_title();
    gui_refresh();
}

/* The next zoom up or down: 10, 25, 50, 75, 100, 150, 200, 300, 400, 800, 1600 percent */
static void zoom_step(int direction, int x, int y)
{
    static const int steps[] = {10, 25, 50, 75, 100, 150, 200, 300, 400, 800, 1600};
    int now = zoom ? zoom : fit_zoom(), count = (int)(sizeof(steps) / sizeof(steps[0]));
    int next = direction > 0 ? steps[count - 1] : steps[0];
    if (direction > 0)
    {
        for (int i = count - 1; i >= 0; --i)
            if (steps[i] > now)
                next = steps[i];
    }
    else
        for (int i = 0; i < count; ++i)
            if (steps[i] < now)
                next = steps[i];
    zoom_to(next, x, y);
}

static void load(void)
{
    char path[PATH_CAPACITY];
    release();
    truncated = false;
    message = 0;
    found_at = 0xFFFFFFFFu;
    scroll.first = 0;
    shown_path[0] = '\0';
    fat32_entry_t entry;
    if (!field[0])
        message = "Type a file path and press Enter.";
    else if (!path_normalize("/", field, path))
        message = "The path is too long.";
    else if (app_api->stat(path, &entry) != FAT32_OK)
        message = "The file cannot be found.";
    else if (entry.directory)
        message = "That is a folder; open it in Files.";
    else if (file_kind(path, false) == KIND_IMAGE)
    {
        text_copy(field, path, sizeof(field));
        text_copy(shown_path, path, sizeof(shown_path));
        message = image_load(path, &picture);
        zoom = 0;
        list_folder();
        scale_picture();
    }
    else
    {
        text_copy(field, path, sizeof(field));
        text_copy(shown_path, path, sizeof(shown_path));
        uint32_t size = entry.size < TEXT_LIMIT ? entry.size : TEXT_LIMIT;
        uintptr_t address = 0;
        uintptr_t lines_address = 0;
        int32_t shm = size ? app_api->shm_create(size, 0, &address) : -1;
        int32_t lines = size ? app_api->shm_create(LINE_LIMIT * 4u, 0, &lines_address) : -1;
        if (!size)
            message = "The file is empty.";
        else if (shm < 0 || lines < 0)
        {
            message = "Not enough RAM for the file.";
            if (shm >= 0)
                (void)app_api->shm_unmap((uint32_t)shm);
            if (lines >= 0)
                (void)app_api->shm_unmap((uint32_t)lines);
        }
        else
        {
            text_shm = (uint32_t)shm;
            line_shm = (uint32_t)lines;
            text = (uint8_t *)(uintptr_t)address;
            line_start = (uint32_t *)(uintptr_t)lines_address;
            uint32_t count = 0;
            fat32_result_t result = app_api->read_at(path, 0, text, size, &count);
            if (result != FAT32_OK)
                message = text_fs_error(result);
            else
            {
                text_size = count;
                build_lines();
                truncated = truncated || entry.size > TEXT_LIMIT;
            }
        }
    }
    set_title();
    gui_refresh();
}

/* Finding */

static bool matches(uint32_t at)
{
    for (unsigned i = 0; find_text[i]; ++i)
        if (at + i >= text_size || text_upper((char)text[at + i]) != text_upper(find_text[i]))
            return false;
    return true;
}

static void find_next(void)
{
    if (!find_text[0] || !text_size)
        return;
    uint32_t start = found_at == 0xFFFFFFFFu ? 0 : found_at + 1;
    for (uint32_t n = 0; n < text_size; ++n)
    {
        uint32_t at = (start + n) % text_size;
        if (matches(at))
        {
            if (found_at != 0xFFFFFFFFu && at <= found_at)
                show_notice("Search went back to the start.");
            found_at = at;
            find_at = at;
            int line = line_of(at);
            if (line < scroll.first || line >= scroll.first + scroll.visible)
                scroll.first = line - scroll.visible / 3;
            scroll_clamp(&scroll);
            gui_refresh();
            return;
        }
    }
    found_at = 0xFFFFFFFFu;
    show_notice("The text is not in the file.");
}

static void find(void)
{
    if (!text_size)
        return;
    if (gui_prompt("Find", "Text to find:", find_text, sizeof(find_text)))
    {
        found_at = 0xFFFFFFFFu;
        find_next();
    }
}

/* Drawing */

static void draw_line(int x, int y, int index)
{
    char line[1024];
    unsigned used = 0;
    uint32_t position = line_start[index];
    uint32_t end = index + 1 < line_count ? line_start[index + 1] : text_size;
    int column = 0;
    int mark_from = -1;
    int mark_to = -1;
    unsigned find_length = text_length(find_text);
    while (position < end && text[position] != '\n' && column < columns && column < 255)
    {
        if (position == found_at)
            mark_from = column;
        if (found_at != 0xFFFFFFFFu && position == found_at + find_length)
            mark_to = column;
        uint8_t c = (uint8_t)text[position];
        if (c >= 0x80)
        {
            /* UTF-8 text shows whole characters; a byte that is not shows as its CP437 one */
            text_char_t one;
            unsigned size = text_char((const char *)text + position, end - position, &one);
            if (column + (int)one.cells > columns || used + size >= sizeof(line))
                break;
            for (unsigned k = 0; k < size; ++k)
                line[used++] = (char)text[position + k];
            position += size;
            column += (int)one.cells;
            continue;
        }
        ++position;
        if (c == '\t')
            do
            {
                line[used++] = ' ';
                ++column;
            } while (column % 8 && column < columns && column < 255);
        else if (c != '\r')
        {
            line[used++] = c >= 32 && c <= 126 ? (char)c : '.';
            ++column;
        }
    }
    if (mark_from >= 0 && mark_to < 0)
        mark_to = column;
    line[used] = '\0';
    if (mark_from >= 0)
        gfx_fill(x + mark_from * FONT_WIDTH, y, (mark_to - mark_from) * FONT_WIDTH, FONT_HEIGHT, theme->selection);
    int font = gfx_font(GFX_FONT_MONO); /* columns */
    gfx_text(x, y, line, COLOR_TEXT);
    (void)gfx_font(font);
}

static void paint(void)
{
    place_bar();
    int width = gui_width();
    int height = text_height();
    if (picture.pixels)
    {
        gfx_fill(0, 0, width, gui_height(), theme->panel);
        if (scaled)
            gfx_blit(scaled_x(), scaled_y(), scaled, scaled_w, scaled_h, scaled_w);
    }
    else
    {
        gfx_fill(0, 0, width - SCROLLBAR_WIDTH, gui_height(), COLOR_FIELD);
        gfx_fill(width - SCROLLBAR_WIDTH, 0, SCROLLBAR_WIDTH, top_y, COLOR_FIELD);
        int row = 0;
        for (; row < scroll.visible && scroll.first + row < line_count; ++row)
            draw_line(TEXT_LEFT, text_top() + row * FONT_HEIGHT, scroll.first + row);
        if (message)
            gfx_text_fit(TEXT_LEFT, text_top(), message, width - 2 * TEXT_LEFT - SCROLLBAR_WIDTH, COLOR_MUTED);
        else if (truncated && row < scroll.visible)
            gfx_text(TEXT_LEFT, text_top() + row * FONT_HEIGHT, "(The rest of the file is not shown.)",
                     COLOR_MUTED);
        scroll_draw(&scroll, width - SCROLLBAR_WIDTH, top_y, height);
    }
    /* The bar floats over what is below it */
    rect_t f = field_area, o = open_area;
    gfx_glass(bar_area.x, bar_area.y, bar_area.w, bar_area.h, bar_area.h / 2);
    gfx_soft_round(f.x, f.y, f.w, f.h, f.h / 2, field_focus ? theme->field : theme->text, field_focus ? 255 : 16);
    if (field_focus)
        gfx_soft_edge(f.x, f.y, f.w, f.h, f.h / 2, theme->accent, 255);
    const char *shown = field;
    while (*shown && gfx_text_width(shown) > f.w - 24)
        shown += text_next(shown, 0);
    int end = gfx_text(f.x + 10, f.y + (f.h - FONT_HEIGHT) / 2, shown, COLOR_TEXT);
    if (field_focus && caret_visible)
        gfx_fill(end + 1, f.y + 3, 2, f.h - 6, COLOR_TEXT);
    gfx_soft_round(o.x, o.y, o.w, o.h, o.h / 2, theme->accent, 255);
    gfx_text(o.x + (o.w - gfx_text_width("Open")) / 2, o.y + (o.h - FONT_HEIGHT) / 2, "Open", theme->on_accent);
    if (notice[0])
    {
        int notice_width = gfx_text_width(notice) + 20;
        int x = width - notice_width - SCROLLBAR_WIDTH - 8;
        int y = gui_height() - 34;
        gfx_fill(x, y, notice_width, 26, 0x1B1F24u);
        gfx_text(x + 10, y + 5, notice, 0xE6EDF3u);
    }
}

/* Input */

static void scroll_text(int rows)
{
    if (scroll_by(&scroll, rows))
        gui_refresh_area(0, top_y, gui_width(), text_height());
}

static void refresh_field(void)
{
    caret_visible = true;
    caret_time = app_api->milliseconds();
    gui_refresh_rect(&field_area);
}

static void key(uint8_t key, uint8_t mods)
{
    unsigned length = text_length(field);
    int page = scroll.visible - 1;
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'f')
            find();
        else if (key == 'l' || key == 'o')
        {
            field_focus = true;
            refresh_field();
        }
        return;
    }
    if (slideshow)
    {
        set_slideshow(false);
        if (key == KEY_F5 || key == 27)
            return;
    }
    if (picture.pixels && !field_focus)
    {
        int middle_x = gui_width() / 2, middle_y = top_y + text_height() / 2;
        switch (key)
        {
        case KEY_F5:
            set_slideshow(true);
            return;
        case KEY_LEFT:
        case KEY_PAGE_UP:
            step_picture(-1, false);
            return;
        case KEY_RIGHT:
        case KEY_PAGE_DOWN:
        case ' ':
            step_picture(1, false);
            return;
        case KEY_HOME:
        case KEY_END:
            step_picture(key == KEY_HOME ? -1 : 1, true);
            return;
        case '+':
        case '=':
            zoom_step(1, middle_x, middle_y);
            return;
        case '-':
            zoom_step(-1, middle_x, middle_y);
            return;
        case '0':
            zoom_to(0, middle_x, middle_y);
            return;
        case '1':
            zoom_to(100, middle_x, middle_y);
            return;
        case 'r':
        case 'R':
            turn(key == 'r');
            return;
        default:
            break;
        }
    }
    switch (key)
    {
    case '\n':
        field_focus = false;
        load();
        break;
    case '\b':
        if (length)
        {
            field[length - 1] = '\0';
            field_focus = true;
            refresh_field();
        }
        break;
    case 27:
        if (field_focus)
        {
            field_focus = false;
            text_copy(field, shown_path, sizeof(field));
            refresh_field();
        }
        else
            gui_quit();
        break;
    case KEY_F3:
        find_next();
        break;
    case KEY_UP:
        scroll_text(-1);
        break;
    case KEY_DOWN:
        scroll_text(1);
        break;
    case KEY_PAGE_UP:
        scroll_text(-page);
        break;
    case KEY_PAGE_DOWN:
    case ' ':
        if (key == ' ' && field_focus)
            goto typed;
        scroll_text(page);
        break;
    case KEY_HOME:
        scroll_text(-line_count);
        break;
    case KEY_END:
        scroll_text(line_count);
        break;
    default:
    typed:
        if (key >= 32 && key <= 126 && length + 1 < sizeof(field))
        {
            if (!field_focus)
            {
                field_focus = true;
                length = 0;
            }
            field[length] = (char)key;
            field[length + 1] = '\0';
            refresh_field();
        }
        break;
    }
}

/* Open acts when it is let go over it */
static bool open_held;

static void press(int x, int y, bool twice)
{
    set_slideshow(false);
    scroll.grab = -1;
    panning = false;
    open_held = false;
    if (rect_contains(&bar_area, x, y))
    {
        if (rect_contains(&open_area, x, y))
            open_held = true;
        else if (rect_contains(&field_area, x, y))
        {
            field_focus = true;
            refresh_field();
        }
        return;
    }
    if (field_focus)
    {
        field_focus = false;
        refresh_field();
    }
    if (picture.pixels && y >= top_y)
    {
        if (twice)
        {
            /* a double click: every pixel at the place clicked, or the whole picture again */
            zoom_to(zoom ? 0 : 100, x, y);
            return;
        }
        panning = true;
        pan_from_x = x, pan_from_y = y;
        pan_view_x = view_x, pan_view_y = view_y;
        return;
    }
    if (!picture.pixels && x >= gui_width() - SCROLLBAR_WIDTH &&
        scroll_press(&scroll, y - top_y, text_height()))
        gui_refresh();
}

static void let_go(int x, int y)
{
    if (open_held && rect_contains(&open_area, x, y))
    {
        field_focus = false;
        load();
    }
    open_held = false;
    panning = false;
}

static void drag(int x, int y)
{
    if (panning && picture.pixels)
    {
        int old_x = view_x, old_y = view_y;
        view_x = pan_view_x + x - pan_from_x;
        view_y = pan_view_y + y - pan_from_y;
        scale_picture();
        if (view_x != old_x || view_y != old_y)
            gui_refresh_area(0, top_y, gui_width(), text_height());
        return;
    }
    if (scroll_drag(&scroll, y - top_y, text_height()))
        gui_refresh();
}

static void wheel(int steps)
{
    if (picture.pixels)
    {
        /* the wheel zooms a picture around the middle of the window */
        zoom_step(steps < 0 ? 1 : -1, gui_width() / 2, top_y + text_height() / 2);
        return;
    }
    scroll_text(steps * 3);
}

static void context(int x, int y)
{
    gui_menu_item_t items[] = {
        {"Open a file...", 0},
        {"Find...", MENU_SEPARATOR | (text_size ? 0 : MENU_DISABLED)},
        {"Find next", text_size && find_text[0] ? 0 : MENU_DISABLED},
        {"Use as wallpaper", MENU_SEPARATOR | (picture.pixels ? 0 : MENU_DISABLED)},
        {"Show in Files", shown_path[0] ? 0 : MENU_DISABLED},
        {"Turn right\tR", MENU_SEPARATOR | (picture.pixels ? 0 : MENU_DISABLED)},
        {zoom ? "Fit the window\t0" : "Actual size\t1", picture.pixels ? 0 : MENU_DISABLED},
        {"Slideshow\tF5", picture.pixels ? 0 : MENU_DISABLED},
    };
    switch (gui_menu(x, y, items, 8))
    {
    case 0:
        field_focus = true;
        field[0] = '\0';
        refresh_field();
        break;
    case 1:
        find();
        break;
    case 2:
        find_next();
        break;
    case 3:
        text_copy(gui_settings.image, shown_path, sizeof(gui_settings.image));
        gui_settings.wallpaper = WALLPAPER_IMAGE;
        if (settings_save())
            gui_notify_settings();
        break;
    case 4:
    {
        int32_t result = gui_launch(GUI_FILES, shown_path);
        if (result < 0)
            show_notice(gui_error_text(result));
        break;
    }
    case 5:
        turn(true);
        break;
    case 6:
        zoom_to(zoom ? 0 : 100, gui_width() / 2, top_y + text_height() / 2);
        break;
    case 7:
        set_slideshow(true);
        break;
    default:
        break;
    }
}

static void drop(const gui_drop_t *dropped)
{
    if (dropped->kind != GUI_ITEMS_FILES)
        return;
    char folder[PATH_CAPACITY];
    char name[PATH_CAPACITY];
    const char *next = items_next(dropped->data, folder, sizeof(folder));
    if (next && items_next(next, name, sizeof(name)) && path_child(field, folder, name))
    {
        field_focus = false;
        load();
    }
}

static void tick(uint32_t now)
{
    if (slideshow && picture.pixels && now - slide_time >= SLIDE_MS)
    {
        slide_time = now;
        step_picture(1, false);
    }
    if (notice[0] && now - notice_time >= NOTICE_MS)
    {
        notice[0] = '\0';
        gui_refresh();
    }
    if (!field_focus || now - caret_time < CARET_MS)
        return;
    caret_time = now;
    caret_visible = !caret_visible;
    gui_refresh_rect(&field_area);
}

static void resized(void)
{
    place_bar();
    if (picture.pixels)
        scale_picture();
    else if (text_size)
    {
        /* The same text stays at the top after the lines wrap again. */
        uint32_t top = line_count ? line_start[scroll.first] : 0;
        build_lines();
        scroll.first = line_count ? line_of(top) : 0;
        scroll_clamp(&scroll);
    }
    else
        scroll.visible = (text_height() - 12) / FONT_HEIGHT;
}

static void files(const char *folder)
{
    char parent[PATH_CAPACITY];
    text_copy(parent, shown_path, sizeof(parent));
    path_parent(parent);
    if (shown_path[0] && text_same_nocase(parent, folder) && !file_exists(shown_path, 0))
    {
        message = "The file was deleted or moved.";
        gui_refresh();
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    const char *argument = text_arguments();
    if (argument[0])
        text_copy(field, argument, sizeof(field));
    gui_spec_t spec = {.title = app_info.name,
                       .width = WIDTH,
                       .height = HEIGHT,
                       .min_width = 260,
                       .min_height = 140,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    place_bar();
    load();
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .release = let_go,
                              .drag = drag,
                              .wheel = wheel,
                              .context = context,
                              .resize = resized,
                              .drop = drop,
                              .files = files,
                              .tick = tick,
                              .tick_ms = 100});
    release();
    return 0;
}
