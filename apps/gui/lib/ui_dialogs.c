#include "ui.h"

/* Standard dialogs of the SDK: open or save a file, pick a color. */

#define FILE_LIMIT 256
#define FILE_DIALOG_W 520
#define FILE_DIALOG_H 420

typedef struct
{
    char name[NAME_CAPACITY];
    bool directory;
    uint32_t size;
} file_row_t;

static ui_widget_t file_widgets[16];
static file_row_t rows[FILE_LIMIT];
static int row_count;
static char folder[PATH_CAPACITY];
static char last_folder[PATH_CAPACITY] = "/";
static char name_text[PATH_CAPACITY];
static char chosen[PATH_CAPACITY];
static char type_text[64];
static const char *type_items[2];
static const char *extension;
static bool filtering;
static bool saving;
static ui_widget_t *file_view;
static ui_widget_t *name_field;
static ui_widget_t *folder_label;
static ui_widget_t *error_label;

/* wanted may list several, such as "BMP,PNG,JPG" */
static bool has_extension(const char *name, const char *wanted)
{
    const char *dot = 0;
    for (const char *c = name; *c; ++c)
        if (*c == '.')
            dot = c;
    if (!dot)
        return false;
    for (const char *start = wanted; *start;)
    {
        const char *end = start;
        while (*end && *end != ',')
            ++end;
        unsigned length = (unsigned)(end - start);
        if (text_length(dot + 1) == length)
        {
            bool same = true;
            for (unsigned i = 0; i < length && same; ++i)
                same = text_upper(dot[1 + i]) == text_upper(start[i]);
            if (same)
                return true;
        }
        start = *end ? end + 1 : end;
    }
    return false;
}

static void visit(const file_entry_t *entry)
{
    if (row_count >= FILE_LIMIT || entry->name[0] == '.')
        return;
    if (!entry->directory && filtering && !has_extension(entry->name, extension))
        return;
    file_row_t *row = &rows[row_count++];
    text_copy(row->name, entry->name, sizeof(row->name));
    row->directory = entry->directory;
    row->size = entry->size;
}

static bool before(const file_row_t *a, const file_row_t *b)
{
    if (a->directory != b->directory)
        return a->directory;
    return text_compare_nocase(a->name, b->name) < 0;
}

static void show_error(const char *text)
{
    ui_set_text(error_label, text);
}

static void load(void)
{
    row_count = 0;
    if (file_list(folder, visit) != FAT32_OK)
    {
        text_copy(folder, "/", sizeof(folder));
        row_count = 0;
        (void)file_list(folder, visit);
    }
    for (int i = 1; i < row_count; ++i)
        for (int j = i; j > 0 && before(&rows[j], &rows[j - 1]); --j)
        {
            file_row_t swap = rows[j];
            rows[j] = rows[j - 1];
            rows[j - 1] = swap;
        }
    int choice = row_count && !saving ? 0 : -1;
    for (int i = 0; i < row_count; ++i)
        if (text_same_nocase(rows[i].name, name_text))
            choice = i;
    if (choice >= 0 && !saving && !rows[choice].directory && !name_text[0])
    {
        /* The chosen file is the one Open opens. */
        text_copy(name_text, rows[choice].name, sizeof(name_text));
        name_field->caret = name_field->anchor = (int)text_length(name_text);
        name_field->offset = 0;
        ui_refresh(name_field);
    }
    file_view->count = row_count;
    file_view->value = choice;
    file_view->scroll.first = 0;
    ui_set_items(file_view, 0, row_count);
    if (choice >= 0)
        ui_set_value(file_view, choice);
    ui_set_text(folder_label, folder);
    show_error("");
}

static void draw_row(ui_widget_t *widget, int index, const rect_t *row, uint32_t color)
{
    (void)widget;
    const file_row_t *file = &rows[index];
    gfx_file_icon(row->x + 4, row->y + 2, file_kind(file->name, file->directory), true);
    int y = row->y + (row->h - FONT_HEIGHT) / 2;
    gfx_text(row->x + 26, y, file->name, color);
    char size[24];
    if (file->directory)
        text_copy(size, "Folder", sizeof(size));
    else
        text_append_size(size, file->size);
    gfx_text(row->x + row->w - 8 - gfx_text_width(size), y, size, color);
}

static void enter(const char *path)
{
    text_copy(folder, path, sizeof(folder));
    name_text[0] = '\0';
    name_field->caret = name_field->anchor = name_field->offset = 0;
    ui_refresh(name_field);
    load();
}

#define BAD_NAME "A name cannot hold \" * / : < > ? | nor end with a dot or a space."

static void accept(ui_widget_t *widget)
{
    (void)widget;
    char path[PATH_CAPACITY];
    if (!name_text[0])
    {
        if (file_view->value >= 0 && rows[file_view->value].directory &&
            path_child(path, folder, rows[file_view->value].name))
            enter(path);
        else
            show_error("Type a name or choose a file.");
        return;
    }
    if (!path_normalize(folder, name_text, path))
    {
        show_error("This name cannot be used.");
        return;
    }
    bool directory = false;
    bool exists = text_same(path, "/") || file_exists(path, &directory);
    if (exists && (directory || text_same(path, "/")))
    {
        enter(path);
        return;
    }
    if (saving)
    {
        const char *name = path_name(path);
        bool dotted = false;
        for (const char *c = name; *c; ++c)
            dotted |= *c == '.';
        if (!dotted && extension && filtering && text_length(path) + 5 < sizeof(path))
        {
            /* the first of a list */
            char first[8];
            unsigned i = 0;
            for (; extension[i] && extension[i] != ',' && i + 1 < sizeof(first); ++i)
                first[i] = extension[i];
            first[i] = '\0';
            text_append(text_append(path + text_length(path), "."), first);
            exists = file_exists(path, &directory);
        }
        if (!file_name_valid(path_name(path)))
        {
            show_error(BAD_NAME);
            return;
        }
        char parent[PATH_CAPACITY];
        text_copy(parent, path, sizeof(parent));
        path_parent(parent);
        bool parent_folder = text_same(parent, "/") || (file_exists(parent, &directory) && directory);
        if (!parent_folder)
        {
            show_error("That folder does not exist.");
            return;
        }
        if (exists)
        {
            char question[PATH_CAPACITY + 48];
            text_append(text_append(question, path_name(path)), " already exists. Replace it?");
            if (!gui_confirm("Save", question))
                return;
        }
    }
    else if (!exists)
    {
        show_error("The file does not exist.");
        return;
    }
    text_copy(chosen, path, sizeof(chosen));
    text_copy(last_folder, path, sizeof(last_folder));
    path_parent(last_folder);
    ui_dialog_end(1);
}

static void list_changed(ui_widget_t *widget)
{
    if (widget->value < 0 || widget->value >= row_count)
        return;
    const file_row_t *row = &rows[widget->value];
    char path[PATH_CAPACITY];
    if (widget->id)
    {
        if (row->directory && path_child(path, folder, row->name))
            enter(path);
        else if (!row->directory)
        {
            text_copy(name_text, row->name, sizeof(name_text));
            accept(widget);
        }
        return;
    }
    if (!row->directory)
    {
        text_copy(name_text, row->name, sizeof(name_text));
        name_field->caret = name_field->anchor = (int)text_length(name_text);
        name_field->offset = 0;
        ui_refresh(name_field);
    }
}

static void go_up(ui_widget_t *widget)
{
    (void)widget;
    if (text_same(folder, "/"))
        return;
    char path[PATH_CAPACITY];
    text_copy(path, folder, sizeof(path));
    path_parent(path);
    enter(path);
}

static void new_folder(ui_widget_t *widget)
{
    (void)widget;
    char name[NAME_CAPACITY] = "";
    char path[PATH_CAPACITY];
    if (!gui_prompt("New folder", "Name of the new folder:", name, sizeof(name)) || !name[0])
        return;
    if (!file_name_valid(name) || !path_child(path, folder, name))
    {
        show_error(BAD_NAME);
        return;
    }
    fat32_result_t result = app_api->make_directory(path);
    if (result != FAT32_OK)
    {
        show_error(text_fs_error(result));
        return;
    }
    text_copy(name_text, path_name(path), sizeof(name_text));
    load();
    name_text[0] = '\0';
    ui_refresh(name_field);
}

static void type_changed(ui_widget_t *widget)
{
    filtering = widget->value == 0 && extension;
    load();
}

static void cancel(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(-1);
}

static void build_file(void)
{
    ui_label(16, 40, 60, "Folder:");
    folder_label = ui_label(80, 40, -212, folder);
    folder_label->flags |= UI_BOLD;
    ui_tool(-200, 36, &ui_icon_up, "Up", go_up);
    ui_tool(-170, 36, &ui_icon_folder_new, "New folder", new_folder);
    file_view = ui_list(16, 72, -16, -118, 0, 0, list_changed);
    file_view->draw = draw_row;
    ui_label(16, -104, 84, "File name:");
    name_field = ui_field(104, -108, -16, name_text, sizeof(name_text), 0);
    ui_label(16, -70, 84, "Show:");
    int count = extension ? 2 : 1;
    ui_dropdown(104, -74, 200, extension ? type_items : type_items + 1, count, 0, type_changed);
    error_label = ui_label(16, -44, -250, "");
    error_label->h = 40;
    error_label->flags |= UI_WRAP;
    ui_widget_t *ok = ui_button(-232, -40, 100, saving ? "Save" : "Open", accept);
    ok->flags |= UI_DEFAULT;
    ui_button(-116, -40, 100, "Cancel", cancel)->flags |= UI_CANCEL;
    ui_focus(saving ? name_field : file_view);
    /* Typing replaces the name and keeps the extension. */
    name_field->anchor = 0;
    name_field->caret = (int)text_length(name_text);
    for (int i = 0; name_text[i]; ++i)
        if (name_text[i] == '.')
            name_field->caret = i;
    load();
}

static bool file_dialog(const char *title, const char *ext, char *path, unsigned capacity, bool save)
{
    extension = ext && ext[0] ? ext : 0;
    filtering = extension != 0;
    saving = save;
    if (extension)
    {
        /* "*.TXT files", or for a list "BMP, PNG, JPG files" */
        bool list = false;
        for (const char *c = extension; *c; ++c)
            list |= *c == ',';
        unsigned at = 0;
        if (!list)
            type_text[at++] = '*', type_text[at++] = '.';
        for (const char *c = extension; *c && at + 8 < sizeof(type_text); ++c)
        {
            type_text[at++] = *c;
            if (*c == ',')
                type_text[at++] = ' ';
        }
        type_text[at] = '\0';
        text_copy(type_text + at, " files", sizeof(type_text) - at);
    }
    type_items[0] = type_text;
    type_items[1] = "All files";
    name_text[0] = '\0';
    bool directory = false;
    if (path && path[0] && (text_same(path, "/") || (file_exists(path, &directory) && directory)))
        text_copy(folder, path, sizeof(folder));
    else if (path && path[0] == '/')
    {
        text_copy(folder, path, sizeof(folder));
        path_parent(folder);
        text_copy(name_text, path_name(path), sizeof(name_text));
    }
    else
    {
        text_copy(folder, last_folder, sizeof(folder));
        if (path && path[0])
            text_copy(name_text, path, sizeof(name_text));
    }
    int result = ui_dialog(title, FILE_DIALOG_W, FILE_DIALOG_H, file_widgets,
                           (int)(sizeof(file_widgets) / sizeof(file_widgets[0])), build_file);
    if (result != 1)
        return false;
    text_copy(path, chosen, capacity);
    return true;
}

bool ui_open_file(const char *title, const char *ext, char *path, unsigned capacity)
{
    return file_dialog(title, ext, path, capacity, false);
}

bool ui_save_file(const char *title, const char *ext, char *path, unsigned capacity)
{
    return file_dialog(title, ext, path, capacity, true);
}

/* The color picker: basic colors, a spectrum, sliders for red, green and blue, and the code. */

#define SPECTRUM_W 384
#define SPECTRUM_H 64
#define BASIC_COLUMNS 16
#define BASIC_SIZE 24

static const uint32_t basic_colors[32] = {
    0x000000, 0x404040, 0x808080, 0xC0C0C0, 0xFFFFFF, 0x800000, 0xFF0000, 0xFF8080,
    0x804000, 0xFF8000, 0xFFC080, 0x808000, 0xFFFF00, 0xFFFF80, 0x008000, 0x00FF00,
    0x80FF80, 0x008080, 0x00FFFF, 0x80FFFF, 0x000080, 0x0000FF, 0x8080FF, 0x400080,
    0x8000FF, 0xC080FF, 0x800080, 0xFF00FF, 0xFF80FF, 0x603018, 0xA05A2C, 0xF0C8A0};

static ui_widget_t color_widgets[24];
static uint32_t color_old;
static uint32_t color_new;
static ui_widget_t *channel[3];
static ui_widget_t *channel_text[3];
static char channel_numbers[3][8];
static ui_widget_t *code_field;
static char code_text[8];
static ui_widget_t *preview;
static ui_widget_t *basic;
static ui_widget_t *spectrum;

static uint32_t spectrum_color(int x, int y)
{
    int hue = x * 1536 / SPECTRUM_W; /* six parts of 256 */
    int part = hue / 256;
    int f = hue % 256;
    int r = 0, g = 0, b = 0;
    switch (part)
    {
    case 0: r = 255; g = f; break;
    case 1: r = 255 - f; g = 255; break;
    case 2: g = 255; b = f; break;
    case 3: g = 255 - f; b = 255; break;
    case 4: r = f; b = 255; break;
    default: r = 255; b = 255 - f; break;
    }
    /* The top half goes from white to the hue, the bottom half from the hue to black. */
    int half = SPECTRUM_H / 2;
    if (y < half)
    {
        int t = y * 256 / half;
        r = 255 - (255 - r) * t / 256;
        g = 255 - (255 - g) * t / 256;
        b = 255 - (255 - b) * t / 256;
    }
    else
    {
        int t = (SPECTRUM_H - y) * 256 / half;
        r = r * t / 256;
        g = g * t / 256;
        b = b * t / 256;
    }
    return (uint32_t)(r << 16 | g << 8 | b);
}

static void show_color(ui_widget_t *except)
{
    for (int i = 0; i < 3; ++i)
    {
        int value = (int)(color_new >> (16 - 8 * i) & 255u);
        if (channel[i] != except)
            ui_set_value(channel[i], value);
        text_append_number(channel_numbers[i], (uint32_t)value);
        ui_refresh(channel_text[i]);
    }
    if (code_field != except)
    {
        text_append_hex(code_text, color_new, 6);
        code_field->caret = code_field->anchor = 6;
        code_field->offset = 0;
        ui_refresh(code_field);
    }
    ui_refresh(preview);
    ui_refresh(basic);
}

static void paint_preview(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w / 2, a.h, color_new);
    gfx_fill(a.x + a.w / 2, a.y, a.w - a.w / 2, a.h, color_old);
    gfx_frame(a.x, a.y, a.w, a.h, theme->button_edge);
}

static void paint_basic(ui_widget_t *widget)
{
    rect_t a = widget->area;
    for (int i = 0; i < 32; ++i)
    {
        int x = a.x + (i % BASIC_COLUMNS) * BASIC_SIZE;
        int y = a.y + (i / BASIC_COLUMNS) * BASIC_SIZE;
        gfx_fill(x + 2, y + 2, BASIC_SIZE - 4, BASIC_SIZE - 4, basic_colors[i]);
        gfx_frame(x + 1, y + 1, BASIC_SIZE - 2, BASIC_SIZE - 2,
                  basic_colors[i] == color_new ? theme->accent : theme->button_edge);
        if (basic_colors[i] == color_new)
            gfx_frame(x, y, BASIC_SIZE, BASIC_SIZE, theme->accent);
    }
}

static void mouse_basic(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE && event != UI_MOUSE_DRAG)
        return;
    int column = x / BASIC_SIZE;
    int row = y / BASIC_SIZE;
    if (column < 0 || column >= BASIC_COLUMNS || row < 0 || row > 1)
        return;
    color_new = basic_colors[row * BASIC_COLUMNS + column];
    show_color(0);
    if (event == UI_MOUSE_DOUBLE)
        ui_dialog_end(1);
}

static void paint_spectrum(ui_widget_t *widget)
{
    rect_t a = widget->area;
    for (int y = 0; y < SPECTRUM_H; y += 2)
        for (int x = 0; x < SPECTRUM_W; x += 2)
            gfx_fill(a.x + x, a.y + y, 2, 2, spectrum_color(x, y));
    gfx_frame(a.x - 1, a.y - 1, a.w + 2, a.h + 2, theme->button_edge);
}

static void mouse_spectrum(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE && event != UI_MOUSE_DRAG)
        return;
    x = x < 0 ? 0 : (x >= SPECTRUM_W ? SPECTRUM_W - 1 : x);
    y = y < 0 ? 0 : (y >= SPECTRUM_H ? SPECTRUM_H - 1 : y);
    color_new = spectrum_color(x, y);
    show_color(0);
}

static void channel_changed(ui_widget_t *widget)
{
    for (int i = 0; i < 3; ++i)
        if (channel[i] == widget)
        {
            unsigned shift = (unsigned)(16 - 8 * i);
            color_new = (color_new & ~(255u << shift)) | ((uint32_t)widget->value << shift);
        }
    show_color(widget);
}

static void code_changed(ui_widget_t *widget)
{
    uint32_t value;
    if (text_length(code_text) == 6 && text_parse_hex(code_text, &value))
    {
        color_new = value & 0xFFFFFFu;
        show_color(widget);
    }
}

static void color_ok(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(1);
}

static void build_color(void)
{
    static const char *names[3] = {"Red", "Green", "Blue"};
    ui_label(16, 36, 200, "Basic colors:");
    basic = ui_canvas(16, 56, BASIC_COLUMNS * BASIC_SIZE, 2 * BASIC_SIZE, paint_basic, mouse_basic);
    ui_label(16, 112, 200, "Any color:");
    spectrum = ui_canvas(18, 134, SPECTRUM_W, SPECTRUM_H, paint_spectrum, mouse_spectrum);
    for (int i = 0; i < 3; ++i)
    {
        int y = 212 + i * 28;
        ui_label(16, y + 2, 56, names[i]);
        channel[i] = ui_slider(72, y, 200, 0, 255, 0, channel_changed);
        channel[i]->step = 1;
        channel_text[i] = ui_label(282, y + 2, 40, channel_numbers[i]);
    }
    ui_label(16, 300, 56, "Code #");
    code_field = ui_field(72, 296, 90, code_text, sizeof(code_text), code_changed);
    ui_label(330, 196, 80, "New  Old")->flags |= UI_MUTED;
    preview = ui_canvas(330, 216, 72, 72, paint_preview, 0);
    ui_button(-232, -40, 100, "OK", color_ok)->flags |= UI_DEFAULT;
    ui_button(-116, -40, 100, "Cancel", cancel)->flags |= UI_CANCEL;
    show_color(0);
}

bool ui_pick_color(const char *title, uint32_t *color)
{
    color_old = color_new = *color & 0xFFFFFFu;
    int result = ui_dialog(title, 420, 380, color_widgets,
                           (int)(sizeof(color_widgets) / sizeof(color_widgets[0])), build_color);
    if (result != 1)
        return false;
    *color = color_new;
    return true;
}
