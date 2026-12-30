#include "ui.h"

/* /GUI/Apps/Controls.bin: every widget of the SDK (ui.h) on five pages. It is also the example
   for writing programs with the SDK; /Docs/SDK.txt walks through it. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Controls",
    .keys = "abcde",
    .colors = {0x4A5568u, 0x2F81F7u, 0xF4F6FAu, 0xFFFFFFu, 0x8C959Fu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        "  abbbbbbbbbbbbbbbbbbbbbbbbbba  ",
        "  abbbbbbbbbbbbbbbbbbbbbbbbbba  ",
        "  abbbbbbbbbbbbbbbbbbbbbbbbbba  ",
        "  abbbbbbbbbbbbbbbbbbbbbbbbbba  ",
        "  acccccccccccccccccccccccccca  ",
        "  acccccccccccccccccccccccccca  ",
        "  acccaaaabaccccccccccccccccca  ",
        "  acccadddbaccccccccccccccccca  ",
        "  acccabdbdacceeeeeeeeeeeeccca  ",
        "  acccadbbdacceeeeeeeeeeeeccca  ",
        "  acccadbddaccccccccccccccccca  ",
        "  acccaaaaaaccccccccccccccccca  ",
        "  acccccccccccccccccccccccccca  ",
        "  acccccccccccaaaaccccccccccca  ",
        "  acccccccccccaddaccccccccccca  ",
        "  acccbbbbbbbbaddaeeeeeeeeccca  ",
        "  acccbbbbbbbbaddaeeeeeeeeccca  ",
        "  acccccccccccaddaccccccccccca  ",
        "  acccccccccccaaaaccccccccccca  ",
        "  acccccccccccccccccccccccccca  ",
        "  acccccccccccccccccccccccccca  ",
        "  acccccccccccccccccccccccccca  ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    PAGE_BUTTONS = 1,
    PAGE_TEXT,
    PAGE_LISTS,
    PAGE_VALUES,
    PAGE_DRAWING
};

#define GROUP_SIZE 1
#define CANVAS_ROWS 60

static ui_widget_t widgets[96];
static ui_widget_t *status;
static ui_widget_t *progress;
static ui_widget_t *slider_value;
static ui_widget_t *list_choice;
static ui_widget_t *canvas;
static ui_widget_t *disabled_button;
static char status_text[96] = "Ready.";
static char slider_text[16] = "50";
static char choice_text[48] = "Chosen: Apples";
static char name[40] = "SYtem";
static char number[8] = "42";
static char locked[24] = "Cannot change";
static char page_text[16] = "Page 1 of 5";
static const char *status_items[1] = {page_text};
static scroll_t canvas_scroll = {.grab = -1};
static uint32_t pen_color = 0x2F81F7;
static int pen_size = 2;
static bool running = true;

static const char *const pages[] = {"Buttons", "Text", "Lists", "Values", "Drawing"};
static const char *const fruits[] = {
    "Apples", "Apricots", "Bananas", "Blackberries", "Blueberries", "Cherries", "Coconuts",
    "Cranberries", "Dates", "Figs", "Grapes", "Grapefruit", "Guavas", "Kiwis", "Lemons", "Limes",
    "Lychees", "Mangoes", "Melons", "Nectarines", "Oranges", "Papayas", "Peaches", "Pears",
    "Pineapples", "Plums", "Pomegranates", "Quinces", "Raspberries", "Strawberries", "Watermelons"};
static const char *const sizes[] = {"Small", "Medium", "Large", "Huge"};

/* Dots drawn on the canvas, kept as rows of the scrolled sheet. */
#define DOT_LIMIT 8192
typedef struct
{
    int16_t x;
    int16_t y;
    uint8_t size;
    uint32_t color;
} dot_t;

static dot_t dots[DOT_LIMIT];
static int dot_count;
static int last_x;
static int last_y;

static void say(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_set_text(status, status_text);
}

static void say_widget(const char *what, ui_widget_t *widget)
{
    char text[96];
    char *end = text_append(text_append(text, what), widget->text[0] ? widget->text : "");
    if (widget->type == UI_CHECK)
        text_append(end, widget->value ? " is on" : " is off");
    say(text);
}

/* Page 1: buttons, checks and radios. */

static void clicked(ui_widget_t *widget)
{
    say_widget("Clicked ", widget);
}

static void toggled(ui_widget_t *widget)
{
    say_widget("", widget);
    if (widget->id == 1)
        ui_enable(disabled_button, widget->value);
}

static void size_chosen(ui_widget_t *widget)
{
    say_widget("Size: ", widget);
}

static void ask(ui_widget_t *widget)
{
    (void)widget;
    char answer[32] = "";
    if (gui_prompt("Question", "What is your name?", answer, sizeof(answer)) && answer[0])
    {
        char text[64];
        text_append(text_append(text, "Hello, "), answer);
        say(text);
    }
}

/* Page 2: text. */

static void typed(ui_widget_t *widget)
{
    char text[96];
    text_append(text_append(text, "Text: "), widget->buffer);
    say(text);
}

/* Page 3: lists. */

static void fruit_chosen(ui_widget_t *widget)
{
    char *end = text_append(text_append(choice_text, "Chosen: "), fruits[widget->value]);
    if (widget->id)
        text_append(end, " (opened)");
    ui_refresh(list_choice);
    say(choice_text);
}

static void size_picked(ui_widget_t *widget)
{
    char text[48];
    text_append(text_append(text, "Dropdown: "), sizes[widget->value]);
    say(text);
}

/* Page 4: values. */

static void slid(ui_widget_t *widget)
{
    text_append_number(slider_text, (uint32_t)widget->value);
    ui_refresh(slider_value);
    ui_set_value(progress, widget->value);
}

static void spun(ui_widget_t *widget)
{
    char text[32];
    text_append_number(text_append(text, "Number: "), (uint32_t)widget->value);
    say(text);
}

static void colored(ui_widget_t *widget)
{
    pen_color = (uint32_t)widget->value;
    char text[32];
    text_append_hex(text_append(text, "Pen color: #"), pen_color, 6);
    say(text);
}

/* Page 5: drawing on a canvas with a scroll bar. */

static void paint_canvas(ui_widget_t *widget)
{
    rect_t a = widget->area;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    int top = canvas_scroll.first * 10;
    for (int line = 0; line < CANVAS_ROWS; ++line)
    {
        int y = a.y + line * 40 - top;
        if (y + 40 < a.y || y > a.y + a.h)
            continue;
        gfx_fill(a.x + 1, y, a.w - 2, 1, theme->line);
        char label[16];
        text_append_number(text_append(label, "Row "), (uint32_t)line + 1);
        gfx_text(a.x + 6, y + 4, label, theme->muted);
    }
    for (int i = 0; i < dot_count; ++i)
        gfx_fill(a.x + dots[i].x, a.y + dots[i].y - top, dots[i].size, dots[i].size, dots[i].color);
}

static void canvas_mouse(ui_widget_t *widget, int event, int x, int y)
{
    if (event == UI_MOUSE_WHEEL)
    {
        if (scroll_by(&canvas_scroll, x * 3))
            ui_refresh(0);
        return;
    }
    bool erase = event == UI_MOUSE_RIGHT || event == UI_MOUSE_RIGHT_DRAG;
    bool start = event == UI_MOUSE_PRESS || event == UI_MOUSE_RIGHT;
    if (!start && event != UI_MOUSE_DRAG && event != UI_MOUSE_RIGHT_DRAG)
        return;
    if (start)
    {
        last_x = x;
        last_y = y;
    }
    /* Dots along the way from the last place, so fast strokes stay lines. */
    int size = pen_size * 2;
    int dx = x - last_x;
    int dy = y - last_y;
    int steps = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    steps = steps / (size > 2 ? size / 2 : 1) + 1;
    for (int i = 1; i <= steps; ++i)
    {
        int px = last_x + dx * i / steps;
        int py = last_y + dy * i / steps;
        if (px < 1 || py < 1 || px >= widget->area.w - 1 || py >= widget->area.h - 1)
            continue;
        if (dot_count >= DOT_LIMIT)
        {
            say("The sheet is full; Clear starts again.");
            break;
        }
        dots[dot_count++] = (dot_t){(int16_t)(px - size / 2), (int16_t)(py - size / 2 + canvas_scroll.first * 10),
                                    (uint8_t)size, erase ? theme->field : pen_color};
        rect_t spot = {widget->area.x + px - size / 2, widget->area.y + py - size / 2, size, size};
        gui_refresh_rect(&spot);
    }
    last_x = x;
    last_y = y;
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(canvas);
}

static void pen_sized(ui_widget_t *widget)
{
    pen_size = widget->value;
}

static void clear(ui_widget_t *widget)
{
    (void)widget;
    dot_count = 0;
    ui_refresh(canvas);
    say("The sheet is clear.");
}

/* Menu bar and toolbar. */

static gui_menu_item_t file_items[] = {{"Open a file...", 0}, {"Save as...", 0}, {"Exit", MENU_SEPARATOR}};
static gui_menu_item_t edit_items[] = {{"Copy the status text", 0}, {"Paste into the status", 0}};
static gui_menu_item_t view_items[] = {{"Buttons", 0}, {"Text", 0}, {"Lists", 0}, {"Values", 0}, {"Drawing", 0}};
static gui_menu_item_t help_items[] = {{"About Controls", 0}};
static const ui_menu_t menus[] = {{"File", file_items, 3}, {"Edit", edit_items, 2},
                                  {"View", view_items, 5}, {"Help", help_items, 1}};
static ui_widget_t *tabs;

static void pasted(const char *text, unsigned length)
{
    char line[96];
    unsigned count = length < sizeof(line) - 1 ? length : sizeof(line) - 1;
    for (unsigned i = 0; i < count; ++i)
        line[i] = text[i] == '\n' || text[i] == '\r' ? ' ' : text[i];
    line[count] = '\0';
    say(line);
}

static void open_file(void)
{
    char path[PATH_CAPACITY] = "/Docs";
    if (ui_open_file("Open", "TXT", path, sizeof(path)))
    {
        char text[PATH_CAPACITY + 16];
        text_append(text_append(text, "Opened "), path);
        say(text);
    }
}

static void save_file(void)
{
    char path[PATH_CAPACITY] = "/Docs/NOTE.TXT";
    if (ui_save_file("Save as", "TXT", path, sizeof(path)))
    {
        fat32_result_t result = app_api->write_file(path, (const uint8_t *)status_text, text_length(status_text));
        char text[PATH_CAPACITY + 16];
        text_append(text_append(text, result == FAT32_OK ? "Saved " : "Could not save "), path);
        say(text);
    }
}

static void menu_chosen(ui_widget_t *widget)
{
    switch (widget->value * 10 + widget->id)
    {
    case 0:
        open_file();
        break;
    case 1:
        save_file();
        break;
    case 2:
        running = false;
        gui_quit();
        break;
    case 10:
        ui_copy(status_text, text_length(status_text));
        say("The status text is on the clipboard.");
        break;
    case 11:
        ui_paste(pasted);
        break;
    case 40:
        gui_alert("About Controls", "Controls shows every widget of the SYtem SDK. Read /Docs/SDK.txt "
                                    "to write programs like it.");
        break;
    default:
        if (widget->value == 2)
            ui_set_value(tabs, widget->id);
        break;
    }
}

static void tool(ui_widget_t *widget)
{
    switch (widget->id)
    {
    case 1:
        open_file();
        break;
    case 2:
        save_file();
        break;
    case 3:
        ui_copy(status_text, text_length(status_text));
        say("The status text is on the clipboard.");
        break;
    case 4:
        ui_paste(pasted);
        break;
    default:
        say_widget("Tool: ", widget);
        break;
    }
}

static void page_changed(ui_widget_t *widget)
{
    text_append(text_append_number(text_append(page_text, "Page "), (uint32_t)widget->value + 1), " of 5");
    ui_refresh(status);
}

static void build(void)
{
    ui_menubar(menus, 4, menu_chosen);
    int x = 6;
    const ui_icon_t *icons[] = {&ui_icon_open, &ui_icon_save, &ui_icon_copy, &ui_icon_paste, &ui_icon_find};
    const char *names[] = {"Open", "Save", "Copy", "Paste", "Find"};
    for (int i = 0; i < 5; ++i)
    {
        ui_widget_t *w = ui_tool(x, UI_MENUBAR_HEIGHT + 2, icons[i], names[i], tool);
        w->id = i + 1;
        x += 28;
    }
    tabs = ui_tabs(8, 60, -8, pages, 5, page_changed);
    status = ui_status(status_text);
    status->items = status_items;
    status->count = 1;

    /* Buttons */
    ui_widget_t *w = ui_group(16, 100, 250, 150, "Buttons");
    w->page = PAGE_BUTTONS;
    ui_button(32, 124, 100, "Plain", clicked)->page = PAGE_BUTTONS;
    w = ui_button(144, 124, 100, "Default", clicked);
    w->page = PAGE_BUTTONS;
    w->flags |= UI_DEFAULT;
    disabled_button = ui_button(32, 160, 100, "Disabled", clicked);
    disabled_button->page = PAGE_BUTTONS;
    disabled_button->flags |= UI_DISABLED;
    ui_button(144, 160, 100, "Ask...", ask)->page = PAGE_BUTTONS;
    w = ui_check(32, 204, 220, "Enable the button", false, toggled);
    w->page = PAGE_BUTTONS;
    w->id = 1;
    w = ui_group(282, 100, 220, 150, "Size");
    w->page = PAGE_BUTTONS;
    for (int i = 0; i < 4; ++i)
        ui_radio(298, 122 + i * 28, 180, sizes[i], GROUP_SIZE, i, i == 1, size_chosen)->page = PAGE_BUTTONS;
    w = ui_check(32, 270, 300, "A check box that does nothing", true, toggled);
    w->page = PAGE_BUTTONS;

    /* Text */
    ui_label(16, 106, 120, "Your name:")->page = PAGE_TEXT;
    ui_field(140, 102, 240, name, sizeof(name), typed)->page = PAGE_TEXT;
    ui_label(16, 142, 120, "Digits only:")->page = PAGE_TEXT;
    w = ui_field(140, 138, 120, number, sizeof(number), typed);
    w->page = PAGE_TEXT;
    w->flags |= UI_NUMBER;
    ui_label(16, 178, 120, "Disabled:")->page = PAGE_TEXT;
    w = ui_field(140, 174, 240, locked, sizeof(locked), 0);
    w->page = PAGE_TEXT;
    w->flags |= UI_DISABLED;
    w = ui_label(16, 220, -16, "Fields select text with the mouse or Shift and the arrows. Ctrl+A selects "
                               "everything, Ctrl+C, Ctrl+X and Ctrl+V use the clipboard and a right click "
                               "opens a menu. A double click selects the whole text.");
    w->page = PAGE_TEXT;
    w->h = 80;
    w->flags |= UI_WRAP | UI_MUTED;

    /* Lists */
    w = ui_list(16, 100, 220, -40, fruits, (int)(sizeof(fruits) / sizeof(fruits[0])), fruit_chosen);
    w->page = PAGE_LISTS;
    list_choice = ui_label(252, 104, -16, choice_text);
    list_choice->page = PAGE_LISTS;
    ui_label(252, 140, 100, "Dropdown:")->page = PAGE_LISTS;
    ui_dropdown(252, 162, 180, sizes, 4, 0, size_picked)->page = PAGE_LISTS;
    w = ui_label(252, 204, -16, "Arrows, Page Up and Page Down, Home and End move in a list; Enter "
                                "or a double click opens the item.");
    w->page = PAGE_LISTS;
    w->h = 60;
    w->flags |= UI_WRAP | UI_MUTED;

    /* Values */
    ui_label(16, 104, 80, "Slider:")->page = PAGE_VALUES;
    ui_slider(100, 102, 220, 0, 100, 50, slid)->page = PAGE_VALUES;
    slider_value = ui_label(332, 104, 60, slider_text);
    slider_value->page = PAGE_VALUES;
    ui_label(16, 140, 80, "Progress:")->page = PAGE_VALUES;
    progress = ui_progress(100, 142, 220, 50);
    progress->page = PAGE_VALUES;
    ui_label(16, 176, 80, "Number:")->page = PAGE_VALUES;
    ui_spin(100, 172, 120, -10, 10, 1, 0, spun)->page = PAGE_VALUES;
    ui_label(16, 212, 80, "Color:")->page = PAGE_VALUES;
    ui_color(100, 208, 120, pen_color, colored)->page = PAGE_VALUES;
    w = ui_label(16, 250, -16, "The wheel and the arrows change sliders and numbers too. The color "
                               "button opens the color dialog; the pen of the Drawing page uses it.");
    w->page = PAGE_VALUES;
    w->h = 60;
    w->flags |= UI_WRAP | UI_MUTED;

    /* Drawing */
    canvas = ui_canvas(16, 100, -16 - SCROLLBAR_WIDTH, -66, paint_canvas, canvas_mouse);
    canvas->page = PAGE_DRAWING;
    w = ui_scrollbar(-16 - SCROLLBAR_WIDTH, 100, SCROLLBAR_WIDTH, -66, &canvas_scroll, false, scrolled);
    w->page = PAGE_DRAWING;
    ui_label(16, -56, 60, "Pen:")->page = PAGE_DRAWING;
    ui_spin(60, -60, 100, 1, 8, 1, pen_size, pen_sized)->page = PAGE_DRAWING;
    ui_button(-116, -60, 100, "Clear", clear)->page = PAGE_DRAWING;
    w = ui_label(176, -56, -130, "Left draws, right erases.");
    w->page = PAGE_DRAWING;
    w->flags |= UI_MUTED;
}

static void resized(void)
{
    canvas_scroll.total = CANVAS_ROWS * 4;
    canvas_scroll.visible = canvas->area.h / 10;
    scroll_clamp(&canvas_scroll);
}

static void tick(uint32_t now)
{
    (void)now;
    if (!running || tabs->value + 1 != PAGE_VALUES)
        return;
    /* The progress bar breathes while its page shows. */
    static int direction = 1;
    int value = progress->value + direction;
    if (value >= 100 || value <= 0)
        direction = -direction;
    ui_set_value(progress, value);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = app_info.name,
                       .width = 560,
                       .height = 420,
                       .min_width = 520,
                       .min_height = 380,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    build();
    resized();
    ui_run(&(gui_handlers_t){.resize = resized, .tick = tick, .tick_ms = 60});
    return 0;
}
