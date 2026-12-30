#include "lib/heap.h"
#include "net/http.h"
#include "gui.h"
#include "lib/region.h"

/* /GUI/Apps/Downloads.bin [address]: downloads files into /Downloads. Each one comes in pieces
   of 256 KiB asked for with Range, so the window shows its progress and speed, and a paused
   or broken download goes on where it stopped: the bytes so far wait in NAME.part. A server
   that does not answer Range sends the whole file at once. The list stays in
   /GUI/DOWNLOADS.CFG. Started again with an address while it runs, it hands the address to the
   window that runs. Files of up to 8 MiB (the most a program writes at once). */

#define WIDTH 560
#define HEIGHT 380
#define ROW 66
#define ITEM_LIMIT 40
#define URL_CAPACITY 1024u
#define PIECE (256u * 1024u)
#define FILE_LIMIT (8u * 1024u * 1024u)
#define PART_EVERY (1024u * 1024u)
#define LIST_FILE "/GUI/DOWNLOADS.CFG"
#define FOLDER "/Downloads"
#define HANDOFF 0x444C4144u /* "DADL": an address for the window that runs */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Downloads",
    .keys = "dbwl",
    .colors = {0x1D4ED8u, 0x3B82F6u, 0xFFFFFFu, 0xBFDBFEu},
    .pixels = {
        "                                ",
        "                                ",
        "           dddddddddd           ",
        "         ddbbbbbbbbbbdd         ",
        "       ddbbbbbbbbbbbbbbdd       ",
        "      dbbbbbbbbbbbbbbbbbbd      ",
        "     dbbbbbbbbwwwwbbbbbbbbd     ",
        "    dbbbbbbbbbwwwwbbbbbbbbbd    ",
        "    dbbbbbbbbbwwwwbbbbbbbbbd    ",
        "   dbbbbbbbbbbwwwwbbbbbbbbbbd   ",
        "   dbbbbbbbbbbwwwwbbbbbbbbbbd   ",
        "  dbbbbbbbbbbbwwwwbbbbbbbbbbbd  ",
        "  dbbbbbbbbbbbwwwwbbbbbbbbbbbd  ",
        "  dbbbbbbwwbbbwwwwbbbwwbbbbbbd  ",
        "  dbbbbbbbwwwbwwwwbwwwbbbbbbbd  ",
        "  dbbbbbbbbwwwwwwwwwwbbbbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwbbbbbbbbbd  ",
        "  dbbbbbbbbbbwwwwwwbbbbbbbbbbd  ",
        "  dbbbbbbbbbbbwwwwbbbbbbbbbbbd  ",
        "   dbbbbbbbbbbbwwbbbbbbbbbbbd   ",
        "   dbbbbbbbbbbbbbbbbbbbbbbbbd   ",
        "    dbbbbbwwwwwwwwwwwwwwbbbd    ",
        "    dbbbbbwwwwwwwwwwwwwwbbbd    ",
        "     dbbbbbbbbbbbbbbbbbbbbd     ",
        "      dbbbbbbbbbbbbbbbbbbd      ",
        "       ddbbbbbbbbbbbbbbdd       ",
        "         ddbbbbbbbbbbdd         ",
        "           dddddddddd           ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

enum
{
    QUEUED,
    ACTIVE,
    PAUSED,
    DONE,
    FAILED,
    CANCELLED,
    STATES
};

static const char *const state_words[STATES] = {"QUEUED", "ACTIVE", "PAUSED", "DONE", "FAILED", "CANCELLED"};

typedef struct
{
    char url[URL_CAPACITY];
    char path[PATH_CAPACITY]; /* empty until the first answer names the file */
    uint32_t total;           /* 0: not known yet */
    uint32_t done;
    uint8_t state;
    char error[64];
    /* speed */
    uint32_t mark_at, mark_done, speed;
} item_t;

typedef struct
{
    uint32_t magic;
    char url[URL_CAPACITY];
} handoff_t;

static item_t items[ITEM_LIMIT];
static int count;
static int selected = -1;
static int first_row;
static int active = -1;     /* the item whose bytes are in data */
static uint8_t *data;       /* its bytes so far */
static uint32_t data_capacity;
static uint32_t data_part;  /* how many of them are in its .part file */
static http_session_t session;
static char notice[96];

/* ------------------------------------------------------------------ the list file */

static void save_list(void)
{
    static char text[ITEM_LIMIT * (URL_CAPACITY + PATH_CAPACITY + 64)];
    char *out = text_append(text, "# Downloads: STATE<TAB>bytes done<TAB>bytes in all<TAB>file<TAB>address\n");
    for (int i = 0; i < count; ++i)
    {
        const item_t *item = &items[i];
        out = text_append(out, state_words[item->state]);
        *out++ = '\t';
        out = text_append_number(out, item->done);
        *out++ = '\t';
        out = text_append_number(out, item->total);
        *out++ = '\t';
        out = text_append(out, item->path);
        *out++ = '\t';
        out = text_append(out, item->url);
        out = text_append(out, "\n");
    }
    (void)app_api->write_file(LIST_FILE, (const uint8_t *)text, (uint32_t)(out - text));
}

static char *field(char *text, char **next)
{
    char *end = text;
    while (*end && *end != '\t')
        ++end;
    *next = *end ? end + 1 : end;
    *end = '\0';
    return text;
}

static void list_line(char *line)
{
    if (line[0] == '#' || !line[0] || count >= ITEM_LIMIT)
        return;
    char *next;
    const char *word = field(line, &next);
    const char *done = field(next, &next);
    const char *total = field(next, &next);
    const char *file = field(next, &next);
    const char *url = field(next, &next);
    item_t *item = &items[count];
    *item = (item_t){0};
    int state = -1;
    for (int s = 0; s < STATES; ++s)
        if (text_same(word, state_words[s]))
            state = s;
    if (state < 0 || !url[0] || !text_parse_number(done, &item->done) || !text_parse_number(total, &item->total))
    {
        gui_data_problem(LIST_FILE, "a line is not understood");
        return;
    }
    /* what was on its way when the program ended goes on now */
    item->state = (uint8_t)(state == ACTIVE ? QUEUED : state);
    text_copy(item->path, file, sizeof(item->path));
    text_copy(item->url, url, sizeof(item->url));
    ++count;
}

/* ------------------------------------------------------------------ texts */

static char *size_text(char *out, uint32_t bytes)
{
    if (bytes < 1024u)
        return text_append(text_append_number(out, bytes), " B");
    uint32_t unit = bytes < 1024u * 1024u ? 1024u : 1024u * 1024u;
    uint32_t tenths = (uint32_t)((uint64_t)bytes * 10u / unit);
    out = text_append_number(out, tenths / 10u);
    out = text_append(out, ".");
    out = text_append_number(out, tenths % 10u);
    return text_append(out, unit == 1024u ? " KB" : " MB");
}

static void status_text(const item_t *item, char *out)
{
    switch (item->state)
    {
    case QUEUED:
        out = text_append(out, tr("Waiting"));
        break;
    case ACTIVE:
        out = size_text(out, item->done);
        if (item->total)
            out = size_text(text_append(out, tr(" of ")), item->total);
        if (item->speed)
            out = text_append(size_text(text_append(out, " - "), item->speed), "/s");
        break;
    case PAUSED:
        out = size_text(text_append(out, tr("Paused - ")), item->done);
        if (item->total)
            out = size_text(text_append(out, tr(" of ")), item->total);
        break;
    case DONE:
        out = size_text(text_append(out, tr("Done - ")), item->total ? item->total : item->done);
        break;
    case FAILED:
        out = text_append(text_append(out, tr("Failed: ")), item->error[0] ? item->error : "?");
        break;
    default:
        out = text_append(out, tr("Cancelled"));
        break;
    }
}

static const char *item_name(const item_t *item)
{
    if (item->path[0])
        return path_name(item->path);
    const char *end = item->url;
    while (*end && *end != '?' && *end != '#')
        ++end;
    const char *start = end;
    while (start > item->url && start[-1] != '/')
        --start;
    return start < end ? start : item->url;
}

/* ------------------------------------------------------------------ downloading */

static void part_path(const item_t *item, char *out)
{
    text_append(text_append(out, item->path), ".part");
}

static bool hold(uint32_t size)
{
    if (size <= data_capacity)
        return true;
    uint32_t capacity = data_capacity ? data_capacity : PIECE;
    while (capacity < size)
        capacity *= 2;
    if (capacity > FILE_LIMIT)
        capacity = FILE_LIMIT;
    if (capacity < size)
        return false;
    uint8_t *grown = data ? heap_resize(data, capacity) : heap_alloc(capacity);
    if (!grown)
        return false;
    data = grown;
    data_capacity = capacity;
    return true;
}

static void drop_data(void)
{
    if (data)
        heap_free(data);
    data = 0;
    data_capacity = data_part = 0;
    active = -1;
    http_session_close(&session);
    session = (http_session_t){0};
}

static void write_part(item_t *item)
{
    if (!item->path[0] || data_part == item->done)
        return;
    char part[PATH_CAPACITY + 8];
    part_path(item, part);
    if (!file_exists(part, 0))
        (void)app_api->create_file(part);
    if (app_api->write_file(part, data, item->done) == FAT32_OK)
        data_part = item->done;
}

static void fail(item_t *item, const char *why)
{
    item->state = FAILED;
    text_copy(item->error, why, sizeof(item->error));
    if (active == item - items)
    {
        write_part(item);
        drop_data();
    }
    save_list();
    gui_refresh();
}

/* The file's name, from Content-Disposition or the address; a free one in /Downloads */
static void name_file(item_t *item, const http_response_t *response)
{
    char disposition[300] = "", wanted[NAME_CAPACITY] = "";
    if (http_header(response, "Content-Disposition", disposition, sizeof(disposition)))
    {
        const char *found = 0;
        for (const char *p = disposition; *p && !found; ++p)
            if ((p[0] == 'f' || p[0] == 'F') && text_starts_with(p + 1, "ilename="))
                found = p + 9;
        unsigned used = 0;
        if (found && *found == '"')
            ++found;
        for (; found && *found && *found != '"' && *found != ';' && used + 1 < sizeof(wanted); ++found)
            wanted[used++] = *found;
        wanted[used] = '\0';
    }
    if (!wanted[0])
        text_copy(wanted, item_name(item), sizeof(wanted));
    for (unsigned i = 0; wanted[i]; ++i)
        for (const char *bad = "/\\:*?\"<>|"; *bad; ++bad)
            if ((uint8_t)wanted[i] < 32 || wanted[i] == *bad)
                wanted[i] = '_';
    while (wanted[0] == '.' || wanted[0] == ' ')
        memmove(wanted, wanted + 1, text_length(wanted));
    if (!wanted[0])
        text_copy(wanted, "download", sizeof(wanted));
    (void)app_api->make_directory(FOLDER);
    char name[NAME_CAPACITY];
    if (!file_free_long_name(FOLDER, wanted, name) || !path_child(item->path, FOLDER, name))
        text_copy(item->path, FOLDER "/download", sizeof(item->path));
}

static void finish(item_t *item)
{
    if (!file_exists(item->path, 0))
        (void)app_api->create_file(item->path);
    if (app_api->write_file(item->path, data, item->done) != FAT32_OK)
    {
        fail(item, tr("the file cannot be written"));
        return;
    }
    char part[PATH_CAPACITY + 8];
    part_path(item, part);
    (void)app_api->remove(part, false);
    item->state = DONE;
    item->total = item->done;
    drop_data();
    save_list();
    char folder[PATH_CAPACITY];
    text_copy(folder, item->path, sizeof(folder));
    path_parent(folder);
    gui_notify_files(folder);
    text_append(text_append(notice, tr("Saved ")), path_name(item->path));
    gui_refresh();
}

/* Takes the bytes of an item's .part file after the program started again */
static bool take_part(item_t *item)
{
    if (!item->done)
        return true;
    char part[PATH_CAPACITY + 8];
    part_path(item, part);
    if (!item->path[0] || !hold(item->done))
        return false;
    for (uint32_t at = 0; at < item->done;)
    {
        uint32_t got = 0;
        if (app_api->read_at(part, at, data + at, item->done - at, &got) != FAT32_OK || !got)
            return false;
        at += got;
    }
    data_part = item->done;
    return true;
}

/* Keys and clicks that came while a piece was on its way: handled once it is in, as the
   pause or cancel they ask for must not free the buffer the piece is copied into. */
#define KEPT_LIMIT 16
static struct
{
    uint32_t sender, size;
    uint8_t data[MSG_SIZE_LIMIT];
} kept[KEPT_LIMIT];
static unsigned kept_count;

static void keep_message(uint32_t sender, const void *message_data, uint32_t size)
{
    if (kept_count >= KEPT_LIMIT || size > MSG_SIZE_LIMIT)
        return;
    kept[kept_count].sender = sender;
    kept[kept_count].size = size;
    memcpy(kept[kept_count].data, message_data, size);
    ++kept_count;
}

static void replay_kept(void)
{
    for (unsigned i = 0; i < kept_count; ++i)
        gui_dispatch(kept[i].data, kept[i].size, kept[i].sender);
    kept_count = 0;
}

static void next_piece(item_t *item)
{
    net_other_message = keep_message;
    http_url_t url;
    if (!http_parse_url(item->url, &url))
    {
        fail(item, tr("the address is not one SYtem can use"));
        return;
    }
    char headers[96];
    char *out = text_append_number(text_append(headers, "Range: bytes="), item->done);
    text_append(text_append_number(text_append(out, "-"), item->done + PIECE - 1u), "\r\n");
    http_request_t request = {.headers = headers};
    http_response_t response = {0};
    int32_t result = http_session_send(&session, &url, &request, FILE_LIMIT, &response);
    if (result < 0)
    {
        http_free(&response);
        fail(item, http_error(result));
        return;
    }
    if (response.status == 301 || response.status == 302 || response.status == 303 || response.status == 307 ||
        response.status == 308)
    {
        char location[URL_CAPACITY];
        http_url_t moved;
        if (http_header(&response, "Location", location, sizeof(location)) && http_join_url(&url, location, &moved))
            http_format_url(&moved, item->url, sizeof(item->url));
        http_free(&response);
        save_list();
        return;
    }
    if (!item->path[0])
        name_file(item, &response);
    if (response.status == 416 && item->total && item->done >= item->total)
    {
        http_free(&response);
        finish(item);
        return;
    }
    if (response.status == 200)
    {
        /* no ranges: the whole file came */
        if (!hold(response.body_size ? response.body_size : 1))
        {
            http_free(&response);
            fail(item, tr("the file is larger than 8 MB"));
            return;
        }
        memcpy(data, response.body, response.body_size);
        item->done = item->total = response.body_size;
        http_free(&response);
        finish(item);
        return;
    }
    if (response.status != 206)
    {
        char why[40];
        text_append_number(text_append(why, tr("the server answered ")), response.status);
        http_free(&response);
        fail(item, why);
        return;
    }
    char range[96];
    uint32_t from = 0, total = 0;
    if (http_header(&response, "Content-Range", range, sizeof(range)))
    {
        const char *p = range;
        while (*p && (*p < '0' || *p > '9'))
            ++p;
        (void)text_parse_number(p, &from);
        while (*p && *p != '/')
            ++p;
        if (*p == '/')
            (void)text_parse_number(p + 1, &total);
    }
    if (from != item->done)
    {
        http_free(&response);
        fail(item, tr("the server sent another part of the file"));
        return;
    }
    if (total > FILE_LIMIT || !hold(item->done + response.body_size))
    {
        http_free(&response);
        fail(item, tr("the file is larger than 8 MB"));
        return;
    }
    item->total = total;
    memcpy(data + item->done, response.body, response.body_size);
    item->done += response.body_size;
    bool empty = !response.body_size;
    http_free(&response);
    uint32_t now = app_api->milliseconds();
    if (now - item->mark_at >= 500u)
    {
        item->speed = (uint32_t)((uint64_t)(item->done - item->mark_done) * 1000u / (now - item->mark_at));
        item->mark_at = now;
        item->mark_done = item->done;
    }
    if ((total && item->done >= total) || empty)
        finish(item);
    else if (item->done - data_part >= PART_EVERY)
    {
        write_part(item);
        save_list();
    }
}

/* One piece of the download that runs, or the start of the next one that waits */
static void work(void)
{
    if (active < 0)
    {
        for (int i = 0; i < count && active < 0; ++i)
            if (items[i].state == QUEUED)
            {
                active = i;
                if (!take_part(&items[i]))
                {
                    items[i].done = 0; /* the .part file is gone: from the start */
                    data_part = 0;
                }
                items[i].state = ACTIVE;
                items[i].mark_at = app_api->milliseconds();
                items[i].mark_done = items[i].done;
                items[i].speed = 0;
                save_list();
            }
        if (active < 0)
            return;
    }
    item_t *item = &items[active];
    if (item->state != ACTIVE)
        return;
    next_piece(item);
    replay_kept();
    gui_refresh();
}

/* ------------------------------------------------------------------ the items */

static void add(const char *url)
{
    if (!url[0])
        return;
    if (count >= ITEM_LIMIT)
    {
        /* the oldest finished one makes room */
        int oldest = -1;
        for (int i = 0; i < count && oldest < 0; ++i)
            if (items[i].state >= DONE && i != active)
                oldest = i;
        if (oldest < 0)
            return;
        for (int i = oldest; i + 1 < count; ++i)
            items[i] = items[i + 1];
        if (active > oldest)
            --active;
        --count;
    }
    item_t *item = &items[count];
    *item = (item_t){0};
    text_copy(item->url, url, sizeof(item->url));
    item->state = QUEUED;
    selected = count++;
    save_list();
    gui_refresh();
}

static void pause_item(int index, bool on)
{
    if (index < 0 || index >= count)
        return;
    item_t *item = &items[index];
    if (on && (item->state == ACTIVE || item->state == QUEUED))
    {
        if (index == active)
        {
            write_part(item);
            drop_data();
        }
        item->state = PAUSED;
        item->speed = 0;
    }
    else if (!on && (item->state == PAUSED || item->state == FAILED || item->state == CANCELLED))
    {
        if (item->state == CANCELLED)
        {
            item->done = 0;
            item->total = 0;
        }
        item->state = QUEUED;
        item->error[0] = '\0';
    }
    save_list();
    gui_refresh();
}

static void cancel_item(int index)
{
    if (index < 0 || index >= count)
        return;
    item_t *item = &items[index];
    if (item->state >= DONE && item->state != FAILED)
        return;
    if (index == active)
        drop_data();
    char part[PATH_CAPACITY + 8];
    if (item->path[0])
    {
        part_path(item, part);
        (void)app_api->remove(part, false);
    }
    item->state = CANCELLED;
    item->done = 0;
    item->speed = 0;
    save_list();
    gui_refresh();
}

static void forget_item(int index)
{
    if (index < 0 || index >= count || index == active)
        return;
    if (items[index].state < DONE || items[index].state == FAILED)
        cancel_item(index);
    for (int i = index; i + 1 < count; ++i)
        items[i] = items[i + 1];
    if (active > index)
        --active;
    --count;
    if (selected >= count)
        selected = count - 1;
    save_list();
    gui_refresh();
}

static void clear_finished(void)
{
    for (int i = count - 1; i >= 0; --i)
        if (items[i].state == DONE || items[i].state == CANCELLED)
            forget_item(i);
}

/* ------------------------------------------------------------------ drawing and input */

typedef struct
{
    rect_t first, second;
    const char *first_label, *second_label;
} buttons_t;

static buttons_t buttons_of(int index, int y)
{
    const item_t *item = &items[index];
    int w = gui_width();
    buttons_t b = {{w - 196, y + 18, 88, 28}, {w - 100, y + 18, 88, 28}, 0, 0};
    switch (item->state)
    {
    case QUEUED:
    case ACTIVE:
        b.first_label = tr("Pause");
        b.second_label = tr("Cancel");
        break;
    case PAUSED:
    case FAILED:
        b.first_label = tr("Resume");
        b.second_label = tr("Cancel");
        break;
    case DONE:
        b.first_label = tr("Open");
        b.second_label = tr("Show in Files");
        break;
    default:
        b.first_label = tr("Retry");
        b.second_label = tr("Remove");
        break;
    }
    return b;
}

static void draw_action(const rect_t *r, const char *label)
{
    gfx_round_box(r->x, r->y, r->w, r->h, 8, COLOR_FIELD, COLOR_LINE);
    int width = gfx_text_width(label);
    gfx_text_fit(r->x + (r->w - width) / 2 > r->x + 4 ? r->x + (r->w - width) / 2 : r->x + 4, r->y + 6, label,
                 r->w - 8, COLOR_TEXT);
}

static int rows_shown(void)
{
    return (gui_height() - 34) / ROW;
}

static void paint(void)
{
    int w = gui_width(), h = gui_height();
    gfx_fill(0, 0, w, h, COLOR_WINDOW);
    if (!count)
    {
        const char *empty = tr("No downloads yet. Files the Browser does not show come here.");
        gfx_text_fit(16, 24, empty, w - 32, COLOR_MUTED);
    }
    int rows = rows_shown();
    if (first_row > count - rows)
        first_row = count - rows;
    if (first_row < 0)
        first_row = 0;
    for (int r = 0; r < rows && first_row + r < count; ++r)
    {
        int index = first_row + r, y = 4 + r * ROW;
        const item_t *item = &items[index];
        if (index == selected)
            gfx_round_box(6, y, w - 12, ROW - 4, 10, COLOR_PANEL, COLOR_LINE);
        buttons_t b = buttons_of(index, y);
        int text_w = b.first.x - 28;
        gfx_font(GFX_FONT_BOLD);
        gfx_text_fit(18, y + 8, item_name(item), text_w, COLOR_TEXT);
        gfx_font(GFX_FONT_SANS);
        char status[160];
        status_text(item, status);
        gfx_text_fit(18, y + 28, status, text_w, item->state == FAILED ? COLOR_ERROR : COLOR_MUTED);
        int bar_w = text_w, bar_y = y + 48;
        gfx_round_box(18, bar_y, bar_w, 5, 2, COLOR_LINE, COLOR_LINE);
        uint32_t total = item->total ? item->total : 0;
        int filled = item->state == DONE ? bar_w : total ? (int)((uint64_t)item->done * (uint32_t)bar_w / total) : 0;
        if (filled > 0)
            gfx_round_box(18, bar_y, filled, 5, 2, item->state == FAILED ? COLOR_ERROR : COLOR_ACCENT,
                          item->state == FAILED ? COLOR_ERROR : COLOR_ACCENT);
        draw_action(&b.first, b.first_label);
        draw_action(&b.second, b.second_label);
    }
    gfx_fill(0, h - 30, w, 1, COLOR_LINE);
    gfx_text_fit(12, h - 23, notice[0] ? notice : tr("Right-click: add an address, clear the finished ones"),
                 w - 24, COLOR_MUTED);
}

static void open_item(int index, bool in_files)
{
    if (index < 0 || index >= count || items[index].state != DONE)
        return;
    int32_t result = in_files ? gui_launch(GUI_FILES, items[index].path) : gui_open_path(items[index].path);
    if (result < 0)
    {
        text_copy(notice, gui_error_text(result), sizeof(notice));
        gui_refresh();
    }
}

static void press(int x, int y, bool twice)
{
    int row = (y - 4) / ROW;
    int index = first_row + row;
    if (y < 4 || row >= rows_shown() || index >= count)
        return;
    selected = index;
    buttons_t b = buttons_of(index, 4 + row * ROW);
    const item_t *item = &items[index];
    bool first = rect_contains(&b.first, x, y), second = rect_contains(&b.second, x, y);
    if (first)
    {
        if (item->state == QUEUED || item->state == ACTIVE)
            pause_item(index, true);
        else if (item->state == DONE)
            open_item(index, false);
        else
            pause_item(index, false);
    }
    else if (second)
    {
        if (item->state == DONE)
            open_item(index, true);
        else if (item->state == CANCELLED)
            forget_item(index);
        else
            cancel_item(index);
    }
    else if (twice)
        open_item(index, false);
    gui_refresh();
}

static void ask_address(void)
{
    char url[URL_CAPACITY] = "https://";
    if (gui_prompt("Add a download", "The address of the file:", url, sizeof(url)))
        add(url);
}

static void context(int x, int y)
{
    gui_menu_item_t menu[] = {
        {"Add an address...", 0},
        {"Clear the finished ones", MENU_SEPARATOR},
        {"Open the Downloads folder", 0},
    };
    switch (gui_menu(x, y, menu, 3))
    {
    case 0:
        ask_address();
        break;
    case 1:
        clear_finished();
        break;
    case 2:
        (void)app_api->make_directory(FOLDER);
        (void)gui_launch(GUI_FILES, FOLDER);
        break;
    default:
        break;
    }
}

static void key(uint8_t key, uint8_t mods)
{
    if ((mods & KEY_MOD_CTRL) && (key == 'v' || key == 'n'))
    {
        ask_address();
        return;
    }
    if (!count)
        return;
    if (selected < 0)
        selected = 0;
    switch (key)
    {
    case KEY_UP:
        if (selected > 0)
            --selected;
        break;
    case KEY_DOWN:
        if (selected + 1 < count)
            ++selected;
        break;
    case ' ':
        pause_item(selected, items[selected].state == ACTIVE || items[selected].state == QUEUED);
        break;
    case KEY_DELETE:
        if (items[selected].state == DONE || items[selected].state == CANCELLED)
            forget_item(selected);
        else
            cancel_item(selected);
        break;
    case '\n':
        open_item(selected, false);
        break;
    default:
        return;
    }
    if (selected < first_row)
        first_row = selected;
    if (selected >= first_row + rows_shown())
        first_row = selected - rows_shown() + 1;
    gui_refresh();
}

static void wheel(int steps)
{
    first_row += steps;
    gui_refresh();
}

static void message(uint32_t sender, const void *message_data, uint32_t size)
{
    (void)sender;
    const handoff_t *handoff = message_data;
    if (size >= sizeof(uint32_t) + 2 && handoff->magic == HANDOFF)
    {
        char url[URL_CAPACITY];
        uint32_t length = size - (uint32_t)sizeof(uint32_t);
        if (length >= sizeof(url))
            length = sizeof(url) - 1;
        memcpy(url, handoff->url, length);
        url[length] = '\0';
        add(url);
        gui_command(gui_window(), WINDOW_ACTIVATE);
    }
}

static void tick(uint32_t now)
{
    (void)now;
    work();
}

static void closing(void)
{
    if (active >= 0)
    {
        item_t *item = &items[active];
        write_part(item);
        item->state = QUEUED; /* goes on when the window opens again */
        drop_data();
    }
    save_list();
    gui_quit();
}

/* Another Downloads.bin that runs takes the address instead */
static bool hand_off(const char *url)
{
    process_info_t info;
    uint32_t self = app_api->get_pid();
    for (uint32_t after = 0; app_api->process_next(after, &info); after = info.pid)
        if (info.pid != self && text_same_nocase(path_name(info.name), "Downloads.bin"))
        {
            static handoff_t handoff;
            handoff.magic = HANDOFF;
            uint32_t length = text_length(url);
            if (length >= URL_CAPACITY)
                length = URL_CAPACITY - 1;
            memcpy(handoff.url, url, length);
            return app_api->msg_send(info.pid, &handoff, (uint32_t)sizeof(uint32_t) + length) >= 0;
        }
    return false;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 18)
        return -1;
    app_bind(api);
    const char *argument = text_arguments();
    if (argument[0] && hand_off(argument))
        return 0;
    if (!gui_connect())
        return 1;
    gui_spec_t spec = {.title = "Downloads", .width = WIDTH, .height = HEIGHT, .min_width = 420, .min_height = 200,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    (void)gui_data_lines(LIST_FILE, list_line);
    if (argument[0])
        add(argument);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .press = press,
                              .key = key,
                              .wheel = wheel,
                              .context = context,
                              .message = message,
                              .close = closing,
                              .tick = tick,
                              .tick_ms = 40});
    return 0;
}

/* Downloads is an ELF program: its heap holds the file on its way */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return app_entry(app_api);
}
