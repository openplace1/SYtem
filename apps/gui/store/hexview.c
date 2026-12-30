#include "ui.h"

/* HEXVIEW.BIN, a sample program of SYStore (/Store/HEXVIEW): any file as bytes. Rows of 16
   bytes with their offset, hexadecimal and ASCII; a click or the arrows choose a byte, whose
   values as 8, 16 and 32-bit numbers (little endian) show at the bottom. Go to jumps to a
   hexadecimal offset, Find looks for text or hex bytes ("4D 5A"). The file is read a screen
   at a time, so its size does not matter. */

#define ROW_BYTES 16
#define ROW_HEIGHT 18
#define TOP (UI_TOOLBAR_HEIGHT + 8)
#define FIND_CHUNK 4096u

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Hex Viewer",
    .keys = "bdgwy",
    .colors = {0x0D1117u, 0x30363Du, 0x3FB950u, 0xE6EDF3u, 0xF2CC60u},
    .pixels = {
        "                                ",
        "                                ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbddddddddddddddddddddddddddbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbyybyybbyyyybbb ",
        " bbggbggbbwwbwwbbyybyybbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbggbggbbwwbwwbbwwbwwbbyyyybbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

static ui_widget_t widgets[24];
static ui_widget_t *view;
static ui_widget_t *bar;
static ui_widget_t *status;
static scroll_t rows;
static char path[PATH_CAPACITY];
static uint32_t file_size;
static bool opened;
static uint32_t chosen;
static char goto_text[12];
static char find_text[48];
static char status_text[160];
static uint8_t screen[ROW_BYTES * 128];
static uint32_t screen_first = 0xFFFFFFFFu, screen_count;

static void say(void)
{
    char *end = status_text;
    if (!opened)
        end = text_append(end, "Open a file (Ctrl+O), or drop one here.");
    else
    {
        end = text_append(text_append(end, path_name(path)), "  ");
        end = text_append(text_append_size(end, file_size), "   offset 0x");
        end = text_append_hex(end, chosen, 8);
        uint8_t bytes[4] = {0};
        uint32_t count = 0;
        if (chosen < file_size)
            (void)app_api->read_at(path, chosen, bytes, 4, &count);
        if (count)
        {
            end = text_append_number(text_append(end, "   u8 "), bytes[0]);
            if (count >= 2)
                end = text_append_number(text_append(end, "   u16 "), (uint32_t)(bytes[0] | bytes[1] << 8));
            if (count >= 4)
                text_append_number(text_append(end, "   u32 "),
                                   bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
                                       (uint32_t)bytes[3] << 24);
        }
    }
    ui_set_text(status, status_text);
}

static int visible_rows(void)
{
    return view->area.h / ROW_HEIGHT;
}

static void fit(void)
{
    rows.total = (int)((file_size + ROW_BYTES - 1) / ROW_BYTES);
    rows.visible = visible_rows();
    scroll_clamp(&rows);
    ui_refresh(bar);
}

static void load(const char *wanted)
{
    fat32_entry_t entry;
    char full[PATH_CAPACITY];
    if (!path_normalize("/", wanted, full) || app_api->stat(full, &entry) != FAT32_OK ||
        entry.directory)
    {
        gui_alert("Hex Viewer", "This file cannot be opened.");
        return;
    }
    text_copy(path, full, sizeof(path));
    file_size = entry.size;
    opened = true;
    chosen = 0;
    rows.first = 0;
    screen_first = 0xFFFFFFFFu;
    char title[PATH_CAPACITY + 16];
    text_append(text_append(title, path_name(path)), " - Hex Viewer");
    gui_set_title(title);
    fit();
    say();
    ui_refresh(0);
}

/* The bytes of the rows on screen, read once for each scroll position */
static void read_screen(void)
{
    uint32_t start = (uint32_t)rows.first * ROW_BYTES;
    uint32_t wanted = (uint32_t)visible_rows() * ROW_BYTES;
    if (wanted > sizeof(screen))
        wanted = sizeof(screen);
    if (start == screen_first && wanted == screen_count)
        return;
    screen_first = start;
    screen_count = wanted;
    uint32_t got = 0;
    if (app_api->read_at(path, start, screen, wanted, &got) != FAT32_OK)
        got = 0;
    for (uint32_t i = got; i < wanted; ++i)
        screen[i] = 0;
}

static int column_x(int column)
{
    return 10 * FONT_WIDTH + column * 3 * FONT_WIDTH + (column >= 8 ? FONT_WIDTH : 0);
}

static int ascii_x(void)
{
    return column_x(ROW_BYTES) + 2 * FONT_WIDTH;
}

static void paint_bytes(ui_widget_t *widget);

static void paint_view(ui_widget_t *widget)
{
    (void)gfx_font(GFX_FONT_MONO); /* columns of bytes; the rest of the window is drawn after */
    paint_bytes(widget);
    (void)gfx_font(GFX_FONT_SANS);
}

static void paint_bytes(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, 0x0D1117u);
    if (!opened)
    {
        const char *hint = "No file. Open one with the button above.";
        gfx_text(a.x + (a.w - gfx_text_width(hint)) / 2, a.y + a.h / 2 - 8, hint, 0x8B949Eu);
        return;
    }
    read_screen();
    int count = visible_rows();
    for (int r = 0; r < count; ++r)
    {
        uint32_t offset = (uint32_t)(rows.first + r) * ROW_BYTES;
        if (offset >= file_size)
            break;
        int y = a.y + r * ROW_HEIGHT + 1;
        char text[12];
        text_append_hex(text, offset, 8);
        gfx_text(a.x + 6, y, text, 0x8B949Eu);
        for (int c = 0; c < ROW_BYTES && offset + (uint32_t)c < file_size; ++c)
        {
            uint8_t byte = screen[r * ROW_BYTES + c];
            bool selected = offset + (uint32_t)c == chosen;
            int x = a.x + 6 + column_x(c);
            int ax = a.x + 6 + ascii_x() + c * FONT_WIDTH;
            if (selected)
            {
                gfx_fill(x - 2, y - 1, 2 * FONT_WIDTH + 4, FONT_HEIGHT + 1, 0x1F6FEBu);
                gfx_fill(ax, y - 1, FONT_WIDTH, FONT_HEIGHT + 1, 0x1F6FEBu);
            }
            char hex[4];
            text_append_hex(hex, byte, 2);
            uint32_t color = selected ? 0xFFFFFFu : byte == 0 ? 0x484F58u : byte < 32 || byte > 126 ? 0xD29922u : 0x7EE787u;
            gfx_text(x, y, hex, color);
            char one[2] = {byte >= 32 && byte <= 126 ? (char)byte : '.', 0};
            gfx_text(ax, y, one, selected ? 0xFFFFFFu : byte >= 32 && byte <= 126 ? 0xE6EDF3u : 0x484F58u);
        }
    }
    gfx_fill(a.x + 6 + ascii_x() - FONT_WIDTH, a.y, 1, a.h, 0x30363Du);
}

static void show_chosen(void)
{
    int row = (int)(chosen / ROW_BYTES);
    if (row < rows.first)
        rows.first = row;
    else if (row >= rows.first + rows.visible)
        rows.first = row - rows.visible + 1;
    scroll_clamp(&rows);
    say();
    ui_refresh(0);
}

static void view_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_WHEEL)
    {
        if (scroll_by(&rows, x * 3))
            ui_refresh(0);
        return;
    }
    if (!opened || (event != UI_MOUSE_PRESS && event != UI_MOUSE_DRAG))
        return;
    int row = rows.first + y / ROW_HEIGHT;
    int column = -1;
    x -= 6;
    if (x >= ascii_x())
        column = (x - ascii_x()) / FONT_WIDTH;
    else
        for (int c = 0; c < ROW_BYTES; ++c)
            if (x >= column_x(c) - FONT_WIDTH / 2 && x < column_x(c) + 2 * FONT_WIDTH + FONT_WIDTH / 2)
                column = c;
    if (column < 0 || column >= ROW_BYTES)
        return;
    uint32_t offset = (uint32_t)row * ROW_BYTES + (uint32_t)column;
    if (offset < file_size)
    {
        chosen = offset;
        say();
        ui_refresh(view);
    }
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(view);
}

static void open_clicked(ui_widget_t *widget)
{
    (void)widget;
    char wanted[PATH_CAPACITY];
    text_copy(wanted, opened ? path : "/", sizeof(wanted));
    if (opened)
        path_parent(wanted);
    if (ui_open_file("Open", 0, wanted, sizeof(wanted)))
        load(wanted);
}

static void goto_clicked(ui_widget_t *widget)
{
    (void)widget;
    uint32_t offset = 0;
    const char *text = goto_text;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text += 2;
    if (!opened || !text_parse_hex(text, &offset) || offset >= file_size)
    {
        gui_alert("Go to", "Type a hexadecimal offset inside the file, such as 1F0.");
        return;
    }
    chosen = offset;
    show_chosen();
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* "4D 5A 90" as bytes; otherwise the text itself */
static unsigned pattern_of(uint8_t *pattern, unsigned capacity)
{
    unsigned count = 0;
    bool hex = true;
    for (const char *p = find_text; *p && hex;)
    {
        if (*p == ' ')
        {
            ++p;
            continue;
        }
        if (hex_digit(p[0]) < 0 || hex_digit(p[1]) < 0 || (p[2] && p[2] != ' ') || count == capacity)
            hex = false;
        else
        {
            pattern[count++] = (uint8_t)(hex_digit(p[0]) << 4 | hex_digit(p[1]));
            p += 2;
        }
    }
    if (hex && count)
        return count;
    count = 0;
    for (const char *p = find_text; *p && count < capacity; ++p)
        pattern[count++] = (uint8_t)*p;
    return count;
}

static void find_clicked(ui_widget_t *widget)
{
    (void)widget;
    uint8_t pattern[sizeof(find_text)];
    unsigned length = pattern_of(pattern, sizeof(pattern));
    if (!opened || !length)
        return;
    static uint8_t chunk[FIND_CHUNK + sizeof(find_text)];
    for (uint32_t at = chosen + 1; at < file_size; at += FIND_CHUNK)
    {
        uint32_t got = 0;
        if (app_api->read_at(path, at, chunk, FIND_CHUNK + length - 1, &got) != FAT32_OK)
            break;
        for (uint32_t i = 0; i + length <= got && i < FIND_CHUNK; ++i)
        {
            unsigned k = 0;
            while (k < length && chunk[i + k] == pattern[k])
                ++k;
            if (k == length)
            {
                chosen = at + i;
                show_chosen();
                return;
            }
        }
    }
    gui_alert("Find", "Not found after the chosen byte.");
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'o' || key == 'O' || key == 15))
    {
        open_clicked(0);
        return;
    }
    if (!opened)
        return;
    int64_t at = chosen;
    int page = rows.visible > 1 ? rows.visible - 1 : 1;
    switch (key)
    {
    case KEY_LEFT: at -= 1; break;
    case KEY_RIGHT: at += 1; break;
    case KEY_UP: at -= ROW_BYTES; break;
    case KEY_DOWN: at += ROW_BYTES; break;
    case KEY_PAGE_UP: at -= (int64_t)page * ROW_BYTES; break;
    case KEY_PAGE_DOWN: at += (int64_t)page * ROW_BYTES; break;
    case KEY_HOME: at = (mods & KEY_MOD_CTRL) ? 0 : at - at % ROW_BYTES; break;
    case KEY_END: at = (mods & KEY_MOD_CTRL) ? (int64_t)file_size - 1 : at - at % ROW_BYTES + ROW_BYTES - 1; break;
    default: return;
    }
    if (at < 0)
        at = 0;
    if (at >= (int64_t)file_size)
        at = file_size ? (int64_t)file_size - 1 : 0;
    chosen = (uint32_t)at;
    show_chosen();
}

static void dropped(const gui_drop_t *drop)
{
    char line[PATH_CAPACITY];
    if (items_next(drop->data, line, sizeof(line)))
        load(line);
}

static void resized(void)
{
    fit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = "Hex Viewer", .width = 672, .height = 440, .min_width = 672, .min_height = 260,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_button(8, 4, 80, "Open...", open_clicked);
    ui_label(100, 9, 50, "Go to");
    ui_field(146, 4, 90, goto_text, sizeof(goto_text), 0);
    ui_button(240, 4, 40, "Go", goto_clicked);
    ui_label(296, 9, 40, "Find");
    ui_field(334, 4, -60, find_text, sizeof(find_text), 0);
    ui_button(-56, 4, 48, "Next", find_clicked);
    view = ui_canvas(8, TOP, -8 - SCROLLBAR_WIDTH, -8 - UI_STATUS_HEIGHT, paint_view, view_mouse);
    view->flags |= UI_OPAQUE;
    bar = ui_scrollbar(-8 - SCROLLBAR_WIDTH, TOP, SCROLLBAR_WIDTH, -8 - UI_STATUS_HEIGHT, &rows, false, scrolled);
    status = ui_status(status_text);
    ui_layout();
    const char *argument = text_arguments();
    if (argument && argument[0])
        load(argument);
    else
        say();
    fit();
    ui_run(&(gui_handlers_t){.key = key, .resize = resized, .drop = dropped});
    return 0;
}
