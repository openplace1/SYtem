#include "ui.h"

/* /GUI/Apps/CharacterMap.bin: all 256 characters of the system font (code page 437) and the color
   emoji of /GUI/EMOJI.TXT with a large preview. Double-click, Enter or Select adds a character
   to the text to copy, which is UTF-8 like all desktop text. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Character map",
    .keys = "abcde",
    .colors = {0x4A5568u, 0xB8C0CCu, 0xFFFFFFu, 0x3A4250u, 0x2F81F7u},
    .pixels = {
        "                                ",
        "                                ",
        "  aaaaaaabaaaaaabaaaaaabaaaaaa  ",
        "  accccccbccccccbccccccbccccca  ",
        "  acdddccbccccccbcdddccbcdddca  ",
        "  acdddccbccccccbcdddccbcdddca  ",
        "  acdddccbccccccbcdddccbcdddca  ",
        "  accccccbccccccbccccccbccccca  ",
        "  accccccbccccccbccccccbccccca  ",
        "  bbbbbbbeeeeeeeebbbbbbbbbbbbb  ",
        "  acccccceeeeeeeeccccccbccccca  ",
        "  acccccceeecceeeccccccbcdddca  ",
        "  acccccceeecceeeccccccbcdddca  ",
        "  acccccceeeccceeccccccbcdddca  ",
        "  acccccceeceeceeccccccbccccca  ",
        "  acccccceeceeceeccccccbccccca  ",
        "  bbbbbbbeeeeeeeebbbbbbbbbbbbb  ",
        "  accccccbccccccbccccccbccccca  ",
        "  acdddccbccccccbcdddccbccccca  ",
        "  acdddccbccccccbcdddccbccccca  ",
        "  acdddccbccccccbcdddccbccccca  ",
        "  accccccbccccccbccccccbccccca  ",
        "  accccccbccccccbccccccbccccca  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  accccccbccccccbccccccbccccca  ",
        "  accccccbcdddccbccccccbcdddca  ",
        "  accccccbcdddccbccccccbcdddca  ",
        "  accccccbcdddccbccccccbcdddca  ",
        "  accccccbccccccbccccccbccccca  ",
        "  aaaaaaabaaaaaabaaaaaabaaaaaa  ",
        "                                ",
        "                                ",
    },
};

#define COLUMNS 32
#define ROWS 8
#define CELL_W 16
#define CELL_H 24
#define EMOJI_CELL 24
#define EMOJI_COLUMNS (COLUMNS * CELL_W / EMOJI_CELL)
#define EMOJI_FILE "/GUI/EMOJI.TXT"
#define EMOJI_DATA (96u * 1024u)
#define EMOJI_LIMIT 2400
#define TOP 40

typedef struct
{
    const char *emoji;
    const char *name;
} emoji_t;

static ui_widget_t widgets[16];
static ui_widget_t *tabs;
static ui_widget_t *grid;
static ui_widget_t *bar;
static ui_widget_t *preview;
static ui_widget_t *copy_field;
static ui_widget_t *status;
static char copy_text[128];
static char status_text[96];
static int chosen = 'A';
static int hover = -1;
static char emoji_data[EMOJI_DATA];
static emoji_t emoji[EMOJI_LIMIT];
static int emoji_count;
static int emoji_chosen;
static scroll_t emoji_scroll = {.grab = -1};

static bool emoji_page(void)
{
    return tabs->value == 1;
}

static void load_emoji(void)
{
    uint32_t size = 0;
    if (app_api->read_at(EMOJI_FILE, 0, (uint8_t *)emoji_data, EMOJI_DATA - 1, &size) != FAT32_OK)
        return;
    emoji_data[size] = '\0';
    for (char *line = emoji_data; *line && emoji_count < EMOJI_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        /* group, emoji and name, apart by tabs */
        char *fields[3] = {line, 0, 0};
        for (int i = 1; i < 3; ++i)
        {
            char *tab = fields[i - 1];
            while (*tab && *tab != '\t')
                ++tab;
            if (!*tab)
                break;
            *tab = '\0';
            fields[i] = tab + 1;
        }
        if (line[0] != '#' && fields[2])
            emoji[emoji_count++] = (emoji_t){fields[1], fields[2]};
        line = next;
    }
    emoji_scroll.total = (emoji_count + EMOJI_COLUMNS - 1) / EMOJI_COLUMNS;
    emoji_scroll.visible = ROWS;
}

static const char *kind_of(int c)
{
    if (c == 0)
        return "Empty";
    if (c < 32)
        return "Symbol (control code)";
    if (c == 32)
        return "Space";
    if (c >= '0' && c <= '9')
        return "Digit";
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        return "Latin letter";
    if (c < 127)
        return "Punctuation or symbol";
    if (c == 127)
        return "House";
    if (c <= 154 || (c >= 160 && c <= 165))
        return "Accented letter";
    if (c <= 159)
        return "Currency or symbol";
    if (c <= 175)
        return "Punctuation or symbol";
    if (c <= 178 || c == 219 || (c >= 220 && c <= 223))
        return "Shade or block";
    if (c <= 218)
        return "Box drawing";
    if (c <= 235)
        return "Greek letter";
    if (c <= 254)
        return "Math symbol";
    return "Non-breaking space";
}

/* The chosen character as UTF-8 */
static const char *chosen_text(void)
{
    static char text[8];
    if (emoji_page())
        return emoji_chosen < emoji_count ? emoji[emoji_chosen].emoji : "";
    text_append_utf8(text, text_vga_code((uint8_t)chosen));
    return chosen ? text : "";
}

static void paint_grid(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->field);
    if (emoji_page())
    {
        for (int row = 0; row < ROWS; ++row)
            for (int column = 0; column < EMOJI_COLUMNS; ++column)
            {
                int i = (emoji_scroll.first + row) * EMOJI_COLUMNS + column;
                if (i >= emoji_count)
                    break;
                int x = a.x + column * EMOJI_CELL, y = a.y + row * EMOJI_CELL;
                if (i == emoji_chosen)
                    gfx_fill(x, y, EMOJI_CELL, EMOJI_CELL, theme->accent);
                else if (i == hover)
                    gfx_blend(x, y, EMOJI_CELL, EMOJI_CELL, theme->accent, 60);
                gfx_text(x + (EMOJI_CELL - 16) / 2, y + (EMOJI_CELL - 16) / 2, emoji[i].emoji,
                         theme->text);
            }
        if (!emoji_count)
            gfx_text(a.x + 8, a.y + 8, "No " EMOJI_FILE, theme->muted);
    }
    else
    {
        for (int i = 0; i <= COLUMNS; ++i)
            gfx_fill(a.x + i * CELL_W, a.y, 1, ROWS * CELL_H + 1, theme->line);
        for (int i = 0; i <= ROWS; ++i)
            gfx_fill(a.x, a.y + i * CELL_H, COLUMNS * CELL_W + 1, 1, theme->line);
        for (int c = 0; c < 256; ++c)
        {
            int x = a.x + (c % COLUMNS) * CELL_W;
            int y = a.y + (c / COLUMNS) * CELL_H;
            bool picked = c == chosen;
            if (picked)
                gfx_fill(x + 1, y + 1, CELL_W - 1, CELL_H - 1, theme->accent);
            else if (c == hover)
                gfx_blend(x + 1, y + 1, CELL_W - 1, CELL_H - 1, theme->accent, 60);
            if (c)
                gfx_glyph(x + (CELL_W - FONT_WIDTH) / 2, y + (CELL_H - FONT_HEIGHT) / 2,
                          (uint8_t)c, picked ? theme->on_accent : theme->text);
        }
    }
    if (ui_focused(widget))
        gfx_frame(a.x - 2, a.y - 2, COLUMNS * CELL_W + 5, ROWS * CELL_H + 5, theme->accent);
}

static void paint_preview(ui_widget_t *widget)
{
    rect_t a = widget->area;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    const char *text = chosen_text();
    int scale = emoji_page() ? 4 : 5;
    int width = gfx_text_width(text) * scale;
    if (text[0])
        gfx_text_scaled(a.x + (a.w - width) / 2, a.y + (a.h - FONT_HEIGHT * scale) / 2, text,
                        scale, theme->text);
}

static void update_status(void)
{
    if (emoji_page())
        text_copy(status_text, emoji_chosen < emoji_count ? emoji[emoji_chosen].name : "",
                  sizeof(status_text));
    else
    {
        char *end = text_append_number(text_append(status_text, "Character "), (uint32_t)chosen);
        end = text_append(end, "  (0x");
        end = text_append_hex(end, (uint32_t)chosen, 2);
        end = text_append(end, ", U+");
        end = text_append_hex(end, text_vga_code((uint8_t)chosen), 4);
        end = text_append(end, ")  ");
        text_append(end, kind_of(chosen));
    }
    ui_refresh(status);
    ui_refresh(preview);
    ui_refresh(grid);
    ui_refresh(bar);
}

static void add_chosen(void)
{
    const char *text = chosen_text();
    unsigned length = text_length(copy_text), size = text_length(text);
    if (!size || length + size >= sizeof(copy_text))
        return;
    text_append(copy_text + length, text);
    copy_field->caret = copy_field->anchor = (int)(length + size);
    ui_refresh(copy_field);
}

static void choose(int c)
{
    if (emoji_page())
    {
        emoji_chosen = c < 0 ? 0 : (c >= emoji_count ? emoji_count - 1 : c);
        int row = emoji_chosen / EMOJI_COLUMNS;
        if (row < emoji_scroll.first)
            emoji_scroll.first = row;
        else if (row >= emoji_scroll.first + ROWS)
            emoji_scroll.first = row - ROWS + 1;
    }
    else
        chosen = c < 0 ? 0 : (c > 255 ? 255 : c);
    update_status();
}

static void grid_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    int c = -1;
    if (event == UI_MOUSE_WHEEL)
    {
        if (emoji_page() && scroll_by(&emoji_scroll, x * 3))
            update_status();
        return;
    }
    if (emoji_page())
    {
        int column = x / EMOJI_CELL, row = y / EMOJI_CELL;
        if (x >= 0 && y >= 0 && column < EMOJI_COLUMNS && row < ROWS)
            c = (emoji_scroll.first + row) * EMOJI_COLUMNS + column;
        if (c >= emoji_count)
            c = -1;
    }
    else
    {
        int column = x / CELL_W, row = y / CELL_H;
        if (x >= 0 && y >= 0 && column < COLUMNS && row < ROWS)
            c = row * COLUMNS + column;
    }
    switch (event)
    {
    case UI_MOUSE_PRESS:
    case UI_MOUSE_DRAG:
        if (c >= 0)
            choose(c);
        break;
    case UI_MOUSE_DOUBLE:
        if (c >= 0)
        {
            choose(c);
            add_chosen();
        }
        break;
    case UI_MOUSE_MOVE:
        if (c != hover)
        {
            hover = c;
            ui_refresh(grid);
        }
        break;
    case UI_MOUSE_LEAVE:
        hover = -1;
        ui_refresh(grid);
        break;
    default:
        break;
    }
}

static bool grid_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return false;
    int at = emoji_page() ? emoji_chosen : chosen;
    int columns = emoji_page() ? EMOJI_COLUMNS : COLUMNS;
    switch (key)
    {
    case KEY_LEFT: choose(at - 1); return true;
    case KEY_RIGHT: choose(at + 1); return true;
    case KEY_UP: choose(at - columns); return true;
    case KEY_DOWN: choose(at + columns); return true;
    case KEY_PAGE_UP: choose(at - columns * ROWS); return true;
    case KEY_PAGE_DOWN: choose(at + columns * ROWS); return true;
    case KEY_HOME: choose(at - at % columns); return true;
    case KEY_END: choose(at - at % columns + columns - 1); return true;
    case '\n':
    case ' ': add_chosen(); return true;
    default: return false;
    }
}

static void tab_changed(ui_widget_t *widget)
{
    (void)widget;
    hover = -1;
    update_status();
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(grid);
}

static void select_clicked(ui_widget_t *widget)
{
    (void)widget;
    add_chosen();
}

static void copy_clicked(ui_widget_t *widget)
{
    (void)widget;
    const char *text = copy_text[0] ? copy_text : chosen_text();
    if (text[0])
        ui_copy(text, text_length(text));
}

static void clear_clicked(ui_widget_t *widget)
{
    (void)widget;
    copy_text[0] = '\0';
    copy_field->caret = copy_field->anchor = copy_field->offset = 0;
    ui_refresh(copy_field);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_emoji();
    int grid_w = COLUMNS * CELL_W + 1;
    gui_spec_t spec = {.title = "Character map",
                       .width = grid_w + 32 + SCROLLBAR_WIDTH,
                       .height = 400,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    static const char *const tab_names[] = {"System font", "Emoji"};
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    tabs = ui_tabs(8, 6, -8, tab_names, 2, tab_changed);
    grid = ui_canvas(16, TOP, grid_w, ROWS * CELL_H + 1, paint_grid, grid_mouse);
    grid->key = grid_key;
    grid->flags |= UI_FOCUSABLE;
    bar = ui_scrollbar(16 + grid_w + 2, TOP, SCROLLBAR_WIDTH, ROWS * CELL_H + 1, &emoji_scroll,
                       false, scrolled);
    bar->page = 2;
    int below = TOP + ROWS * CELL_H + 14;
    preview = ui_canvas(16, below, 100, 100, paint_preview, 0);
    ui_label(132, below + 4, -16, "Characters to copy:");
    copy_field = ui_field(132, below + 24, -16, copy_text, sizeof(copy_text), 0);
    ui_button(132, below + 62, 100, "Select", select_clicked)->flags |= UI_DEFAULT;
    ui_button(240, below + 62, 100, "Copy", copy_clicked);
    ui_button(348, below + 62, 100, "Clear", clear_clicked);
    status = ui_status(status_text);
    ui_focus(grid);
    update_status();
    ui_run(0);
    return 0;
}
