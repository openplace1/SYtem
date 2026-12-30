#include "console.h"
#include "gui.h"

/* /GUI/Core/Console.bin shows a text program in a window. It opens a pseudo-terminal, starts
   the program on it, draws what the program prints and passes the keys typed in the window.
   The window can be resized; earlier lines stay in a scrollback that the wheel, Shift+PgUp
   and Shift+PgDn move through. Output is UTF-8 (a byte that is not shows as its CP437
   character); an emoji takes two cells, and a backspace takes back a whole character.
   Dragging selects text (a double click a word), Ctrl+Shift+C or Ctrl+Insert copies it,
   Ctrl+Shift+V or Shift+Insert pastes, and the right button has the same in a menu. A paste
   goes to the program a piece at a time, as fast as it takes keys. */

#define COLUMN_LIMIT 160
#define BYTE_LIMIT 320 /* UTF-8 of a line */
#define LINE_LIMIT 500
#define PADDING 4
/* The color scheme chosen in Setup */
#define CONSOLE_BACK (gui_terminal_colors[gui_settings.terminal % gui_terminal_count][0])
/* As glass a quarter of what is below shows through, blurred */
#define CONSOLE_CLEAR 0x40000000u
#define CONSOLE_TEXT (gui_terminal_colors[gui_settings.terminal % gui_terminal_count][1])
#define CONSOLE_DIM (gui_terminal_colors[gui_settings.terminal % gui_terminal_count][2])

typedef struct
{
    char bytes[BYTE_LIMIT + 1]; /* ends with a zero */
    uint16_t used;
    uint8_t length; /* cells */
    bool wrapped;   /* continues the line above */
} line_t;

static line_t lines[LINE_LIMIT];
static int first_line; /* ring index of the oldest line */
static int line_count = 1;
static int column;
static int columns = 80;
static int rows = 25;
static int scrolled; /* lines above the bottom */
static uint32_t pty;
static int32_t child;
static bool finished;
static bool reading;
static bool close_on_exit;
static char program[PATH_CAPACITY];
static char title[GUI_TITLE_CAPACITY];
static char pending[4]; /* the start of a UTF-8 character */
static unsigned pending_count, pending_size;

/* The selection: from the cell of a line (counted from the oldest kept) to another; equal
   ends select nothing */
typedef struct
{
    int line, cell;
} spot_t;
static spot_t mark_from, mark_to;
static bool marking; /* the left button is held */

/* A paste waiting for room among the program's keys */
#define PASTE_LIMIT 16384u
#define TICK_IDLE_MS 1000u
#define TICK_PASTE_MS 20u
static char paste_text[PASTE_LIMIT];
static uint32_t paste_at, paste_size;

static line_t *line_at(int index)
{
    return &lines[(first_line + index) % LINE_LIMIT];
}

static line_t *current(void)
{
    return line_at(line_count - 1);
}

static void new_line(bool wrapped)
{
    if (line_count < LINE_LIMIT)
        ++line_count;
    else
    {
        first_line = (first_line + 1) % LINE_LIMIT;
        /* the oldest line went: the selection moves up with its text */
        --mark_from.line;
        --mark_to.line;
        if (mark_from.line < 0 || mark_to.line < 0)
            mark_from = mark_to = (spot_t){0, 0};
    }
    line_t *line = current();
    line->bytes[0] = '\0';
    line->used = line->length = 0;
    line->wrapped = wrapped;
    column = 0;
}

/* Puts bytes in place of the bytes from..to of the line */
static bool splice(line_t *line, unsigned from, unsigned to, const char *bytes, unsigned size)
{
    if (line->used - (to - from) + size > BYTE_LIMIT)
        return false;
    if (to - from != size)
    {
        unsigned tail = line->used - to + 1;
        char *base = line->bytes;
        if (size > to - from)
            for (unsigned i = tail; i-- > 0;)
                base[from + size + i] = base[to + i];
        else
            for (unsigned i = 0; i < tail; ++i)
                base[from + size + i] = base[to + i];
    }
    for (unsigned i = 0; i < size; ++i)
        line->bytes[from + i] = bytes[i];
    line->used = (uint16_t)(line->used - (to - from) + size);
    line->length = (uint8_t)text_cells(line->bytes, line->used);
    return true;
}

/* A character (or a part of an emoji sequence, which joins the one before) at the column */
static void put_char(const char *bytes, unsigned size)
{
    line_t *line = current();
    while (line->length < column && splice(line, line->used, line->used, " ", 1))
        ;
    if (column >= line->length)
    {
        unsigned before = line->length;
        if (!splice(line, line->used, line->used, bytes, size))
            return;
        /* Too wide: it goes to a new line, unless it joined the last character */
        if (line->length > columns && before &&
            text_previous(line->bytes, line->used) == line->used - size)
        {
            splice(line, line->used - size, line->used, "", 0);
            new_line(true);
            line = current();
            splice(line, 0, 0, bytes, size);
        }
        column = line->length;
        return;
    }
    unsigned from = text_bytes_of_cells(line->bytes, line->used, (unsigned)column);
    unsigned to = text_next(line->bytes, from);
    if (splice(line, from, to, bytes, size))
        column = (int)text_cells(line->bytes, from + size);
}

static void put(char c)
{
    line_t *line = current();
    if (pending_count || (uint8_t)c >= 0x80)
    {
        uint8_t byte = (uint8_t)c;
        if (pending_count && (byte & 0xC0) == 0x80)
        {
            pending[pending_count++] = c;
            if (pending_count == pending_size)
            {
                put_char(pending, pending_count);
                pending_count = 0;
            }
            return;
        }
        /* A broken sequence shows its bytes as they are */
        for (unsigned i = 0; i < pending_count; ++i)
            put_char(&pending[i], 1);
        pending_count = 0;
        if (byte >= 0xC2 && byte <= 0xF4)
        {
            pending[0] = c;
            pending_count = 1;
            pending_size = byte < 0xE0 ? 2 : byte < 0xF0 ? 3 : 4;
            return;
        }
        if (byte >= 0x80)
        {
            put_char(&c, 1);
            return;
        }
    }
    if (c == '\n')
        new_line(false);
    else if (c == '\r')
        column = 0;
    else if (c == '\f')
    {
        mark_from = mark_to = (spot_t){0, 0};
        first_line = 0;
        line_count = 1;
        lines[0].bytes[0] = '\0';
        lines[0].used = lines[0].length = 0;
        lines[0].wrapped = false;
        column = 0;
    }
    else if (c == '\b')
    {
        /* The character before the column goes; at the end of the line it is taken away */
        if (column == 0 && line->wrapped && line_count > 1)
        {
            --line_count;
            line = current();
            column = line->length;
        }
        if (column > 0)
        {
            unsigned end = text_bytes_of_cells(line->bytes, line->used, (unsigned)column);
            unsigned start = text_previous(line->bytes, end);
            unsigned cells = (unsigned)column - text_cells(line->bytes, start);
            if (end >= line->used)
                splice(line, start, end, "", 0);
            else
                splice(line, start, end, "    ", cells < 4 ? cells : 4);
            column = (int)text_cells(line->bytes, start);
        }
    }
    else if (c == '\t')
    {
        do
            put(' ');
        while (column % 8);
    }
    else if ((uint8_t)c >= 32 && c != 127)
    {
        if (column >= columns || column >= COLUMN_LIMIT)
            new_line(true);
        put_char(&c, 1);
    }
}

/* The window has no title bar: the text starts below the capsules of the top row */
#define TOP (GUI_TOP_ROW + PADDING)

static void layout(void)
{
    columns = (gui_width() - 2 * PADDING) / FONT_WIDTH;
    rows = (gui_height() - TOP - PADDING) / FONT_HEIGHT;
    columns = columns < 1 ? 1 : (columns > COLUMN_LIMIT ? COLUMN_LIMIT : columns);
    rows = rows < 1 ? 1 : rows;
}

/* The line at the top of the window: text starts at the top until the window is full */
static int first_shown(void)
{
    int last = line_count - 1 - scrolled;
    return last - rows + 1 < 0 ? 0 : last - rows + 1;
}

/* The ends of the selection in order */
static void marked(spot_t *from, spot_t *to)
{
    bool turned = mark_to.line < mark_from.line || (mark_to.line == mark_from.line && mark_to.cell < mark_from.cell);
    *from = turned ? mark_to : mark_from;
    *to = turned ? mark_from : mark_to;
}

static bool any_marked(void)
{
    return mark_from.line != mark_to.line || mark_from.cell != mark_to.cell;
}

static uint32_t blend(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8)
        out |= (((a >> shift & 255u) * (255u - t) + (b >> shift & 255u) * t) / 255u) << shift;
    return out;
}

static void paint(void)
{
    gfx_fill(0, 0, gui_width(), gui_height(),
             (gui_flags() & WINDOW_GLASS) ? CONSOLE_CLEAR | (CONSOLE_BACK & 0xFFFFFFu) : CONSOLE_BACK);
    int first = first_shown();
    spot_t from, to;
    marked(&from, &to);
    uint32_t mark_color = blend(CONSOLE_BACK & 0xFFFFFFu, theme->accent, 110);
    for (int row = 0; row < rows; ++row)
    {
        int index = first + row;
        if (index < 0 || index >= line_count)
            continue;
        const line_t *line = line_at(index);
        if (any_marked() && index >= from.line && index <= to.line)
        {
            /* whole lines in the middle are marked to their end, and one cell for the break */
            int start = index == from.line ? from.cell : 0;
            int end = index == to.line ? to.cell : (int)line->length + (line_at(index + 1)->wrapped ? 0 : 1);
            end = end > columns ? columns : end;
            if (end > start)
                gfx_fill(PADDING + start * FONT_WIDTH, TOP + row * FONT_HEIGHT, (end - start) * FONT_WIDTH,
                         FONT_HEIGHT, mark_color);
        }
        gfx_text_count(PADDING, TOP + row * FONT_HEIGHT, line->bytes,
                       text_bytes_of_cells(line->bytes, line->used, (unsigned)columns),
                       CONSOLE_TEXT);
    }
    if (reading && !scrolled && !finished)
    {
        int row = line_count - 1 - first;
        if (row >= 0 && row < rows && column < columns)
            gfx_fill(PADDING + column * FONT_WIDTH, TOP + row * FONT_HEIGHT + FONT_HEIGHT - 3,
                     FONT_WIDTH, 2, CONSOLE_TEXT);
    }
    if (scrolled)
    {
        char text[32];
        text_append(text_append_number(text_append(text, "Scrolled back "), (uint32_t)scrolled),
                    " lines");
        int width = gfx_text_width(text) + 12;
        gfx_soft_round(gui_width() - width - 6, TOP, width, 20, 10, 0x30363Du, 255);
        gfx_text(gui_width() - width, TOP + 2, text, CONSOLE_DIM);
    }
}

/* The line and cell under a point of the window; to the nearest cell edge when between */
static spot_t spot_at(int x, int y, bool nearest)
{
    int row = (y - TOP) / FONT_HEIGHT;
    if (y < TOP)
        row = -1;
    int index = first_shown() + row;
    index = index < 0 ? 0 : index >= line_count ? line_count - 1 : index;
    int cell = (x - PADDING + (nearest ? FONT_WIDTH / 2 : 0)) / FONT_WIDTH;
    if (x < PADDING)
        cell = 0;
    int length = line_at(index)->length;
    cell = cell > length ? length : cell < 0 ? 0 : cell;
    return (spot_t){index, cell};
}

/* Whether the cell holds a part of a word: no space and nothing past the line's end */
static bool word_cell(int index, int cell)
{
    const line_t *line = line_at(index);
    if (cell < 0 || cell >= line->length)
        return false;
    unsigned at = text_bytes_of_cells(line->bytes, line->used, (unsigned)cell);
    return at < line->used && line->bytes[at] != ' ';
}

/* The selected text: wrapped lines join, others end with a new line, spaces at their ends go */
static unsigned marked_text(char *out, unsigned capacity)
{
    spot_t from, to;
    marked(&from, &to);
    unsigned used = 0;
    for (int index = from.line; index <= to.line && index < line_count; ++index)
    {
        const line_t *line = line_at(index);
        unsigned start = text_bytes_of_cells(line->bytes, line->used, index == from.line ? (unsigned)from.cell : 0);
        unsigned end = index == to.line ? text_bytes_of_cells(line->bytes, line->used, (unsigned)to.cell) : line->used;
        bool breaks = index < to.line && !line_at(index + 1)->wrapped;
        if (breaks || index == to.line)
            while (end > start && line->bytes[end - 1] == ' ')
                --end;
        for (unsigned i = start; i < end && used + 1 < capacity; ++i)
            out[used++] = line->bytes[i];
        if (breaks && used + 1 < capacity)
            out[used++] = '\n';
    }
    out[used] = '\0';
    return used;
}

static void copy_marked(void)
{
    static char text[GUI_PAYLOAD_CAPACITY];
    if (any_marked() && marked_text(text, sizeof(text)))
        gui_clip_set(GUI_CLIP_COPY, GUI_ITEMS_TEXT, 1, text);
}

static void unmark(void)
{
    if (any_marked())
    {
        mark_from = mark_to = (spot_t){0, 0};
        gui_refresh();
    }
}

static void scroll_lines(int amount)
{
    int limit = line_count > rows ? line_count - rows : 0;
    int value = scrolled + amount;
    value = value < 0 ? 0 : (value > limit ? limit : value);
    if (value != scrolled)
    {
        scrolled = value;
        gui_refresh();
    }
}

static void drain(void)
{
    char buffer[512];
    for (;;)
    {
        uint32_t state = 0;
        int32_t count = app_api->pty_read(pty, buffer, sizeof(buffer), &state);
        if (count < 0)
            break;
        for (int32_t i = 0; i < count; ++i)
            put(buffer[i]);
        reading = (state & PTY_READING) != 0;
        if (count < (int32_t)sizeof(buffer))
            break;
    }
    gui_refresh();
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (sender == 0 && size >= sizeof(kernel_pty_t) &&
        ((const kernel_pty_t *)data)->type == KERNEL_MSG_PTY)
        drain();
}

static void print(const char *text)
{
    while (*text)
        put(*text++);
    gui_refresh();
}

static void child_ended(uint32_t pid, int32_t code)
{
    int32_t status = 0;
    (void)app_api->wait((int32_t)pid, &status);
    (void)code;
    if ((int32_t)pid != child)
        return;
    drain();
    finished = true;
    if (close_on_exit)
    {
        gui_quit();
        return;
    }
    print("\n[The program ended. Press a key or close the window.]");
    char text[GUI_TITLE_CAPACITY];
    text_copy(text, title, sizeof(text) - 8);
    text_append(text + text_length(text), " (ended)");
    gui_set_title(text);
}

/* Gives the program as much of the waiting paste as fits among its keys */
static void feed_paste(void)
{
    while (paste_at < paste_size && !finished)
    {
        uint32_t piece = paste_size - paste_at < 32u ? paste_size - paste_at : 32u;
        int32_t taken = app_api->pty_input(pty, (const uint8_t *)paste_text + paste_at, piece);
        if (taken <= 0)
            break;
        paste_at += (uint32_t)taken;
    }
    if (paste_at >= paste_size || finished)
    {
        paste_at = paste_size = 0;
        gui_set_tick(TICK_IDLE_MS);
    }
    else
        gui_set_tick(TICK_PASTE_MS);
}

/* Text for the program as if typed: line ends become new lines, tabs spaces (a typed Tab
   completes names, src/proc/complete.c) and other control characters go, so that a paste
   cannot press Esc or Backspace */
static void paste(const char *text, unsigned length)
{
    if (finished || paste_size)
        return;
    for (unsigned i = 0; i < length && paste_size < PASTE_LIMIT; ++i)
    {
        char c = text[i];
        if (c == '\r')
            c = i + 1 < length && text[i + 1] == '\n' ? 0 : '\n';
        if (c == '\n' || c == '\t' || (uint8_t)c >= 32)
            paste_text[paste_size++] = c == 127 || c == '\t' ? ' ' : c;
    }
    if (scrolled)
        scroll_lines(-scrolled);
    unmark();
    feed_paste();
}

static void clipboard(const gui_clip_t *clip)
{
    if (clip->kind == GUI_ITEMS_TEXT)
        paste(clip->data, text_length(clip->data));
    else if (clip->kind == GUI_ITEMS_TEXT_FILE)
    {
        /* a long copy waits in a file */
        static char text[PASTE_LIMIT];
        uint32_t count = 0;
        if (app_api->read_at(clip->data, 0, (uint8_t *)text, sizeof(text), &count) == FAT32_OK)
            paste(text, count);
    }
    else if (clip->kind == GUI_ITEMS_FILES)
    {
        /* files paste as the path of the first */
        char folder[PATH_CAPACITY], name[PATH_CAPACITY], path[PATH_CAPACITY];
        const char *rest = items_next(clip->data, folder, sizeof(folder));
        if (rest && items_next(rest, name, sizeof(name)) && path_child(path, folder, name))
            paste(path, text_length(path));
    }
}

static void tick(uint32_t now)
{
    (void)now;
    if (paste_size)
        feed_paste();
}

static void key(uint8_t key, uint8_t mods)
{
    if (finished)
    {
        gui_quit();
        return;
    }
    if ((mods & KEY_MOD_SHIFT) && (key == KEY_PAGE_UP || key == KEY_PAGE_DOWN))
    {
        scroll_lines(key == KEY_PAGE_UP ? rows - 1 : 1 - rows);
        return;
    }
    bool ctrl_shift = (mods & KEY_MOD_CTRL) && (mods & KEY_MOD_SHIFT);
    if ((ctrl_shift && (key == 'c' || key == 'C')) || ((mods & KEY_MOD_CTRL) && key == KEY_INSERT))
    {
        copy_marked();
        return;
    }
    if ((ctrl_shift && (key == 'v' || key == 'V')) || ((mods & KEY_MOD_SHIFT) && key == KEY_INSERT))
    {
        gui_clip_request();
        return;
    }
    if (ctrl_shift && (key == 'a' || key == 'A'))
    {
        mark_from = (spot_t){0, 0};
        mark_to = (spot_t){line_count - 1, line_at(line_count - 1)->length};
        gui_refresh();
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_WIN))
        return;
    if (scrolled)
        scroll_lines(-scrolled);
    unmark();
    (void)app_api->pty_input(pty, &key, 1);
}

static void press(int x, int y, bool twice)
{
    if (y < GUI_TOP_ROW)
        return;
    spot_t at = spot_at(x, y, !twice);
    if (twice)
    {
        /* a double click: the word under the pointer */
        int start = at.cell, end = at.cell;
        if (word_cell(at.line, at.cell))
        {
            while (word_cell(at.line, start - 1))
                --start;
            while (word_cell(at.line, end))
                ++end;
        }
        mark_from = (spot_t){at.line, start};
        mark_to = (spot_t){at.line, end};
        marking = false;
    }
    else
    {
        mark_from = mark_to = at;
        marking = true;
    }
    gui_refresh();
}

static void drag(int x, int y)
{
    if (!marking)
        return;
    /* past the top or the bottom the text scrolls along */
    if (y < TOP)
        scroll_lines(1);
    else if (y >= TOP + rows * FONT_HEIGHT)
        scroll_lines(-1);
    spot_t at = spot_at(x, y, true);
    if (at.line != mark_to.line || at.cell != mark_to.cell)
    {
        mark_to = at;
        gui_refresh();
    }
}

static void let_go(int x, int y)
{
    (void)x;
    (void)y;
    marking = false;
}

static void context(int x, int y)
{
    gui_menu_item_t items[] = {
        {"Copy\tCtrl+Shift+C", any_marked() ? 0 : MENU_DISABLED},
        {"Paste\tCtrl+Shift+V", finished || paste_size ? MENU_DISABLED : 0},
        {"Select all", MENU_SEPARATOR},
    };
    switch (gui_menu(x, y, items, 3))
    {
    case 0:
        copy_marked();
        break;
    case 1:
        gui_clip_request();
        break;
    case 2:
        key('A', KEY_MOD_CTRL | KEY_MOD_SHIFT);
        break;
    default:
        break;
    }
}

/* Text such as an emoji from the panel goes to the program as its UTF-8 bytes */
static void typed(const char *text)
{
    if (finished)
        return;
    if (scrolled)
        scroll_lines(-scrolled);
    (void)app_api->pty_input(pty, (const uint8_t *)text, text_length(text));
}

static void wheel(int steps)
{
    scroll_lines(-steps * 3);
}

static void close_window(void)
{
    gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    (void)gfx_font(GFX_FONT_MONO); /* columns, like a terminal */
    const char *line = text_arguments();
    unsigned length = 0;
    while (line[length] && line[length] != ' ' && length + 1 < sizeof(program))
    {
        program[length] = line[length];
        ++length;
    }
    program[length] = '\0';
    if (!program[0])
    {
        console_print("Usage: CONSOLE.BIN program [arguments]\n");
        return 1;
    }
    if (!gui_connect())
        return 1;
    app_info_t info;
    (void)gui_program_info(program, &info);
    text_copy(title, info.name, sizeof(title));
    close_on_exit = info.magic == APP_INFO_MAGIC && (info.flags & APP_INFO_CLOSE);
    int32_t id = api->pty_open();
    if (id < 0)
        return 1;
    pty = (uint32_t)id;
    gui_spec_t spec = {.title = title,
                       .width = 80 * FONT_WIDTH + 2 * PADDING,
                       .height = 25 * FONT_HEIGHT + TOP + PADDING,
                       .min_width = 24 * FONT_WIDTH + 2 * PADDING,
                       .min_height = 4 * FONT_HEIGHT + TOP + PADDING,
                       .role = WINDOW_NORMAL,
                       .flags = WINDOW_FULL | (gui_settings.glass_terminal ? WINDOW_GLASS : 0),
                       .x = GUI_PLACE,
                       .y = GUI_PLACE,
                       .program = program};
    if (!gui_open(&spec))
        return 1;
    gui_set_center(0); /* nothing of the terminal's in the top row: all of it moves the window */
    layout();
    child = api->spawn(program, line, SPAWN_NOTIFY);
    if (child < 0)
    {
        print(gui_error_text(child));
        finished = true;
    }
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .text = typed,
                              .press = press,
                              .drag = drag,
                              .release = let_go,
                              .context = context,
                              .clipboard = clipboard,
                              .wheel = wheel,
                              .close = close_window,
                              .resize = layout,
                              .child = child_ended,
                              .message = message,
                              .tick = tick,
                              .tick_ms = TICK_IDLE_MS});
    return 0;
}
