#include "browser/frames.h"
#include "browser/dom.h"
#include "gui_internal.h"
#include "lib/heap.h"
#include "protocol.h"

/* Messages with long text: the shared memory waits for the receiver's FRAME_RELEASE. */

#define OUTGOING_LIMIT 16u

static uint32_t outgoing[OUTGOING_LIMIT];
static unsigned outgoing_next;

bool frame_send(uint32_t pid, uint32_t type, uint32_t window, uint32_t value, const void *text,
                uint32_t size)
{
    static frame_message_t m;
    if (size > FRAME_DATA)
        return false;
    m.type = type;
    m.window = window;
    m.value = value;
    m.size = size;
    m.shm = 0;
    uint32_t length = 20u + size;
    if (size <= FRAME_INLINE)
        memcpy(m.text, text, size);
    else
    {
        uintptr_t address = 0;
        int32_t shm = app_api->shm_create(size, pid, &address);
        if (shm <= 0 || !address)
            return false;
        memcpy((void *)(uintptr_t)address, text, size);
        if (outgoing[outgoing_next])
            (void)app_api->shm_unmap(outgoing[outgoing_next]);
        outgoing[outgoing_next] = (uint32_t)shm;
        outgoing_next = (outgoing_next + 1) % OUTGOING_LIMIT;
        m.shm = (uint32_t)shm;
        length = 20u;
    }
    for (unsigned tries = 0; tries < 50; ++tries)
    {
        int32_t result = app_api->msg_send(pid, &m, length);
        if (result != PROCESS_BUSY)
            return result == 0;
        app_api->sleep(10);
    }
    return false;
}

void frame_released(uint32_t shm)
{
    for (unsigned i = 0; i < OUTGOING_LIMIT; ++i)
        if (shm && outgoing[i] == shm)
        {
            (void)app_api->shm_unmap(shm);
            outgoing[i] = 0;
        }
}

char *frame_text(uint32_t sender, const void *data, uint32_t size, uint32_t *text_size)
{
    const frame_message_t *m = data;
    if (size < 20u || m->size > FRAME_DATA)
        return 0;
    const char *from = m->text;
    uintptr_t address = 0;
    uint32_t shared = 0;
    if (m->shm)
    {
        if (app_api->shm_map(m->shm, &address, &shared) < 0 || !address || shared < m->size)
        {
            if (address)
                (void)app_api->shm_unmap(m->shm);
            return 0;
        }
        from = (const char *)(uintptr_t)address;
    }
    else if (m->size > size - 20u)
        return 0;
    char *text = heap_alloc(m->size + 1);
    if (text)
    {
        memcpy(text, from, m->size);
        text[m->size] = '\0';
        *text_size = m->size;
    }
    if (m->shm)
    {
        (void)app_api->shm_unmap(m->shm);
        frame_message_t release = {FRAME_RELEASE, m->window, m->shm, 0, 0, {0}};
        (void)app_api->msg_send(sender, &release, 20u);
    }
    return text;
}

/* The page that shows frames */

/* A message for a Worker whose script has not run yet */
typedef struct waiting_message
{
    struct waiting_message *next;
    uint32_t size;
    char text[];
} waiting_message_t;

typedef struct
{
    node_t *node; /* the iframe; 0 for a Worker */
    waiting_message_t *waiting;
    bool ready;      /* a Worker's script ran: messages go at once */
    uint32_t worker; /* the id of a Worker */
    bool used;
    uint32_t pid;
    uint32_t shm; /* the frame's pixels */
    picture_t picture;
    int32_t x, y, w, h; /* the content box on the page */
    bool created;       /* its window exists */
    bool focused;
    char address[1001];
    char name[128]; /* of the window: the iframe's name attribute */
    char origin[256];
    bool module;  /* a Worker's script is a module */
    char *source; /* heap: the text of a blob: script of a Worker, or 0 */
    uint32_t source_size;
} frame_t;

static frame_t frames[FRAME_LIMIT];
static uint32_t worker_count;
static frame_t *pointer_frame; /* the frame under the pointer, or holding it while pressed */
static frame_t *key_frame;     /* the frame clicked last: it gets the keys */

static void unmap(frame_t *f)
{
    if (f->shm)
        (void)app_api->shm_unmap(f->shm);
    f->shm = 0;
    f->picture = (picture_t){0, 0, 0};
}

static void stop(frame_t *f)
{
    if (f->pid)
        (void)app_api->kill((int32_t)f->pid);
    unmap(f);
    while (f->waiting)
    {
        waiting_message_t *next = f->waiting->next;
        heap_free(f->waiting);
        f->waiting = next;
    }
    if (pointer_frame == f)
        pointer_frame = 0;
    if (key_frame == f)
        key_frame = 0;
    heap_free(f->source);
    *f = (frame_t){0};
}

void frames_clear(void)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (frames[i].used)
            stop(&frames[i]);
}

static void repaint(const frame_t *f)
{
    if (f->node)
        browser_frame_repaint(f->node);
}

static frame_t *free_frame(void)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (!frames[i].used)
        {
            frames[i] = (frame_t){0};
            frames[i].used = true;
            return &frames[i];
        }
    return 0;
}

static uint32_t window_of(const frame_t *f)
{
    return (uint32_t)(f - frames) + 1u;
}

static frame_t *frame_of_node(const node_t *node)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (node && frames[i].node == node)
            return &frames[i];
    return 0;
}

static frame_t *frame_of_pid(uint32_t pid)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (pid && frames[i].pid == pid)
            return &frames[i];
    return 0;
}

/* The address and the name; for a frame then the address of its page (the referrer of the
   frame's page), for a Worker "module" or "classic" and the text of a blob: script */
static void send_go(frame_t *f)
{
    if (!f->created)
        return;
    const char *parent = browser_address();
    uint32_t size = text_size(f->address) + 1 + text_size(f->name) + 1 + 8 + f->source_size +
                    text_size(parent) + 1;
    char *text = heap_alloc(size);
    if (!text)
        return;
    char *out = text_append(text, f->address) + 1;
    out = text_append(out, f->name) + 1;
    if (f->worker)
    {
        out = text_append(out, f->module ? "module" : "classic") + 1;
        if (f->source)
            memcpy(out, f->source, f->source_size);
        out += f->source_size;
    }
    else
        out = text_append(out, parent) + 1;
    (void)frame_send(f->pid, FRAME_GO, window_of(f),
                     (browser_frame_depth() + 1u) | (f->worker ? FRAME_WORKER : 0u), text,
                     (uint32_t)(out - text));
    heap_free(text);
}

static void send_size(frame_t *f)
{
    if (!f->created || ((int32_t)f->picture.width == f->w && (int32_t)f->picture.height == f->h))
        return;
    gui_size_t resize = {GUI_EVT_RESIZE, window_of(f), (uint32_t)f->w, (uint32_t)f->h};
    (void)app_api->msg_send(f->pid, &resize, sizeof(resize));
}

static bool start(frame_t *f)
{
    const char *program = browser_frame_program();
    char line[200];
    if (text_size(program) + sizeof(FRAME_ARGUMENT) + 2 > sizeof(line))
        return false;
    text_append(text_append(text_append(line, program), " "), FRAME_ARGUMENT);
    int32_t pid = app_api->spawn(program, line, SPAWN_NOTIFY);
    if (pid <= 0)
        return false;
    f->pid = (uint32_t)pid;
    return true;
}

static node_t *following(node_t *n)
{
    return node_walk_next(n, 0);
}

void frames_update(node_t *document)
{
    bool seen[FRAME_LIMIT] = {false};
    for (node_t *n = document; n; n = following(n))
    {
        if (n->type != NODE_ELEMENT || n->tag != TAG_IFRAME)
            continue;
        const box_t *b = n->box;
        char address[sizeof(frames[0].address)];
        if (!b || !browser_frame_address(n, address, sizeof(address)))
            continue;
        frame_t *f = frame_of_node(n);
        if (!f)
        {
            if (!(f = free_frame()))
                continue;
            f->node = n;
            if (!start(f))
            {
                *f = (frame_t){0};
                continue;
            }
        }
        seen[f - frames] = true;
        f->x = b->x + b->border[LEFT] + b->padding[LEFT];
        f->y = b->y + b->border[TOP] + b->padding[TOP];
        f->w = b->w - b->border[LEFT] - b->border[RIGHT] - b->padding[LEFT] - b->padding[RIGHT];
        f->h = b->h - b->border[TOP] - b->border[BOTTOM] - b->padding[TOP] - b->padding[BOTTOM];
        if (f->w < 1)
            f->w = 1;
        if (f->h < 1)
            f->h = 1;
        send_size(f);
        if (!text_same(f->address, address))
        {
            const char *name = node_attribute_text(n, "name");
            text_copy(f->name, name ? name : "", sizeof(f->name));
            text_copy(f->address, address, sizeof(f->address));
            f->origin[0] = '\0';
            send_go(f);
        }
    }
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (frames[i].node && !seen[i])
            stop(&frames[i]);
}

uint32_t frames_worker_start(const char *url, const char *origin, bool module,
                             const char *source, uint32_t size)
{
    if (text_size(url) >= sizeof(((frame_t *)0)->address))
        return 0;
    frame_t *f = free_frame();
    if (!f)
        return 0;
    f->worker = ++worker_count;
    f->w = f->h = 1;
    text_copy(f->address, url, sizeof(f->address));
    text_copy(f->origin, origin, sizeof(f->origin));
    f->module = module;
    if (source && (f->source = heap_alloc(size + 1)) != 0)
    {
        memcpy(f->source, source, size);
        f->source_size = size;
    }
    if ((source && !f->source) || !start(f))
    {
        heap_free(f->source);
        *f = (frame_t){0};
        return 0;
    }
    return f->worker;
}

static frame_t *frame_of_worker(uint32_t id)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
        if (id && frames[i].used && frames[i].worker == id)
            return &frames[i];
    return 0;
}

void frames_worker_post(uint32_t id, const char *text, uint32_t size)
{
    frame_t *f = frame_of_worker(id);
    if (!f || !f->pid)
        return;
    if (f->ready && f->created)
    {
        (void)frame_send(f->pid, FRAME_POST, window_of(f), 1, text, size);
        return;
    }
    waiting_message_t *m = heap_alloc((uint32_t)sizeof(*m) + size);
    if (!m)
        return;
    m->next = 0;
    m->size = size;
    memcpy(m->text, text, size);
    waiting_message_t **end = &f->waiting;
    while (*end)
        end = &(*end)->next;
    *end = m;
}

static void worker_ready(frame_t *f)
{
    f->ready = true;
    while (f->waiting)
    {
        waiting_message_t *m = f->waiting;
        f->waiting = m->next;
        if (f->created)
            (void)frame_send(f->pid, FRAME_POST, window_of(f), 1, m->text, m->size);
        heap_free(m);
    }
}

void frames_worker_stop(uint32_t id)
{
    frame_t *f = frame_of_worker(id);
    if (f)
        stop(f);
}

/* The compositor's part of the protocol, for the frame's window */
static void window_request(frame_t *f, const void *data, uint32_t size)
{
    uint32_t type = *(const uint32_t *)data;
    if (type == GUI_REQ_CREATE && size >= sizeof(gui_create_t))
    {
        const gui_create_t *create = data;
        /* One window each: popups such as menus and dialogs are refused. */
        gui_created_t reply = {GUI_EVT_CREATED, 0, create->tag, 0, 0, 0};
        if (!f->created && create->shm)
        {
            uintptr_t address = 0;
            uint32_t shared = 0;
            if (app_api->shm_map(create->shm, &address, &shared) >= 0 && address &&
                shared >= create->width * create->height * 4u)
            {
                f->shm = create->shm;
                f->picture =
                    (picture_t){create->width, create->height, (uint32_t *)(uintptr_t)address};
                f->created = true;
                reply.window = window_of(f);
                reply.width = (uint32_t)f->w;
                reply.height = (uint32_t)f->h;
            }
            else if (address)
                (void)app_api->shm_unmap(create->shm);
        }
        (void)app_api->msg_send(f->pid, &reply, sizeof(reply));
        if (reply.window)
            send_go(f);
        return;
    }
    const gui_header_t *header = data;
    if (!f->created || size < sizeof(gui_header_t) || header->window != window_of(f))
        return;
    if (type == GUI_REQ_ATTACH && size >= sizeof(gui_attach_t))
    {
        const gui_attach_t *attach = data;
        uintptr_t address = 0;
        uint32_t shared = 0;
        if (attach->shm == f->shm)
            return;
        if (app_api->shm_map(attach->shm, &address, &shared) < 0 || !address ||
            shared < attach->width * attach->height * 4u)
        {
            if (address)
                (void)app_api->shm_unmap(attach->shm);
            return;
        }
        unmap(f);
        f->shm = attach->shm;
        f->picture = (picture_t){attach->width, attach->height, (uint32_t *)(uintptr_t)address};
        repaint(f);
    }
    else if (type == GUI_REQ_PRESENT)
        repaint(f);
    else if (type == GUI_REQ_DESTROY)
    {
        unmap(f);
        f->created = false;
        repaint(f);
    }
}

static void frame_request(frame_t *f, uint32_t sender, const void *data, uint32_t size)
{
    const frame_message_t *m = data;
    if (m->type == FRAME_RELEASE)
    {
        frame_released(m->value);
        return;
    }
    uint32_t length = 0;
    char *text = frame_text(sender, data, size, &length);
    if (!text)
        return;
    switch (m->type)
    {
    case FRAME_LOADED:
    {
        if (m->value == 1)
        {
            if (f->node)
                browser_frame_loaded(f->node);
            else if (f->worker)
                worker_ready(f);
            break;
        }
        /* the address, a 0 and the origin */
        text_copy(f->address, text, sizeof(f->address));
        uint32_t at = text_size(text) + 1;
        text_copy(f->origin, at < length ? text + at : "", sizeof(f->origin));
        break;
    }
    case FRAME_POST:
    {
        /* target origin, sender origin, data; to a frame of this page by its name first */
        const char *name = 0;
        const char *target = text;
        if (m->value == 4)
        {
            name = text;
            target = text + text_size(name) + 1;
            if (target > text + length)
                break;
        }
        uint32_t at = (uint32_t)(target - text) + text_size(target) + 1;
        if (at >= length)
            break;
        const char *origin = text + at;
        at += text_size(origin) + 1;
        if (at > length)
            break;
        /* The sender's own origin is the one it reported loading, when it has one. */
        if (f->origin[0])
            origin = f->origin;
        if (name && f->node)
            browser_frame_forward(f->node, name, target, origin, text + at, length - at);
        else if (name)
            break;
        else if (f->worker)
            browser_worker_message(f->worker, origin, text + at, length - at);
        else
            browser_frame_message(f->node, m->value == 2 ? 2 : 1, target, origin, text + at,
                                  length - at);
        break;
    }
    case FRAME_COOKIES:
    {
        static char header[8192];
        header[0] = '\0';
        browser_frame_cookies(text, m->value != 0, header, sizeof(header));
        (void)frame_send(f->pid, FRAME_COOKIES, window_of(f), 0, header, text_size(header));
        break;
    }
    case FRAME_SET_COOKIE:
    {
        uint32_t at = text_size(text) + 1;
        if (at <= length)
            browser_frame_set_cookie(text, text + at, m->value != 0);
        break;
    }
    case FRAME_OPEN:
        browser_frame_open(text);
        break;
    case FRAME_CONSOLE:
        browser_frame_console(m->value <= 4 ? (int)m->value : 0, text, length);
        break;
    default:
        break;
    }
    heap_free(text);
}

bool frames_message(uint32_t sender, const void *data, uint32_t size)
{
    frame_t *f = frame_of_pid(sender);
    if (!f || size < 4)
        return false;
    uint32_t type = *(const uint32_t *)data;
    if (type >= GUI_EMBED_FIRST)
        frame_request(f, sender, data, size);
    else
        window_request(f, data, size);
    return true;
}

bool frames_service(uint32_t sender, const void *data, uint32_t size)
{
    frame_t *f = frame_of_pid(sender);
    if (!f || size < 4)
        return false;
    const frame_message_t *m = data;
    uint32_t type = m->type;
    if (type >= GUI_EMBED_FIRST && (size < 20 || type == FRAME_POST || type == FRAME_OPEN ||
                                    (type == FRAME_LOADED && m->value == 1)))
        return false;
    return frames_message(sender, data, size);
}

bool frames_child_ended(uint32_t pid)
{
    frame_t *f = frame_of_pid(pid);
    if (!f)
        return false;
    int32_t code = 0;
    (void)app_api->wait((int32_t)pid, &code);
    unmap(f);
    f->pid = 0;
    f->created = false;
    repaint(f);
    return true;
}

const picture_t *frames_picture(const node_t *node)
{
    frame_t *f = frame_of_node(node);
    return f && f->created && f->picture.pixels ? &f->picture : 0;
}

static frame_t *frame_at(int32_t x, int32_t y)
{
    for (unsigned i = 0; i < FRAME_LIMIT; ++i)
    {
        frame_t *f = &frames[i];
        if (f->node && f->created && x >= f->x && y >= f->y && x < f->x + f->w && y < f->y + f->h)
            return f;
    }
    return 0;
}

static void send_focus(frame_t *f, bool focused)
{
    if (!f || !f->created || f->focused == focused)
        return;
    f->focused = focused;
    gui_command_t event = {GUI_EVT_FOCUS, window_of(f), focused ? 1u : 0u};
    (void)app_api->msg_send(f->pid, &event, sizeof(event));
}

bool frames_mouse(int32_t x, int32_t y, uint8_t buttons, uint8_t mods, int8_t wheel)
{
    /* A frame pressed keeps the pointer until the buttons are up. */
    frame_t *f = pointer_frame && pointer_frame->created && (buttons & 7) && !wheel
                     ? pointer_frame
                     : frame_at(x, y);
    static uint8_t last_buttons;
    bool pressed = (buttons & ~last_buttons & 7) != 0;
    last_buttons = buttons;
    if (pointer_frame && pointer_frame != f)
    {
        gui_mouse_t leave = {GUI_EVT_LEAVE, window_of(pointer_frame), 0, 0, 0, mods, 0, 0, 0};
        (void)app_api->msg_send(pointer_frame->pid, &leave, sizeof(leave));
    }
    pointer_frame = f;
    if (pressed)
    {
        if (key_frame != f)
            send_focus(key_frame, false);
        key_frame = f;
        send_focus(f, true);
    }
    if (!f)
        return false;
    gui_mouse_t event = {GUI_EVT_MOUSE,
                         window_of(f),
                         (int16_t)(x - f->x),
                         (int16_t)(y - f->y),
                         buttons,
                         mods,
                         wheel,
                         0,
                         app_api->milliseconds() | 1u};
    (void)app_api->msg_send(f->pid, &event, sizeof(event));
    return true;
}

void frames_leave(void)
{
    if (!pointer_frame)
        return;
    gui_mouse_t leave = {GUI_EVT_LEAVE, window_of(pointer_frame), 0, 0, 0, 0, 0, 0, 0};
    (void)app_api->msg_send(pointer_frame->pid, &leave, sizeof(leave));
    pointer_frame = 0;
}

bool frames_key(uint8_t key, uint8_t mods)
{
    if (!key_frame || !key_frame->created)
        return false;
    gui_key_t event = {GUI_EVT_KEY, window_of(key_frame), key, mods};
    (void)app_api->msg_send(key_frame->pid, &event, sizeof(event));
    return true;
}

void frames_focus(bool focused)
{
    send_focus(key_frame, focused);
}

void frames_post(const node_t *iframe, uint32_t value, const char *text, uint32_t size)
{
    frame_t *f = frame_of_node(iframe);
    if (f && f->created)
        (void)frame_send(f->pid, FRAME_POST, window_of(f), value, text, size);
}

const char *frames_origin(const node_t *iframe)
{
    frame_t *f = frame_of_node(iframe);
    return f ? f->origin : "";
}
