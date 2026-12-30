#include "lib/region.h"
#include "ui.h"

/* /GUI/Apps/Notepad.bin: a text editor. Text up to 1 MiB with selection by mouse and keyboard,
   the clipboard, undo and redo, find and replace, go to line, word wrap, line numbers, zoom
   and tab width; Windows line ends (CRLF) stay as they were. The view options are kept in
   /GUI/NOTEPAD.CFG.

   Built with NOTES_APP it is /GUI/Apps/Notes.bin (README: Notatki): the notes of
   /Docs/Notes, one text file each, listed on the left newest first with the pinned ones on
   top (/Docs/Notes/PINNED.TXT) and a search field over them; a note saves itself a second
   after the last change, when another is chosen and when the window closes. Its view options
   are kept in /GUI/NOTES.CFG. */

#ifdef NOTES_APP
APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Notes",
    .keys = "abcde",
    .colors = {0xC9961Au, 0xFFD54Fu, 0xFFE89Au, 0x9A7A20u, 0xE0B530u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "     aaaaaaaaaaaaaaaaaaaaaa     ",
        "     aeeeeeeeeeeeeeeeeeeeea     ",
        "     aeeeeeeeeeeeeeeeeeeeea     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbddddddddddddddddbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbddddddddddddddbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbdddddddddddddddddba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbddddddddddbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbcca     ",
        "     abbbbbbbbbbbbbbbbbcccaa    ",
        "     abbbbbbbbbbbbbbbbccca      ",
        "     abbbbbbbbbbbbbbbbcca       ",
        "     aaaaaaaaaaaaaaaaaaa        ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};
#else
APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Notepad",
    .keys = "abcdefgh",
    .colors = {0x4A5568u, 0x5B8DEFu, 0xFFFFFFu, 0x7A8494u, 0x8A5A10u, 0xF2B233u, 0xE8C9A0u, 0x303030u},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "     aaaaaaaaaaaaaaaaaaaaaa     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     aaaaaaaaaaaaaaaaaaaaaa     ",
        "     acccccccccccccccccccca     ",
        "     acccccccccccccccccccca     ",
        "     acccccccccccccccccccca     ",
        "     accdddddddddddddddddca     ",
        "     accccccccccccccccccccae    ",
        "     accccccccccccccccccccefe   ",
        "     accdddddddddddddccccefffe  ",
        "     accccccccccccccccccefffffe ",
        "     acccccccccccccccccefffffe  ",
        "     accddddddddddddddefffffe   ",
        "     acccccccccccccccefffffe    ",
        "     accccccccccccccefffffe     ",
        "     accddddddddddcefffffea     ",
        "     accccccccccccefffffeca     ",
        "     acccccccccccgfffffecca     ",
        "     accdddddddddggfffeccca     ",
        "     acccccccccccgggfecccca     ",
        "     accccccccccgggggccccca     ",
        "     accddddddddhdddcccccca     ",
        "     acccccccccccccccccccca     ",
        "     acccccccccccccccccccca     ",
        "     aaaaaaaaaaaaaaaaaaaaaa     ",
        "                                ",
        "                                ",
    },
};
#endif

#define TEXT_LIMIT (1024u * 1024u)
#define LINE_LIMIT 262144u
#define CHANGE_LIMIT 4096
#define UNDO_BYTES (256u * 1024u)
#define NONE 0xFFFFFFFFu
#ifdef NOTES_APP
#define CONFIG_PATH "/GUI/NOTES.CFG"
#define APP_NAME "Notes"
#else
#define CONFIG_PATH "/GUI/NOTEPAD.CFG"
#define APP_NAME "Notepad"
#endif
#define PAD 4

enum
{
    CHANGE_EDIT,
    CHANGE_TYPED
};

typedef struct
{
    uint32_t pos;
    uint32_t removed;
    uint32_t inserted;
    uint32_t data; /* removed bytes, then inserted bytes, in undo_data */
    uint16_t group;
    uint8_t kind;
} change_t;

static char *text;
static uint32_t length;
static uint32_t *lines; /* starts of the lines on screen, after wrapping */
static uint32_t line_count;
static int widest;      /* columns of the longest line */
static uint32_t caret;
static uint32_t anchor;
static int want_column = -1;
static scroll_t vscroll = {.grab = -1};
static scroll_t hscroll = {.grab = -1};
static char path[PATH_CAPACITY];
static bool crlf;
static bool focused = true;

static change_t changes[CHANGE_LIMIT];
static int change_count;
static int change_done;
static int saved_done;
static char *undo_data;
static uint32_t undo_used;
static uint16_t group;
static bool grouping;

static bool wrap = true;
static bool numbers;
static bool show_status = true;
static bool show_toolbar = true;
static int zoom = 1;
static int tab_width = 4;

static ui_widget_t widgets[32];
static ui_widget_t *editor;
static ui_widget_t *vbar;
static ui_widget_t *hbar;
static ui_widget_t *status;
static ui_widget_t *tools[10];
static int tool_count;
static char status_text[64];
static char ends_text[24];
static char zoom_text[8];
static const char *status_items[2] = {ends_text, zoom_text};
static char find_text[64];
static char replace_text[64];
static bool match_case;

static bool is_modified(void)
{
    return change_done != saved_done;
}

/* Lines */

/* The character at offset i of the UTF-8 text (an emoji sequence is one): its size in bytes
   and its width in columns where it starts at column */
static uint32_t char_at(uint32_t i, int column, int *width)
{
    if (text[i] == '\t' || text[i] == '\n')
    {
        *width = text[i] == '\t' ? tab_width - column % tab_width : 1;
        return 1;
    }
    text_char_t c;
    uint32_t size = text_char(text + i, length - i, &c);
    *width = c.cells;
    return size;
}

static int width_between(uint32_t from, uint32_t to)
{
    int column = 0;
    for (uint32_t i = from; i < to;)
    {
        int width;
        i += char_at(i, column, &width);
        column += width;
    }
    return column;
}

static int cell_w(void)
{
    return FONT_WIDTH * zoom;
}

static int cell_h(void)
{
    return FONT_HEIGHT * zoom;
}

static uint32_t logical_lines(void)
{
    uint32_t count = 1;
    for (uint32_t i = 0; i < length; ++i)
        count += text[i] == '\n';
    return count;
}

static int gutter_width(void)
{
    if (!numbers)
        return 0;
    int digits = 1;
    for (uint32_t count = logical_lines(); count >= 10; count /= 10)
        ++digits;
    return (digits < 3 ? 3 : digits) * cell_w() + 12;
}

static int text_columns(void)
{
    int columns = (editor->area.w - SCROLLBAR_WIDTH - gutter_width() - 2 * PAD) / cell_w();
    return columns > 8 ? columns : 8;
}

/* The text starts below what floats at the top (the top row and the toolbar) and scrolls
   under it; at the bottom the status floats over it. */
static int top_pad;
static int bottom_pad;

static int text_rows(void)
{
    int rows = (editor->area.h - top_pad - bottom_pad - PAD) / cell_h();
    return rows > 1 ? rows : 1;
}

static uint32_t line_end(uint32_t line)
{
    uint32_t end = line + 1 < line_count ? lines[line + 1] : length;
    if (end > lines[line] && end <= length && text[end - 1] == '\n')
        --end;
    return end;
}

static void relayout(void)
{
    int columns = text_columns();
    line_count = 0;
    widest = 0;
    lines[line_count++] = 0;
    uint32_t start = 0;
    uint32_t space = NONE;
    int column = 0;
    for (uint32_t i = 0; i < length;)
    {
        char c = text[i];
        if (c == '\n')
        {
            widest = column > widest ? column : widest;
            if (line_count < LINE_LIMIT)
                lines[line_count++] = i + 1;
            start = i + 1;
            space = NONE;
            column = 0;
            ++i;
            continue;
        }
        int width;
        uint32_t size = char_at(i, column, &width);
        if (wrap && column + width > columns && i > start)
        {
            uint32_t at = space != NONE && space > start ? space : i;
            if (line_count < LINE_LIMIT)
                lines[line_count++] = at;
            start = at;
            space = NONE;
            column = width_between(at, i);
            size = char_at(i, column, &width);
        }
        column += width;
        i += size;
        if (c == ' ' || c == '\t')
            space = i;
    }
    widest = column > widest ? column : widest;
    vscroll.total = (int)line_count;
    vscroll.visible = text_rows();
    scroll_clamp(&vscroll);
    hscroll.total = wrap ? 0 : widest + 1;
    hscroll.visible = text_columns();
    if (wrap)
        hscroll.first = 0;
    scroll_clamp(&hscroll);
}

static uint32_t line_of(uint32_t offset)
{
    uint32_t low = 0;
    uint32_t high = line_count - 1;
    while (low < high)
    {
        uint32_t middle = (low + high + 1) / 2;
        if (lines[middle] <= offset)
            low = middle;
        else
            high = middle - 1;
    }
    return low;
}

/* Where the character before or after offset at starts; the line start is a sure place to
   count from */
static uint32_t char_before(uint32_t at)
{
    if (!at)
        return 0;
    uint32_t i = lines[line_of(at - 1)], before = i;
    int column = 0;
    while (i < at)
    {
        int width;
        before = i;
        i += char_at(i, column, &width);
        column += width;
    }
    return before;
}

static uint32_t char_after(uint32_t at)
{
    if (at >= length)
        return length;
    int width;
    uint32_t next = at + char_at(at, 0, &width);
    return next > length ? length : next;
}

/* The place at a column of a line; inside a tab, the nearer side. */
static uint32_t offset_at(uint32_t line, int column)
{
    uint32_t end = line_end(line);
    int at = 0;
    for (uint32_t i = lines[line]; i < end;)
    {
        int width;
        uint32_t size = char_at(i, at, &width);
        if (column <= at)
            return i;
        if (column < at + width)
            return column - at <= width / 2 ? i : i + size;
        at += width;
        i += size;
    }
    return end;
}

/* Status, title and menus */

static void set_title(void)
{
    char title[PATH_CAPACITY + 24];
    char *end = title;
    if (is_modified())
        end = text_append(end, "*");
#ifdef NOTES_APP
    (void)end;
    gui_set_title("Notes");
#else
    end = text_append(end, path[0] ? path_name(path) : "Untitled");
    text_append(end, " - Notepad");
    gui_set_title(title);
#endif
}

static void show_place(void)
{
    uint32_t line = 1;
    uint32_t start = 0;
    for (uint32_t i = 0; i < caret; ++i)
        if (text[i] == '\n')
        {
            ++line;
            start = i + 1;
        }
    char *end = text_append_number(text_append(status_text, "Ln "), line);
    end = text_append_number(text_append(end, ", Col "), (uint32_t)width_between(start, caret) + 1);
    uint32_t chosen = caret > anchor ? caret - anchor : anchor - caret;
    if (chosen)
        text_append(text_append_number(text_append(end, "   "), chosen), " selected");
    text_copy(ends_text, crlf ? "Windows (CRLF)" : "Unix (LF)", sizeof(ends_text));
    text_append(text_append_number(zoom_text, (uint32_t)zoom * 100u), "%");
    ui_refresh(status);
}

#ifdef NOTES_APP
static gui_menu_item_t file_items[] = {
    {"New note\tCtrl+N", 0}, {"Delete note", 0}, {"Pin to the top", 0}, {"Exit", MENU_SEPARATOR}};
#define FILE_ITEMS 4
#else
static gui_menu_item_t file_items[] = {
    {"New\tCtrl+N", 0}, {"Open...\tCtrl+O", 0}, {"Save\tCtrl+S", 0}, {"Save as...", 0},
    {"Windows line ends (CRLF)", MENU_SEPARATOR}, {"Exit", MENU_SEPARATOR}};
#define FILE_ITEMS 6
#endif
static gui_menu_item_t edit_items[] = {
    {"Undo\tCtrl+Z", 0},           {"Redo\tCtrl+Y", 0},
    {"Cut\tCtrl+X", MENU_SEPARATOR}, {"Copy\tCtrl+C", 0},
    {"Paste\tCtrl+V", 0},          {"Delete\tDel", 0},
    {"Find...\tCtrl+F", MENU_SEPARATOR}, {"Find next\tF3", 0},
    {"Replace...\tCtrl+H", 0},     {"Go to line...\tCtrl+G", 0},
    {"Select all\tCtrl+A", MENU_SEPARATOR}, {"Time and date\tF5", 0}};
static gui_menu_item_t view_items[] = {
    {"Word wrap", 0},          {"Line numbers", 0},   {"Toolbar", 0},
    {"Status bar", 0},         {"Zoom in\tCtrl++", MENU_SEPARATOR},
    {"Zoom out\tCtrl+-", 0},   {"Normal size\tCtrl+0", 0},
    {"Tab width 2", MENU_SEPARATOR}, {"Tab width 4", 0}, {"Tab width 8", 0}};
static gui_menu_item_t help_items[] = {{"About " APP_NAME, 0}};
static const ui_menu_t menus[] = {{"File", file_items, FILE_ITEMS}, {"Edit", edit_items, 12},
                                  {"View", view_items, 10}, {"Help", help_items, 1}};

#ifdef NOTES_APP
static bool note_pinned(void);
#endif

static void set_flag(gui_menu_item_t *item, uint32_t flag, bool on)
{
    item->flags = on ? item->flags | flag : item->flags & ~flag;
}

static void update_menus(void)
{
    bool chosen = caret != anchor;
#ifdef NOTES_APP
    set_flag(&file_items[2], MENU_CHECKED, note_pinned());
#else
    set_flag(&file_items[4], MENU_CHECKED, crlf);
#endif
    set_flag(&edit_items[0], MENU_DISABLED, change_done == 0);
    set_flag(&edit_items[1], MENU_DISABLED, change_done == change_count);
    set_flag(&edit_items[2], MENU_DISABLED, !chosen);
    set_flag(&edit_items[3], MENU_DISABLED, !chosen);
    set_flag(&edit_items[5], MENU_DISABLED, !chosen);
    set_flag(&edit_items[7], MENU_DISABLED, !find_text[0]);
    set_flag(&view_items[0], MENU_CHECKED, wrap);
    set_flag(&view_items[1], MENU_CHECKED, numbers);
    set_flag(&view_items[2], MENU_CHECKED, show_toolbar);
    set_flag(&view_items[3], MENU_CHECKED, show_status);
    set_flag(&view_items[4], MENU_DISABLED, zoom >= 4);
    set_flag(&view_items[5], MENU_DISABLED, zoom <= 1);
    for (int i = 0; i < 3; ++i)
        set_flag(&view_items[7 + i], MENU_CHECKED, tab_width == 2 << i);
    for (int i = 0; i < tool_count; ++i)
    {
        int id = tools[i]->id;
        bool enabled = !((id == 3 || id == 4) && !chosen) && !(id == 6 && change_done == 0) &&
                       !(id == 7 && change_done == change_count);
        ui_enable(tools[i], enabled);
    }
}

/* The view follows the caret. */
static void reveal(void)
{
    uint32_t line = line_of(caret);
    scroll_reveal(&vscroll, (int)line);
    if (!wrap)
    {
        int column = width_between(lines[line], caret);
        if (column < hscroll.first)
            hscroll.first = column > 4 ? column - 4 : 0;
        else if (column >= hscroll.first + hscroll.visible)
            hscroll.first = column - hscroll.visible + 5;
        scroll_clamp(&hscroll);
    }
}

static void changed_view(void)
{
    reveal();
    show_place();
    update_menus();
    ui_refresh(editor);
    ui_refresh(vbar);
    ui_refresh(hbar);
}

static void move_caret(uint32_t to, bool extend)
{
    caret = to > length ? length : to;
    if (!extend)
        anchor = caret;
    changed_view();
}

/* Editing */

static bool forget_history(void)
{
    change_count = change_done = 0;
    undo_used = 0;
    saved_done = -1;
    return false;
}

/* Grows with every recorded change, also with letters that join the change before them */
static uint32_t edit_serial;

static void record(uint32_t pos, uint32_t removed, const char *inserted_text, uint32_t inserted, uint8_t kind)
{
    ++edit_serial;
    change_count = change_done;
    undo_used = change_count ? changes[change_count - 1].data + changes[change_count - 1].removed +
                                   changes[change_count - 1].inserted
                             : 0;
    if (saved_done > change_count)
        saved_done = -1;
    change_t *last = change_count ? &changes[change_count - 1] : 0;
    if (kind == CHANGE_TYPED && last && last->kind == CHANGE_TYPED && !removed && !last->removed &&
        last->pos + last->inserted == pos && inserted == 1 && inserted_text[0] != '\n' &&
        saved_done != change_count && undo_used + 1 <= UNDO_BYTES)
    {
        undo_data[undo_used++] = inserted_text[0];
        ++last->inserted;
        return;
    }
    if (removed + inserted > UNDO_BYTES)
    {
        forget_history();
        return;
    }
    if (change_count == CHANGE_LIMIT || undo_used + removed + inserted > UNDO_BYTES)
        forget_history();
    change_t *change = &changes[change_count++];
    *change = (change_t){.pos = pos, .removed = removed, .inserted = inserted, .data = undo_used,
                         .group = grouping ? group : ++group, .kind = kind};
    memcpy(undo_data + undo_used, text + pos, removed);
    memcpy(undo_data + undo_used + removed, inserted_text, inserted);
    undo_used += removed + inserted;
    change_done = change_count;
}

/* Puts inserted in place of removed bytes at pos; false when the text would not fit. */
static bool splice(uint32_t pos, uint32_t removed, const char *inserted_text, uint32_t inserted)
{
    if (length - removed + inserted > TEXT_LIMIT)
    {
        gui_alert("Notepad", "The text cannot grow beyond 1 MiB.");
        return false;
    }
    memmove(text + pos + inserted, text + pos + removed, length - pos - removed);
    memcpy(text + pos, inserted_text, inserted);
    length = length - removed + inserted;
    text[length] = '\0';
    return true;
}

#ifdef NOTES_APP
static uint32_t edited_at; /* when the text last changed: it saves itself a second later */
#endif

static bool replace(uint32_t pos, uint32_t removed, const char *inserted_text, uint32_t inserted, uint8_t kind)
{
#ifdef NOTES_APP
    edited_at = app_api->milliseconds();
#endif
    if (!removed && !inserted)
        return true;
    if (length - removed + inserted > TEXT_LIMIT)
    {
        gui_alert("Notepad", "The text cannot grow beyond 1 MiB.");
        return false;
    }
    record(pos, removed, inserted_text, inserted, kind);
    splice(pos, removed, inserted_text, inserted);
    caret = anchor = pos + inserted;
    want_column = -1;
    relayout();
    set_title();
    changed_view();
    return true;
}

static void replace_selection(const char *inserted_text, uint32_t inserted, uint8_t kind)
{
    uint32_t low = caret < anchor ? caret : anchor;
    uint32_t high = caret < anchor ? anchor : caret;
    replace(low, high - low, inserted_text, inserted, kind);
}

static void undo(void)
{
    if (!change_done)
        return;
    uint16_t which = changes[change_done - 1].group;
    while (change_done && changes[change_done - 1].group == which)
    {
        const change_t *change = &changes[--change_done];
        splice(change->pos, change->inserted, undo_data + change->data, change->removed);
        anchor = change->pos;
        caret = change->pos + change->removed;
    }
    want_column = -1;
    relayout();
    set_title();
    changed_view();
}

static void redo(void)
{
    if (change_done == change_count)
        return;
    uint16_t which = changes[change_done].group;
    while (change_done < change_count && changes[change_done].group == which)
    {
        const change_t *change = &changes[change_done++];
        splice(change->pos, change->removed, undo_data + change->data + change->removed, change->inserted);
        caret = anchor = change->pos + change->inserted;
    }
    want_column = -1;
    relayout();
    set_title();
    changed_view();
}

/* Clipboard */

static void copy(void)
{
    uint32_t low = caret < anchor ? caret : anchor;
    uint32_t high = caret < anchor ? anchor : caret;
    if (low == high)
        return;
    /* Other programs get Windows line ends when the file has them. */
    ui_copy(text + low, high - low);
}

static void paste_text(const char *pasted, unsigned count)
{
    /* Line ends become \n; other control characters except tabs are left out. */
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(count + 1, 0, &address);
    if (shm < 0)
        return;
    char *clean = (char *)(uintptr_t)address;
    unsigned used = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        char c = pasted[i];
        if (c == '\r')
        {
            if (i + 1 < count && pasted[i + 1] == '\n')
                continue;
            c = '\n';
        }
        if ((unsigned char)c < 32 && c != '\n' && c != '\t')
            continue;
        clean[used++] = c;
    }
    replace_selection(clean, used, CHANGE_EDIT);
    (void)app_api->shm_unmap((uint32_t)shm);
}

/* Words */

static bool word_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           (unsigned char)c >= 128;
}

static uint32_t word_left(uint32_t at)
{
    while (at > 0 && !word_char(text[at - 1]))
        --at;
    while (at > 0 && word_char(text[at - 1]))
        --at;
    return at;
}

static uint32_t word_right(uint32_t at)
{
    while (at < length && word_char(text[at]))
        ++at;
    while (at < length && !word_char(text[at]))
        ++at;
    return at;
}

/* Files */

static void load_settings(void)
{
    static char data[256];
    uint32_t size = 0;
    if (app_api->read_file(CONFIG_PATH, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    char line[64];
    const char *next = data;
    while ((next = items_next(next, line, sizeof(line))) != 0)
    {
        uint32_t value = 0;
        char *equal = line;
        while (*equal && *equal != '=')
            ++equal;
        if (!*equal || !text_parse_number(equal + 1, &value))
            continue;
        *equal = '\0';
        if (text_same(line, "WRAP"))
            wrap = value != 0;
        else if (text_same(line, "NUMBERS"))
            numbers = value != 0;
        else if (text_same(line, "STATUS"))
            show_status = value != 0;
        else if (text_same(line, "TOOLBAR"))
            show_toolbar = value != 0;
        else if (text_same(line, "ZOOM") && value >= 1 && value <= 4)
            zoom = (int)value;
        else if (text_same(line, "TAB") && (value == 2 || value == 4 || value == 8))
            tab_width = (int)value;
    }
}

static void save_settings(void)
{
    char data[128];
    char *end = text_append(data, "# Notepad view\n");
    end = text_append(text_append(end, "WRAP="), wrap ? "1\n" : "0\n");
    end = text_append(text_append(end, "NUMBERS="), numbers ? "1\n" : "0\n");
    end = text_append(text_append(end, "STATUS="), show_status ? "1\n" : "0\n");
    end = text_append(text_append(end, "TOOLBAR="), show_toolbar ? "1\n" : "0\n");
    end = text_append(text_append_number(text_append(end, "ZOOM="), (uint32_t)zoom), "\n");
    end = text_append(text_append_number(text_append(end, "TAB="), (uint32_t)tab_width), "\n");
    (void)app_api->write_file(CONFIG_PATH, (const uint8_t *)data, text_length(data));
}

/* Forgets the place, the view and the history; the text stays for load to replace. */
static void reset_state(void)
{
    length = 0;
    caret = anchor = 0;
    vscroll.first = hscroll.first = 0;
    forget_history();
    saved_done = 0;
    want_column = -1;
}

static void reset_document(void)
{
    reset_state();
    text[0] = '\0';
}

static bool load(const char *file)
{
    fat32_entry_t entry;
    fat32_result_t result = app_api->stat(file, &entry);
    if (result == FAT32_OK && entry.directory)
        result = FAT32_NOT_FOUND;
    if (result == FAT32_OK && entry.size > TEXT_LIMIT)
    {
        gui_alert("Notepad", "The file is larger than 1 MiB.");
        return false;
    }
    uint32_t size = 0;
    if (result == FAT32_OK && entry.size)
        result = app_api->read_at(file, 0, (uint8_t *)text, entry.size, &size);
    if (result != FAT32_OK)
    {
        char message[PATH_CAPACITY + 64];
        text_append(text_append(text_append(message, "Cannot open "), file), ": ");
        text_append(message + text_length(message), text_fs_error(result));
        gui_alert("Notepad", message);
        return false;
    }
    reset_state();
    crlf = false;
    for (uint32_t i = 0; i < size; ++i)
    {
        if (text[i] == '\r' && i + 1 < size && text[i + 1] == '\n')
        {
            crlf = true;
            continue;
        }
        text[length++] = text[i] == '\r' ? '\n' : text[i];
    }
    text[length] = '\0';
    text_copy(path, file, sizeof(path));
    relayout();
    set_title();
    changed_view();
    return true;
}

static void recovery_forget(void);

static bool save_to(const char *file)
{
    recovery_forget();
    uint32_t extra = 0;
    if (crlf)
        for (uint32_t i = 0; i < length; ++i)
            extra += text[i] == '\n';
    const char *data = text;
    int32_t shm = -1;
    if (extra)
    {
        uintptr_t address = 0;
        shm = app_api->shm_create(length + extra, 0, &address);
        if (shm < 0)
        {
            gui_alert("Notepad", "There is not enough memory to save.");
            return false;
        }
        char *out = (char *)(uintptr_t)address;
        for (uint32_t i = 0, o = 0; i < length; ++i)
        {
            if (text[i] == '\n')
                out[o++] = '\r';
            out[o++] = text[i];
        }
        data = out;
    }
    fat32_result_t result = app_api->write_file(file, (const uint8_t *)data, length + extra);
    if (shm >= 0)
        (void)app_api->shm_unmap((uint32_t)shm);
    if (result != FAT32_OK)
    {
        char message[PATH_CAPACITY + 64];
        text_append(text_append(text_append(message, "Cannot save "), file), ": ");
        text_append(message + text_length(message), text_fs_error(result));
        gui_alert("Notepad", message);
        return false;
    }
    text_copy(path, file, sizeof(path));
    saved_done = change_done;
    char folder[PATH_CAPACITY];
    text_copy(folder, file, sizeof(folder));
    path_parent(folder);
    gui_notify_files(folder);
    set_title();
    return true;
}

static bool save_as(void)
{
    char file[PATH_CAPACITY];
    text_copy(file, path[0] ? path : "/Docs/UNTITLED.TXT", sizeof(file));
    return ui_save_file("Save as", "TXT", file, sizeof(file)) && save_to(file);
}

static bool save(void)
{
    return path[0] ? save_to(path) : save_as();
}

/* Asks about unsaved changes; false when the user stays. */
static ui_widget_t ask_widgets[8];

static void answer(ui_widget_t *widget)
{
    ui_dialog_end(widget->id);
}

static void build_ask(void)
{
    static char question[PATH_CAPACITY + 40];
    text_append(text_append(text_append(question, "Save the changes to "), path[0] ? path_name(path) : "Untitled"), "?");
    ui_label(16, 44, -16, question);
    ui_widget_t *w = ui_button(-348, -40, 100, "Save", answer);
    w->id = 1;
    w->flags |= UI_DEFAULT;
    ui_button(-232, -40, 100, "Don't save", answer)->id = 2;
    w = ui_button(-116, -40, 100, "Cancel", answer);
    w->id = -1;
    w->flags |= UI_CANCEL;
}

static void recovery_forget(void);

static bool may_leave(void)
{
    if (!is_modified())
    {
        recovery_forget();
        return true;
    }
    int choice = ui_dialog("Notepad", 380, 130, ask_widgets, 8, build_ask);
    if (choice == 1)
        return save();
    if (choice == 2)
        recovery_forget();
    return choice == 2;
}

static void new_document(void)
{
    if (!may_leave())
        return;
    reset_document();
    path[0] = '\0';
    crlf = false;
    relayout();
    set_title();
    changed_view();
}

static void open_document(void)
{
    if (!may_leave())
        return;
    char file[PATH_CAPACITY];
    text_copy(file, path[0] ? path : "/Docs", sizeof(file));
    if (ui_open_file("Open", "TXT", file, sizeof(file)))
        if (load(file))
            gui_recent_note(file); /* Start's Recent, as when Files opens it */
}

#ifdef NOTES_APP
/* Notes */

#define NOTES_FOLDER "/Docs/Notes"
#define PINS_FILE "/Docs/Notes/PINNED.TXT"
#define NOTE_LIMIT 160
#define NOTES_WIDTH 196

typedef struct
{
    char name[40];  /* NOTE0001.TXT */
    char title[48]; /* its first line that has something */
    bool pinned;
} note_t;

static note_t notes[NOTE_LIMIT];
static int note_count;
static int shown[NOTE_LIMIT];
static const char *shown_titles[NOTE_LIMIT];
static int shown_count;
static char search_text[48];
static ui_widget_t *note_list;
static ui_widget_t *search_field;
static char pins[2048];

static void note_path(char *out, const char *name)
{
    (void)path_child(out, NOTES_FOLDER, name);
}

static bool note_pinned(void)
{
    for (int i = 0; i < note_count; ++i)
        if (text_same_nocase(path_name(path), notes[i].name))
            return notes[i].pinned;
    return false;
}

/* The first line with something on it, or "New note" */
static void title_of(const char *data, uint32_t size, char *title, unsigned capacity)
{
    uint32_t i = 0;
    while (i < size && (data[i] == '\n' || data[i] == '\r' || data[i] == ' ' || data[i] == '\t'))
        ++i;
    unsigned out = 0;
    while (i < size && data[i] != '\n' && data[i] != '\r' && out + 1 < capacity)
        title[out++] = data[i++];
    while (out && title[out - 1] == ' ')
        --out;
    title[out] = '\0';
    if (!out)
        text_copy(title, tr("New note"), capacity);
}

static void note_visit(const file_entry_t *entry)
{
    unsigned length_of = text_length(entry->name);
    if (entry->directory || note_count >= NOTE_LIMIT || length_of < 5 || length_of >= sizeof(notes[0].name) ||
        !text_same_nocase(entry->name + length_of - 4, ".txt") || text_same_nocase(entry->name, "PINNED.TXT"))
        return;
    note_t *n = &notes[note_count++];
    text_copy(n->name, entry->name, sizeof(n->name));
}

static bool pinned_name(const char *name)
{
    char line[64];
    const char *next = pins;
    while ((next = items_next(next, line, sizeof(line))) != 0)
        if (text_same_nocase(line, name))
            return true;
    return false;
}

/* Pinned first, then the newest (the highest name) first */
static bool before(const note_t *a, const note_t *b)
{
    if (a->pinned != b->pinned)
        return a->pinned;
    return text_compare_nocase(a->name, b->name) > 0;
}

static void notes_read(void)
{
    note_count = 0;
    (void)app_api->make_directory(NOTES_FOLDER);
    (void)file_list(NOTES_FOLDER, note_visit);
    uint32_t size = 0;
    if (app_api->read_file(PINS_FILE, (uint8_t *)pins, sizeof(pins) - 1, &size) != FAT32_OK)
        size = 0;
    pins[size] = '\0';
    static char head[256];
    for (int i = 0; i < note_count; ++i)
    {
        char file[PATH_CAPACITY];
        note_path(file, notes[i].name);
        uint32_t got = 0;
        if (app_api->read_at(file, 0, (uint8_t *)head, sizeof(head), &got) != FAT32_OK)
            got = 0;
        title_of(head, got, notes[i].title, sizeof(notes[i].title));
        notes[i].pinned = pinned_name(notes[i].name);
    }
    for (int i = 1; i < note_count; ++i)
        for (int k = i; k > 0 && before(&notes[k], &notes[k - 1]); --k)
        {
            note_t swap = notes[k];
            notes[k] = notes[k - 1];
            notes[k - 1] = swap;
        }
}

static bool contains_nocase(const char *data, uint32_t size, const char *what)
{
    uint32_t count = text_length(what);
    for (uint32_t i = 0; i + count <= size; ++i)
    {
        uint32_t k = 0;
        while (k < count && text_upper(data[i + k]) == text_upper(what[k]))
            ++k;
        if (k == count)
            return true;
    }
    return false;
}

/* The notes whose title or text holds the search */
static void notes_filter(void)
{
    static char body[16384];
    shown_count = 0;
    for (int i = 0; i < note_count; ++i)
    {
        bool match = !search_text[0] || contains_nocase(notes[i].title, text_length(notes[i].title), search_text);
        if (!match)
        {
            char file[PATH_CAPACITY];
            note_path(file, notes[i].name);
            uint32_t got = 0;
            if (app_api->read_at(file, 0, (uint8_t *)body, sizeof(body), &got) == FAT32_OK)
                match = contains_nocase(body, got, search_text);
        }
        if (match)
        {
            shown[shown_count] = i;
            shown_titles[shown_count++] = notes[i].title;
        }
    }
    note_list->items = shown_titles;
    note_list->count = shown_count;
    note_list->value = -1;
    for (int i = 0; i < shown_count; ++i)
        if (text_same_nocase(notes[shown[i]].name, path_name(path)))
            note_list->value = i;
    ui_refresh(note_list);
}

/* A pinned note has a bar of the accent before its title */
static void draw_note(ui_widget_t *widget, int index, const rect_t *row, uint32_t color)
{
    (void)widget;
    if (index < 0 || index >= shown_count)
        return;
    if (notes[shown[index]].pinned)
        gfx_fill(row->x + 3, row->y + 4, 3, row->h - 8, COLOR_ACCENT);
    gfx_text_fit(row->x + 12, row->y + (row->h - FONT_HEIGHT) / 2, shown_titles[index], row->w - 16, color);
}

static void save_quietly(void)
{
    if (path[0] && is_modified())
    {
        bool title_changed = false;
        char title[48];
        title_of(text, length, title, sizeof(title));
        for (int i = 0; i < note_count; ++i)
            if (text_same_nocase(notes[i].name, path_name(path)) && !text_same(notes[i].title, title))
            {
                text_copy(notes[i].title, title, sizeof(notes[i].title));
                title_changed = true;
            }
        (void)save_to(path);
        if (title_changed)
            ui_refresh(note_list);
    }
}

static void open_note(const char *name)
{
    save_quietly();
    char file[PATH_CAPACITY];
    note_path(file, name);
    if (load(file))
        notes_filter();
}

static void note_chosen(ui_widget_t *widget)
{
    if (widget->value >= 0 && widget->value < shown_count &&
        !text_same_nocase(notes[shown[widget->value]].name, path_name(path)))
        open_note(notes[shown[widget->value]].name);
}

static void search_changed(ui_widget_t *widget)
{
    (void)widget;
    notes_filter();
}

static void new_note(void)
{
    save_quietly();
    char name[40], file[PATH_CAPACITY];
    for (uint32_t number = 1; number < 10000; ++number)
    {
        char digits[8];
        text_append_number(digits, 10000 + number); /* 1xxxx: four digits after the 1 */
        text_append(text_append(text_append(name, "NOTE"), digits + 1), ".TXT");
        note_path(file, name);
        if (!file_exists(file, 0))
            break;
    }
    if (app_api->create_file(file) != FAT32_OK)
    {
        gui_alert("Notes", "A new note cannot be made in /Docs/Notes.");
        return;
    }
    search_text[0] = '\0';
    notes_read();
    open_note(name);
    gui_notify_files(NOTES_FOLDER);
    ui_focus(editor);
}

static void save_pins(void)
{
    char *out = text_append(pins, "");
    for (int i = 0; i < note_count; ++i)
        if (notes[i].pinned && out + text_length(notes[i].name) + 2 < pins + sizeof(pins))
            out = text_append(text_append(out, notes[i].name), "\n");
    (void)app_api->create_file(PINS_FILE);
    (void)app_api->write_file(PINS_FILE, (const uint8_t *)pins, text_length(pins));
}

static void pin_note(void)
{
    for (int i = 0; i < note_count; ++i)
        if (text_same_nocase(notes[i].name, path_name(path)))
            notes[i].pinned = !notes[i].pinned;
    save_pins();
    save_quietly();
    notes_read();
    notes_filter();
    update_menus();
}

static ui_widget_t delete_widgets[8];

static void delete_answer(ui_widget_t *widget)
{
    ui_dialog_end(widget->id);
}

static void build_delete(void)
{
    ui_label(16, 44, -16, "Delete this note? It cannot be brought back.");
    ui_widget_t *w = ui_button(-232, -40, 100, "Delete", delete_answer);
    w->id = 1;
    w = ui_button(-116, -40, 100, "Cancel", delete_answer);
    w->id = -1;
    w->flags |= UI_CANCEL | UI_DEFAULT;
}

static void delete_note(void)
{
    if (!path[0] || ui_dialog("Notes", 380, 130, delete_widgets, 8, build_delete) != 1)
        return;
    (void)app_api->remove(path, false);
    for (int i = 0; i < note_count; ++i)
        if (text_same_nocase(notes[i].name, path_name(path)))
            notes[i].pinned = false;
    save_pins();
    path[0] = '\0';
    reset_document();
    notes_read();
    gui_notify_files(NOTES_FOLDER);
    if (!note_count)
        new_note();
    else
        open_note(notes[0].name);
}

static void notes_tick(uint32_t now)
{
    if (is_modified() && now - edited_at >= 1000u)
        save_quietly();
}
#endif

/* Find and replace */

static ui_widget_t find_widgets[16];
static ui_widget_t *find_note;
static bool replacing;

static bool same_char(char a, char b)
{
    return match_case ? a == b : text_upper(a) == text_upper(b);
}

static bool matches_at(uint32_t at, const char *what, uint32_t count)
{
    if (at + count > length)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (!same_char(text[at + i], what[i]))
            return false;
    return true;
}

/* Selects the next match after the selection, going around the end; false when none. */
static bool find_next(void)
{
    uint32_t count = text_length(find_text);
    if (!count || count > length)
        return false;
    uint32_t from = caret > anchor ? caret : anchor;
    for (uint32_t step = 0; step <= length; ++step)
    {
        uint32_t at = (from + step) % (length + 1);
        if (matches_at(at, find_text, count))
        {
            anchor = at;
            caret = at + count;
            changed_view();
            return true;
        }
    }
    return false;
}

static void note(const char *message)
{
    if (find_note)
        ui_set_text(find_note, message);
}

static void find_clicked(ui_widget_t *widget)
{
    (void)widget;
    note(find_next() ? "" : "Not found.");
}

static bool selection_matches(void)
{
    uint32_t low = caret < anchor ? caret : anchor;
    uint32_t high = caret < anchor ? anchor : caret;
    uint32_t count = text_length(find_text);
    return count && high - low == count && matches_at(low, find_text, count);
}

static void replace_clicked(ui_widget_t *widget)
{
    (void)widget;
    if (selection_matches())
        replace_selection(replace_text, text_length(replace_text), CHANGE_EDIT);
    note(find_next() ? "" : "Not found.");
}

static void replace_all_clicked(ui_widget_t *widget)
{
    (void)widget;
    uint32_t count = text_length(find_text);
    uint32_t with = text_length(replace_text);
    if (!count)
        return;
    uint32_t done = 0;
    grouping = true;
    ++group;
    for (uint32_t at = 0; at + count <= length;)
    {
        if (!matches_at(at, find_text, count))
        {
            ++at;
            continue;
        }
        if (!replace(at, count, replace_text, with, CHANGE_EDIT))
            break;
        at += with;
        ++done;
    }
    grouping = false;
    static char message[40];
    text_append(text_append_number(text_append(message, "Replaced "), done), done == 1 ? " time." : " times.");
    note(message);
}

static void case_clicked(ui_widget_t *widget)
{
    match_case = widget->value != 0;
}

static void close_clicked(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(0);
}

static void build_find(void)
{
    ui_label(16, 42, 112, "Find what:");
    ui_field(128, 38, -136, find_text, sizeof(find_text), 0);
    int y = 72;
    if (replacing)
    {
        ui_label(16, 76, 112, "Replace with:");
        ui_field(128, 72, -136, replace_text, sizeof(replace_text), 0);
        y = 106;
    }
    ui_check(16, y, 160, "Match case", match_case, case_clicked);
    find_note = ui_label(16, y + 32, -136, "");
    find_note->flags |= UI_MUTED;
    ui_widget_t *w = ui_button(-120, 38, 104, "Find next", find_clicked);
    w->flags |= UI_DEFAULT;
    if (replacing)
    {
        ui_button(-120, 72, 104, "Replace", replace_clicked);
        ui_button(-120, 106, 104, "Replace all", replace_all_clicked);
    }
    ui_button(-120, -40, 104, "Close", close_clicked)->flags |= UI_CANCEL;
}

static void find_dialog(bool replace_too)
{
    uint32_t low = caret < anchor ? caret : anchor;
    uint32_t high = caret < anchor ? anchor : caret;
    if (high > low && high - low < sizeof(find_text))
    {
        bool one_line = true;
        for (uint32_t i = low; i < high; ++i)
            one_line &= text[i] != '\n';
        if (one_line)
        {
            memcpy(find_text, text + low, high - low);
            find_text[high - low] = '\0';
        }
    }
    replacing = replace_too;
    ui_dialog(replace_too ? "Replace" : "Find", 440, replace_too ? 200 : 160, find_widgets, 16, build_find);
    find_note = 0;
    update_menus();
}

static void go_to_line(void)
{
    char number[12] = "";
    if (!gui_prompt("Go to line", "Line number:", number, sizeof(number)))
        return;
    uint32_t wanted = 0;
    if (!text_parse_number(number, &wanted) || wanted == 0)
        return;
    uint32_t line = 1;
    uint32_t at = 0;
    while (line < wanted && at < length)
        if (text[at++] == '\n')
            ++line;
    move_caret(at, false);
}

static void insert_date(void)
{
    rtc_time_t now;
    if (!region_now(&now))
        return;
    char stamp[24];
    char *end = text_append_two_digits(stamp, now.hour);
    end = text_append_two_digits(text_append(end, ":"), now.minute);
    end = text_append_number(text_append(end, " "), now.year);
    end = text_append_two_digits(text_append(end, "-"), now.month);
    text_append_two_digits(text_append(end, "-"), now.day);
    replace_selection(stamp, text_length(stamp), CHANGE_EDIT);
}

/* View */

static void arrange(void)
{
    for (int i = 0; i < tool_count; ++i)
        ui_show(tools[i], show_toolbar);
    ui_show(status, show_status);
    ui_layout();
    /* Wrapped text runs under the status; a horizontal scroll bar stands above it */
    int status_room = show_status ? UI_STATUS_HEIGHT : 0;
    int bottom = wrap ? 0 : status_room + SCROLLBAR_WIDTH;
    top_pad = ui_top() + 2;
    bottom_pad = wrap ? status_room : 0;
#ifdef NOTES_APP
    search_field->y = (int16_t)(ui_top() + 6);
    note_list->y = (int16_t)(ui_top() + 6 + UI_ROW + 8);
    note_list->h = (int16_t)-(status_room + 4);
    editor->x = NOTES_WIDTH;
    hbar->x = NOTES_WIDTH;
#endif
    editor->y = 0;
    editor->h = (int16_t)-bottom;
    vbar->y = (int16_t)ui_top();
    vbar->h = (int16_t)-(wrap ? status_room : bottom);
    hbar->y = (int16_t)-(status_room + SCROLLBAR_WIDTH);
    ui_show(hbar, !wrap);
    ui_layout();
    relayout();
    changed_view();
}

static void set_zoom(int level)
{
    if (level < 1 || level > 4 || level == zoom)
        return;
    uint32_t top = lines[vscroll.first];
    zoom = level;
    relayout();
    vscroll.first = (int)line_of(top);
    scroll_clamp(&vscroll);
    save_settings();
    changed_view();
}

static void select_all(void)
{
    anchor = 0;
    caret = length;
    changed_view();
}

static void delete_selection(void)
{
    if (caret != anchor)
        replace_selection("", 0, CHANGE_EDIT);
}

static void quit(void)
{
#ifdef NOTES_APP
    save_quietly();
    gui_quit();
#else
    if (may_leave())
        gui_quit();
#endif
}

static void command(int menu, int item)
{
#ifdef NOTES_APP
    if (menu == 0)
    {
        if (item == 0)
            new_note();
        else if (item == 1)
            delete_note();
        else if (item == 2)
            pin_note();
        else if (item == 3)
            quit();
        return;
    }
#endif
    switch (menu * 100 + item)
    {
    case 0: new_document(); break;
    case 1: open_document(); break;
    case 2: (void)save(); break;
    case 3: (void)save_as(); break;
    case 4:
        crlf = !crlf;
        saved_done = -1;
        set_title();
        changed_view();
        break;
    case 5: quit(); break;
    case 100: undo(); break;
    case 101: redo(); break;
    case 102: copy(); delete_selection(); break;
    case 103: copy(); break;
    case 104: ui_paste(paste_text); break;
    case 105: delete_selection(); break;
    case 106: find_dialog(false); break;
    case 107: if (!find_next()) gui_alert("Notepad", "Not found."); break;
    case 108: find_dialog(true); break;
    case 109: go_to_line(); break;
    case 110: select_all(); break;
    case 111: insert_date(); break;
    case 200: wrap = !wrap; save_settings(); arrange(); break;
    case 201: numbers = !numbers; save_settings(); arrange(); break;
    case 202: show_toolbar = !show_toolbar; save_settings(); arrange(); break;
    case 203: show_status = !show_status; save_settings(); arrange(); break;
    case 204: set_zoom(zoom + 1); break;
    case 205: set_zoom(zoom - 1); break;
    case 206: set_zoom(1); break;
    case 207:
    case 208:
    case 209:
        tab_width = 2 << (item - 7);
        save_settings();
        relayout();
        changed_view();
        break;
    case 300:
#ifdef NOTES_APP
        gui_alert("About Notes", "Notes keeps short texts in /Docs/Notes and saves them by itself. "
                                 "It is written with the SYtem SDK; see /Docs/SDK.txt.");
#else
        gui_alert("About Notepad", "Notepad edits text files of up to 1 MiB. It is written with the "
                                   "SYtem SDK; see /Docs/SDK.txt.");
#endif
        break;
    default:
        break;
    }
}

static void menu_chosen(ui_widget_t *widget)
{
    command(widget->value, widget->id);
}

static void tool_pressed(ui_widget_t *widget)
{
    static const int map[][2] = {{0, 0}, {0, 1}, {0, 2}, {1, 2}, {1, 3}, {1, 4}, {1, 0}, {1, 1}, {1, 6}};
    command(map[widget->id][0], map[widget->id][1]);
}

/* The text area */

static void paint_text(ui_widget_t *widget)
{
    rect_t a = widget->area;
    int cw = cell_w();
    int ch = cell_h();
    int gutter = gutter_width();
    gfx_fill(a.x, a.y, a.w, a.h, theme->field);
    if (gutter)
    {
        gfx_fill(a.x, a.y, gutter - 4, a.h, theme->panel);
        gfx_fill(a.x + gutter - 5, a.y, 1, a.h, theme->line);
    }
    uint32_t low = caret < anchor ? caret : anchor;
    uint32_t high = caret < anchor ? anchor : caret;
    /* Lines above the first one show under the glass at the top */
    int start_row = -((top_pad + PAD / 2 + ch - 1) / ch);
    if (vscroll.first + start_row < 0)
        start_row = -vscroll.first;
    uint32_t number = 1;
    if (gutter)
        for (uint32_t i = 0; i < lines[vscroll.first + start_row]; ++i)
            number += text[i] == '\n';
    rect_t saved = gfx_get_clip();
    rect_t body = {a.x + gutter, a.y, a.w - gutter, a.h};
    rect_t body_clip = rect_intersection(&saved, &body);
    int x0 = a.x + gutter + PAD - hscroll.first * cw;
    int font = gfx_font(GFX_FONT_MONO); /* the text keeps to columns */
    for (int row = start_row;; ++row)
    {
        uint32_t line = (uint32_t)(vscroll.first + row);
        int y = a.y + top_pad + PAD / 2 + row * ch;
        if (line >= line_count || y >= a.y + a.h)
            break;
        uint32_t start = lines[line];
        bool first = line == 0 || text[start - 1] == '\n';
        if (gutter && first)
        {
            char digits[12];
            text_append_number(digits, number);
            int width = gfx_text_width(digits) * zoom;
            if (zoom == 1)
                gfx_text(a.x + gutter - 10 - width, y, digits, theme->muted);
            else
                gfx_text_scaled(a.x + gutter - 10 - width, y, digits, zoom, theme->muted);
        }
        rect_t row_area = {a.x, y, a.w, ch};
        if (!gfx_visible(&row_area))
        {
            uint32_t end = line_end(line);
            if (gutter && end < length && text[end] == '\n')
                ++number;
            continue;
        }
        gfx_set_clip(&body_clip);
        uint32_t end = line_end(line);
        int column = 0;
        for (uint32_t i = start; i < end;)
        {
            int width;
            uint32_t size = char_at(i, column, &width);
            int x = x0 + column * cw;
            bool chosen = i >= low && i < high;
            if (chosen)
                gfx_fill(x, y, width * cw, ch, focused ? theme->accent : theme->selection);
            if (text[i] != '\t' && text[i] != ' ' && x + width * cw > body.x && x < a.x + a.w)
            {
                uint32_t color = chosen && focused ? theme->on_accent : theme->text;
                if (zoom == 1)
                    gfx_text_count(x, y, text + i, size, color);
                else
                {
                    char one[64];
                    uint32_t k = 0;
                    for (; k < size && k + 1 < sizeof(one); ++k)
                        one[k] = text[i + k];
                    one[k] = '\0';
                    gfx_text_scaled(x, y, one, zoom, color);
                }
            }
            column += width;
            i += size;
        }
        /* A selected line end shows as a narrow block. */
        if (end < length && text[end] == '\n' && end >= low && end < high)
            gfx_fill(x0 + column * cw, y, cw / 2, ch, focused ? theme->accent : theme->selection);
        if (focused && caret >= start && caret <= end && line_of(caret) == line)
            gfx_fill(x0 + width_between(start, caret) * cw - 1, y, 2, ch, theme->text);
        gfx_set_clip(&saved);
        if (gutter && end < length && text[end] == '\n')
            ++number;
    }
    (void)gfx_font(font);
}

static uint32_t offset_from_point(int x, int y)
{
    y -= top_pad;
    int row = (y - PAD / 2) / cell_h();
    if (y < PAD / 2)
        row = -1;
    int64_t line = (int64_t)vscroll.first + row;
    if (line < 0)
        return 0;
    if (line >= (int64_t)line_count)
        return length;
    int column = (x - gutter_width() - PAD + cell_w() / 2) / cell_w() + hscroll.first;
    return offset_at((uint32_t)line, column < 0 ? 0 : column);
}

static void select_word(uint32_t at)
{
    uint32_t start = at;
    uint32_t end = at;
    if (at < length && word_char(text[at]))
    {
        while (start > 0 && word_char(text[start - 1]))
            --start;
        while (end < length && word_char(text[end]))
            ++end;
    }
    else if (at < length && text[at] != '\n')
        end = at + 1;
    anchor = start;
    caret = end;
    changed_view();
}

static void context_menu(int x, int y)
{
    bool chosen = caret != anchor;
    gui_menu_item_t items[] = {{"Undo", change_done ? 0 : MENU_DISABLED},
                               {"Cut", MENU_SEPARATOR | (chosen ? 0 : MENU_DISABLED)},
                               {"Copy", chosen ? 0 : MENU_DISABLED},
                               {"Paste", 0},
                               {"Delete", chosen ? 0 : MENU_DISABLED},
                               {"Select all", MENU_SEPARATOR}};
    static const int map[] = {100, 102, 103, 104, 105, 110};
    int choice = gui_menu(x, y, items, 6);
    if (choice >= 0)
        command(map[choice] / 100, map[choice] % 100);
}

static void text_mouse(ui_widget_t *widget, int event, int x, int y)
{
    switch (event)
    {
    case UI_MOUSE_PRESS:
        want_column = -1;
        move_caret(offset_from_point(x, y), (gui_mods() & KEY_MOD_SHIFT) != 0);
        break;
    case UI_MOUSE_DOUBLE:
        select_word(offset_from_point(x, y));
        break;
    case UI_MOUSE_DRAG:
        if (y < top_pad && vscroll.first > 0)
            scroll_by(&vscroll, -1);
        else if (y >= widget->area.h - bottom_pad)
            scroll_by(&vscroll, 1);
        move_caret(offset_from_point(x, y), true);
        break;
    case UI_MOUSE_WHEEL:
        if (gui_mods() & KEY_MOD_CTRL)
            set_zoom(zoom - x);
        else if (scroll_by(&vscroll, x * 3))
        {
            ui_refresh(editor);
            ui_refresh(vbar);
        }
        break;
    case UI_MOUSE_RIGHT:
    {
        uint32_t at = offset_from_point(x, y);
        uint32_t low = caret < anchor ? caret : anchor;
        uint32_t high = caret < anchor ? anchor : caret;
        if (at < low || at > high)
            move_caret(at, false);
        context_menu(widget->area.x + x, widget->area.y + y);
        break;
    }
    default:
        break;
    }
}

static void vertical(int rows, bool extend)
{
    uint32_t line = line_of(caret);
    if (want_column < 0)
        want_column = width_between(lines[line], caret);
    int64_t target = (int64_t)line + rows;
    if (target < 0)
    {
        int keep = want_column;
        move_caret(0, extend);
        want_column = keep;
        return;
    }
    if (target >= (int64_t)line_count)
    {
        int keep = want_column;
        move_caret(length, extend);
        want_column = keep;
        return;
    }
    int keep = want_column;
    move_caret(offset_at((uint32_t)target, want_column), extend);
    want_column = keep;
}

/* Text typed at once, such as an emoji from the panel */
static bool text_typed(ui_widget_t *widget, const char *typed)
{
    (void)widget;
    replace_selection(typed, text_length(typed), CHANGE_EDIT);
    return true;
}

static bool text_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    bool shift = (mods & KEY_MOD_SHIFT) != 0;
    bool ctrl = (mods & KEY_MOD_CTRL) != 0;
    if (mods & KEY_MOD_ALT)
        return false;
    if (ctrl)
    {
        switch (key)
        {
        case 'n': command(0, 0); return true;
#ifdef NOTES_APP
        case 's': save_quietly(); return true;
#else
        case 'o': command(0, 1); return true;
        case 's': command(0, 2); return true;
#endif
        case 'z': command(1, 0); return true;
        case 'y': command(1, 1); return true;
        case 'x': command(1, 2); return true;
        case 'c': command(1, 3); return true;
        case 'v': command(1, 4); return true;
        case 'f': command(1, 6); return true;
        case 'h': command(1, 8); return true;
        case 'g': command(1, 9); return true;
        case 'a': command(1, 10); return true;
        case '+':
        case '=': command(2, 4); return true;
        case '-': command(2, 5); return true;
        case '0': command(2, 6); return true;
        case KEY_HOME: want_column = -1; move_caret(0, shift); return true;
        case KEY_END: want_column = -1; move_caret(length, shift); return true;
        case KEY_LEFT: want_column = -1; move_caret(word_left(caret), shift); return true;
        case KEY_RIGHT: want_column = -1; move_caret(word_right(caret), shift); return true;
        case '\b':
            if (caret == anchor)
                anchor = word_left(caret);
            delete_selection();
            return true;
        case KEY_DELETE:
            if (caret == anchor)
                anchor = word_right(caret);
            delete_selection();
            return true;
        default:
            return false;
        }
    }
    uint32_t line = line_of(caret);
    int page = text_rows() > 1 ? text_rows() - 1 : 1;
    switch (key)
    {
    case KEY_LEFT:
        want_column = -1;
        if (caret != anchor && !shift)
            move_caret(caret < anchor ? caret : anchor, false);
        else
            move_caret(char_before(caret), shift);
        return true;
    case KEY_RIGHT:
        want_column = -1;
        if (caret != anchor && !shift)
            move_caret(caret > anchor ? caret : anchor, false);
        else
            move_caret(char_after(caret), shift);
        return true;
    case KEY_UP: vertical(-1, shift); return true;
    case KEY_DOWN: vertical(1, shift); return true;
    case KEY_PAGE_UP:
        scroll_by(&vscroll, -page);
        vertical(-page, shift);
        return true;
    case KEY_PAGE_DOWN:
        scroll_by(&vscroll, page);
        vertical(page, shift);
        return true;
    case KEY_HOME:
    {
        want_column = -1;
        /* The first press goes past the indent, the second to the start of the line. */
        uint32_t start = lines[line];
        uint32_t indent = start;
        while (indent < line_end(line) && (text[indent] == ' ' || text[indent] == '\t'))
            ++indent;
        move_caret(caret == indent ? start : indent, shift);
        return true;
    }
    case KEY_END:
    {
        want_column = -1;
        /* A wrapped line ends before the space it was broken at. */
        uint32_t end = line_end(line);
        if (end < length && text[end] != '\n' && end > lines[line] && text[end - 1] == ' ')
            --end;
        move_caret(end, shift);
        return true;
    }
    case KEY_F3: command(1, 7); return true;
    case KEY_F5: command(1, 11); return true;
    case '\b':
        if (caret == anchor)
        {
            if (!caret)
                return true;
            anchor = char_before(caret);
        }
        delete_selection();
        return true;
    case KEY_DELETE:
        if (caret == anchor)
        {
            if (caret >= length)
                return true;
            anchor = char_after(caret);
        }
        delete_selection();
        return true;
    case 27:
        if (caret != anchor)
            move_caret(caret, false);
        return true;
    case '\n':
    {
        /* A new line keeps the indent of the one before. */
        char indent[65] = "\n";
        unsigned count = 1;
        uint32_t first = caret;
        while (first > 0 && text[first - 1] != '\n')
            --first;
        for (uint32_t i = first; i < caret && (text[i] == ' ' || text[i] == '\t') && count < sizeof(indent) - 1; ++i)
            indent[count++] = text[i];
        replace_selection(indent, count, CHANGE_EDIT);
        return true;
    }
    default:
        if ((key >= 32 && key < 127) || key == '\t')
        {
            char c = (char)key;
            replace_selection(&c, 1, caret == anchor ? CHANGE_TYPED : CHANGE_EDIT);
            return true;
        }
        return false;
    }
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(editor);
}

/* Events */

static void resized(void)
{
    uint32_t top = line_count ? lines[vscroll.first] : 0;
    if (top_pad != ui_top() + 2) /* the toolbar moved between the top row and below it */
    {
        top_pad = ui_top() + 2;
        vbar->y = (int16_t)ui_top();
        ui_layout();
    }
    relayout();
    vscroll.first = (int)line_of(top);
    scroll_clamp(&vscroll);
    changed_view();
}

static void focus_changed(bool now)
{
    focused = now;
    ui_refresh(editor);
}

static void dropped(const gui_drop_t *drop)
{
#ifdef NOTES_APP
    (void)drop;
    return;
#endif
    char folder[PATH_CAPACITY];
    char name[PATH_CAPACITY];
    char file[PATH_CAPACITY];
    const char *rest = drop->kind == GUI_ITEMS_FILES ? items_next(drop->data, folder, sizeof(folder)) : 0;
    if (!rest || !items_next(rest, name, sizeof(name)) || !path_child(file, folder, name))
        return;
    if (may_leave())
        (void)load(file);
}

static void closing(void)
{
    quit();
}

/* Recovery (README: Notatnik): unsaved text goes to /GUI/Recovery/XXXXXXXX.TXT, named by a
   hash of the document's path, a moment after it changes. Saving the document or leaving it
   removes the copy, so a copy that stays was left by a Notepad that ended without asking (the
   program stopped, the session ended), and the next Notepad that opens the same document, or
   an untitled one, offers the text back. */
#define RECOVERY_FOLDER "/GUI/Recovery"
#define RECOVERY_MS 1500u

static bool backed;      /* a copy of this document's text is there */
static int backed_done;  /* change_done when it was made */
static uint32_t backed_serial; /* and edit_serial */
static uint32_t backed_at;

static void recovery_path(char *out)
{
    uint32_t hash = 2166136261u;
    for (const char *p = path[0] ? path : "UNTITLED"; *p; ++p)
        hash = (hash ^ (uint8_t)text_upper(*p)) * 16777619u;
    text_append(text_append_hex(text_append(out, RECOVERY_FOLDER "/"), hash, 8), ".TXT");
}

static void recovery_forget(void)
{
    if (!backed)
        return;
    char file[PATH_CAPACITY];
    recovery_path(file);
    (void)app_api->remove(file, false);
    backed = false;
}

static void recovery_tick(uint32_t now)
{
    if (!is_modified())
    {
        recovery_forget(); /* undone back to the saved text */
        return;
    }
    if ((backed && change_done == backed_done && edit_serial == backed_serial) || now - backed_at < RECOVERY_MS)
        return;
    backed_at = now;
    char file[PATH_CAPACITY];
    recovery_path(file);
    (void)app_api->make_directory(RECOVERY_FOLDER);
    if (!file_exists(file, 0))
        (void)app_api->create_file(file);
    if (app_api->write_file(file, (const uint8_t *)text, length) == FAT32_OK)
    {
        backed = true;
        backed_done = change_done;
        backed_serial = edit_serial;
    }
}

/* At the start: a copy left for this document is offered back */
static void recovery_offer(void)
{
    char file[PATH_CAPACITY];
    recovery_path(file);
    fat32_entry_t entry;
    if (app_api->stat(file, &entry) != FAT32_OK || entry.directory)
        return;
    backed = true;
    static char question[PATH_CAPACITY + 160];
    text_append(text_append(text_append(question, tr("Notepad ended before the changes to ")),
                            path[0] ? path_name(path) : tr("Untitled")),
                tr(" were saved. Restore them?"));
    uint32_t size = 0;
    if (entry.size > TEXT_LIMIT || !gui_confirm("Notepad", question) ||
        app_api->read_at(file, 0, (uint8_t *)text, entry.size, &size) != FAT32_OK)
    {
        recovery_forget();
        return;
    }
    reset_state();
    length = size;
    text[length] = '\0';
    saved_done = -1; /* not saved */
    backed_done = change_done;
    relayout();
    set_title();
    changed_view();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    uintptr_t address = 0;
    if (app_api->shm_create(TEXT_LIMIT + 4, 0, &address) < 0)
        return 1;
    text = (char *)(uintptr_t)address;
    if (app_api->shm_create(LINE_LIMIT * sizeof(uint32_t), 0, &address) < 0)
        return 1;
    lines = (uint32_t *)(uintptr_t)address;
    if (app_api->shm_create(UNDO_BYTES, 0, &address) < 0)
        return 1;
    undo_data = (char *)(uintptr_t)address;
    load_settings();
    gui_spec_t spec = {.title = APP_NAME,
                       .width = 640,
                       .height = 440,
                       .min_width = 320,
                       .min_height = 200,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 4, menu_chosen);
    static const ui_icon_t *const icons[] = {&ui_icon_new, &ui_icon_open, &ui_icon_save, &ui_icon_cut,
                                             &ui_icon_copy, &ui_icon_paste, &ui_icon_undo, &ui_icon_redo,
                                             &ui_icon_find};
    static const char *const names[] = {"New", "Open", "Save", "Cut", "Copy", "Paste", "Undo", "Redo", "Find"};
#ifdef NOTES_APP
    search_field = ui_field(8, 0, NOTES_WIDTH - 16, search_text, sizeof(search_text), search_changed);
    note_list = ui_list(0, 0, NOTES_WIDTH, 0, shown_titles, 0, note_chosen);
    note_list->draw = draw_note;
#endif
    /* The text runs under the floating parts and the scroll bar, which stands on it */
    editor = ui_canvas(0, 0, 0, 0, paint_text, text_mouse);
    editor->flags |= UI_FOCUSABLE | UI_TAB_KEYS;
    editor->key = text_key;
    editor->typed = text_typed;
    vbar = ui_scrollbar(-SCROLLBAR_WIDTH, 0, SCROLLBAR_WIDTH, 0, &vscroll, false, scrolled);
    hbar = ui_scrollbar(0, -SCROLLBAR_WIDTH, -SCROLLBAR_WIDTH, SCROLLBAR_WIDTH, &hscroll, true, scrolled);
    /* The tools float in the top row, over the text */
    for (int i = 0; i < 9; ++i)
    {
#ifdef NOTES_APP
        if (i == 1 || i == 2) /* notes are not opened or saved by hand */
            continue;
#endif
        tools[tool_count] = ui_tool(0, 0, icons[i], names[i], tool_pressed);
        tools[tool_count++]->id = i;
    }
#ifdef NOTES_APP
    (void)ui_toolbar(tools, tool_count, 1u << 0 | 1u << 3 | 1u << 5);
#else
    (void)ui_toolbar(tools, tool_count, 1u << 2 | 1u << 5 | 1u << 7);
#endif
    status = ui_status(status_text);
    status->items = status_items;
    status->count = 2;
    ui_focus(editor);
    reset_document();
#ifdef NOTES_APP
    notes_read();
    if (!note_count)
        new_note();
    else
    {
        /* a note given by its path, else the first */
        const char *wanted = text_arguments();
        int first = 0;
        for (int i = 0; wanted && wanted[0] && i < note_count; ++i)
            if (text_same_nocase(notes[i].name, path_name(wanted)))
                first = i;
        open_note(notes[first].name);
    }
    arrange();
    set_title();
    ui_run(&(gui_handlers_t){.resize = resized,
                             .focus = focus_changed,
                             .close = closing,
                             .tick = notes_tick,
                             .tick_ms = 250});
    return 0;
#endif
    const char *argument = text_arguments();
    char file[PATH_CAPACITY];
    if (argument[0] && path_normalize("/", argument, file))
    {
        if (file_exists(file, 0))
            (void)load(file);
        else
            text_copy(path, file, sizeof(path));
    }
    arrange();
    set_title();
    recovery_offer();
    ui_run(&(gui_handlers_t){.resize = resized,
                             .focus = focus_changed,
                             .drop = dropped,
                             .close = closing,
                             .tick = recovery_tick,
                             .tick_ms = 500});
    return 0;
}
