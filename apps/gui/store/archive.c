#include "lib/heap.h"
#include "lib/region.h"
#include "lib/zip.h"
#include "ui.h"

/* ARCHIVE.BIN, a program of SYStore (/Store/ARCHIVE): the files of a ZIP archive with their
   sizes and dates, and Extract, which unpacks all of them or the chosen one into a folder
   (next to the archive, named after it, unless another is typed). Names that would leave the
   folder (/x, ../x, C:x) are never written. The archive is read through read_at, so only the
   central directory and the file being unpacked are in memory (apps/lib/zip.c). */

#define ROW_HEIGHT 22
#define ENTRY_LIMIT 4096

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Archives",
    .keys = "bdyzw",
    .colors = {0x9A6B2Fu, 0x5C3D17u, 0xE8B04Bu, 0x3A2A14u, 0xFFF4DCu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "    bbbbbbbbbbbbbbbbbbbbbbbb    ",
        "   bbbbbbbbbbbzzzbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbzyzbbbbbbbbbbbb   ",
        "   ddddddddddddyddddddddddddd   ",
        "   bbbbbbbbbbbzyzbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbybbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbzyzbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbybbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbzyzbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbybbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbzyzbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbyyybbbbbbbbbbbb   ",
        "   bbbbbbbbbbyyyyybbbbbbbbbbb   ",
        "   bbbbbbbbbbyywyybbbbbbbbbbb   ",
        "   bbbbbbbbbbyyyyybbbbbbbbbbb   ",
        "   bbbbbbbbbbbyyybbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "   dddddddddddddddddddddddddd   ",
        "    dddddddddddddddddddddddd    ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

typedef struct
{
    uint32_t cursor; /* where its record starts in the central directory */
    uint32_t size, compressed;
    uint16_t dos_date, dos_time;
    bool directory;
    bool safe;
    char name[96]; /* shown; the whole name is read again for extracting */
} row_t;

static ui_widget_t widgets[24];
static ui_widget_t *view, *bar, *status, *extract_button, *chosen_button;
static scroll_t rows;
static char path[PATH_CAPACITY];
static char target[PATH_CAPACITY];
static char status_text[200];
static bool opened;
static zip_t zip;
static row_t *list;
static uint32_t count, files, unsafe;
static uint64_t total_size, total_compressed;
static int chosen = -1;

static uint32_t read_archive(void *context, uint32_t offset, uint8_t *buffer, uint32_t size)
{
    (void)context;
    uint32_t got = 0;
    if (app_api->read_at(path, offset, buffer, size, &got) != FAT32_OK)
        return 0;
    return got;
}

static char *append_size64(char *end, uint64_t bytes)
{
    return text_append_size(end, bytes > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)bytes);
}

static void say(void)
{
    char *end = status_text;
    *end = '\0';
    if (!opened)
        end = text_append(end, tr("Open a ZIP archive (Ctrl+O), or drop one here."));
    else
    {
        end = text_append_number(end, files);
        end = text_append(text_append(end, " "), tr("files"));
        end = append_size64(text_append(end, ", "), total_size);
        end = append_size64(text_append(text_append(text_append(end, ", "), tr("packed")), " "), total_compressed);
        if (unsafe)
        {
            end = text_append_number(text_append(end, "   "), unsafe);
            text_append(text_append(end, " "), tr("with names outside the folder are left out"));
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
    rows.total = (int)count;
    rows.visible = visible_rows();
    scroll_clamp(&rows);
    ui_refresh(bar);
}

/* The folder next to the archive, named after it without .ZIP */
static void default_target(void)
{
    text_copy(target, path, sizeof(target));
    unsigned length = text_length(target);
    if (length > 4 && target[length - 4] == '.')
        target[length - 4] = '\0';
    else
        text_append(target, "_files");
}

static void close_archive(void)
{
    if (list)
        heap_free(list);
    list = 0;
    count = files = unsafe = 0;
    total_size = total_compressed = 0;
    opened = false;
    chosen = -1;
}

static void load(const char *wanted)
{
    fat32_entry_t entry;
    char full[PATH_CAPACITY];
    if (!path_normalize("/", wanted, full) || app_api->stat(full, &entry) != FAT32_OK || entry.directory)
    {
        gui_alert("Archives", "This file cannot be opened.");
        return;
    }
    close_archive();
    text_copy(path, full, sizeof(path));
    int result = zip_open(&zip, read_archive, 0, entry.size);
    if (result != ZIP_OK)
    {
        gui_alert("Archives", zip_error_text(result));
        ui_refresh(0);
        say();
        return;
    }
    uint32_t wanted_rows = zip.entries < ENTRY_LIMIT ? zip.entries : ENTRY_LIMIT;
    list = heap_alloc((wanted_rows ? wanted_rows : 1) * (uint32_t)sizeof(row_t));
    if (!list)
    {
        gui_alert("Archives", "There is not enough memory for the list of this archive.");
        return;
    }
    zip_entry_t e;
    uint32_t cursor = 0, at = 0;
    while (count < wanted_rows && (at = cursor, zip_next(&zip, &cursor, &e)))
    {
        row_t *r = &list[count++];
        r->cursor = at;
        r->size = e.size;
        r->compressed = e.compressed;
        r->dos_date = e.dos_date;
        r->dos_time = e.dos_time;
        r->directory = e.directory;
        r->safe = !e.too_long && zip_safe_name(e.name);
        text_copy(r->name, e.name, sizeof(r->name));
        if (!r->directory)
        {
            ++files;
            total_size += e.size;
            total_compressed += e.compressed;
        }
        if (!r->safe)
            ++unsafe;
    }
    opened = true;
    default_target();
    rows.first = 0;
    char title[PATH_CAPACITY + 16];
    text_append(text_append(title, path_name(path)), " - Archives");
    gui_set_title(title);
    fit();
    say();
    ui_refresh(0);
}

static void paint_view(ui_widget_t *widget)
{
    rect_t a = widget->area;
    gfx_fill(a.x, a.y, a.w, a.h, theme->field);
    if (!opened)
    {
        const char *hint = tr("No archive. Open one with the button above.");
        gfx_text(a.x + (a.w - gfx_text_width(hint)) / 2, a.y + a.h / 2 - 8, hint, theme->muted);
        return;
    }
    int size_x = a.x + a.w - 250, packed_x = a.x + a.w - 170, date_x = a.x + a.w - 96;
    int visible = visible_rows();
    for (int i = 0; i < visible && rows.first + i < (int)count; ++i)
    {
        const row_t *r = &list[rows.first + i];
        int y = a.y + i * ROW_HEIGHT;
        bool picked = rows.first + i == chosen;
        /* a light tint of the accent keeps the grey columns readable */
        if (picked)
            gfx_soft_round(a.x + 2, y + 1, a.w - 4, ROW_HEIGHT - 2, 6, theme->accent, 46);
        uint32_t color = r->safe ? theme->text : theme->error;
        /* a small folder or page before the name, as Files draws them */
        gfx_file_icon(a.x + 8, y + (ROW_HEIGHT - 16) / 2, r->directory ? KIND_FOLDER : KIND_FILE, true);
        gfx_text_fit(a.x + 30, y + 3, r->name, size_x - a.x - 40, color);
        if (!r->directory)
        {
            char text[40];
            text_append_size(text, r->size);
            gfx_text(size_x, y + 3, text, theme->muted);
            uint32_t percent = r->size ? (uint32_t)((uint64_t)r->compressed * 100u / r->size) : 100u;
            text_append(text_append_number(text, percent > 999 ? 999 : percent), "%");
            gfx_text(packed_x, y + 3, text, theme->muted);
        }
        if (r->dos_date)
        {
            char date[16];
            char *end = text_append_number(date, 1980u + (r->dos_date >> 9));
            end = text_append_two_digits(text_append(end, "-"), (r->dos_date >> 5) & 15u);
            text_append_two_digits(text_append(end, "-"), r->dos_date & 31u);
            gfx_text(date_x, y + 3, date, theme->muted);
        }
    }
}

static void choose(int index)
{
    chosen = index;
    if (chosen >= 0)
    {
        if (chosen < rows.first)
            rows.first = chosen;
        else if (chosen >= rows.first + rows.visible)
            rows.first = chosen - rows.visible + 1;
        scroll_clamp(&rows);
    }
    ui_enable(chosen_button, chosen >= 0 && !list[chosen].directory && list[chosen].safe);
    ui_refresh(0);
}

/* Makes the folders of name below the target folder (each part before a /) */
static bool make_folders(const char *name)
{
    char folder[PATH_CAPACITY];
    unsigned at = text_length(target);
    if (at + 2 + text_length(name) >= sizeof(folder))
        return false;
    text_copy(folder, target, sizeof(folder));
    folder[at++] = '/';
    for (const char *p = name; *p; ++p)
    {
        if (*p == '/')
        {
            folder[at] = '\0';
            fat32_entry_t entry;
            if (app_api->stat(folder, &entry) != FAT32_OK && app_api->make_directory(folder) != FAT32_OK)
                return false;
        }
        folder[at++] = *p;
    }
    return true;
}

/* Unpacks one entry; 0 when it is written, else why not */
static const char *extract_one(const row_t *r)
{
    zip_entry_t e;
    uint32_t cursor = r->cursor;
    if (!zip_next(&zip, &cursor, &e))
        return "The archive is damaged.";
    if (e.too_long || !zip_safe_name(e.name))
        return "Its name would be outside the folder.";
    if (!make_folders(e.name))
        return "A folder could not be made.";
    char file[PATH_CAPACITY];
    text_append(text_append(text_append(file, target), "/"), e.name);
    if (e.directory)
    {
        file[text_length(file) - 1] = '\0';
        fat32_entry_t entry;
        return app_api->stat(file, &entry) == FAT32_OK || app_api->make_directory(file) == FAT32_OK
                   ? 0
                   : "A folder could not be made.";
    }
    uint8_t *out = heap_alloc(e.size ? e.size : 1);
    uint8_t *scratch = e.method == 8 ? heap_alloc(e.compressed ? e.compressed : 1) : 0;
    const char *problem = 0;
    if (!out || (e.method == 8 && !scratch))
        problem = "There is not enough memory for this file.";
    else
    {
        int32_t written = zip_extract(&zip, &e, scratch, e.compressed, out, e.size);
        if (written < 0)
            problem = zip_error_text(written);
        else if (app_api->write_file(file, out, (uint32_t)written) != FAT32_OK)
            problem = "The file could not be written (is the disk full?).";
    }
    if (scratch)
        heap_free(scratch);
    if (out)
        heap_free(out);
    return problem;
}

static bool target_ready(void)
{
    char full[PATH_CAPACITY];
    if (!target[0] || !path_normalize("/", target, full))
    {
        gui_alert("Extract", "Type the folder to extract into.");
        return false;
    }
    text_copy(target, full, sizeof(target));
    fat32_entry_t entry;
    if (app_api->stat(target, &entry) == FAT32_OK)
    {
        if (!entry.directory)
        {
            gui_alert("Extract", "A file has the name of the folder to extract into.");
            return false;
        }
        char question[PATH_CAPACITY + 120];
        text_append(text_append(text_append(question, target), " "),
                    tr("exists. Files in it with the same names will be replaced. Extract?"));
        if (!gui_confirm("Extract", question))
            return false;
    }
    else if (app_api->make_directory(target) != FAT32_OK)
    {
        gui_alert("Extract", "The folder could not be made.");
        return false;
    }
    ui_refresh(0);
    return true;
}

static void finish(uint32_t written, uint32_t failed, const char *problem)
{
    gui_notify_files(target);
    char text[PATH_CAPACITY + 200];
    char *end = text_append_number(text, written);
    end = text_append(text_append(text_append(end, " "), tr("files extracted to")), " ");
    end = text_append(end, target);
    if (failed)
    {
        end = text_append_number(text_append(end, ". "), failed);
        end = text_append(text_append(text_append(end, " "), tr("could not be extracted:")), " ");
        text_append(end, tr(problem));
        gui_alert("Extract", text);
        return;
    }
    text_append(text_append(end, ". "), tr("Open the folder?"));
    if (gui_confirm("Extract", text))
        (void)gui_open_path(target);
}

static void extract_all(ui_widget_t *widget)
{
    (void)widget;
    if (!opened || !target_ready())
        return;
    uint32_t written = 0, failed = 0;
    const char *problem = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!list[i].safe)
            continue;
        const char *why = extract_one(&list[i]);
        if (why)
        {
            ++failed;
            problem = why;
        }
        else if (!list[i].directory)
            ++written;
        if ((i & 15u) == 15u)
        {
            char text[80];
            text_append_number(text_append(text_append_number(text, i + 1), " / "), count);
            ui_set_text(status, text);
            ui_refresh(status);
        }
    }
    say();
    finish(written, failed, problem);
}

static void extract_chosen(ui_widget_t *widget)
{
    (void)widget;
    if (!opened || chosen < 0 || list[chosen].directory || !target_ready())
        return;
    const char *why = extract_one(&list[chosen]);
    finish(why ? 0 : 1, why ? 1 : 0, why);
}

static void view_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    (void)x;
    if (event == UI_MOUSE_WHEEL)
    {
        if (scroll_by(&rows, x * 3))
            ui_refresh(0);
        return;
    }
    if (!opened || (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE))
        return;
    int index = rows.first + y / ROW_HEIGHT;
    if (index < 0 || index >= (int)count)
        return;
    choose(index);
    if (event == UI_MOUSE_DOUBLE)
        extract_chosen(0);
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
    if (ui_open_file("Open", "ZIP", wanted, sizeof(wanted)))
        load(wanted);
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'o' || key == 'O' || key == 15))
    {
        open_clicked(0);
        return;
    }
    if ((mods & KEY_MOD_CTRL) && (key == 'e' || key == 'E' || key == 5))
    {
        extract_all(0);
        return;
    }
    if (!opened || !count)
        return;
    int at = chosen < 0 ? 0 : chosen;
    int page = rows.visible > 1 ? rows.visible - 1 : 1;
    switch (key)
    {
    case KEY_UP: at -= chosen < 0 ? 0 : 1; break;
    case KEY_DOWN: at += chosen < 0 ? 0 : 1; break;
    case KEY_PAGE_UP: at -= page; break;
    case KEY_PAGE_DOWN: at += page; break;
    case KEY_HOME: at = 0; break;
    case KEY_END: at = (int)count - 1; break;
    case '\n':
    case '\r': extract_chosen(0); return;
    default: return;
    }
    if (at < 0)
        at = 0;
    if (at >= (int)count)
        at = (int)count - 1;
    choose(at);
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
    gui_spec_t spec = {.title = "Archives", .width = 640, .height = 420, .min_width = 520, .min_height = 260,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    int top = 0;
    ui_button(8, top + 4, 80, "Open...", open_clicked);
    extract_button = ui_button(96, top + 4, 96, "Extract all", extract_all);
    chosen_button = ui_button(200, top + 4, 110, "Extract file", extract_chosen);
    ui_label(8, top + 40, 24, "To");
    ui_field(36, top + 35, -8, target, sizeof(target), 0);
    view = ui_canvas(8, top + 68, -8 - SCROLLBAR_WIDTH, -8 - UI_STATUS_HEIGHT, paint_view, view_mouse);
    view->flags |= UI_OPAQUE;
    bar = ui_scrollbar(-8 - SCROLLBAR_WIDTH, top + 68, SCROLLBAR_WIDTH, -8 - UI_STATUS_HEIGHT, &rows, false, scrolled);
    status = ui_status(status_text);
    ui_layout();
    ui_enable(chosen_button, false);
    const char *argument = text_arguments();
    if (argument && argument[0])
        load(argument);
    else
        say();
    fit();
    ui_run(&(gui_handlers_t){.key = key, .resize = resized, .drop = dropped});
    return 0;
}

/* Archives is an ELF program: heap_alloc needs the heap of brk */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return app_entry(app_api);
}
