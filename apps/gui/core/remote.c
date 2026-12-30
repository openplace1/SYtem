#include "lib/region.h"
#include "net/client.h"
#include "ui.h"

/* /GUI/Core/Remote.bin: remote access (README: Zdalny dostęp). While REMOTE=ON in /GUI/SETUP.CFG
   the session starts it, and Setup does when the switch goes on. It listens on TCP port 7070
   for computers of the local network only (NET_LISTEN_NEARBY) and shows a window with this
   computer's address and a code of six digits. One connection at a time, which has to give
   the code first; then the other computer may send, one line each:

     AUTH code              first: the code (a wrong one waits 2 s and ends the connection;
                            after five a new code is made)
     SHOT [FULL]            the screen: the changes since the last SHOT, or all of it, as the
                            runs of a frame of the .svr format (svr.c)
     MOUSE x y buttons wheel   the pointer where it should be, MOUSE_* buttons held
     KEY key mods           a key as the keyboard gives it (input.h: ASCII or KEY_*, KEY_MOD_*)
     TEXT n                 then n bytes of UTF-8 to type into the window that has the keys
     RUN n                  then n bytes: a line for a shell of its own; the answer is what it
                            printed until it waits for the next line (up to 120 s)
     BREAK                  Ctrl+C for that shell
     GET path               a file;   PUT path n   then n bytes: writes the file
     BYE

   Each answer starts with a line: "OK" and numbers, then as many bytes as the last number
   says for SHOT, RUN and GET, or "ERR" and why. tools/remote.py is the other side. Closing the
   window, or REMOTE=OFF, ends the remote access.

   CODE=123456 in /GUI/REMOTE.CFG keeps one code instead of a new one each time; five wrong
   codes then shut the door for five minutes. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Remote access",
    .keys = "abcd",
    .colors = {0x3A4250u, 0x2F81F7u, 0xFFFFFFu, 0x8B949Eu},
    .pixels = {
        "                                ",
        "                                ",
        "                                ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        "  aabbbbbbbbbbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbcbbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbccbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbcccbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbccccbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbcccccbbbbbbbbbbbbaa  ",
        "  aabbbbbbbccccccbbbbbbbbbbbaa  ",
        "  aabbbbbbbcccccccbbbbbbbbbbaa  ",
        "  aabbbbbbbccccbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbcbbccbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbccbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbbbbbbbbbbbbbbbaa  ",
        "  aabbbbbbbbbbbbbbbbbbbbbbbbaa  ",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaa  ",
        "   aaaaaaaaaaaaaaaaaaaaaaaaaa   ",
        "             dddddd             ",
        "             dddddd             ",
        "          dddddddddddd          ",
        "          dddddddddddd          ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

#define REMOTE_PORT 7070u
#define CODE_TRIES 5u
#define AUTH_MS 15000u
#define LINE_CAPACITY 320u
#define TEXT_LIMIT 4096u
#define RUN_LIMIT 4096u
#define RUN_MS 120000u
#define OUTPUT_LIMIT (256u * 1024u)
#define PUT_LIMIT (32u * 1024u * 1024u)
#define FILE_PIECE 4096u
#define SHELL "/GUI/Apps/Terminal.bin"
#define CODE_FILE "/GUI/REMOTE.CFG"
#define LOCKED_MS (5u * 60u * 1000u)

static ui_widget_t widgets[8];
static ui_widget_t *address_label, *code_label, *state_label;
static char address_text[64], code_text[16], state_text[96];

static char code[7];
static unsigned wrong;
static bool fixed_code;
static uint32_t locked_at;
static bool locked;
static bool listening;
static uint32_t listener;
static uint32_t last_try, last_status;

static bool connected, authorized;
static uint32_t client;
static uint32_t connected_at;
static char peer[NET_IP_TEXT];

static gui_remote_t *screen;
static int32_t screen_shm = -1;
static void share_screen(void);
static uint32_t *before;
static uint8_t *packed;
static uint32_t buffer_pixels;
static bool before_valid;

static int32_t pty = -1;
static int32_t shell = -1;

/* ---- messages that come while a network call waits ---- */

#define KEPT_LIMIT 24
static struct
{
    uint32_t sender, size;
    uint8_t data[MSG_SIZE_LIMIT];
} kept[KEPT_LIMIT];
static unsigned kept_count;

static void keep_message(uint32_t sender, const void *data, uint32_t size)
{
    if (kept_count >= KEPT_LIMIT || size > MSG_SIZE_LIMIT)
        return;
    kept[kept_count].sender = sender;
    kept[kept_count].size = size;
    memcpy(kept[kept_count].data, data, size);
    ++kept_count;
}

static void replay_kept(void)
{
    unsigned count = kept_count;
    kept_count = 0;
    for (unsigned i = 0; i < count; ++i)
        gui_dispatch(kept[i].data, kept[i].size, kept[i].sender);
}

/* ---- the window ---- */

static void code_line(char *line)
{
    if (!text_starts_with(line, "CODE="))
        return;
    for (unsigned i = 0; i < 6; ++i)
        if (line[5 + i] < '0' || line[5 + i] > '9')
            return;
    if (line[11])
        return;
    text_copy(code, line + 5, sizeof(code));
    fixed_code = true;
}

static void show_code(void);

static void new_code(void)
{
    if (fixed_code)
    {
        wrong = 0;
        locked = true; /* the same code again: for a while, none */
        locked_at = app_api->milliseconds();
        return;
    }
    uint8_t bytes[6];
    if (!app_api->random(bytes, sizeof(bytes)))
        for (unsigned i = 0; i < 6; ++i)
            bytes[i] = (uint8_t)(app_api->milliseconds() >> (i * 3));
    for (unsigned i = 0; i < 6; ++i)
        code[i] = (char)('0' + bytes[i] % 10u);
    code[6] = '\0';
    show_code();
}

static void show_code(void)
{
    char *out = code_text;
    for (unsigned i = 0; i < 6; ++i)
    {
        if (i == 3)
            *out++ = ' ';
        *out++ = code[i];
    }
    *out = '\0';
    wrong = 0;
    if (code_label)
        ui_set_text(code_label, code_text);
}

static void show_state(void)
{
    if (connected)
        text_append(text_append(text_append(state_text, tr(authorized ? "Connected:" : "Checking the code of")), " "),
                    peer);
    else if (listening)
        text_copy(state_text, tr("Waiting for a connection"), sizeof(state_text));
    else
        text_copy(state_text, tr("Waiting for the network"), sizeof(state_text));
    ui_set_text(state_label, state_text);
    gui_set_title(connected && authorized ? "Remote access - connected" : "Remote access");
}

static void show_address(void)
{
    net_status_t status;
    memset(&status, 0, sizeof(status));
    status.header.type = NET_STATUS;
    if (net_call(&status, sizeof(status.header), &status, sizeof(status), 3000) == (int32_t)sizeof(status) &&
        status.state == NET_STATE_READY && status.address)
    {
        /* "192.168.1.23, port 7070" */
        char address[16];
        net_format_address(status.address, address);
        char *out = text_append(text_append(address_text, address), ", ");
        text_append_number(text_append(text_append(out, tr("port")), " "), REMOTE_PORT);
    }
    else
        text_copy(address_text, tr("no address yet"), sizeof(address_text));
    ui_set_text(address_label, address_text);
}

/* ---- the connection ---- */

static uint8_t in[8192];
static uint32_t in_head, in_length;

/* More bytes from the other side: how many came, 0 when it finished, or a NET_* error */
static int32_t fill(uint32_t timeout_ms)
{
    if (in_head && in_length)
        memmove(in, in + in_head, in_length);
    in_head = 0;
    if (in_length >= sizeof(in))
        return NET_INVALID;
    int32_t got = net_tcp_receive(client, in + in_length, (uint32_t)sizeof(in) - in_length, timeout_ms);
    if (got > 0)
        in_length += (uint32_t)got;
    return got;
}

/* One line without its end; false when none came in time or it is too long */
static bool read_line(char *line, uint32_t capacity, uint32_t timeout_ms)
{
    uint32_t start = app_api->milliseconds();
    for (;;)
    {
        for (uint32_t i = 0; i < in_length; ++i)
            if (in[in_head + i] == '\n')
            {
                uint32_t length = i && in[in_head + i - 1] == '\r' ? i - 1 : i;
                if (length >= capacity)
                    return false;
                memcpy(line, in + in_head, length);
                line[length] = '\0';
                in_head += i + 1;
                in_length -= i + 1;
                return true;
            }
        uint32_t spent = app_api->milliseconds() - start;
        if (in_length >= capacity || spent >= timeout_ms || fill(timeout_ms - spent) <= 0)
            return false;
    }
}

static bool read_bytes(uint8_t *out, uint32_t count, uint32_t timeout_ms)
{
    uint32_t start = app_api->milliseconds();
    while (count)
    {
        if (!in_length)
        {
            uint32_t spent = app_api->milliseconds() - start;
            if (spent >= timeout_ms || fill(timeout_ms - spent) <= 0)
                return false;
            continue;
        }
        uint32_t part = in_length < count ? in_length : count;
        memcpy(out, in + in_head, part);
        in_head += part;
        in_length -= part;
        out += part;
        count -= part;
    }
    return true;
}

static bool send_text(const char *text)
{
    return net_tcp_send(client, text, text_length(text)) == 0;
}

static bool answer_ok(uint32_t a, uint32_t b, uint32_t c, unsigned count)
{
    char line[64];
    char *out = text_append(line, "OK");
    uint32_t numbers[3] = {a, b, c};
    for (unsigned i = 0; i < count; ++i)
        out = text_append_number(text_append(out, " "), numbers[i]);
    text_append(out, "\n");
    return send_text(line);
}

static bool answer_error(const char *why)
{
    char line[128];
    char *out = text_append(line, "ERR ");
    text_copy(out, why, (unsigned)(sizeof(line) - 6));
    text_append(out + text_length(out), "\n");
    return send_text(line);
}

static void hang_up(void)
{
    if (connected)
        net_tcp_close(client);
    connected = authorized = false;
    in_head = in_length = 0;
    before_valid = false;
    show_state();
}

/* ---- requests ---- */

static bool number_at(const char **text, uint32_t *value)
{
    const char *at = *text;
    while (*at == ' ')
        ++at;
    bool negative = *at == '-';
    if (negative)
        ++at;
    if (*at < '0' || *at > '9')
        return false;
    uint32_t v = 0;
    while (*at >= '0' && *at <= '9')
        v = v * 10u + (uint32_t)(*at++ - '0');
    *value = negative ? (uint32_t)-(int32_t)v : v;
    *text = at;
    return true;
}

static void *take_memory(uint32_t size)
{
    return (void *)app_api->mmap(0, size, MMAP_WRITE, 0, 0);
}

static bool shot(bool full)
{
    if (!screen)
        return answer_error("the screen is not shared yet");
    uint32_t width = 0, height = 0, pixels = 0;
    for (int attempt = 0; attempt < 2 && !pixels; ++attempt)
    {
        if (attempt)
        {
            share_screen(); /* the screen grew (an extended desktop): the compositor shares a bigger one */
            if (!screen)
                return answer_error("the screen is not shared any more");
        }
        uint32_t seq = screen->seq + 1u;
        screen->seq = seq;
        gui_header_t request = {.type = GUI_REQ_REMOTE_SHOT};
        (void)app_api->msg_send(gui_compositor(), &request, sizeof(request));
        uint32_t start = app_api->milliseconds();
        while (screen->done != seq)
        {
            if (app_api->milliseconds() - start > 3000u)
                return answer_error("the desktop did not give the screen");
            app_api->sleep(2);
        }
        width = screen->width;
        height = screen->height;
        pixels = width * height;
    }
    if (!pixels)
        return answer_error("the screen changed its size and could not be shared again");
    if (pixels > buffer_pixels)
    {
        if (before)
            (void)app_api->munmap((uintptr_t)before, buffer_pixels * 4u);
        if (packed)
            (void)app_api->munmap((uintptr_t)packed, buffer_pixels * 4u + 4096u);
        before = take_memory(pixels * 4u);
        packed = take_memory(pixels * 4u + 4096u);
        buffer_pixels = before && packed ? pixels : 0;
        before_valid = false;
        if (!buffer_pixels)
            return answer_error("not enough memory");
    }
    const uint32_t *now = (const uint32_t *)(screen + 1);
    static uint32_t last_width, last_height;
    bool delta = !full && before_valid && last_width == width && last_height == height;
    uint32_t size = svr_encode(delta ? before : 0, now, pixels, packed, pixels * 4u + 4096u);
    if (!size)
        return answer_error("the screen does not fit");
    memcpy(before, now, pixels * 4u);
    before_valid = true;
    last_width = width;
    last_height = height;
    if (!answer_ok(width, height, size, 3))
        return false;
    return net_tcp_send(client, packed, size) == 0;
}

static void input(const input_event_t *event)
{
    gui_remote_input_t message = {.type = GUI_REQ_REMOTE_INPUT, .event = *event};
    (void)app_api->msg_send(gui_compositor(), &message, sizeof(message));
}

static bool type_text(uint32_t count)
{
    static uint8_t text[TEXT_LIMIT + 1];
    if (count > TEXT_LIMIT)
        return answer_error("the text is too long");
    if (!read_bytes(text, count, 10000))
        return false;
    text[count] = '\0';
    /* ASCII goes as keys; the rest, in pieces, as typed text */
    uint32_t i = 0;
    while (i < count)
    {
        if (text[i] < 0x80u)
        {
            input_event_t key = {.type = INPUT_KEY, .key = text[i] == '\r' ? '\n' : text[i]};
            input(&key);
            ++i;
            app_api->sleep(1);
            continue;
        }
        gui_text_t piece = {.type = GUI_REQ_TEXT};
        uint32_t length = 0;
        while (i + length < count && text[i + length] >= 0x80u && length < GUI_TEXT_CAPACITY - 5u)
            ++length;
        /* never half a character */
        while (length && i + length < count && (text[i + length] & 0xC0u) == 0x80u)
            --length;
        if (!length)
            length = 1;
        memcpy(piece.text, text + i, length);
        piece.text[length] = '\0';
        (void)app_api->msg_send(gui_compositor(), &piece, sizeof(piece));
        i += length;
    }
    return answer_ok(count, 0, 0, 1);
}

/* The shell of the remote access: its own pseudo-terminal */
static bool shell_running(void)
{
    process_stats_t stats;
    return shell > 0 && app_api->process_stats((uint32_t)shell, &stats);
}

static char *output;
static uint32_t output_length;

static void collect(uint32_t *state)
{
    char piece[512];
    for (;;)
    {
        int32_t got = app_api->pty_read((uint32_t)pty, piece, sizeof(piece), state);
        if (got <= 0)
            return;
        for (int32_t k = 0; k < got && output_length < OUTPUT_LIMIT; ++k)
            output[output_length++] = piece[k];
        if (got < (int32_t)sizeof(piece))
            return;
    }
}

/* Waits until the shell waits for a line; false when it did not within limit_ms */
static bool until_reading(uint32_t limit_ms)
{
    uint32_t start = app_api->milliseconds();
    for (;;)
    {
        uint32_t state = 0;
        collect(&state);
        if (state & PTY_READING)
        {
            /* a little longer: the prompt may still be on its way */
            app_api->sleep(20);
            collect(&state);
            if (state & PTY_READING)
                return true;
        }
        if (app_api->milliseconds() - start >= limit_ms || !shell_running())
            return false;
        app_api->sleep(10);
    }
}

static bool start_shell(void)
{
    if (shell_running())
        return true;
    if (pty < 0)
        pty = app_api->pty_open();
    if (pty < 0)
        return false;
    shell = app_api->spawn(SHELL, "", 0);
    if (shell < 0)
        return false;
    output_length = 0;
    (void)until_reading(10000);
    return true;
}

static bool feed(const uint8_t *keys, uint32_t count)
{
    uint32_t start = app_api->milliseconds();
    while (count)
    {
        int32_t taken = app_api->pty_input((uint32_t)pty, keys, count < PTY_INPUT_LIMIT ? count : PTY_INPUT_LIMIT);
        if (taken < 0)
            return false;
        keys += taken;
        count -= (uint32_t)taken;
        if (count)
        {
            uint32_t state;
            collect(&state);
            if (app_api->milliseconds() - start > 10000u)
                return false;
            app_api->sleep(5);
        }
    }
    return true;
}

static bool run(uint32_t count)
{
    static uint8_t line[RUN_LIMIT + 1];
    if (count > RUN_LIMIT)
        return answer_error("the line is too long");
    if (!read_bytes(line, count, 10000))
        return false;
    for (uint32_t i = 0; i < count; ++i)
        if (line[i] == '\n' || line[i] == '\r')
            line[i] = ' ';
    if (!output && !(output = take_memory(OUTPUT_LIMIT)))
        return answer_error("not enough memory");
    if (!start_shell())
        return answer_error("the shell does not start");
    output_length = 0;
    line[count] = '\n';
    if (!feed(line, count + 1u))
        return answer_error("the shell does not take the line");
    bool finished = until_reading(RUN_MS);
    /* the echo of the line first, the prompt last: only what the command printed goes back */
    uint32_t from = 0, to = output_length;
    while (from < to && output[from] != '\n')
        ++from;
    if (from < to)
        ++from;
    if (finished)
        while (to > from && output[to - 1] != '\n')
            --to;
    if (!answer_ok(finished ? 0 : 1, to - from, 0, 2))
        return false;
    return to == from || net_tcp_send(client, output + from, to - from) == 0;
}

static bool get(const char *path)
{
    fs_entry_t entry;
    if (app_api->stat_long(path, &entry) != FAT32_OK || (entry.flags & FS_ENTRY_DIRECTORY))
        return answer_error("no such file");
    if (entry.size_high)
        return answer_error("the file is too big");
    if (!answer_ok(entry.size, 0, 0, 1))
        return false;
    static uint8_t piece[FILE_PIECE];
    uint32_t at = 0;
    while (at < entry.size)
    {
        uint32_t count = 0;
        uint32_t want = entry.size - at < FILE_PIECE ? entry.size - at : FILE_PIECE;
        if (app_api->read_at(path, at, piece, want, &count) != FAT32_OK || !count)
        {
            /* the length was promised: zeros make it up, and the line is dropped */
            memset(piece, 0, sizeof(piece));
            while (at < entry.size)
            {
                uint32_t part = entry.size - at < FILE_PIECE ? entry.size - at : FILE_PIECE;
                if (net_tcp_send(client, piece, part))
                    return false;
                at += part;
            }
            return false;
        }
        if (net_tcp_send(client, piece, count))
            return false;
        at += count;
    }
    return true;
}

static bool put(const char *path, uint32_t count)
{
    if (count > PUT_LIMIT)
        return answer_error("the file is too big");
    uint8_t *data = count ? take_memory(count) : (uint8_t *)"";
    if (!data)
        return answer_error("not enough memory");
    bool ok = read_bytes(data, count, 60000);
    fat32_result_t result = FAT32_OK;
    if (ok)
    {
        fs_entry_t entry;
        if (app_api->stat_long(path, &entry) != FAT32_OK)
            result = app_api->create_file(path);
        if (result == FAT32_OK)
            result = app_api->write_file(path, data, count);
    }
    if (count)
        (void)app_api->munmap((uintptr_t)data, count);
    if (!ok)
        return false;
    if (result != FAT32_OK)
        return answer_error("the file cannot be written");
    gui_files_t event = {.type = GUI_REQ_FILES};
    text_copy(event.path, path, sizeof(event.path));
    char *slash = event.path;
    for (char *c = event.path; *c; ++c)
        if (*c == '/')
            slash = c;
    *(slash == event.path ? slash + 1 : slash) = '\0';
    (void)app_api->msg_send(gui_compositor(), &event, sizeof(event));
    return answer_ok(count, 0, 0, 1);
}

/* One request; false ends the connection */
static bool request(const char *line)
{
    const char *at = line;
    uint32_t a = 0, b = 0, c = 0, d = 0;
    if (!authorized)
    {
        if (text_starts_with(line, "AUTH ") && text_same(line + 5, code))
        {
            authorized = true;
            wrong = 0;
            show_state();
            return answer_ok(screen ? screen->capacity : 0, 0, 0, 1);
        }
        app_api->sleep(2000);
        (void)answer_error("wrong code");
        if (++wrong >= CODE_TRIES)
            new_code();
        return false;
    }
    if (text_same(line, "SHOT") || text_same(line, "SHOT FULL"))
        return shot(line[4] != '\0');
    if (text_starts_with(line, "MOUSE ") && (at = line + 6, number_at(&at, &a)) && number_at(&at, &b) &&
        number_at(&at, &c) && number_at(&at, &d))
    {
        input_event_t event = {.type = INPUT_MOUSE,
                               .buttons = (uint8_t)c,
                               .wheel = (int8_t)(int32_t)d,
                               .x = (uint16_t)a,
                               .y = (uint16_t)b};
        input(&event);
        return answer_ok(0, 0, 0, 0);
    }
    if (text_starts_with(line, "KEY ") && (at = line + 4, number_at(&at, &a)) && number_at(&at, &b) && a && a < 256)
    {
        input_event_t event = {.type = INPUT_KEY, .key = (uint8_t)a, .buttons = (uint8_t)b};
        input(&event);
        return answer_ok(0, 0, 0, 0);
    }
    if (text_starts_with(line, "TEXT ") && (at = line + 5, number_at(&at, &a)))
        return type_text(a);
    if (text_starts_with(line, "RUN ") && (at = line + 4, number_at(&at, &a)))
        return run(a);
    if (text_same(line, "BREAK"))
    {
        if (shell_running())
        {
            uint8_t key = 3;
            (void)app_api->pty_input((uint32_t)pty, &key, 1);
        }
        return answer_ok(0, 0, 0, 0);
    }
    if (text_starts_with(line, "GET /"))
        return get(line + 4);
    if (text_starts_with(line, "PUT /"))
    {
        /* the length is the last word */
        char path[LINE_CAPACITY];
        text_copy(path, line + 4, sizeof(path));
        char *space = 0;
        for (char *p = path; *p; ++p)
            if (*p == ' ')
                space = p;
        const char *number = space ? space + 1 : "";
        if (!space || !number_at(&number, &a) || *number)
            return answer_error("PUT path size");
        *space = '\0';
        return put(path, a);
    }
    if (text_same(line, "BYE"))
    {
        (void)answer_ok(0, 0, 0, 0);
        return false;
    }
    return answer_error("unknown request");
}

/* ---- the loop ---- */

static void accept_new(void)
{
    uint32_t socket = 0;
    net_ip_t from;
    uint16_t port = 0;
    if (net_tcp_accept(listener, 1, &socket, &from, &port) != 0)
        return;
    if (locked && app_api->milliseconds() - locked_at >= LOCKED_MS)
        locked = false;
    if (connected || locked)
    {
        /* one at a time; after five wrong codes for the fixed one, nobody for a while */
        const char *why = connected ? "ERR busy\n" : "ERR too many wrong codes; try again later\n";
        (void)net_tcp_send(socket, why, text_length(why));
        net_tcp_close(socket);
        return;
    }
    client = socket;
    connected = true;
    authorized = false;
    connected_at = app_api->milliseconds();
    in_head = in_length = 0;
    before_valid = false;
    net_format_ip(&from, peer);
    show_state();
}

static void serve(void)
{
    uint32_t start = app_api->milliseconds();
    while (connected && app_api->milliseconds() - start < 400u)
    {
        if (!in_length)
        {
            int32_t got = fill(1);
            if (got == NET_TIMEOUT)
                break;
            if (got <= 0)
            {
                hang_up();
                return;
            }
        }
        char line[LINE_CAPACITY];
        if (!read_line(line, sizeof(line), 10000) || !request(line))
        {
            hang_up();
            return;
        }
    }
    if (connected && !authorized && app_api->milliseconds() - connected_at > AUTH_MS)
        hang_up();
}

static void tick(uint32_t now)
{
    replay_kept();
    if (!gui_settings.remote)
    {
        gui_quit();
        return;
    }
    if (!listening && now - last_try >= 2000u)
    {
        last_try = now;
        listening = net_tcp_listen((uint16_t)REMOTE_PORT, NET_LISTEN_NEARBY, &listener) == 0;
        show_state();
    }
    if (now - last_status >= 5000u || !last_status)
    {
        last_status = now ? now : 1;
        show_address();
    }
    if (listening)
        accept_new();
    if (connected)
        serve();
    gui_set_tick(connected ? 20 : 200);
    replay_kept();
}

/* The compositor shares the screen (GUI_REQ_REMOTE); the answer is taken here, since the
   desktop library hands only its own events on. What else comes meanwhile is kept. */
static void share_screen(void)
{
    gui_header_t ask = {.type = GUI_REQ_REMOTE};
    if (app_api->msg_send(gui_compositor(), &ask, sizeof(ask)) < 0)
        return;
    static uint8_t data[MSG_SIZE_LIMIT];
    uint32_t start = app_api->milliseconds();
    while (app_api->milliseconds() - start < 5000u)
    {
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(data, sizeof(data), &sender, 5000u - (app_api->milliseconds() - start));
        if (size <= 0)
            return;
        const gui_command_t *event = (const gui_command_t *)data;
        if (sender != gui_compositor() || (uint32_t)size < sizeof(gui_command_t) || event->type != GUI_EVT_REMOTE)
        {
            keep_message(sender, data, (uint32_t)size);
            continue;
        }
        uintptr_t address = 0;
        uint32_t bytes = 0;
        if ((int32_t)event->command == screen_shm)
            return; /* the same one is still big enough */
        if (screen)
            (void)app_api->shm_unmap((uint32_t)screen_shm);
        screen = 0;
        screen_shm = -1;
        if ((int32_t)event->command >= 0 && app_api->shm_map(event->command, &address, &bytes) >= 0 &&
            bytes >= sizeof(gui_remote_t))
        {
            screen = (gui_remote_t *)address;
            screen_shm = (int32_t)event->command;
        }
        return;
    }
}

static void stop(void)
{
    settings_load();
    if (gui_settings.remote)
    {
        gui_settings.remote = false;
        if (settings_save())
            gui_notify_settings();
    }
    gui_quit();
}

static void stop_clicked(ui_widget_t *widget)
{
    (void)widget;
    stop();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 15)
        return -1;
    app_bind(api);
    settings_load();
    if (!gui_settings.remote)
        return 0;
    net_other_message = keep_message;
    gui_spec_t spec = {.title = "Remote access", .width = 400, .height = 210, .flags = WINDOW_FIXED,
                       .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    fs_entry_t entry;
    if (api->stat_long(CODE_FILE, &entry) == FAT32_OK) /* no file is the usual case: nothing to log */
        (void)gui_data_lines(CODE_FILE, code_line);
    if (fixed_code)
        show_code();
    else
        new_code();
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_label(16, 14, 130, "This computer:")->flags |= UI_MUTED;
    address_label = ui_label(150, 14, -16, "");
    ui_label(16, 44, 130, "Code:")->flags |= UI_MUTED;
    code_label = ui_label(150, 44, -16, code_text);
    code_label->flags |= UI_BOLD;
    state_label = ui_label(16, 78, -16, "");
    ui_label(16, 108, -16, "Only a computer of this network that knows the code can connect.")->flags |=
        UI_WRAP | UI_MUTED;
    ui_button(-196, -42, 180, "End remote access", stop_clicked)->flags |= UI_DEFAULT;
    show_state();
    share_screen();
    gui_handlers_t handlers = {.tick = tick, .tick_ms = 50, .close = stop};
    ui_run(&handlers);
    if (connected)
        hang_up();
    if (listening)
        net_tcp_close(listener);
    if (shell_running())
        (void)api->kill(shell);
    return 0;
}
