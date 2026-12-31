#include "gui.h"
#include "ui.h"
#include "browser/dom.h"
#include "browser/engine.h"
#include "browser/frames.h"
#include "elf.h"
#include "browser/video.h"
#include "browser/store.h"
#include "gui_internal.h"
#include "js/js.h"
#include "lib/heap.h"
#include "lib/region.h"
#include "net/http.h"

/* /GUI/Apps/Browser.bin [address]: a web browser for HTML, CSS and JavaScript. Pages come
   over http:// and https:// or from the disk, and the engine (engine.h) lays them out with the
   fonts in /GUI/Fonts. Network calls wait for their answers, so a second copy of the program,
   started with -loader, fetches the files and hands them over in shared memory while the
   window keeps working; it serves only the browser that started it. The scripts of a page run
   in an engine of their own (apps/js) with limits of memory and time, after its style sheets.
   The browser's own pages and data are in /GUI/Web, its settings in /GUI/BROWSER.CFG. */

#define WIDTH 908
#define HEIGHT 678
#define ADDRESS_CAPACITY 8000u /* reddit asks for scripts by addresses of over 2000 bytes */
#define MESSAGE_URL_CAPACITY 2000u /* longer addresses go to the loader in shared memory */
#define BODY_LIMIT (12u * 1024u * 1024u)
#define FILE_LIMIT (12u * 1024u * 1024u)
#define SHEET_LIMIT 128u
#define HISTORY_LIMIT 50u
#define FIELD_CAPACITY 512u
#define FIND_CAPACITY 64u
#define LINE_STEP 40
#define CARET_MS 500u
#define LOADER_ARGUMENT "-loader"
#define USER_AGENT "Mozilla/5.0 (X11; SYtem x86_64; rv:128.0) Gecko/20100101 Firefox/128.0 SYtemBrowser/0.7"
/* Sites whose host starts with m. are mobile versions; they get a phone's Firefox */
#define MOBILE_AGENT "Mozilla/5.0 (Android 14; Mobile; rv:128.0) Gecko/128.0 Firefox/128.0 SYtemBrowser/0.6"
#define WEB_FOLDER "/GUI/Web/"
#define FONT_FOLDER "/GUI/Fonts/"
#define SETTINGS_FILE "/GUI/BROWSER.CFG"
#define START_ADDRESS "about:start"
#define SESSION_LIMIT 3u                     /* connections the loader keeps open */
#define SESSION_IDLE_MS 30000u               /* and for how long when unused */
#define BUSY_TRIES 8u                        /* requests again while all connections are taken */
#define BUSY_WAIT_MS 250u
#define IMAGE_LIMIT 4000u                    /* pictures of a page */
#define BACKDROP_ROOM 256u                   /* of them background pictures */
#define PICTURE_PIXELS 4194304u              /* the most one picture may have */
#define PICTURE_BUDGET (16u * 1024u * 1024u) /* bytes for the pictures of a page, at least */
#define PICTURE_BUDGET_MOST (96u * 1024u * 1024u) /* with much free memory: an eighth of it */
#define SCALED_BUDGET (4u * 1024u * 1024u)   /* bytes for copies scaled to their boxes */
#define RELAYOUT_MS 1500u /* while pictures come, the page is laid out again at most this often */
#define SCRIPT_LIMIT 512u /* scripts of a page */
#define SCRIPT_MEMORY (48u * 1024u * 1024u) /* for the engine of a page, at least */
/* With half the free memory; three quarters of the heap a program may have, so that the
   document, its layout and pictures still fit when the engine is full */
#define SCRIPT_MEMORY_MOST (ELF_HEAP_LIMIT / 4u * 3u)
#define SCRIPT_TIME_MS 20000u               /* for each script and each round of jobs */
#define CONSOLE_LIMIT 200u                  /* messages kept for about:console */
#define CONSOLE_TEXT 1000u                  /* bytes of each */
#define CONSOLE_ADDRESS "about:console"
#define LOAD_QUEUE 64u       /* scripts that scripts added, waiting */
#define DOM_RELAYOUT_MS 100u /* after scripts changed the page, a new layout at most this often */
#define ANIMATION_MS 33u      /* the time between steps while CSS animations run */
#define VIDEO_TICK_MS 10u     /* and while a video plays */
#define ANIMATION_LAYOUT_MS 120u /* animations that move boxes lay out the page at most this often */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Browser",
    .keys = "dbg",
    .colors = {0x1D4E89u, 0x2F80EDu, 0x3FA34Du},
    .pixels =
        {
            "                                ", "                                ",
            "              dddd              ", "           dddddddddd           ",
            "         ddbbbbbbbbbbdd         ", "       ddbbbbgbbbbbbbbbdd       ",
            "      ddbgggggggbbbbbbbbdd      ", "     ddbggggggggbbbbbbbbbdd     ",
            "     dbggggggggggbbbbbbbbbd     ", "    dbggggggggggbbbbgggbbbbd    ",
            "    dbggggggggggbbbgggggbbbd    ", "   dbbgggggggggbbbgggggggbbbd   ",
            "   dbbbgggggggbbbbgggggggbbbd   ", "   dbbbggggggbbbbbgggggggbbbd   ",
            "  ddbbgggggggbbbbbbgggggggbbdd  ", "  ddbbgggggggbbbbbbgggggggbbdd  ",
            "  ddbbggggggggbbbbggggggggbbdd  ", "  ddbbbggggggggbbbgggggggbbbdd  ",
            "   dbbbbgggggggbbbgggggbbbbbd   ", "   dbbbbbbgggggbbbbgggbbbbbbd   ",
            "   dbbbbbbbgggbbbgbbbbbbbbbbd   ", "    dbbbbbbbbbbgggggbbbbbbbd    ",
            "    dbbbbbbbbbbgggggbbbbbbbd    ", "     dbbbbbbbbgggggggbbbbbd     ",
            "     ddbbbbbbgggggggbbbbbdd     ", "      ddbbbbggggggggbbbbdd      ",
            "       ddbbbbgggbgbbbbbdd       ", "         ddbbbgbbbbbbdd         ",
            "           dddddddddd           ", "              dddd              ",
            "                                ", "                                ",
        },
};

/* Messages between the browser and its loader. */
enum
{
    LOADER_GET = 0x42574731u,
    LOADER_ANSWER,
    LOADER_RELEASE
};

typedef struct
{
    uint32_t kind;
    uint32_t id;
    uint32_t shm; /* the rest of the request, 0 for a plain GET: loader_extra_t */
    char url[MESSAGE_URL_CAPACITY + 1]; /* empty when the address is in the shared memory */
} loader_get_t;
_Static_assert(sizeof(loader_get_t) <= MSG_SIZE_LIMIT, "a request is one message");

/* Shared memory of a request: this header, the method and the header lines, each with a zero
   byte after it, the body, then an address too long for the message with a zero byte. */
typedef struct
{
    uint32_t method_size;
    uint32_t headers_size;
    uint32_t body_size;
    uint32_t url_size;
} loader_extra_t;

typedef struct
{
    uint32_t kind;
    uint32_t id;
    int32_t result; /* 0, or an HTTP, TLS or network error */
    uint32_t shm;
} loader_answer_t;

typedef struct
{
    uint32_t kind;
    uint32_t shm;
    uint32_t id; /* of the answer */
} loader_release_t;

/* Shared memory of an answer: this header, the address that answered, the content type and the
   header lines of the answer, each with a zero byte after it, then the body. */
typedef struct
{
    uint32_t status;
    uint32_t url_size;
    uint32_t type_size;
    uint32_t headers_size;
    uint32_t body_size;
} loader_body_t;

/* The loader */

static bool process_alive(uint32_t pid)
{
    process_stats_t stats;
    return app_api->process_stats(pid, &stats) && stats.state != PROCESS_STATE_EXITED;
}

static uint32_t answer_memory(uint32_t parent, uint32_t status, const char *url, const char *type,
                              const char *headers, uint32_t headers_size, const uint8_t *body,
                              uint32_t body_size)
{
    uint32_t url_size = text_length(url), type_size = text_length(type);
    uint32_t size =
        (uint32_t)sizeof(loader_body_t) + url_size + type_size + headers_size + 3 + body_size;
    uintptr_t address = 0;
    int32_t id = app_api->shm_create(size, parent, &address);
    if (id <= 0 || !address)
        return 0;
    loader_body_t *header = (loader_body_t *)address;
    header->status = status;
    header->url_size = url_size;
    header->type_size = type_size;
    header->headers_size = headers_size;
    header->body_size = body_size;
    char *data = (char *)(header + 1);
    memcpy(data, url, url_size + 1);
    data += url_size + 1;
    memcpy(data, type, type_size + 1);
    data += type_size + 1;
    if (headers_size)
        memcpy(data, headers, headers_size);
    data[headers_size] = '\0';
    data += headers_size + 1;
    if (body_size)
        memcpy(data, body, body_size);
    return (uint32_t)id;
}

/* Connections stay open between requests, one to each of the servers used last, so that the
   pictures of a page come without a new connection each. */
static http_session_t sessions[SESSION_LIMIT];
static uint32_t session_used[SESSION_LIMIT];

static http_session_t *session_for(const http_url_t *url, uint32_t now)
{
    unsigned chosen = SESSION_LIMIT;
    for (unsigned i = 0; i < SESSION_LIMIT && chosen == SESSION_LIMIT; ++i)
        if (http_session_serves(&sessions[i], url))
            chosen = i;
    for (unsigned i = 0; i < SESSION_LIMIT && chosen == SESSION_LIMIT; ++i)
        if (!sessions[i].open)
            chosen = i;
    if (chosen == SESSION_LIMIT)
    {
        chosen = 0;
        for (unsigned i = 1; i < SESSION_LIMIT; ++i)
            if (now - session_used[i] > now - session_used[chosen])
                chosen = i;
        http_session_close(&sessions[chosen]);
    }
    return &sessions[chosen];
}

static void close_idle_sessions(uint32_t now)
{
    for (unsigned i = 0; i < SESSION_LIMIT; ++i)
        if (sessions[i].open && now - session_used[i] >= SESSION_IDLE_MS)
            http_session_close(&sessions[i]);
}

static bool mobile_host(const char *host)
{
    return host[0] == 'm' && host[1] == '.';
}

static const char *agent_of(const http_url_t *url)
{
    return mobile_host(url->host) ? MOBILE_AGENT : 0;
}

static int loader_main(void)
{
    process_stats_t self;
    if (!app_api->process_stats(app_api->get_pid(), &self))
        return 1;
    uint32_t parent = self.parent;
    http_user_agent = USER_AGENT;
    http_agent_of = agent_of;
    uint32_t shared = 0, shared_id = 0;
    static loader_get_t request;
    static char url_text[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
    for (;;)
    {
        uint32_t sender = 0;
        int32_t got = app_api->msg_receive(&request, sizeof(request) - 1, &sender, 4000);
        if (got <= 0 || sender != parent)
        {
            if (!process_alive(parent))
                return 0;
            close_idle_sessions(app_api->milliseconds());
            continue;
        }
        if (request.kind == LOADER_RELEASE && got >= (int32_t)sizeof(loader_release_t))
        {
            /* A release names the answer too: one for an answer the browser did not want may
               come after the next answer has taken the same memory id. */
            const loader_release_t *release = (const loader_release_t *)&request;
            if (shared && release->shm == shared && release->id == shared_id)
            {
                (void)app_api->shm_unmap(shared);
                shared = 0;
            }
            continue;
        }
        if (request.kind != LOADER_GET || got <= 8)
            continue;
        if (shared)
        {
            (void)app_api->shm_unmap(shared);
            shared = 0;
        }
        ((char *)&request)[got] = '\0';
        loader_answer_t answer = {LOADER_ANSWER, request.id, 0, 0};
        http_url_t url;
        static http_response_t response;
        memset(&response, 0, sizeof(response));
        /* The method, header lines and body, copied out of the browser's memory */
        http_request_t options = {0};
        uint8_t *extra = 0;
        const char *long_address = 0;
        if (request.shm)
        {
            uintptr_t address = 0;
            uint32_t size = 0;
            if (app_api->shm_map(request.shm, &address, &size) >= 0 && address)
            {
                const loader_extra_t *e = (const loader_extra_t *)address;
                uint32_t room = size - (uint32_t)sizeof(*e);
                if (size >= sizeof(*e) + 2 && e->method_size < 16 && e->headers_size < room &&
                    e->body_size <= room - e->method_size - e->headers_size - 2 &&
                    e->url_size < HTTP_PATH_CAPACITY + NET_NAME_CAPACITY &&
                    e->url_size <= room - e->method_size - e->headers_size - 2 - e->body_size &&
                    (extra = heap_alloc(room + 1)))
                {
                    memcpy(extra, e + 1, room);
                    extra[room] = 0;
                    extra[e->method_size] = 0;
                    extra[e->method_size + 1 + e->headers_size] = 0;
                    options.method = (const char *)extra;
                    options.headers = (const char *)extra + e->method_size + 1;
                    options.body = extra + e->method_size + e->headers_size + 2;
                    options.body_size = e->body_size;
                    if (e->url_size)
                    {
                        char *long_url = (char *)options.body + e->body_size;
                        long_url[e->url_size] = 0;
                        long_address = long_url;
                    }
                }
                (void)app_api->shm_unmap(request.shm);
            }
        }
        if (!http_parse_url(long_address ? long_address : request.url, &url))
            answer.result = HTTP_BAD_URL;
        else
        {
            /* When the connections of the whole system are taken (pages with many frames
               use many), those this loader keeps idle go, and the request waits a little for
               the closing ones to end. */
            for (unsigned tries = 0;; ++tries)
            {
                uint32_t now = app_api->milliseconds();
                http_session_t *session = session_for(&url, now);
                answer.result = http_session_send(session, &url, &options, BODY_LIMIT, &response);
                session_used[session - sessions] = app_api->milliseconds();
                if (answer.result != NET_BUSY || tries >= BUSY_TRIES)
                    break;
                for (unsigned i = 0; i < SESSION_LIMIT; ++i)
                    http_session_close(&sessions[i]);
                app_api->sleep(BUSY_WAIT_MS);
            }
        }
        heap_free(extra);
        if (answer.result >= 0)
        {
            char type[128] = "";
            (void)http_header(&response, "Content-Type", type, sizeof(type));
            http_format_url(&url, url_text, sizeof(url_text));
            shared = answer_memory(parent, response.status, url_text, type, response.headers,
                                   response.headers_size, response.body, response.body_size);
            shared_id = request.id;
            answer.result = shared ? 0 : HTTP_NO_MEMORY;
            answer.shm = shared;
        }
        http_free(&response);
        (void)app_api->msg_send(parent, &answer, sizeof(answer));
    }
}

/* The browser */

typedef struct
{
    node_t *node;      /* the style or link element, also of the sheets that link imports */
    const char *url;   /* linked and imported sheets */
    const char *media; /* the media attribute, or 0 */
    const char *text;  /* in page memory; 0 until it comes */
    uint32_t size;
    bool wanted; /* still to fetch */
    bool imported;
    bool late; /* linked by a script after the page came */
    uint16_t wrap; /* the length of the @media ...{ put before the text, 0 when none */
    uint32_t sum; /* of the text of a style element, to see when scripts change it */
    uint32_t raw_size;
    bool told; /* its link element got load or error */
    bool shadow; /* of a link element in a shadow tree: its scope reads it, not the document */
} sheet_t;

typedef struct
{
    char address[ADDRESS_CAPACITY + 1];
    int32_t scroll;
} visit_t;

enum
{
    WAIT_NONE,
    WAIT_PAGE,
    WAIT_SHEET,
    WAIT_IMAGE,
    WAIT_SCRIPT,
    WAIT_DYNAMIC, /* a script that a script added */
    WAIT_FETCH,   /* XMLHttpRequest, fetch or sendBeacon */
    WAIT_SYNC,    /* importScripts of a Worker, which waits for it */
    WAIT_FONT     /* the file of an @font-face rule */
};

enum
{
    SCRIPT_NONE,
    SCRIPT_CLASSIC,
    SCRIPT_MODULE,   /* DOM.JS fetches and runs them after the classic ones */
    SCRIPT_IMPORTMAP /* given to DOM.JS in document order */
};

typedef struct
{
    node_t *node;
    const char *url;  /* of external scripts, in page memory; 0 for those in the page; modules
                         keep their src attribute as it is */
    const char *text; /* in page memory; 0 until it comes */
    uint32_t size;
    bool wanted; /* still to fetch */
    uint8_t kind;
    bool async; /* modules: they run when they come */
} script_t;

typedef struct
{
    char *text;    /* heap */
    uint8_t level; /* 0 log, 1 info, 2 warn, 3 error, 4 debug */
} console_line_t;

/* Pictures of the page: each address once, however many elements show it. */
enum
{
    IMAGE_IDLE, /* no box shows it yet */
    IMAGE_WANTED,
    IMAGE_READY,
    IMAGE_FAILED /* or stopped: the frame with the alternative text stays */
};

typedef struct
{
    const char *url; /* in page memory */
    picture_t picture;
    picture_t scaled; /* a copy at the size it was drawn at last, when that is another */
    uint8_t state;
} image_t;

static char program_path[128];
static bool frame_mode;        /* this copy shows a frame of a page another copy shows */
static uint32_t embedder;      /* in frame mode: that copy */
static uint32_t frame_depth;   /* in frame mode: windows above, from FRAME_GO */
static bool frame_load_told;   /* in frame mode: the parent knows the page loaded */
static bool frame_worker;      /* in frame mode: the copy runs the script of a Worker */
static bool worker_module;     /* its script is a module */
static char *worker_source;    /* heap: the text of a blob: script of the page, or 0 */
static uint32_t worker_source_size;
static char frame_name[128];   /* in frame mode: window.name, the iframe's name attribute */
static char address[ADDRESS_CAPACITY + 1];
static char shown_address[ADDRESS_CAPACITY + 1]; /* the page in the window, with its fragment */
static char status_text[ADDRESS_CAPACITY + 64];
static char title[96];
static ui_widget_t widgets[16];
static ui_widget_t *address_field;
static ui_widget_t *view;

static struct
{
    char home[ADDRESS_CAPACITY + 1];
    char search[256];
    int32_t zoom;
    bool serif;
    bool styles;
    bool scripts;
} settings = {START_ADDRESS, "https://en.wikipedia.org/w/index.php?search=", 100, false, true,
              true};

static char *ua_sheet;
static uint32_t ua_size;
static char *charsets;

static node_t *document;
static box_t *root;
static int32_t page_width;
static int32_t page_height;
static int32_t layout_width = -1;
static int32_t scroll_x;
static int32_t scroll_y;
static uint32_t *frame;
static int32_t frame_w;
static int32_t frame_h;
static bool frame_valid;
static bool page_web; /* the page came over the network; base is its address */
static http_url_t base;
static char local_base[PATH_CAPACITY];
static char fragment[256];
static int32_t restore_scroll = -1;
static sheet_t sheets[SHEET_LIMIT];
static unsigned sheet_count;
static script_t *scripts; /* page memory */
static uint32_t script_count;
static uint32_t script_next; /* the first that has not run */
static uint32_t script_errors;
/* Module scripts of the page: 0 none, 1 DOM.JS runs them, 2 they ran and DOMContentLoaded is
   due, 3 it came */
static uint8_t modules_state;
static bool modules_pending; /* async ones still to run: the load event waits */
static js_t *page_js;    /* the engine of the page, made when its first script runs */
static bool page_dom;    /* DOM.JS runs in it */
static char *dom_source; /* heap: DOM.JS, read once */
static uint32_t dom_source_size;
static bool dom_dirty;         /* scripts changed the page since the last layout */
static uint32_t dom_wake;      /* when timers of the page are due; 0 for none */
static bool load_fired;        /* the load event of the page */
static bool user_gesture;      /* an event of the user is being handled: scripts may open windows */
static bool resize_pending;    /* the window changed size: resize for the page */
static int32_t told_x, told_y; /* the scroll place the page heard of last */
static uint32_t focus_sum;     /* of the value of the focused field when it got the focus */
static uint32_t dialog_count;  /* dialogs scripts of the page opened */
static node_t *script_focus;   /* an element that is not a text field, focused by a script */
static struct
{
    uint32_t handle;
    const char *url; /* page memory */
} load_queue[LOAD_QUEUE];
static uint32_t load_count;
static uint32_t waiting_handle;
static char pending_target[ADDRESS_CAPACITY + 1]; /* where scripts asked to go, done after them */
static int8_t pending_kind; /* 0 none, 1 navigate, 2 replace, 3 reload, 4 history */
static int32_t pending_delta;
static uint8_t *unicode_table; /* heap; the engine keeps the pointer */
static uint32_t unicode_size;
static console_line_t console_lines[CONSOLE_LIMIT];
static uint32_t console_count;
static char console_page[ADDRESS_CAPACITY + 1]; /* whose messages they are */
static bool console_shown;                      /* about:console is being opened */

static uint32_t loader_pid;
static uint32_t loader_request;
static uint32_t next_request = 1;
static uint32_t request_time;
static uint8_t waiting;
static unsigned waiting_sheet;

static image_t *images; /* heap */
static uint32_t image_count;
static uint32_t image_capacity;
static node_t **image_nodes; /* elements with pictures, in document order */
static uint32_t image_node_count;
static node_t **backdrop_nodes; /* elements with background pictures; page memory of the view */
static uint32_t backdrop_node_count;
static uint32_t waiting_image;
static uint32_t picture_bytes;
static uint32_t scaled_bytes;
static bool relayout_wanted; /* a picture came whose size the layout did not know */
static uint32_t laid_out_at;
static bool announce_done; /* the status tells the time when the last picture is in */
static char requested[ADDRESS_CAPACITY + 1];

static visit_t history[HISTORY_LIMIT];
static unsigned history_count;
static unsigned history_at;

/* Tabs: the tab shown keeps its visits in history; the others keep a copy and nothing of
   their page, which loads again when the tab is chosen (it costs no memory meanwhile). The
   strip of tabs shows when there are two or more. */
#define TAB_LIMIT 12u
#define TAB_WIDTH 190
typedef struct
{
    visit_t *visits; /* 0 for the tab shown */
    unsigned count, at;
    char title[64];
} tab_t;
static tab_t tabs[TAB_LIMIT];
static unsigned tab_count = 1;
static unsigned tab_current;

/* Bookmarks, the pages seen and the downloads: text files in HOME (with accounts) or /GUI */
#define HISTORY_FILE "BRHIST.TXT"
#define BOOKMARK_FILE "BRMARKS.TXT"
#define DOWNLOAD_FILE "BRDOWN.TXT"
#define HISTORY_FILE_LIMIT (96u * 1024u)
#define DOWNLOAD_LIMIT (8u * 1024u * 1024u)

static node_t *focus_node;   /* the text field with the caret */
static node_t *pressed_node; /* the link or control under the pressed button */
static bool caret_on = true;
static uint32_t caret_time;
static const node_t *hover_link;
static bool has_fixed;    /* boxes stay in place while the page scrolls */
static bool has_scrolled; /* elements scrolled what they hold */
static uint32_t load_started;
static uint32_t layout_due; /* when the window got its new width */
/* Elements for :hover, :active and :target, and the page memory taken when the page was laid
   out; new styles for them take more until the next layout. */
static const node_t *hover_element, *active_element, *target_element;
static uint32_t laid_out_bytes;
static uint32_t refresh_at; /* <meta http-equiv=refresh>: when to go on */
static char refresh_to[ADDRESS_CAPACITY + 1];

static char find_text[FIND_CAPACITY];
static const fragment_t *found;
static uint32_t found_offset;

static uint32_t now_ms(void);
static uint32_t status_time; /* when the status changed; it shows for a while */
static void status_refresh(void);
static void chrome_refresh(void);

static void show_status(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    status_time = now_ms();
    status_refresh();
}

static bool loading(void)
{
    return waiting != WAIT_NONE;
}

/* The page itself or its sheets are still coming; pictures come after it is shown. */
static bool page_loading(void)
{
    return waiting == WAIT_PAGE || waiting == WAIT_SHEET || waiting == WAIT_SCRIPT;
}

/* The toolbar is drawn again only when what it shows changed: messages of the loader come
   many times a second while a page or a video loads. */
static void update_tools(void)
{
    uint32_t key = 2166136261u;
    uint32_t parts[5] = {loading(), (uint32_t)history_at, (uint32_t)history_count, (uint32_t)tab_count,
                         (uint32_t)tab_current};
    for (unsigned i = 0; i < 5; ++i)
        key = (key ^ parts[i]) * 16777619u;
    for (const char *c = address; *c; ++c)
        key = (key ^ (uint8_t)*c) * 16777619u;
    static uint32_t shown_key;
    if (key == shown_key)
        return;
    shown_key = key;
    chrome_refresh();
}

static void set_address(const char *text)
{
    text_copy(address, text, sizeof(address));
    if (address_field)
    {
        address_field->caret = address_field->anchor = address_field->offset = 0;
        ui_refresh(address_field);
    }
}

/* Files */

static uint8_t *read_whole(const char *path, uint32_t *size, uint32_t limit)
{
    fat32_entry_t entry;
    if (app_api->stat(path, &entry) != FAT32_OK || entry.directory || entry.size > limit)
        return 0;
    uint8_t *data = heap_alloc(entry.size + 1);
    if (!data)
        return 0;
    uint32_t done = 0;
    while (done < entry.size)
    {
        uint32_t count = 0, part = entry.size - done < 65536u ? entry.size - done : 65536u;
        if (app_api->read_at(path, done, data + done, part, &count) != FAT32_OK || !count)
            break;
        done += count;
    }
    data[done] = '\0';
    *size = done;
    return data;
}

char *browser_web_file(const char *name, uint32_t *size)
{
    char path[PATH_CAPACITY];
    if (!name[0] || text_length(name) + sizeof(WEB_FOLDER) > sizeof(path))
        return 0;
    for (const char *p = name; *p; ++p)
        if (*p == '/' || *p == '\\' || (*p == '.' && p[1] == '.'))
            return 0;
    text_append(text_append(path, WEB_FOLDER), name);
    return (char *)read_whole(path, size, 1u << 20);
}

static uint8_t *read_font(const char *name, uint32_t *size)
{
    char path[PATH_CAPACITY];
    if (text_length(name) + sizeof(FONT_FOLDER) > sizeof(path))
        return 0;
    text_append(text_append(path, FONT_FOLDER), name);
    return read_whole(path, size, 8u * 1024u * 1024u);
}

/* Settings */

static void settings_read(void)
{
    uint32_t size;
    char *text = (char *)read_whole(SETTINGS_FILE, &size, 16384u);
    if (!text)
        return;
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        if (end > line && end[-1] == '\r')
            end[-1] = '\0';
        char *equals = line;
        while (*equals && *equals != '=')
            ++equals;
        if (*line != '#' && *equals == '=')
        {
            *equals = '\0';
            const char *value = equals + 1;
            uint32_t number;
            if (text_same(line, "home") && *value)
                text_copy(settings.home, value, sizeof(settings.home));
            else if (text_same(line, "search") && *value)
                text_copy(settings.search, value, sizeof(settings.search));
            else if (text_same(line, "zoom") && text_parse_number(value, &number) && number >= 30 &&
                     number <= 300)
                settings.zoom = (int32_t)number;
            else if (text_same(line, "font"))
                settings.serif = text_same_nocase(value, "serif");
            else if (text_same(line, "styles"))
                settings.styles = !text_same_nocase(value, "no");
            else if (text_same(line, "scripts"))
                settings.scripts = !text_same_nocase(value, "no");
        }
        line = next;
    }
    heap_free(text);
}

static bool settings_write(void)
{
    static char text[2048];
    char *p = text_append(
        text,
        "# Browser settings: the home page, the address that searches start with, the zoom in\n"
        "# percent, the font of pages that name none (sans or serif) and whether pages may use\n"
        "# their own styles and run their scripts (yes or no).\n");
    p = text_append(text_append(text_append(p, "home="), settings.home), "\n");
    p = text_append(text_append(text_append(p, "search="), settings.search), "\n");
    p = text_append(text_append_number(text_append(p, "zoom="), (uint32_t)settings.zoom), "\n");
    p = text_append(text_append(text_append(p, "font="), settings.serif ? "serif" : "sans"), "\n");
    p = text_append(text_append(text_append(p, "styles="), settings.styles ? "yes" : "no"), "\n");
    p = text_append(text_append(text_append(p, "scripts="), settings.scripts ? "yes" : "no"), "\n");
    return app_api->write_file(SETTINGS_FILE, (const uint8_t *)text, (uint32_t)(p - text)) ==
           FAT32_OK;
}

/* Character sets */

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = ascii_lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* The Unicode numbers of the bytes 80 to FF of a single-byte character set from CHARSETS.TXT. */
static bool charset_table(const char *wanted, uint16_t table[128])
{
    char name[40];
    uint32_t length = 0;
    while (wanted[length] && length + 1 < sizeof(name))
    {
        name[length] = ascii_lower(wanted[length]);
        ++length;
    }
    name[length] = '\0';
    for (const char *line = charsets; line && *line;)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        const char *names_end = line;
        while (names_end < end && *names_end != ' ')
            ++names_end;
        bool match = false;
        for (const char *n = line; *line != '#' && n < names_end && !match;)
        {
            const char *comma = n;
            while (comma < names_end && *comma != ',')
                ++comma;
            match = same_nocase(n, (uint32_t)(comma - n), name);
            n = comma + 1;
        }
        if (match)
        {
            unsigned count = 0;
            for (const char *p = names_end; p < end && count < 128;)
            {
                while (p < end && *p == ' ')
                    ++p;
                uint32_t value = 0;
                int digits = 0;
                while (p < end && hex_digit(*p) >= 0)
                {
                    value = value * 16 + (uint32_t)hex_digit(*p++);
                    ++digits;
                }
                if (!digits)
                    break;
                table[count++] = (uint16_t)value;
            }
            return count == 128;
        }
        line = *end ? end + 1 : end;
    }
    return false;
}

/* The charset named after "charset=" in text, such as a Content-Type value. */
static bool charset_name(const char *text, uint32_t length, char *name, uint32_t capacity)
{
    for (uint32_t i = 0; i + 8 <= length; ++i)
        if (same_nocase(text + i, 8, "charset="))
        {
            const char *p = text + i + 8, *end = text + length;
            while (p < end && (*p == '"' || *p == '\'' || *p == ' '))
                ++p;
            uint32_t used = 0;
            while (p < end && used + 1 < capacity && *p != '"' && *p != '\'' && *p != ';' &&
                   *p != ' ' && *p != '>' && *p != '/')
                name[used++] = *p++;
            name[used] = '\0';
            return used > 0;
        }
    return false;
}

/* Text in a single-byte charset becomes UTF-8 in new memory; 0 when it is UTF-8 already. */
static char *to_utf8(const uint8_t *data, uint32_t size, const char *type)
{
    char name[40] = "";
    if (!charset_name(type, text_length(type), name, sizeof(name)))
    {
        /* <meta charset> near the start of the page */
        uint32_t look = size < 2048 ? size : 2048;
        for (uint32_t i = 0; i + 5 < look && !name[0]; ++i)
            if (same_nocase((const char *)data + i, 5, "<meta"))
            {
                uint32_t end = i;
                while (end < look && data[end] != '>')
                    ++end;
                (void)charset_name((const char *)data + i, end - i, name, sizeof(name));
            }
    }
    uint16_t table[128];
    if (!name[0] || same_nocase(name, text_length(name), "utf-8") || !charset_table(name, table))
        return 0;
    uint32_t wide = 0;
    for (uint32_t i = 0; i < size; ++i)
        wide += data[i] >= 0x80 ? 3 : 1;
    char *out = heap_alloc(wide + 1);
    if (!out)
        return 0;
    uint32_t used = 0;
    for (uint32_t i = 0; i < size; ++i)
        used += data[i] < 0x80 ? (out[used] = (char)data[i], 1u)
                               : utf8_put(out + used, table[data[i] - 0x80]);
    out[used] = '\0';
    return out;
}

/* Addresses */

static bool has_scheme(const char *text)
{
    for (const char *p = text; *p; ++p)
    {
        if (*p == ':')
            return p > text && p[1] == '/' && p[2] == '/';
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
              *p == '+' || *p == '-' || *p == '.'))
            return false;
    }
    return false;
}

static bool web_address(const char *text)
{
    return text_starts_with(text, "http://") || text_starts_with(text, "https://");
}

static void encode_part(char **out, const char *end, const char *text)
{
    static const char digits[] = "0123456789ABCDEF";
    for (const uint8_t *p = (const uint8_t *)text; *p && *out + 4 < end; ++p)
    {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
            *p == '-' || *p == '_' || *p == '.' || *p == '*')
            *(*out)++ = (char)*p;
        else if (*p == ' ')
            *(*out)++ = '+';
        else
        {
            *(*out)++ = '%';
            *(*out)++ = digits[*p >> 4];
            *(*out)++ = digits[*p & 15];
        }
    }
    **out = '\0';
}

/* What was typed into the address field, as an address: words search, names get https://. */
static void typed_address(const char *typed, char *out, uint32_t capacity)
{
    while (*typed == ' ')
        ++typed;
    char text[ADDRESS_CAPACITY + 1];
    text_copy(text, typed, sizeof(text));
    uint32_t length = text_length(text);
    while (length && text[length - 1] == ' ')
        text[--length] = '\0';
    bool space = false, dot = false;
    for (const char *p = text; *p; ++p)
    {
        space = space || *p == ' ';
        dot = dot || *p == '.';
    }
    if (text_starts_with(text, "about:") || text[0] == '/' || has_scheme(text))
        text_copy(out, text, capacity);
    else if (space || (!dot && !text_starts_with(text, "localhost")))
    {
        text_copy(out, settings.search, capacity);
        char *p = out + text_length(out);
        encode_part(&p, out + capacity, text);
    }
    else
        text_append(text_append(out, "https://"), text_length(text) + 9 < capacity ? text : "");
}

static const char *find_fragment(const char *address_text)
{
    for (const char *p = address_text; *p; ++p)
        if (*p == '#')
            return p;
    return 0;
}

/* The address a link leads to from the page shown: web addresses, paths on the disk and
   about: pages. False for addresses the browser cannot open, such as mailto:. */
static bool resolve(const char *reference, char *out, uint32_t capacity)
{
    while (*reference == ' ' || *reference == '\n' || *reference == '\t')
        ++reference;
    if (text_starts_with(reference, "about:"))
    {
        text_copy(out, reference, capacity);
        return true;
    }
    if (reference[0] == '#')
    {
        const char *own = find_fragment(shown_address);
        uint32_t keep = own ? (uint32_t)(own - shown_address) : text_length(shown_address);
        if (keep + text_length(reference) + 1 > capacity)
            return false;
        memcpy(out, shown_address, keep);
        text_copy(out + keep, reference, capacity - keep);
        return true;
    }
    for (const char *p = reference; *p && *p != '/' && *p != '?' && *p != '#'; ++p)
        if (*p == ':' && !has_scheme(reference))
            return false; /* mailto:, javascript: and the like */
    const char *hash = find_fragment(reference);
    if (page_web || has_scheme(reference) || text_starts_with(reference, "//"))
    {
        http_url_t target;
        bool ok;
        if (page_web)
            ok = http_join_url(&base, reference, &target);
        else if (text_starts_with(reference, "//"))
        {
            char full[ADDRESS_CAPACITY + 8];
            text_append(text_append(full, "https:"),
                        text_length(reference) < ADDRESS_CAPACITY ? reference : "");
            ok = http_parse_url(full, &target);
        }
        else
            ok = web_address(reference) && http_parse_url(reference, &target);
        if (!ok)
            return false;
        static char text[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
        http_format_url(&target, text, sizeof(text));
        if (text_length(text) + (hash ? text_length(hash) : 0) + 1 > capacity)
            return false;
        text_copy(out, text, capacity);
        if (hash)
            text_copy(out + text_length(out), hash, capacity - text_length(out));
        return true;
    }
    /* A path on the disk, from the folder of the page shown */
    char path[PATH_CAPACITY];
    uint32_t length = hash ? (uint32_t)(hash - reference) : text_length(reference);
    if (length >= sizeof(path))
        return false;
    memcpy(path, reference, length);
    path[length] = '\0';
    char folder[PATH_CAPACITY];
    text_copy(folder, local_base[0] ? local_base : "/", sizeof(folder));
    path_parent(folder);
    if (!path_normalize(folder, path, out) ||
        text_length(out) + (hash ? text_length(hash) : 0) + 1 > capacity)
        return false;
    if (hash)
        text_copy(out + text_length(out), hash, capacity - text_length(out));
    return true;
}

/* The address a script or style sheet comes from, in page memory of its own length */
static char *resolved_copy(const char *reference)
{
    static char url[ADDRESS_CAPACITY + 1];
    return resolve(reference, url, sizeof(url)) ? page_text(url, text_length(url)) : 0;
}

/* The loader */

static uint32_t now_ms(void);
static void outgoing_release(void);

static bool loader_start(void)
{
    if (loader_pid && process_alive(loader_pid))
        return true;
    /* The command line starts with the program, as the kernel makes argv from it. */
    char line[sizeof(program_path) + sizeof(LOADER_ARGUMENT) + 1];
    text_append(text_append(text_append(line, program_path), " "), LOADER_ARGUMENT);
    int32_t pid = app_api->spawn(program_path, line, SPAWN_NOTIFY);
    if (pid <= 0)
        return false;
    loader_pid = (uint32_t)pid;
    return true;
}

static void fetch_failed(const char *problem);

static void loader_cancel(void)
{
    outgoing_release();
    if (waiting == WAIT_FETCH)
        fetch_failed("stopped");
    /* It may wait for the network a long time, even for a picture over a connection the server
       has left: a new one starts for the next request. */
    if (loader_request && loader_pid)
    {
        (void)app_api->kill((int32_t)loader_pid);
        loader_pid = 0;
    }
    loader_request = 0;
    waiting = WAIT_NONE;
}

/* The request the loader works on. Redirects come back to the browser, which follows them,
   so that each address gets its own cookies and keeps those it sets. */
enum
{
    COOKIES_NONE,
    COOKIES_ALWAYS, /* the page itself */
    COOKIES_SITE,   /* of the site of the page: other sites get none (third-party cookies) */
    COOKIES_ORIGIN  /* of the origin of the page only */
};

#define REDIRECT_LIMIT 10u
#define COOKIE_HEADER_CAPACITY 8192u

static struct
{
    char url[ADDRESS_CAPACITY + 1];
    char method[12];
    char *headers; /* heap: lines of the request itself, "Name: value\r\n" each */
    uint8_t *body; /* heap */
    uint32_t body_size;
    uint8_t cookies;
    uint8_t redirects;
    bool manual; /* redirects come to the page as they are */
    uint32_t shm;
} outgoing;

static int64_t clock_seconds(void);
static void loader_failed(const char *problem);

/* A POST that navigate sends instead of a GET */
static struct
{
    uint8_t *body; /* heap */
    uint32_t size;
    char type[96];
} form_post;

static bool same_origin_url(const http_url_t *a, const http_url_t *b)
{
    return a->secure == b->secure && a->port == b->port && text_same_nocase(a->host, b->host);
}

static bool one_of(const char *set, char c)
{
    for (; *set; ++set)
        if (*set == c)
            return true;
    return false;
}

/* Frames keep no cookies: the window of its own does, and they ask it. */

/* Sends a request to the embedder and waits for its answer of the same type, keeping what else
   comes for later. */
static void arrived_meanwhile(const uint8_t *data, uint32_t size, uint32_t sender);
static bool script_service(void *data);

static bool embedder_ask(uint32_t type, uint32_t value, const char *text, uint32_t size, char *out,
                         uint32_t capacity)
{
    out[0] = '\0';
    if (!frame_send(embedder, type, gui_window(), value, text, size))
        return false;
    uint32_t until = now_ms() + 5000u;
    static uint8_t message[MSG_SIZE_LIMIT];
    for (;;)
    {
        int32_t left = (int32_t)(until - now_ms());
        uint32_t sender = 0;
        int32_t got = left > 0 ? app_api->msg_receive(message, sizeof(message), &sender,
                                                      (uint32_t)left)
                               : 0;
        if (got <= 0)
            return false;
        const frame_message_t *m = (const frame_message_t *)message;
        if (sender == embedder && got >= 20 && m->type == FRAME_RELEASE)
        {
            frame_released(m->value);
            continue;
        }
        if (sender == embedder && got >= 20 && m->type == type)
        {
            uint32_t length = 0;
            char *answer = frame_text(sender, message, (uint32_t)got, &length);
            if (answer)
                text_copy(out, answer, capacity);
            heap_free(answer);
            return answer != 0;
        }
        arrived_meanwhile(message, (uint32_t)got, sender);
    }
}

static void cookie_address(const char *host, const char *path, bool secure, char *out,
                           uint32_t capacity)
{
    if (text_length(host) + text_length(path) + 10 > capacity)
    {
        out[0] = '\0';
        return;
    }
    text_append(text_append(text_append(out, secure ? "https://" : "http://"), host),
                path[0] == '/' ? path : "/");
}

static void jar_header(const char *host, const char *path, bool secure, bool http, char *out,
                       uint32_t capacity)
{
    if (!frame_mode)
    {
        cookie_header(host, path, secure, http, clock_seconds(), out, capacity);
        return;
    }
    char url[ADDRESS_CAPACITY + 1];
    cookie_address(host, path, secure, url, sizeof(url));
    if (!url[0] || !embedder_ask(FRAME_COOKIES, http, url, text_length(url), out, capacity))
        out[0] = '\0';
}

static void jar_set(const char *host, const char *path, bool secure, const char *line, bool http)
{
    if (!frame_mode)
    {
        cookie_set(host, path, secure, line, http, clock_seconds());
        return;
    }
    static char text[ADDRESS_CAPACITY + 4300];
    cookie_address(host, path, secure, text, ADDRESS_CAPACITY + 1);
    uint32_t at = text_length(text);
    if (!at || at + 1 + text_length(line) >= sizeof(text))
        return;
    text_copy(text + at + 1, line, sizeof(text) - at - 1);
    (void)frame_send(embedder, FRAME_SET_COOKIE, gui_window(), http, text,
                     at + 1 + text_length(line));
}

static bool cookies_allowed(const http_url_t *url)
{
    switch (outgoing.cookies)
    {
    case COOKIES_ALWAYS:
        return true;
    case COOKIES_SITE:
        return page_web && same_site(url->host, base.host);
    case COOKIES_ORIGIN:
        return page_web && same_origin_url(url, &base);
    default:
        return false;
    }
}

static void outgoing_release(void)
{
    if (outgoing.shm)
        (void)app_api->shm_unmap(outgoing.shm);
    outgoing.shm = 0;
}

/* Sends outgoing to the loader, with the cookies of its address */
/* For developers: with /System/JSLOG.TXT on the disk the browser writes the messages of the
   scripts and the times of its requests to the log (the serial line) */
static bool dev_log_on(void)
{
    static int wanted = -1;
    if (wanted < 0)
    {
        fat32_entry_t entry;
        wanted = app_api->stat("/System/JSLOG.TXT", &entry) == FAT32_OK;
    }
    return wanted;
}

static void dev_log(const char *what, const char *text, uint32_t number)
{
    if (!dev_log_on())
        return;
    static char line[300];
    char *p = text_append_number(text_append(line, "["), app_api->milliseconds());
    p = text_append(text_append(text_append(p, frame_mode ? "]f " : "] "), what), " ");
    p = text_append_number(p, number);
    p = text_append(p, " ");
    uint32_t i = 0;
    while (text && text[i] && i < 200)
        *p++ = text[i++];
    *p++ = '\n';
    *p = '\0';
    app_api->print(line);
}

static bool send_hop(uint8_t why)
{
    dev_log("NET>", outgoing.url, why);
    outgoing_release();
    if (!loader_start())
        return false;
    http_url_t url;
    static char cookie[COOKIE_HEADER_CAPACITY];
    cookie[0] = '\0';
    if (http_parse_url(outgoing.url, &url) && cookies_allowed(&url))
        jar_header(url.host, url.path, url.secure, true, cookie, sizeof(cookie));
    uint32_t own = outgoing.headers ? text_length(outgoing.headers) : 0;
    uint32_t cookie_length = text_length(cookie);
    static loader_get_t message;
    message.kind = LOADER_GET;
    message.id = next_request++;
    message.shm = 0;
    uint32_t url_length = text_length(outgoing.url);
    uint32_t url_size = url_length > MESSAGE_URL_CAPACITY ? url_length : 0;
    text_copy(message.url, url_size ? "" : outgoing.url, sizeof(message.url));
    if (!text_same(outgoing.method, "GET") || own || cookie_length || outgoing.body_size || url_size)
    {
        uint32_t method_size = text_length(outgoing.method);
        uint32_t headers_size = own + (cookie_length ? cookie_length + 10 : 0);
        uint32_t size = (uint32_t)sizeof(loader_extra_t) + method_size + headers_size + 2 +
                        outgoing.body_size + url_size + 1;
        uintptr_t address = 0;
        int32_t id = app_api->shm_create(size, loader_pid, &address);
        if (id <= 0 || !address)
            return false;
        loader_extra_t *extra = (loader_extra_t *)address;
        extra->method_size = method_size;
        extra->headers_size = headers_size;
        extra->body_size = outgoing.body_size;
        extra->url_size = url_size;
        char *p = (char *)(extra + 1);
        memcpy(p, outgoing.method, method_size + 1);
        p += method_size + 1;
        if (own)
            memcpy(p, outgoing.headers, own);
        p += own;
        if (cookie_length)
        {
            p = text_append(text_append(text_append(p, "Cookie: "), cookie), "\r\n");
        }
        *p++ = '\0';
        if (outgoing.body_size)
            memcpy(p, outgoing.body, outgoing.body_size);
        p += outgoing.body_size;
        memcpy(p, outgoing.url, url_size);
        p[url_size] = '\0';
        outgoing.shm = (uint32_t)id;
        message.shm = (uint32_t)id;
    }
    if (app_api->msg_send(loader_pid, &message, 12 + text_length(message.url) + 1) < 0)
    {
        outgoing_release();
        return false;
    }
    loader_request = message.id;
    request_time = now_ms();
    waiting = why;
    return true;
}

/* A request with a method, header lines and a body of the heap, which it takes over */
static bool request_with(const char *url, uint8_t why, const char *method, char *headers,
                         uint8_t *body, uint32_t body_size, uint8_t cookies)
{
    heap_free(outgoing.headers);
    heap_free(outgoing.body);
    text_copy(outgoing.url, url, sizeof(outgoing.url));
    text_copy(outgoing.method, method, sizeof(outgoing.method));
    outgoing.headers = headers;
    outgoing.body = body;
    outgoing.body_size = body ? body_size : 0;
    outgoing.cookies = cookies;
    outgoing.redirects = 0;
    outgoing.manual = false;
    return send_hop(why);
}

static bool request(const char *url, uint8_t why)
{
    return request_with(url, why, "GET", 0, 0, 0, why == WAIT_PAGE ? COOKIES_ALWAYS : COOKIES_SITE);
}

/* Takes the header lines with the name out of a heap text of them */
static void drop_header(char *headers, const char *name)
{
    if (!headers)
        return;
    uint32_t length = text_length(name);
    char *out = headers;
    for (char *line = headers; *line;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        if (*end)
            ++end;
        bool drop = same_nocase(line, length, name) && line[length] == ':';
        if (!drop)
        {
            memmove(out, line, (uint32_t)(end - line));
            out += end - line;
        }
        line = end;
    }
    *out = '\0';
}

/* Each header of the name in the header lines of an answer */
static bool answer_header(const char *headers, uint32_t size, const char *name, uint32_t *at,
                          char *value, uint32_t capacity)
{
    http_response_t response = {0};
    response.headers = (char *)headers;
    response.headers_size = size;
    return http_header_next(&response, name, at, value, capacity);
}

static void keep_cookies(const http_url_t *url, const char *headers, uint32_t size)
{
    static char line[4200];
    uint32_t at = 0;
    while (answer_header(headers, size, "Set-Cookie", &at, line, sizeof(line)))
        jar_set(url->host, url->path, url->secure, line, true);
}

/* A redirect answer: true when the next request went out, or when the request failed */
static bool redirected(uint32_t status, const char *headers, uint32_t size)
{
    if ((status != 301 && status != 302 && status != 303 && status != 307 && status != 308) ||
        outgoing.manual)
        return false;
    static char location[ADDRESS_CAPACITY + 1];
    http_url_t from, next;
    uint32_t at = 0;
    if (!answer_header(headers, size, "Location", &at, location, sizeof(location)) ||
        !http_parse_url(outgoing.url, &from) || !http_join_url(&from, location, &next))
        return false;
    uint8_t why = waiting;
    waiting = WAIT_NONE;
    loader_request = 0;
    if (++outgoing.redirects > REDIRECT_LIMIT)
    {
        waiting = why;
        loader_failed(http_error(HTTP_REDIRECTS));
        return true;
    }
    if (status == 303 || ((status == 301 || status == 302) && text_same(outgoing.method, "POST")))
    {
        if (!text_same(outgoing.method, "HEAD"))
            text_copy(outgoing.method, "GET", sizeof(outgoing.method));
        heap_free(outgoing.body);
        outgoing.body = 0;
        outgoing.body_size = 0;
        drop_header(outgoing.headers, "content-type");
    }
    http_format_url(&next, outgoing.url, sizeof(outgoing.url));
    if (why == WAIT_PAGE)
        text_copy(requested, outgoing.url, sizeof(requested));
    if (!send_hop(why))
    {
        waiting = why;
        loader_failed("The browser could not start its loader.");
    }
    return true;
}

/* Style sheets */

static bool token_in(const char *list, const char *word)
{
    uint32_t length = text_length(word);
    for (const char *p = list; *p;)
    {
        while (*p && is_space(*p))
            ++p;
        const char *start = p;
        while (*p && !is_space(*p))
            ++p;
        if ((uint32_t)(p - start) == length && same_nocase(start, length, word))
            return true;
    }
    return false;
}

static const char *skip_css_blank(const char *p, const char *end)
{
    for (;;)
    {
        while (p < end && is_space(*p))
            ++p;
        if (p + 1 < end && p[0] == '/' && p[1] == '*')
        {
            p += 2;
            while (p + 1 < end && !(p[0] == '*' && p[1] == '/'))
                ++p;
            p = p + 1 < end ? p + 2 : end;
        }
        else
            return p;
    }
}

/* The next @import of the rules at the start of a sheet: its address is copied to url, and
   the place after the rule comes back; 0 when the imports are over. */
static const char *next_import(const char *p, const char *end, char *url, uint32_t capacity)
{
    for (;;)
    {
        p = skip_css_blank(p, end);
        if (end - p >= 8 && same_nocase(p, 8, "@charset"))
        {
            while (p < end && *p != ';')
                ++p;
            p = p < end ? p + 1 : end;
            continue;
        }
        if (end - p < 7 || !same_nocase(p, 7, "@import"))
            return 0;
        p = skip_css_blank(p + 7, end);
        if (end - p >= 4 && same_nocase(p, 4, "url("))
            p = skip_css_blank(p + 4, end);
        char quote = p < end && (*p == '"' || *p == '\'') ? *p++ : 0;
        uint32_t used = 0;
        while (p < end && (quote ? *p != quote : !is_space(*p) && *p != ')' && *p != ';'))
        {
            if (used + 1 < capacity)
                url[used++] = *p;
            ++p;
        }
        url[used] = '\0';
        while (p < end && *p != ';')
            ++p;
        return p < end ? p + 1 : end;
    }
}

/* Adds a sheet before index at; false when the list is full. */
static bool sheet_insert(unsigned at, const char *url, const char *media)
{
    if (sheet_count == SHEET_LIMIT)
        return false;
    memmove(&sheets[at + 1], &sheets[at], (sheet_count - at) * sizeof(sheet_t));
    ++sheet_count;
    sheets[at] = (sheet_t){.url = url, .media = media};
    return true;
}

/* A sheet's text for the cascade: its media list, when it has one, goes around it as @media. */
static void sheet_set(sheet_t *sheet, const char *text, uint32_t size)
{
    const char *media = sheet->media;
    if (media && *media && !token_in(media, "all") && !token_in(media, "screen"))
    {
        uint32_t media_size = text_length(media);
        char *wrapped = page_alloc(size + media_size + 12);
        if (wrapped)
        {
            char *p = text_append(text_append(wrapped, "@media "), media);
            *p++ = '{';
            memcpy(p, text, size);
            p[size] = '}';
            p[size + 1] = '\0';
            sheet->text = wrapped;
            sheet->size = (uint32_t)(p - wrapped) + size + 1;
            sheet->wrap = (uint16_t)(p - wrapped);
            return;
        }
    }
    sheet->text = page_text(text, size);
    sheet->size = sheet->text ? size : 0;
    sheet->wrap = 0;
}

/* Rules scripts put into the sheet of a style element (insertRule, deleteRule): the whole text
   of the sheet, used while the element's own text stays as it was then. */
typedef struct
{
    const node_t *node;
    const char *text;
    uint32_t size;
    uint32_t sum, raw_size; /* of the element's own text */
    uint32_t serial;
} sheet_override_t;

static sheet_override_t overrides[SHEET_LIMIT];
static unsigned override_count;
static uint32_t override_serial;

static uint32_t style_sum(const node_t *node, uint32_t *size);

static const sheet_override_t *override_of(const node_t *node, uint32_t sum, uint32_t size)
{
    for (unsigned i = 0; i < override_count; ++i)
        if (overrides[i].node == node)
            return overrides[i].sum == sum && overrides[i].raw_size == size ? &overrides[i] : 0;
    return 0;
}

/* The text of a style element for the sheets, and a checksum that changes with it */
static char *style_text(const node_t *node, uint32_t *size, uint32_t *sum, uint32_t *raw_size)
{
    *sum = style_sum(node, raw_size);
    const sheet_override_t *o = override_of(node, *sum, *raw_size);
    if (o)
    {
        *sum ^= o->serial * 2654435761u;
        *size = o->size;
        return (char *)o->text;
    }
    char *text = page_alloc(*raw_size + 1);
    if (!text)
        return 0;
    uint32_t used = 0;
    for (const node_t *child = node->first; child; child = child->next)
        if (child->type == NODE_TEXT)
        {
            memcpy(text + used, child->text, child->length);
            used += child->length;
        }
    *size = used;
    return text;
}

void browser_sheet_override(const node_t *node, const char *text, uint32_t size)
{
    unsigned i = 0;
    while (i < override_count && overrides[i].node != node)
        ++i;
    if (i == SHEET_LIMIT)
        return;
    char *copy = page_text(text, size);
    if (!copy)
        return;
    sheet_override_t *o = &overrides[i];
    if (i == override_count)
        ++override_count;
    o->node = node;
    o->text = copy;
    o->size = size;
    o->sum = style_sum(node, &o->raw_size);
    o->serial = ++override_serial;
    browser_dom_changed();
}

/* Sheets of scripts by their numbers, their texts in page memory */
typedef struct
{
    uint32_t id;
    const char *text;
    uint32_t size;
} constructed_t;
static constructed_t *constructed; /* heap */
static uint32_t constructed_count, constructed_capacity;

/* The sheets the document (root 0) and shadow roots adopted */
#define ADOPT_LIMIT 32u
typedef struct
{
    const node_t *root;
    uint32_t count;
    uint32_t ids[ADOPT_LIMIT];
} adopting_t;
static adopting_t *adopting; /* heap */
static uint32_t adopting_count, adopting_capacity;

static const constructed_t *constructed_of(uint32_t id)
{
    for (uint32_t i = 0; i < constructed_count; ++i)
        if (constructed[i].id == id)
            return &constructed[i];
    return 0;
}

void browser_constructed_sheet(uint32_t id, const char *text, uint32_t size)
{
    constructed_t *c = (constructed_t *)constructed_of(id);
    bool same = c && c->size == size;
    for (uint32_t i = 0; same && i < size; ++i)
        same = c->text[i] == text[i];
    if (same)
        return; /* the same text keeps its copy, so scopes stay as they were */
    if (!c)
    {
        if (constructed_count == constructed_capacity)
        {
            uint32_t capacity = constructed_capacity ? constructed_capacity * 2 : 64;
            constructed_t *larger = heap_resize(constructed, capacity * sizeof(constructed_t));
            if (!larger)
                return;
            constructed = larger;
            constructed_capacity = capacity;
        }
        c = &constructed[constructed_count++];
        c->id = id;
    }
    c->text = size ? page_text(text, size) : 0;
    c->size = c->text ? size : 0;
    browser_dom_changed();
}

static const adopting_t *adopted_by(const node_t *root)
{
    for (uint32_t i = 0; i < adopting_count; ++i)
        if (adopting[i].root == root)
            return &adopting[i];
    return 0;
}

void browser_adopt(const node_t *root, const uint32_t *ids, uint32_t count)
{
    adopting_t *a = (adopting_t *)adopted_by(root);
    if (!a && !count)
        return;
    if (!a)
    {
        if (adopting_count == adopting_capacity)
        {
            uint32_t capacity = adopting_capacity ? adopting_capacity * 2 : 64;
            adopting_t *larger = heap_resize(adopting, capacity * sizeof(adopting_t));
            if (!larger)
                return;
            adopting = larger;
            adopting_capacity = capacity;
        }
        a = &adopting[adopting_count++];
        a->root = root;
    }
    a->count = count < ADOPT_LIMIT ? count : ADOPT_LIMIT;
    memcpy(a->ids, ids, a->count * sizeof(uint32_t));
    if (!a->count)
        *a = adopting[--adopting_count];
    browser_dom_changed();
}

/* Scopes: the sheets of the trees of shadow roots, in the order the cascade reads them. A
   scope is made once for the sheets it has and stays until the page goes, so that the many
   shadow roots of one kind of element share its rules, parsed once. */
#define SCOPE_MEMBERS 24u
typedef struct
{
    uint32_t count;
    const char *text[SCOPE_MEMBERS];
    uint32_t size[SCOPE_MEMBERS];
    const char *base[SCOPE_MEMBERS];
} scope_t;
static scope_t *scopes; /* heap */
static uint32_t scope_total, scope_parsed, scope_capacity;

/* The texts of style elements of shadow trees, so that the same text is one copy */
#define SHADOW_TEXT_LIMIT 512u
typedef struct
{
    uint32_t sum, raw;
    const char *media;
    const char *text;
    uint32_t size;
} shadow_text_t;
static shadow_text_t shadow_texts[SHADOW_TEXT_LIMIT];
static unsigned shadow_text_count, shadow_text_next;

static void scopes_forget(void)
{
    heap_free(scopes);
    scopes = 0;
    scope_total = scope_parsed = scope_capacity = 0;
    shadow_text_count = shadow_text_next = 0;
}

static uint32_t style_sum(const node_t *node, uint32_t *size);
static char *style_text(const node_t *node, uint32_t *size, uint32_t *sum, uint32_t *raw_size);

static const char *shadow_style(const node_t *node, uint32_t *size)
{
    uint32_t raw, sum = style_sum(node, &raw);
    const sheet_override_t *o = override_of(node, sum, raw);
    if (o)
    {
        *size = o->size;
        return o->text;
    }
    const char *media = node_attribute(node, atom_lower("media", 5));
    for (unsigned i = 0; i < shadow_text_count; ++i)
    {
        const shadow_text_t *t = &shadow_texts[i];
        if (t->sum == sum && t->raw == raw && text_same(t->media ? t->media : "", media ? media : ""))
        {
            *size = t->size;
            return t->text;
        }
    }
    uint32_t used, sum_again, raw_again;
    char *text = style_text(node, &used, &sum_again, &raw_again);
    if (!text)
        return 0;
    sheet_t sheet = {.media = media};
    sheet_set(&sheet, text, used);
    unsigned at = shadow_text_count < SHADOW_TEXT_LIMIT ? shadow_text_count++
                                                        : shadow_text_next++ % SHADOW_TEXT_LIMIT;
    shadow_texts[at] = (shadow_text_t){sum, raw, media, sheet.text, sheet.size};
    *size = sheet.size;
    return sheet.text;
}

static void scope_add(scope_t *s, const char *text, uint32_t size, const char *base)
{
    if (text && size && s->count < SCOPE_MEMBERS)
    {
        s->text[s->count] = text;
        s->size[s->count] = size;
        s->base[s->count] = base;
        ++s->count;
    }
}

static uint16_t scope_for(const scope_t *want)
{
    if (!want->count)
        return SCOPE_NONE;
    for (uint32_t i = 0; i < scope_total; ++i)
    {
        const scope_t *s = &scopes[i];
        bool same = s->count == want->count;
        for (uint32_t k = 0; k < s->count && same; ++k)
            same = s->text[k] == want->text[k] && s->size[k] == want->size[k] &&
                   s->base[k] == want->base[k];
        if (same)
            return (uint16_t)(i + 1);
    }
    if (scope_total + 1 >= SCOPE_NONE)
        return SCOPE_NONE;
    if (scope_total == scope_capacity)
    {
        uint32_t capacity = scope_capacity ? scope_capacity * 2 : 32;
        scope_t *larger = heap_resize(scopes, capacity * sizeof(scope_t));
        if (!larger)
            return SCOPE_NONE;
        scopes = larger;
        scope_capacity = capacity;
    }
    scopes[scope_total++] = *want;
    return (uint16_t)scope_total;
}

static node_t *next_inside(node_t *node, const node_t *top);

static node_t *after_inside(node_t *node, const node_t *top)
{
    while (node != top && !node->next)
        node = node->parent;
    return node == top ? 0 : node->next;
}

/* Every shadow root of the page gets the scope of the sheets of its tree */
static void assign_scopes(void)
{
    for (node_t *root = document; root; root = node_walk_next(root, 0))
    {
        if (!node_is_shadow_root(root))
            continue;
        scope_t want;
        want.count = 0;
        for (node_t *m = root->first; m;)
        {
            bool skip = false;
            if (m->type == NODE_ELEMENT && !m->foreign && m->tag == TAG_TEMPLATE)
                skip = true;
            else if (m->type == NODE_ELEMENT && !m->foreign && m->tag == TAG_STYLE)
            {
                skip = true;
                uint32_t size = 0;
                const char *text = shadow_style(m, &size);
                scope_add(&want, text, size, 0);
            }
            else if (m->type == NODE_ELEMENT && !m->foreign && m->tag == TAG_LINK)
                for (unsigned i = 0; i < sheet_count; ++i)
                    if (sheets[i].node == m && sheets[i].text)
                        scope_add(&want, sheets[i].text, sheets[i].size, sheets[i].url);
            m = skip ? after_inside(m, root) : next_inside(m, root);
        }
        const adopting_t *a = adopted_by(root);
        for (uint32_t k = 0; a && k < a->count; ++k)
        {
            const constructed_t *c = constructed_of(a->ids[k]);
            if (c)
                scope_add(&want, c->text, c->size, 0);
        }
        root->scope = scope_for(&want);
    }
}

static void adopted_forget(void)
{
    heap_free(constructed);
    heap_free(adopting);
    constructed = 0;
    adopting = 0;
    constructed_count = constructed_capacity = adopting_count = adopting_capacity = 0;
}

/* The text of a sheet for the CSSOM: of a link element as it came, or what scripts put into a
   style element; 0 otherwise */
const char *browser_sheet_source(const node_t *node, uint32_t *size)
{
    if (node->tag == TAG_STYLE)
    {
        uint32_t raw, sum = style_sum(node, &raw);
        const sheet_override_t *o = override_of(node, sum, raw);
        if (!o)
            return 0;
        *size = o->size;
        return o->text;
    }
    for (unsigned i = 0; i < sheet_count; ++i)
        if (sheets[i].node == node && sheets[i].url && !sheets[i].imported && sheets[i].text)
        {
            *size = sheets[i].size - sheets[i].wrap - (sheets[i].wrap ? 1u : 0u);
            return sheets[i].text + sheets[i].wrap;
        }
    return 0;
}

/* A checksum of the text of a style element */
static uint32_t style_sum(const node_t *node, uint32_t *size)
{
    uint32_t sum = 2166136261u, total = 0;
    for (const node_t *child = node->first; child; child = child->next)
        if (child->type == NODE_TEXT)
        {
            for (uint32_t i = 0; i < child->length; ++i)
                sum = (sum ^ (uint8_t)child->text[i]) * 16777619u;
            total += child->length;
        }
    *size = total;
    return sum;
}

/* The sheets of the page in document order: <style> elements and <link rel=stylesheet>. */
static void collect_sheets(void)
{
    const char *rel = atom_lower("rel", 3), *href = atom_lower("href", 4),
               *media = atom_lower("media", 5);
    const char *disabled = atom_lower("disabled", 8);
    for (node_t *node = document; node;)
    {
        bool skip = false;
        bool shadow = node_tree_host(node) != 0;
        if (node->type == NODE_ELEMENT && !node->foreign &&
            (node->tag == TAG_TEMPLATE || (node->tag == TAG_STYLE && shadow)))
            skip = true; /* inert, or read by the scope of its shadow tree */
        else if (node->type == NODE_ELEMENT && node->tag == TAG_STYLE && !node->foreign &&
                 sheet_count < SHEET_LIMIT)
        {
            uint32_t used, sum, raw;
            char *text = style_text(node, &used, &sum, &raw);
            if (text)
            {
                sheet_t *sheet = &sheets[sheet_count++];
                *sheet = (sheet_t){.node = node, .media = node_attribute(node, media)};
                sheet_set(sheet, text, used);
                sheet->sum = sum;
                sheet->raw_size = raw;
            }
            skip = true;
        }
        else if (node->type == NODE_ELEMENT && node->tag == TAG_LINK)
        {
            const char *relation = node_attribute(node, rel);
            const char *target = node_attribute(node, href);
            if (relation && target && *target && token_in(relation, "stylesheet") &&
                !token_in(relation, "alternate") && !node_attribute(node, disabled))
            {
                char *url = resolved_copy(target);
                if (url && sheet_insert(sheet_count, url, node_attribute(node, media)))
                {
                    sheets[sheet_count - 1].wanted = true;
                    sheets[sheet_count - 1].node = node;
                    sheets[sheet_count - 1].shadow = shadow;
                }
            }
        }
        node = skip ? node_walk_after(node, 0) : node_walk_next(node, 0);
    }
}

/* Imports of a sheet that just came go before it, resolved against its address. */
static void sheet_imports(unsigned index, const char *sheet_url)
{
    sheet_t *sheet = &sheets[index];
    const char *p = sheet->text, *end = sheet->text + sheet->size;
    if (sheet->media && *sheet->media && !token_in(sheet->media, "all") &&
        !token_in(sheet->media, "screen"))
        return; /* wrapped in @media: imports there do not count */
    char url[ADDRESS_CAPACITY + 1];
    unsigned at = index;
    http_url_t sheet_base;
    bool web = web_address(sheet_url) && http_parse_url(sheet_url, &sheet_base);
    while ((p = next_import(p, end, url, sizeof(url))) != 0)
    {
        char *full = 0;
        if (!url[0])
            continue;
        if (web)
        {
            http_url_t target;
            if (!http_join_url(&sheet_base, url, &target))
                continue;
            static char text[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
            http_format_url(&target, text, sizeof(text));
            if (text_length(text) > ADDRESS_CAPACITY)
                continue;
            full = page_text(text, text_length(text));
        }
        else
            full = resolved_copy(url);
        if (!full)
            continue;
        node_t *owner = sheets[at].node;
        if (!sheet_insert(at, full, 0))
            break;
        sheets[at].node = owner;
        sheets[at].wanted = true;
        sheets[at].imported = true;
        ++at;
    }
}

/* Scripts */

static void finish_page(void);
static void run_scripts(void);
static bool script_done(void);
static const char *dom_address(void);

/* A path of the disk as a file: address */
static const char *dom_address_of(const char *path)
{
    static char text[ADDRESS_CAPACITY + 8];
    text_append(text_append(text, "file://"), path);
    return text;
}
static bool dynamic_next(void);
static void page_work(bool now);
static void posted_clear(void);
static bool page_event(node_t *target, const char *type, int x, int y, uint8_t kind);
static bool page_key(uint8_t key, uint8_t mods);
static bool view_key_default(uint8_t key, uint8_t mods);
static void focus_moved(node_t *from, node_t *to);
static void control_changed(node_t *node);
static void user_submit(node_t *form, node_t *submitter);
static void run_address(const char *source);
static bool in_document(const node_t *node);
static uint32_t value_sum(const char *text);

static void console_clear(void)
{
    for (uint32_t i = 0; i < console_count; ++i)
        heap_free(console_lines[i].text);
    console_count = 0;
}

/* A message for about:console; errors are counted for the status line */
static void console_add(int level, const char *text, uint32_t length)
{
    if (level == 3)
        ++script_errors;
    if (dev_log_on())
    {
        /* the kernel prints a short text at a time: long messages go in pieces */
        uint32_t shown = length < 4 * CONSOLE_TEXT ? length : 4 * CONSOLE_TEXT, at = 0;
        bool first = true;
        do
        {
            uint32_t piece = shown - at > 180 ? 180 : shown - at;
            while (piece && at + piece < shown && ((uint8_t)text[at + piece] & 0xC0u) == 0x80u)
                --piece;
            char line[220];
            char *p = text_append(line, first ? (level == 3 ? "JS error" : "JS") : "JS+ ");
            if (first)
                p = text_append(text_append(text_append_number(text_append(p, frame_mode ? " f(" : " ("),
                                                               app_api->milliseconds()), ")"), ": ");
            memcpy(p, text + at, piece);
            p[piece] = '\n';
            p[piece + 1] = '\0';
            app_api->print(line);
            at += piece;
            first = false;
        } while (at < shown);
    }
    if (console_count == CONSOLE_LIMIT)
    {
        heap_free(console_lines[0].text);
        memmove(console_lines, console_lines + 1, (CONSOLE_LIMIT - 1) * sizeof(console_lines[0]));
        --console_count;
    }
    if (length > CONSOLE_TEXT)
    {
        length = CONSOLE_TEXT;
        while (length && ((uint8_t)text[length] & 0xC0u) == 0x80u)
            --length; /* not inside a character */
    }
    char *copy = heap_alloc(length + 1);
    if (!copy)
        return;
    memcpy(copy, text, length);
    copy[length] = '\0';
    console_lines[console_count++] = (console_line_t){copy, (uint8_t)level};
    if (frame_mode)
    {
        /* The messages of frames show in the console of the page, after the frame's host. */
        static char line[CONSOLE_TEXT + NET_NAME_CAPACITY + 8];
        char *p = text_append(text_append(text_append(line, "["), page_web ? base.host : "frame"), "] ");
        memcpy(p, copy, length + 1);
        (void)frame_send(embedder, FRAME_CONSOLE, gui_window(), (uint32_t)level, line,
                         (uint32_t)(p - line) + length);
    }
}

static void script_print(void *data, int level, const char *utf8, uint32_t length)
{
    (void)data;
    console_add(level, utf8, length);
}

static uint32_t script_clock(void *data)
{
    (void)data;
    return now_ms();
}

/* Days from 1970-01-01 to a day of the Gregorian calendar */
static int32_t days_from_civil(int32_t year, uint32_t month, uint32_t day)
{
    year -= month <= 2;
    int32_t era = (year >= 0 ? year : year - 399) / 400;
    uint32_t of_era = (uint32_t)(year - era * 400);
    uint32_t of_year = (153u * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    return era * 146097 + (int32_t)(of_era * 365 + of_era / 4 - of_era / 100 + of_year) - 719468;
}

/* Date.now(): the clock of the system keeps local time, which scripts see as UTC. The clock
   chip has whole seconds, so the milliseconds run on from the first reading. */
static int64_t script_date(void *data)
{
    (void)data;
    static int64_t base;
    static uint32_t base_ms;
    static bool known;
    if (!known)
    {
        rtc_time_t t;
        if (!app_api->rtc_read(&t) || t.month < 1 || t.month > 12)
            return 0;
        int64_t days = days_from_civil(t.year, t.month, t.day);
        base = ((days * 24 + t.hour) * 60 + t.minute) * 60000 + t.second * 1000;
        base_ms = now_ms();
        known = true;
    }
    return base + (int64_t)(now_ms() - base_ms);
}

/* The minutes local time adds to UTC: the time zone of the system (Setup, Region), with its
   summer time */
static int32_t script_offset(void *data, int64_t utc_ms)
{
    (void)data;
    return region_zone_offset_at(region()->zone, utc_ms);
}

/* Seconds since 1970 by the clock of the system, for cookies */
static int64_t clock_seconds(void)
{
    static int64_t base;
    static uint32_t base_ms;
    static bool known;
    if (!known)
    {
        rtc_time_t t;
        if (!app_api->rtc_read(&t) || t.month < 1 || t.month > 12)
            return 0;
        int64_t days = days_from_civil(t.year, t.month, t.day);
        base = ((days * 24 + t.hour) * 60 + t.minute) * 60 + t.second;
        base_ms = now_ms();
        known = true;
    }
    return base + (now_ms() - base_ms) / 1000u;
}

/* The engine of the page, made for its first script */
static bool script_engine(void)
{
    if (page_js)
        return true;
    if (!unicode_table)
        unicode_table = read_whole(WEB_FOLDER "UNICODE.DAT", &unicode_size, 1u << 20);
    js_host_t host = {0, script_print, script_clock, script_date, script_offset, script_service};
    /* A Worker runs as long as it needs, as in other browsers (proof-of-work pages count for a
       minute and more): it draws nothing, and its page ends its process with kill */
    /* Big pages get more when the machine has it */
    uint32_t memory = SCRIPT_MEMORY;
    system_stats_t stats = {0};
    if (app_api->system_stats(&stats) && stats.free_kib / 2u > memory / 1024u)
        memory = stats.free_kib / 2u >= SCRIPT_MEMORY_MOST / 1024u ? SCRIPT_MEMORY_MOST
                                                                   : stats.free_kib / 2u * 1024u;
    dev_log("JSMEM free KiB", 0, stats.free_kib);
    dev_log("JSMEM limit KiB", 0, memory / 1024u);
    page_js = js_new(&host, memory, browser_is_worker() ? 0 : SCRIPT_TIME_MS);
    if (!page_js)
        return false;
    if (unicode_table)
        js_set_unicode(page_js, unicode_table, unicode_size);
    js_dev_stacks(page_js, dev_log_on());
    if (!dom_source)
        dom_source = (char *)read_whole(WEB_FOLDER "DOM.JS", &dom_source_size, 1u << 20);
    page_dom = dom_source && document && dom_start(page_js, document, dom_source, dom_source_size);
    if (!page_dom)
    {
        static const char problem[] = "The DOM of the page could not start: scripts see no "
                                      "document.";
        console_add(2, problem, sizeof(problem) - 1);
    }
    return true;
}

/* With the developer log, a run of scripts that took long tells where its time went */
static void profile_line(void *data, uint32_t hits, uint32_t total, const char *text)
{
    (void)data;
    char line[180];
    char *p = text_append_number(line, total ? hits * 100u / total : 0);
    p = text_append(p, "% ");
    text_copy(p, text, sizeof(line) - (uint32_t)(p - line));
    dev_log("PROFILE", line, hits);
}

static void profile_start(void)
{
    if (page_js && dev_log_on())
        js_profile(page_js, true);
}

static void profile_end(uint32_t started)
{
    if (!page_js || !dev_log_on())
        return;
    if (app_api->milliseconds() - started >= 2000u)
        js_profile_report(page_js, profile_line, 0, 12);
    js_profile(page_js, false);
}

static void run_script(node_t *node, const char *text, uint32_t size, const char *name)
{
    if (!script_engine())
    {
        static const char problem[] = "Not enough memory for the scripts of the page.";
        console_add(3, problem, sizeof(problem) - 1);
        return;
    }
    uint32_t started = app_api->milliseconds();
    if (page_dom)
    {
        profile_start();
        dom_run_script(node, text, size, name);
        dev_log("JSRUN ms", name, app_api->milliseconds() - started);
        profile_end(started);
    }
    else
    {
        char error[512];
        if (!js_run(page_js, text, size, name, 1, error, sizeof(error)))
            console_add(3, error, text_length(error));
    }
}

/* What a script element is: classic scripts have no type or a name of JavaScript, and those
   with nomodule are for browsers without modules */
static int script_kind(const node_t *node)
{
    const char *type = node_attribute(node, atom_lower("type", 4));
    bool classic = !node_attribute(node, atom_lower("nomodule", 8));
    if (!type)
        return classic ? SCRIPT_CLASSIC : SCRIPT_NONE;
    while (*type == ' ' || *type == '\t')
        ++type;
    char name[32];
    uint32_t n = 0;
    while (type[n] && type[n] != ';' && type[n] != ' ' && n + 1 < sizeof(name))
    {
        name[n] = ascii_lower(type[n]);
        ++n;
    }
    name[n] = '\0';
    static const char *const names[] = {"",
                                        "text/javascript",
                                        "application/javascript",
                                        "text/ecmascript",
                                        "application/ecmascript",
                                        "application/x-javascript",
                                        "application/x-ecmascript",
                                        "text/x-javascript",
                                        "text/x-ecmascript",
                                        "text/jscript",
                                        "text/livescript",
                                        "text/javascript1.0",
                                        "text/javascript1.1",
                                        "text/javascript1.2",
                                        "text/javascript1.3",
                                        "text/javascript1.4",
                                        "text/javascript1.5"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (text_same(name, names[i]))
            return classic ? SCRIPT_CLASSIC : SCRIPT_NONE;
    if (text_same(name, "module"))
        return SCRIPT_MODULE;
    if (text_same(name, "importmap"))
        return SCRIPT_IMPORTMAP;
    return SCRIPT_NONE;
}

/* The text of a script element in page memory */
static char *script_text(const node_t *node, uint32_t *size_out)
{
    uint32_t size = 0;
    for (const node_t *child = node->first; child; child = child->next)
        if (child->type == NODE_TEXT)
            size += child->length;
    char *text = page_alloc(size + 1);
    if (!text)
        return 0;
    uint32_t used = 0;
    for (const node_t *child = node->first; child; child = child->next)
        if (child->type == NODE_TEXT)
        {
            memcpy(text + used, child->text, child->length);
            used += child->length;
        }
    text[used] = '\0';
    *size_out = used;
    return text;
}

static void worker_script(void);

/* The scripts of the page in document order; those in template and noscript do not run. */
static void collect_scripts(void)
{
    const char *src = atom_lower("src", 3);
    for (node_t *node = document; node;)
    {
        bool skip = false;
        if (node->type == NODE_ELEMENT && !node->foreign &&
            (node->tag == TAG_TEMPLATE || node->tag == TAG_NOSCRIPT))
            skip = true;
        else if (node->type == NODE_ELEMENT && node->tag == TAG_SCRIPT && !node->foreign)
        {
            skip = true;
            if (!scripts)
                scripts = page_alloc(SCRIPT_LIMIT * (uint32_t)sizeof(script_t));
            const char *target = node_attribute(node, src);
            int kind = script_kind(node);
            if (scripts && script_count < SCRIPT_LIMIT && kind != SCRIPT_NONE)
            {
                script_t *script = &scripts[script_count];
                *script = (script_t){node, 0, 0, 0, false, (uint8_t)kind, false};
                if (kind == SCRIPT_MODULE)
                {
                    script->async = node_attribute(node, atom_lower("async", 5)) != 0;
                    if (target)
                        script->url = page_text(target, text_length(target));
                    else
                        script->text = script_text(node, &script->size);
                    if (script->url || script->text)
                        ++script_count;
                }
                else if (kind == SCRIPT_IMPORTMAP)
                {
                    /* Import maps of other files are not allowed */
                    if (!target && (script->text = script_text(node, &script->size)) != 0)
                        ++script_count;
                }
                else if (target)
                {
                    char *url = *target ? resolved_copy(target) : 0;
                    if (url)
                    {
                        script->url = url;
                        script->wanted = true;
                        ++script_count;
                    }
                }
                else if ((script->text = script_text(node, &script->size)) != 0)
                    ++script_count;
            }
        }
        if (node->first && !skip)
            node = node->first;
        else
        {
            while (node && !node->next)
                node = node->parent;
            if (node)
                node = node->next;
        }
    }
    worker_script();
}

static node_t *next_node(node_t *node);

/* The module scripts go to DOM.JS after the classic ones */
static void start_modules(void)
{
    uint32_t count = 0;
    for (uint32_t i = 0; i < script_count; ++i)
        if (scripts[i].kind == SCRIPT_MODULE)
            ++count;
    if (modules_state || !count || !script_engine() || !page_dom)
        return;
    dom_module_t *list = heap_alloc(count * (uint32_t)sizeof(dom_module_t));
    if (!list)
        return;
    uint32_t n = 0;
    for (uint32_t i = 0; i < script_count; ++i)
        if (scripts[i].kind == SCRIPT_MODULE)
        {
            script_t *script = &scripts[i];
            list[n++] = (dom_module_t){script->node, script->url, script->text, script->size,
                                       script->async};
        }
    modules_state = 1;
    modules_pending = true;
    show_status("Loading modules...");
    dom_run_modules(list, n);
    heap_free(list);
}

void browser_modules_done(bool all)
{
    if (modules_state == 1)
        modules_state = 2;
    if (all)
        modules_pending = false;
}

/* DOMContentLoaded once the module scripts ran */
static bool modules_ready(void)
{
    if (modules_state != 2 || dom_busy())
        return false;
    modules_state = 3;
    dom_document_state(1);
    return true;
}

/* Attributes like onclick, which need the engine without scripts */
static bool has_handlers(void)
{
    for (node_t *node = document; node; node = next_node(node))
        for (const attribute_t *a = node->type == NODE_ELEMENT ? node->attributes : 0; a;
             a = a->next)
            if (a->name[0] == 'o' && a->name[1] == 'n')
                return true;
    return false;
}

/* <video> and <audio> play through DOM.JS, so a page of them without scripts needs it too */
static bool has_media(void)
{
    for (node_t *node = document; node; node = next_node(node))
        if (node->type == NODE_ELEMENT && (node->tag == TAG_VIDEO || node->tag == TAG_AUDIO))
            return true;
    return false;
}

/* Runs the scripts in order, fetching each external one first; then the page is laid out. */
static void run_scripts(void)
{
    while (script_next < script_count)
    {
        script_t *script = &scripts[script_next];
        if (script->kind != SCRIPT_CLASSIC)
        {
            ++script_next;
            if (script->kind == SCRIPT_IMPORTMAP && script_engine() && page_dom)
                dom_import_map(script->text, script->size);
            continue;
        }
        if (script->wanted && web_address(script->url))
        {
            if (request(script->url, WAIT_SCRIPT))
            {
                char text[80];
                char *p = text_append(
                    text_append_number(text_append(text, "Loading script "), script_next + 1),
                    " of ");
                text_append(text_append_number(p, script_count), "...");
                show_status(text);
                return;
            }
            script->wanted = false;
        }
        else if (script->wanted)
        {
            script->wanted = false;
            uint32_t size;
            char *data = (char *)read_whole(script->url, &size, FILE_LIMIT);
            if (data)
            {
                script->text = page_text(data, size);
                script->size = script->text ? size : 0;
                heap_free(data);
            }
        }
        ++script_next;
        if (script->text)
        {
            show_status("Running scripts...");
            run_script(script->node, script->text, script->size,
                       script->url ? script->url : dom_address());
            if (script_done())
                return; /* a script went to another page */
        }
    }
    if (!page_js && settings.scripts && !console_shown && (has_handlers() || has_media()))
        script_engine(); /* for onclick and the like, and for <video> and <audio> */
    start_modules();
    if (page_dom && modules_state == 0)
        dom_document_state(1);
    else
        modules_ready();
    if (script_done())
        return;
    finish_page();
}

static void script_answer(const loader_body_t *body, const uint8_t *data)
{
    script_t *script = &scripts[script_next];
    script->wanted = false;
    if (body->status < 400 && body->body_size)
    {
        script->text = page_text((const char *)data, body->body_size);
        script->size = script->text ? body->body_size : 0;
    }
    run_scripts();
}

/* about:console: the messages of the scripts of the last page */
static void open_console(void);

/* Pages */

/* The next node in shadow-including tree order: shadow trees count as part of the page */
static node_t *next_node(node_t *node)
{
    return node_walk_next(node, 0);
}

/* The node after node in document order inside the element top; 0 at the end of top. */
static node_t *next_inside(node_t *node, const node_t *top)
{
    if (node->first)
        return node->first;
    while (node != top && !node->next)
        node = node->parent;
    return node == top ? 0 : node->next;
}

static void finish_page(void);
static void scroll_to(int32_t x, int32_t y);
static void update_bars(void);
static void collect_images(void);
static void free_images(void);
static bool show_picture(const uint8_t *data, uint32_t size, const char *page_address);

static uint32_t now_ms(void)
{
    return app_api->milliseconds();
}

static void fetch_forget_page(void);

/* Sheets that scripts linked after the page came: fetched between the other work of the
   loader, then the page is laid out again */
static bool sheets_late;

static void reset_page(void)
{
    has_scrolled = false;
    if (page_dom)
        dom_document_state(3); /* pagehide and unload */
    dom_stop();
    frames_clear();
    video_clear();
    frame_load_told = false;
    free_images();
    if (page_js)
        js_free(page_js);
    page_js = 0;
    page_dom = false;
    dom_dirty = false;
    dom_wake = 0;
    load_fired = false;
    script_focus = 0;
    load_count = 0;
    fetch_forget_page();
    pending_kind = 0;
    dialog_count = 0;
    resize_pending = false;
    told_x = told_y = 0;
    scripts = 0;
    script_count = script_next = 0;
    modules_state = 0;
    modules_pending = false;
    anim_reset();
    page_reset();
    document = 0;
    root = 0;
    sheet_count = 0;
    sheets_late = false; /* a page left while its added sheets came: the next one runs its scripts */
    override_count = 0;
    posted_clear();
    adopted_forget();
    scopes_forget();
    focus_node = 0;
    hover_link = 0;
    pressed_node = 0;
    hover_element = active_element = target_element = 0;
    css_set_state(0, 0, 0, 0);
    found = 0;
    layout_width = -1;
    refresh_at = 0;
    title[0] = '\0';
    /* What the old page used goes back to the system, not only to this heap */
    heap_give_back();
}

/* Text for the window title and dialogs: the desktop draws UTF-8, so whole characters are
   copied and control characters become spaces. */
static void title_text(const char *text, char *out, uint32_t capacity)
{
    uint32_t used = 0;
    for (const char *p = text, *end = text + text_length(text); p < end;)
    {
        const char *start = p;
        uint32_t c = utf8_next(&p, end);
        uint32_t size = c < 0x20 ? 1 : (uint32_t)(p - start);
        if (used + size + 1 > capacity)
            break;
        if (c < 0x20)
            out[used++] = ' ';
        else
            while (start < p)
                out[used++] = *start++;
    }
    out[used] = '\0';
}

static void set_title(const char *fallback)
{
    node_t *element = document ? node_find_tag(document, TAG_TITLE) : 0;
    title[0] = '\0';
    if (element)
        node_text(element, title, sizeof(title));
    if (!title[0])
        text_copy(title, fallback, sizeof(title));
    char text[sizeof(title) + 12];
    title_text(title, text, sizeof(title));
    text_append(text + text_length(text), " - Browser");
    gui_set_title(text);
    text_copy(tabs[tab_current].title, title, sizeof(tabs[tab_current].title));
    if (tab_count > 1)
        chrome_refresh();
}

/* Where links of the page lead from: its address, or <base href>. */
static void set_base(const char *page_address)
{
    /* A Worker of a blob: script has the origin of the page that made it */
    if (text_starts_with(page_address, "blob:"))
        page_address += 5;
    page_web = web_address(page_address) && http_parse_url(page_address, &base);
    local_base[0] = '\0';
    if (!page_web)
    {
        const char *hash = find_fragment(page_address);
        uint32_t length = hash ? (uint32_t)(hash - page_address) : text_length(page_address);
        if (length < sizeof(local_base))
        {
            memcpy(local_base, page_address, length);
            local_base[length] = '\0';
        }
        return;
    }
    node_t *element = node_find_tag(document, TAG_BASE);
    const char *href = element ? node_attribute_text(element, "href") : 0;
    http_url_t joined;
    if (href && *href && http_join_url(&base, href, &joined))
        base = joined;
}

/* The fragment of an address without its #, with %XX escapes undone. */
static void set_fragment(const char *address_text)
{
    const char *hash = find_fragment(address_text);
    uint32_t used = 0;
    for (const char *p = hash ? hash + 1 : ""; *p && used + 1 < sizeof(fragment); ++p)
        if (*p == '%' && hex_digit(p[1]) >= 0 && hex_digit(p[2]) >= 0)
        {
            fragment[used++] = (char)(hex_digit(p[1]) * 16 + hex_digit(p[2]));
            p += 2;
        }
        else
            fragment[used++] = *p;
    fragment[used] = '\0';
}

static void fetch_next_sheet(void)
{
    for (;;)
    {
        unsigned index = 0;
        while (index < sheet_count && !sheets[index].wanted)
            ++index;
        if (index == sheet_count)
            break;
        sheet_t *sheet = &sheets[index];
        if (web_address(sheet->url))
        {
            unsigned number = 1, total = 0;
            for (unsigned i = 0; i < sheet_count; ++i)
            {
                total += sheets[i].wanted || (sheets[i].url && sheets[i].text);
                number += i < index && sheets[i].url && sheets[i].text;
            }
            if (request(sheet->url, WAIT_SHEET))
            {
                waiting_sheet = index;
                announce_done = announce_done || sheets_late;
                char text[80];
                char *p = text_append(
                    text_append_number(text_append(text, "Loading style sheet "), number), " of ");
                text_append(text_append_number(p, total), "...");
                show_status(text);
                return;
            }
            sheet->wanted = false;
            continue;
        }
        sheet->wanted = false;
        uint32_t size;
        char *data = (char *)read_whole(sheet->url, &size, FILE_LIMIT);
        if (data)
        {
            sheet_set(sheet, data, size);
            heap_free(data);
            if (sheet->text)
                sheet_imports(index, sheet->url);
        }
    }
    if (sheets_late)
    {
        sheets_late = false;
        dom_dirty = true;
        /* The link elements of the new sheets get load */
        for (unsigned i = 0; i < sheet_count; ++i)
            if (sheets[i].late && sheets[i].node)
            {
                sheets[i].late = false;
                if (page_dom)
                    dom_dispatch(sheets[i].node, sheets[i].text ? "load" : "error", 0);
            }
        return;
    }
    run_scripts();
}

/* Shows a document that came from page_address: HTML, or plain text when plain is set. */
static void open_document(const uint8_t *data, uint32_t size, const char *type,
                          const char *page_address, bool plain)
{
    reset_page();
    char *converted = to_utf8(data, size, type);
    const char *source = converted ? converted : (const char *)data;
    uint32_t source_size = converted ? text_length(converted) : size;
    if (plain)
    {
        uint32_t wide = 64;
        for (uint32_t i = 0; i < source_size; ++i)
            wide += source[i] == '<' || source[i] == '>' ? 4 : source[i] == '&' ? 5 : 1;
        char *html = heap_alloc(wide);
        if (html)
        {
            char *p = text_append(html, "<!DOCTYPE html><pre style=\"white-space: pre-wrap\">");
            for (uint32_t i = 0; i < source_size; ++i)
                if (source[i] == '<')
                    p = text_append(p, "&lt;");
                else if (source[i] == '>')
                    p = text_append(p, "&gt;");
                else if (source[i] == '&')
                    p = text_append(p, "&amp;");
                else
                    *p++ = source[i];
            document = html_parse(html, (uint32_t)(p - html));
            heap_free(html);
        }
    }
    else
    {
        html_set_scripting(settings.scripts && !console_shown);
        document = html_parse(source, source_size);
    }
    if (converted)
        heap_free(converted);
    if (!document)
    {
        show_status("Not enough memory for the page.");
        return;
    }
    set_base(page_address);
    collect_images();
    if (settings.styles)
        collect_sheets();
    script_errors = 0;
    if (!console_shown)
    {
        console_clear();
        text_copy(console_page, shown_address, sizeof(console_page));
        if (settings.scripts)
            collect_scripts();
    }
    const char *name = page_web ? base.host : path_name(local_base);
    set_title(name[0] ? name : "Browser");
    fetch_next_sheet();
}

static void append_escaped(char **out, const char *end, const char *text)
{
    for (; *text && *out + 7 < end; ++text)
        if (*text == '<')
            *out = text_append(*out, "&lt;");
        else if (*text == '>')
            *out = text_append(*out, "&gt;");
        else if (*text == '&')
            *out = text_append(*out, "&amp;");
        else if (*text == '"')
            *out = text_append(*out, "&quot;");
        else
            *(*out)++ = *text;
    **out = '\0';
}

/* A page of /GUI/Web made from a template file, or from fallback without it: each $NAME of
   names is replaced by the escaped text of values. The page is opened under the file's address. */
static void open_template(const char *file, const char *fallback, const char *const *names,
                          const char *const *values, unsigned count, const char *address)
{
    uint32_t size = 0;
    char *template_text = (char *)read_whole(file, &size, 65536u);
    const char *source = template_text ? template_text : fallback;
    uint32_t capacity = text_length(source) + 1;
    for (unsigned i = 0; i < count; ++i)
        capacity += 6 * (text_length(values[i]) + 1) * 4;
    char *page = heap_alloc(capacity);
    if (page)
    {
        char *out = page, *end = page + capacity;
        for (const char *p = source; *p;)
        {
            unsigned i = 0;
            while (i < count && !(*p == '$' && text_starts_with(p + 1, names[i])))
                ++i;
            if (i < count)
            {
                append_escaped(&out, end, values[i]);
                p += 1 + text_length(names[i]);
            }
            else if (out + 1 < end)
                *out++ = *p++;
            else
                break;
        }
        *out = '\0';
        open_document((const uint8_t *)page, (uint32_t)(out - page), "text/html; charset=utf-8",
                      address, false);
        heap_free(page);
    }
    if (template_text)
        heap_free(template_text);
}

/* The error page from ERROR.HTM, with $ADDRESS and $MESSAGE filled in. */
static void show_error(const char *failed, const char *problem)
{
    static const char fallback[] =
        "<!DOCTYPE html><title>Cannot open the page</title><h1>This page cannot be "
        "opened</h1><p>$ADDRESS</p><p>$MESSAGE</p>";
    static const char *const names[] = {"ADDRESS", "MESSAGE"};
    const char *values[] = {failed, problem};
    open_template(WEB_FOLDER "ERROR.HTM", fallback, names, values, 2, WEB_FOLDER "ERROR.HTM");
    text_copy(shown_address, failed, sizeof(shown_address));
    set_address(failed);
    set_title("Cannot open the page");
    show_status(problem);
}

static void open_console(void)
{
    uint32_t capacity = 1024 + 6 * text_length(console_page);
    for (uint32_t i = 0; i < console_count; ++i)
        capacity += 6 * text_length(console_lines[i].text) + 32;
    char *page = heap_alloc(capacity);
    if (!page)
    {
        show_status("Not enough memory for the console.");
        return;
    }
    char *out = page, *end = page + capacity;
    out =
        text_append(out, "<!DOCTYPE html><title>Console</title><style>"
                         "body{font-family:sans-serif;margin:16px}"
                         "div{font-family:monospace;white-space:pre-wrap;overflow-wrap:anywhere;"
                         "word-break:break-all;padding:3px 6px;"
                         "border-bottom:1px solid #ddd}"
                         ".w{background:#fff8e1;color:#7a5600}.e{background:#fdecea;color:#b00020}"
                         "</style><h1>Console</h1><p>");
    if (console_page[0])
    {
        out = text_append(out, "Messages of the scripts of ");
        append_escaped(&out, end, console_page);
        out = text_append(out, ".");
    }
    if (!settings.scripts)
        out = text_append(out, " JavaScript is off (menu, JavaScript).");
    out = text_append(out, "</p>");
    if (!console_count)
        out = text_append(out, "<p>No messages.</p>");
    for (uint32_t i = 0; i < console_count; ++i)
    {
        uint8_t level = console_lines[i].level;
        out = text_append(out, level == 3   ? "<div class=e>"
                               : level == 2 ? "<div class=w>"
                                            : "<div>");
        append_escaped(&out, end, console_lines[i].text);
        out = text_append(out, "</div>");
    }
    text_copy(shown_address, CONSOLE_ADDRESS, sizeof(shown_address));
    fragment[0] = '\0';
    console_shown = true;
    open_document((const uint8_t *)page, (uint32_t)(out - page), "text/html; charset=utf-8", "/",
                  false);
    console_shown = false;
    heap_free(page);
}

static bool extension_is(const char *path, const char *wanted)
{
    const char *dot = 0;
    for (const char *p = path_name(path); *p; ++p)
        if (*p == '.')
            dot = p;
    return dot && text_same_nocase(dot + 1, wanted);
}

/* A page from the disk; shown is the address for the address field. */
static void open_local(const char *path, const char *shown)
{
    char file[PATH_CAPACITY];
    const char *hash = find_fragment(path);
    uint32_t length = hash ? (uint32_t)(hash - path) : text_length(path);
    if (length >= sizeof(file))
    {
        show_error(shown, "The path is too long.");
        return;
    }
    memcpy(file, path, length);
    file[length] = '\0';
    uint32_t size;
    uint8_t *data = read_whole(file, &size, FILE_LIMIT);
    if (!data)
    {
        show_error(shown, "The file does not exist, or it is too large.");
        return;
    }
    bool html =
        extension_is(file, "HTM") || extension_is(file, "HTML") || extension_is(file, "XHT");
    bool binary = false;
    for (uint32_t i = 0; i < size && i < 4096 && !html; ++i)
        binary = binary || data[i] == 0;
    text_copy(shown_address, shown, sizeof(shown_address));
    set_address(shown);
    set_fragment(shown);
    uint32_t width, height;
    if (!html && picture_size(data, size, &width, &height))
    {
        if (!show_picture(data, size, file))
            show_error(shown, "The picture cannot be shown: it is damaged, too large or of a "
                              "kind the browser does not know.");
    }
    else if (binary)
        show_error(shown, "This file is not a web page or text.");
    else
        open_document(data, size, "", file, !html);
    heap_free(data);
}

static void history_push(const char *visited)
{
    if (history_count)
    {
        history[history_at].scroll = scroll_y;
        history_count = history_at + 1;
    }
    if (history_count == HISTORY_LIMIT)
    {
        memmove(&history[0], &history[1], (HISTORY_LIMIT - 1) * sizeof(visit_t));
        --history_count;
    }
    history_at = history_count++;
    text_copy(history[history_at].address, visited, sizeof(history[history_at].address));
    history[history_at].scroll = 0;
}

static bool same_document(const char *a, const char *b)
{
    const char *hash_a = find_fragment(a), *hash_b = find_fragment(b);
    uint32_t length_a = hash_a ? (uint32_t)(hash_a - a) : text_length(a);
    uint32_t length_b = hash_b ? (uint32_t)(hash_b - b) : text_length(b);
    if (length_a != length_b)
        return false;
    for (uint32_t i = 0; i < length_a; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static void update_state(void);

static void scroll_to_fragment(void)
{
    int32_t top = 0;
    node_t *target = fragment[0] && document ? node_find_id(document, fragment) : 0;
    if (target != target_element)
    {
        target_element = target;
        update_state();
    }
    if (target && layout_top(target, &top))
        scroll_to(0, top);
    else if (!fragment[0] || text_same_nocase(fragment, "top"))
        scroll_to(0, 0);
}

/* Bookmarks, history and downloads */

static void data_path(char *path, const char *name)
{
    const char *home = app_api->env_get("HOME");
    if (home && home[0] == '/' && home[1] && text_length(home) < 200)
        text_append(text_append(text_append(path, home), "/"), name);
    else
        text_append(text_append(path, "/GUI/"), name);
}

static char *data_read(const char *name, uint32_t *size)
{
    char path[256];
    data_path(path, name);
    char *text = (char *)read_whole(path, size, HISTORY_FILE_LIMIT * 2);
    if (!text)
        *size = 0;
    return text;
}

static bool data_write(const char *name, const char *text, uint32_t size)
{
    char path[256];
    data_path(path, name);
    if (app_api->write_file(path, (const uint8_t *)text, size) == FAT32_OK)
        return true;
    (void)app_api->create_file(path);
    return app_api->write_file(path, (const uint8_t *)text, size) == FAT32_OK;
}

/* Adds a line at the end, keeping the file under limit by dropping the oldest lines */
static void data_append(const char *name, const char *line, uint32_t limit)
{
    uint32_t size;
    char *old = data_read(name, &size);
    uint32_t length = text_length(line);
    uint32_t from = 0;
    while (size - from + length > limit && from < size)
    {
        while (from < size && old[from] != '\n')
            ++from;
        if (from < size)
            ++from;
    }
    char *text = heap_alloc(size - from + length + 1);
    if (text)
    {
        if (size > from)
            memcpy(text, old + from, size - from);
        memcpy(text + size - from, line, length);
        (void)data_write(name, text, size - from + length);
        heap_free(text);
    }
    heap_free(old);
}

/* The line after *at (the fields split by tabs into parts); false at the end */
static bool data_line(char *text, uint32_t size, uint32_t *at, char **parts, unsigned count)
{
    while (*at < size && (text[*at] == '\n' || text[*at] == '\r'))
        ++*at;
    if (*at >= size)
        return false;
    for (unsigned i = 0; i < count; ++i)
        parts[i] = "";
    unsigned part = 0;
    parts[part++] = text + *at;
    while (*at < size && text[*at] != '\n' && text[*at] != '\r')
    {
        if (text[*at] == '\t')
        {
            text[*at] = '\0';
            if (part < count)
                parts[part++] = text + *at + 1;
        }
        ++*at;
    }
    if (*at < size)
        text[(*at)++] = '\0';
    return true;
}

/* Text without tabs and line ends, for a field of a line */
static void field_text(char *out, const char *text, unsigned capacity)
{
    unsigned used = 0;
    for (; *text && used + 1 < capacity; ++text)
        out[used++] = *text == '\t' || *text == '\n' || *text == '\r' ? ' ' : *text;
    out[used] = '\0';
}

static bool remembered_page(const char *where)
{
    return where[0] && !text_starts_with(where, "about:") && !text_starts_with(where, WEB_FOLDER);
}

static void history_record(const char *where, const char *name)
{
    static char last[ADDRESS_CAPACITY + 1];
    if (!remembered_page(where) || text_same(last, where))
        return;
    text_copy(last, where, sizeof(last));
    static char line[ADDRESS_CAPACITY + 200];
    char clock[16];
    rtc_time_t now;
    char *out = line;
    if (app_api->rtc_read(&now))
    {
        out = text_append_number(out, now.year);
        for (unsigned i = 0; i < 4; ++i)
        {
            unsigned value = i == 0 ? now.month : i == 1 ? now.day : i == 2 ? now.hour : now.minute;
            *out++ = i == 0 || i == 1 ? '-' : i == 2 ? ' ' : ':';
            if (value < 10)
                *out++ = '0';
            out = text_append_number(out, value);
        }
    }
    (void)clock;
    *out++ = '\t';
    field_text(out, where, ADDRESS_CAPACITY + 1);
    out += text_length(out);
    *out++ = '\t';
    field_text(out, name, 120);
    text_append(out + text_length(out), "\n");
    data_append(HISTORY_FILE, line, HISTORY_FILE_LIMIT);
}

/* The bookmark of an address: its line number, or -1 */
static int bookmark_find(const char *where)
{
    uint32_t size;
    char *text = data_read(BOOKMARK_FILE, &size);
    int found = -1;
    char *parts[2];
    uint32_t at = 0;
    for (int line = 0; text && data_line(text, size, &at, parts, 2); ++line)
        if (text_same(parts[0], where))
        {
            found = line;
            break;
        }
    heap_free(text);
    return found;
}

/* Removes line number index of a file */
static void data_remove_line(const char *name, int index)
{
    uint32_t size;
    char *text = data_read(name, &size);
    if (!text)
        return;
    uint32_t at = 0;
    for (int line = 0; at < size; ++line)
    {
        uint32_t start = at;
        while (at < size && text[at] != '\n')
            ++at;
        if (at < size)
            ++at;
        if (line == index)
        {
            memmove(text + start, text + at, size - at);
            size -= at - start;
            break;
        }
    }
    (void)data_write(name, text, size);
    heap_free(text);
}

static void show_status(const char *text);

static void bookmark_toggle(const char *where, const char *name)
{
    if (!remembered_page(where))
    {
        show_status("Only web pages and files get bookmarks.");
        return;
    }
    int found = bookmark_find(where);
    if (found >= 0)
    {
        data_remove_line(BOOKMARK_FILE, found);
        show_status("The bookmark was removed.");
        return;
    }
    static char line[ADDRESS_CAPACITY + 200];
    field_text(line, where, ADDRESS_CAPACITY + 1);
    char *out = line + text_length(line);
    *out++ = '\t';
    field_text(out, name[0] ? name : where, 120);
    text_append(out + text_length(out), "\n");
    data_append(BOOKMARK_FILE, line, HISTORY_FILE_LIMIT);
    show_status("Bookmarked (Ctrl+B shows the bookmarks).");
}

/* HTML of the pages about:bookmarks, about:history and about:downloads */
typedef struct
{
    char *text;
    uint32_t used, capacity;
} page_text_t;

static void put(page_text_t *page, const char *text)
{
    uint32_t length = text_length(text);
    if (page->used + length + 1 > page->capacity)
    {
        uint32_t capacity = (page->capacity + length) * 2 + 1024;
        char *grown = heap_alloc(capacity);
        if (!grown)
            return;
        if (page->text)
            memcpy(grown, page->text, page->used);
        heap_free(page->text);
        page->text = grown;
        page->capacity = capacity;
    }
    memcpy(page->text + page->used, text, length);
    page->used += length;
    page->text[page->used] = '\0';
}

static void put_escaped(page_text_t *page, const char *text)
{
    char one[2] = {0, 0};
    for (; *text; ++text)
    {
        if (*text == '<')
            put(page, "&lt;");
        else if (*text == '>')
            put(page, "&gt;");
        else if (*text == '&')
            put(page, "&amp;");
        else if (*text == '"')
            put(page, "&quot;");
        else
        {
            one[0] = *text;
            put(page, one);
        }
    }
}

static void put_number(page_text_t *page, uint32_t value)
{
    char text[12];
    text_append_number(text, value);
    put(page, text);
}

static void put_size(page_text_t *page, uint32_t size)
{
    char text[24];
    if (size >= 1024u * 1024u)
        text_append(text_append_number(text, size / (1024u * 1024u)), " MB");
    else if (size >= 1024u)
        text_append(text_append_number(text, size / 1024u), " KB");
    else
        text_append(text_append_number(text, size), " bytes");
    put(page, text);
}

static void put_head(page_text_t *page, const char *name, const char *others)
{
    put(page, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>");
    put(page, name);
    put(page, "</title><style>body{font-family:sans-serif;margin:24px 32px;max-width:900px}"
              "h1{font-size:22px}li{margin:6px 0}small{color:#667}"
              ".tools a{margin-right:16px}</style></head><body><p class=\"tools\">");
    put(page, others);
    put(page, "</p><h1>");
    put(page, name);
    put(page, "</h1>");
}

static const char *const page_links =
    "<a href=\"about:bookmarks\">Bookmarks</a><a href=\"about:history\">History</a>"
    "<a href=\"about:downloads\">Downloads</a>";

static void open_document(const uint8_t *data, uint32_t size, const char *type,
                          const char *page_address, bool plain);

/* about:history[?clear], about:bookmarks[?remove=N], about:downloads[?clear] */
static void open_listing(const char *goal)
{
    page_text_t page = {0};
    char *parts[3];
    uint32_t size, at = 0;
    if (text_starts_with(goal, "about:history"))
    {
        if (text_same(goal, "about:history?clear"))
            (void)data_write(HISTORY_FILE, "", 0);
        put_head(&page, "History", page_links);
        char *text = data_read(HISTORY_FILE, &size);
        /* newest first: the lines are found first, then shown backwards */
        static uint32_t starts[2048];
        unsigned count = 0;
        while (text && count < 2048)
        {
            uint32_t start = at;
            if (!data_line(text, size, &at, parts, 3))
                break;
            starts[count++] = start;
        }
        if (!count)
            put(&page, "<p>No pages yet.</p>");
        else
            put(&page, "<p><a href=\"about:history?clear\">Clear history</a></p><ul>");
        for (unsigned i = count; i-- > 0;)
        {
            const char *when = text + starts[i];
            while (*when == '\n' || *when == '\r')
                ++when;
            const char *where = when + text_length(when) + 1;
            const char *name = where + text_length(where) + 1;
            put(&page, "<li><small>");
            put_escaped(&page, when);
            put(&page, "</small> <a href=\"");
            put_escaped(&page, where);
            put(&page, "\">");
            put_escaped(&page, name[0] ? name : where);
            put(&page, "</a></li>");
        }
        put(&page, "</ul>");
        heap_free(text);
    }
    else if (text_starts_with(goal, "about:bookmarks"))
    {
        if (text_starts_with(goal, "about:bookmarks?remove="))
        {
            uint32_t index = 0;
            for (const char *p = goal + 23; *p >= '0' && *p <= '9'; ++p)
                index = index * 10 + (uint32_t)(*p - '0');
            data_remove_line(BOOKMARK_FILE, (int)index);
        }
        put_head(&page, "Bookmarks", page_links);
        char *text = data_read(BOOKMARK_FILE, &size);
        unsigned line = 0;
        put(&page, "<ul>");
        while (text && data_line(text, size, &at, parts, 2))
        {
            put(&page, "<li><a href=\"");
            put_escaped(&page, parts[0]);
            put(&page, "\">");
            put_escaped(&page, parts[1][0] ? parts[1] : parts[0]);
            put(&page, "</a> <small>");
            put_escaped(&page, parts[0]);
            put(&page, " - <a href=\"about:bookmarks?remove=");
            put_number(&page, line++);
            put(&page, "\">remove</a></small></li>");
        }
        put(&page, "</ul>");
        if (!line)
            put(&page, "<p>No bookmarks yet. Ctrl+D bookmarks the page shown.</p>");
        heap_free(text);
    }
    else
    {
        if (text_same(goal, "about:downloads?clear"))
            (void)data_write(DOWNLOAD_FILE, "", 0);
        put_head(&page, "Downloads", page_links);
        char *text = data_read(DOWNLOAD_FILE, &size);
        unsigned count = 0;
        put(&page, "<ul>");
        while (text && data_line(text, size, &at, parts, 3))
        {
            ++count;
            put(&page, "<li><b>");
            put_escaped(&page, parts[0]);
            put(&page, "</b> <small>(");
            uint32_t bytes = 0;
            for (const char *p = parts[1]; *p >= '0' && *p <= '9'; ++p)
                bytes = bytes * 10 + (uint32_t)(*p - '0');
            put_size(&page, bytes);
            put(&page, ") from ");
            put_escaped(&page, parts[2]);
            put(&page, "</small></li>");
        }
        put(&page, "</ul>");
        put(&page, count ? "<p>Files opens them. <a href=\"about:downloads?clear\">Clear the list</a> "
                           "(the files stay)</p>"
                         : "<p>No downloads yet. Files the browser cannot show are saved in the folder "
                           "DOWNLOADS.</p>");
        heap_free(text);
    }
    put(&page, "</body></html>");
    open_document((const uint8_t *)(page.text ? page.text : ""), page.used, "text/html", goal, false);
    heap_free(page.text);
}

/* The name a download gets: from Content-Disposition, else the end of its address */
static void download_name(const char *url, const char *disposition, char *name, unsigned capacity)
{
    const char *found = 0;
    for (const char *p = disposition; p && *p; ++p)
        if (same_nocase(p, 9, "filename=") || same_nocase(p, 9, "filename*"))
        {
            found = p + 9;
            if (p[8] == '*')
            {
                /* filename*=UTF-8''name */
                while (*found && *found != '\'')
                    ++found;
                while (*found == '\'')
                    ++found;
                if (*found == '=')
                    ++found;
            }
            break;
        }
    unsigned used = 0;
    if (found)
    {
        if (*found == '"')
            ++found;
        for (; *found && *found != '"' && *found != ';' && used + 1 < capacity; ++found)
        {
            char c = *found;
            if (c == '%' && found[1] && found[2])
            {
                int high = hex_digit(found[1]), low = hex_digit(found[2]);
                if (high >= 0 && low >= 0)
                {
                    c = (char)(high * 16 + low);
                    found += 2;
                }
            }
            name[used++] = c;
        }
    }
    else
    {
        const char *end = url;
        while (*end && *end != '?' && *end != '#')
            ++end;
        const char *start = end;
        while (start > url && start[-1] != '/')
            --start;
        for (; start < end && used + 1 < capacity; ++start)
            name[used++] = *start;
    }
    name[used] = '\0';
    /* no folders, no characters FAT keeps out */
    for (unsigned i = 0; name[i]; ++i)
        for (const char *bad = "/\\:*?\"<>|"; *bad; ++bad)
            if ((uint8_t)name[i] < 32 || name[i] == *bad)
                name[i] = '_';
    while (name[0] == '.' || name[0] == ' ')
        memmove(name, name + 1, text_length(name));
    if (!name[0])
        text_copy(name, "download", capacity);
}

static void navigate(const char *target, bool remember);

/* An answer the browser does not show: Downloads.bin gets the file (README: Pobieranie);
   when it cannot run, the browser saves what it has and about:downloads tells where. */
static void save_download(const char *url, const char *disposition, const uint8_t *data, uint32_t size);

static void download(const char *url, const char *disposition, const uint8_t *data, uint32_t size)
{
    if (gui_launch(GUI_DOWNLOADS, url) < 0)
    {
        save_download(url, disposition, data, size);
        return;
    }
    /* the page stays: the address of the file leaves the history */
    if (history_count > 1 && history_at == history_count - 1 &&
        !text_same(history[history_at].address, shown_address))
    {
        --history_count;
        --history_at;
    }
    set_address(shown_address);
    update_tools();
    show_status(tr("The file is in Downloads."));
}

static void save_download(const char *url, const char *disposition, const uint8_t *data, uint32_t size)
{
    char folder[256];
    data_path(folder, "DOWNLOADS");
    if (text_starts_with(folder, "/GUI/"))
        text_copy(folder, "/DOWNLOADS", sizeof(folder));
    (void)app_api->make_directory(folder);
    char wanted[128];
    download_name(url, disposition, wanted, sizeof(wanted));
    char name[NAME_CAPACITY];
    char path[512];
    if (size > DOWNLOAD_LIMIT)
    {
        show_status("The file is larger than 8 MB and was not saved.");
        return;
    }
    if (!file_free_long_name(folder, wanted, name) ||
        !path_child(path, folder, name) || app_api->create_file(path) != FAT32_OK ||
        app_api->write_file(path, data, size) != FAT32_OK)
    {
        show_status("The download could not be saved.");
        return;
    }
    static char line[ADDRESS_CAPACITY + 600];
    char *out = text_append(line, path);
    *out++ = '\t';
    out = text_append_number(out, size);
    *out++ = '\t';
    field_text(out, url, ADDRESS_CAPACITY + 1);
    text_append(out + text_length(out), "\n");
    data_append(DOWNLOAD_FILE, line, HISTORY_FILE_LIMIT);
    gui_notify_files(folder);
    if (history_count)
        text_copy(history[history_at].address, "about:downloads", sizeof(history[history_at].address));
    navigate("about:downloads", false);
    char text[600];
    text_append(text_append(text, "Saved "), path);
    show_status(text);
}

/* Opens an address; remember adds it to the history. */
/* Whether a list of words split by spaces, as in rel, has the word */
static bool has_token(const char *list, const char *word)
{
    uint32_t length = text_length(word);
    for (const char *p = list; *p;)
    {
        while (*p == ' ' || *p == '\t' || *p == '\n')
            ++p;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\n')
            ++p;
        if ((uint32_t)(p - start) == length && same_nocase(start, length, word))
            return true;
    }
    return false;
}

/* The page a link, a form, a script or the parent of a frame leaves from: the next page
   loaded from the web gets a Referer from it, and document.referrer */
static char referrer_source[ADDRESS_CAPACITY + 1];
static char page_referrer[ADDRESS_CAPACITY + 1];

/* strict-origin-when-cross-origin, as other browsers do by default: the address without its
   fragment within one origin, the origin alone to another, nothing from https to http */
static void referrer_for(const char *source, const char *target, char *out, uint32_t capacity)
{
    out[0] = '\0';
    http_url_t from, to;
    if (!web_address(source) || !http_parse_url(source, &from) || !http_parse_url(target, &to) ||
        (from.secure && !to.secure))
        return;
    if (same_origin_url(&from, &to))
    {
        text_copy(out, source, capacity);
        for (char *q = out; *q; ++q)
            if (*q == '#')
                *q = '\0';
        return;
    }
    char text[NET_NAME_CAPACITY + 24];
    char *p = text_append(text_append(text, from.secure ? "https://" : "http://"), from.host);
    if (from.port != (from.secure ? 443 : 80))
        p = text_append_number(text_append(p, ":"), from.port);
    text_append(p, "/");
    text_copy(out, text, capacity);
}

static void navigate(const char *target, bool remember)
{
    if (dom_busy())
    {
        /* From a script: after it, as the page it runs in goes */
        text_copy(pending_target, target, sizeof(pending_target));
        pending_kind = remember ? 1 : 2;
        return;
    }
    if (loading())
        loader_cancel();
    char goal[ADDRESS_CAPACITY + 1];
    text_copy(goal, target, sizeof(goal));
    char source[ADDRESS_CAPACITY + 1];
    text_copy(source, referrer_source, sizeof(source));
    referrer_source[0] = '\0';
    if (text_starts_with(goal, "file://"))
        memmove(goal, goal + 7, text_length(goal + 7) + 1);
    else if (text_starts_with(goal, "file:"))
        memmove(goal, goal + 5, text_length(goal + 5) + 1);
    /* Another part of the page shown: no loading */
    if (remember && document && root && find_fragment(goal) && same_document(goal, shown_address))
    {
        history_push(goal);
        text_copy(shown_address, goal, sizeof(shown_address));
        set_address(goal);
        set_fragment(goal);
        scroll_to_fragment();
        update_tools();
        return;
    }
    if (remember)
        history_push(goal);
    restore_scroll = remember ? -1 : history[history_at].scroll;
    refresh_at = 0;
    page_referrer[0] = '\0';
    load_started = now_ms();
    text_copy(requested, goal, sizeof(requested));
    set_address(goal);
    if (text_same_nocase(goal, START_ADDRESS) || text_same_nocase(goal, "about:home"))
        open_local(WEB_FOLDER "START.HTM", START_ADDRESS);
    else if (text_same_nocase(goal, CONSOLE_ADDRESS))
        open_console();
    else if (text_starts_with(goal, "about:history") || text_starts_with(goal, "about:bookmarks") ||
             text_starts_with(goal, "about:downloads"))
    {
        text_copy(shown_address, goal, sizeof(shown_address));
        fragment[0] = '\0';
        open_listing(goal);
        if (text_starts_with(goal, "about:bookmarks?") || text_starts_with(goal, "about:history?") ||
            text_starts_with(goal, "about:downloads?"))
        {
            /* the change is done; going back shows the list, not the change again */
            char plain[24];
            const char *mark = goal;
            while (*mark && *mark != '?')
                ++mark;
            memcpy(plain, goal, (uint32_t)(mark - goal));
            plain[mark - goal] = '\0';
            if (history_count)
                text_copy(history[history_at].address, plain, sizeof(history[history_at].address));
            text_copy(shown_address, plain, sizeof(shown_address));
            set_address(plain);
        }
    }
    else if (text_same_nocase(goal, "about:blank"))
    {
        text_copy(shown_address, goal, sizeof(shown_address));
        fragment[0] = '\0';
        open_document((const uint8_t *)"", 0, "", "/", false);
    }
    else if (goal[0] == '/')
        open_local(goal, goal);
    else if (web_address(goal))
    {
        set_fragment(goal);
        char url[ADDRESS_CAPACITY + 1];
        const char *hash = find_fragment(goal);
        uint32_t length = hash ? (uint32_t)(hash - goal) : text_length(goal);
        memcpy(url, goal, length);
        url[length] = '\0';
        referrer_for(source, url, page_referrer, sizeof(page_referrer));
        uint32_t referrer_length = text_length(page_referrer);
        bool sent;
        if (form_post.body)
        {
            uint32_t length = text_length(form_post.type);
            char *headers = heap_alloc(length + referrer_length + 32);
            if (headers)
            {
                char *p = text_append(text_append(text_append(headers, "Content-Type: "), form_post.type),
                                      "\r\n");
                if (referrer_length)
                    text_append(text_append(text_append(p, "Referer: "), page_referrer), "\r\n");
            }
            sent = request_with(url, WAIT_PAGE, "POST", headers, form_post.body, form_post.size,
                                COOKIES_ALWAYS);
            form_post.body = 0;
        }
        else if (referrer_length)
        {
            char *headers = heap_alloc(referrer_length + 16);
            if (headers)
                text_append(text_append(text_append(headers, "Referer: "), page_referrer), "\r\n");
            sent = request_with(url, WAIT_PAGE, "GET", headers, 0, 0, COOKIES_ALWAYS);
        }
        else
            sent = request(url, WAIT_PAGE);
        if (!sent)
        {
            show_error(goal, "The browser could not start its loader.");
            return;
        }
        http_url_t parsed;
        char text[NET_NAME_CAPACITY + 16];
        text_append(text_append(text_append(text, "Loading "),
                                http_parse_url(url, &parsed) ? parsed.host : url),
                    "...");
        show_status(text);
    }
    else
        show_error(goal, "The browser opens http://, https:// and file addresses and about:start.");
    heap_free(form_post.body);
    form_post.body = 0;
    update_tools();
}

/* Tabs */

static void tab_save(void)
{
    tab_t *tab = &tabs[tab_current];
    if (history_count)
        history[history_at].scroll = scroll_y;
    heap_free(tab->visits);
    tab->visits = history_count ? heap_alloc(history_count * (uint32_t)sizeof(visit_t)) : 0;
    if (tab->visits)
        memcpy(tab->visits, history, history_count * sizeof(visit_t));
    tab->count = tab->visits ? history_count : 0;
    tab->at = history_at;
}

static void tab_restore(void)
{
    tab_t *tab = &tabs[tab_current];
    history_count = tab->count;
    history_at = tab->at;
    if (tab->visits)
        memcpy(history, tab->visits, tab->count * sizeof(visit_t));
    heap_free(tab->visits);
    tab->visits = 0;
}

static void resized(void);

static int32_t inset(void);
static int32_t lead;

static void tabs_layout(void)
{
    /* The page at its top stays just under the toolbar, which grows by the row of tabs */
    static int32_t was = -1;
    int32_t now = inset();
    if (was >= 0 && now != was && lead == was)
        lead = now;
    lead = lead > now ? now : lead;
    was = now;
    frame_valid = false;
    if (view)
        ui_refresh(view);
}

static void tab_open_shown(void)
{
    if (history_count)
        navigate(history[history_at].address, false);
    else
        navigate(settings.home, true);
}

static void tab_choose(unsigned index)
{
    if (index >= tab_count || index == tab_current)
        return;
    tab_save();
    tab_current = index;
    tab_restore();
    tabs_layout();
    tab_open_shown();
}

static void new_window(const char *target);

/* A new tab after the one shown, with one visit */
static void tab_new(const char *target, bool behind)
{
    if (tab_count >= TAB_LIMIT)
    {
        new_window(target);
        return;
    }
    unsigned index = tab_current + 1;
    memmove(&tabs[index + 1], &tabs[index], (tab_count - index) * sizeof(tab_t));
    ++tab_count;
    tab_t *tab = &tabs[index];
    *tab = (tab_t){0};
    tab->visits = heap_alloc(sizeof(visit_t));
    if (tab->visits)
    {
        text_copy(tab->visits[0].address, target, sizeof(tab->visits[0].address));
        tab->visits[0].scroll = 0;
        tab->count = 1;
    }
    text_copy(tab->title, target, sizeof(tab->title));
    if (behind)
        tabs_layout();
    else
        tab_choose(index);
}

static void closing(void);

static void tab_close(unsigned index)
{
    if (index >= tab_count)
        return;
    if (tab_count == 1)
    {
        closing();
        return;
    }
    heap_free(tabs[index].visits);
    memmove(&tabs[index], &tabs[index + 1], (tab_count - index - 1) * sizeof(tab_t));
    --tab_count;
    if (index < tab_current)
        --tab_current;
    else if (index == tab_current)
    {
        if (tab_current >= tab_count)
            tab_current = tab_count - 1;
        tab_restore();
        tabs_layout();
        tab_open_shown();
        return;
    }
    tabs_layout();
}

static void go_back(void)
{
    if (history_at == 0)
        return;
    history[history_at].scroll = scroll_y;
    --history_at;
    navigate(history[history_at].address, false);
}

static void go_forward(void)
{
    if (history_at + 1 >= history_count)
        return;
    history[history_at].scroll = scroll_y;
    ++history_at;
    navigate(history[history_at].address, false);
}

static void reload(void)
{
    if (!history_count)
        return;
    history[history_at].scroll = scroll_y;
    navigate(history[history_at].address, false);
}

static void stop(void)
{
    if (!loading())
        return;
    uint8_t why = waiting;
    loader_cancel();
    /* Pictures not in yet stay frames with their alternative text. */
    for (uint32_t i = 0; i < image_count; ++i)
        if (images[i].state <= IMAGE_WANTED)
            images[i].state = IMAGE_FAILED;
    announce_done = false;
    if (why == WAIT_SHEET || why == WAIT_SCRIPT)
    {
        /* The page as it is: scripts not run yet are left out */
        for (unsigned i = 0; i < sheet_count; ++i)
            sheets[i].wanted = false;
        script_next = script_count;
        finish_page();
    }
    else
    {
        if (why == WAIT_PAGE)
            set_address(shown_address);
        show_status("Stopped.");
    }
    update_tools();
}

/* Layout and painting */

/* The page fills the window, under the toolbar. At its top, lead empty rows (the toolbar's
   height) keep it below the toolbar; scrolling down takes them away first. */
static int32_t shown_y(void)
{
    return scroll_y - lead;
}

/* Where boxes fixed to the top of the viewport stand in the view: just under the toolbar, or
   under the row of the window's capsules when it is folded, so that nothing hides them. */
static int32_t fixed_top(void);

/* The height of the viewport for the page's layout: the window without the row of capsules */
static int32_t viewport_height(void)
{
    int32_t h = view ? view->area.h : 0;
    if (!frame_mode)
        h -= GUI_TOP_ROW;
    return h > 64 ? h : 64;
}

static bool fixed_inside(const box_t *box)
{
    for (; box; box = box->next)
        if ((box->style && box->style->position == POSITION_FIXED) || fixed_inside(box->first))
            return true;
    return false;
}

/* The address of a background picture, from the sheet it was named in. */
static bool resolve_from(const char *sheet, const char *reference, char *out, uint32_t capacity)
{
    while (is_space(*reference))
        ++reference;
    if (same_nocase(reference, 5, "data:"))
    {
        text_copy(out, reference, capacity);
        return text_length(reference) < capacity;
    }
    if (!sheet || has_scheme(reference))
        return resolve(reference, out, capacity);
    if (web_address(sheet))
    {
        http_url_t from, target;
        static char text[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
        if (!http_parse_url(sheet, &from) || !http_join_url(&from, reference, &target))
            return false;
        http_format_url(&target, text, sizeof(text));
        text_copy(out, text, capacity);
        return text_length(text) < capacity;
    }
    char folder[PATH_CAPACITY];
    text_copy(folder, sheet, sizeof(folder));
    path_parent(folder);
    return path_normalize(folder, reference, out) && text_length(out) < capacity;
}

/* The number of a picture by its address (from 1), a new one added; 0 when it cannot be kept */
static uint16_t picture_number(const char *base, const char *address)
{
    static char url[ADDRESS_CAPACITY + 1];
    if (!resolve_from(base, address, url, sizeof(url)))
        return 0;
    uint32_t index = 0;
    while (index < image_count && !text_same(images[index].url, url))
        ++index;
    if (index == image_count)
    {
        /* Kept outside the view's memory, as the pictures stay over layouts */
        page_view(false);
        const char *kept = page_text(url, text_length(url));
        page_view(true);
        if (image_count == image_capacity || !kept)
            return 0;
        images[image_count++] = (image_t){.url = kept};
    }
    return (uint16_t)(index + 1);
}

/* The elements with background or mask pictures get the numbers of their pictures; after
   styling, in page memory of the view. */
static void collect_backdrops(void)
{
    backdrop_nodes = 0;
    backdrop_node_count = 0;
    uint32_t count = 0;
    for (node_t *node = document; node; node = next_node(node))
    {
        node->backdrop = node->maskdrop = 0;
        count += node->type == NODE_ELEMENT && node->style &&
                 (node->style->background_image || node->style->mask_image);
    }
    if (!count || !images || !(backdrop_nodes = page_alloc(count * (uint32_t)sizeof(node_t *))))
        return;
    for (node_t *node = document; node; node = next_node(node))
    {
        const style_t *style = node->type == NODE_ELEMENT ? node->style : 0;
        if (!style)
            continue;
        if (style->background_image)
            node->backdrop = picture_number(style->background_base, style->background_image);
        if (style->mask_image)
            node->maskdrop = picture_number(style->mask_base, style->mask_image);
        if (node->backdrop || node->maskdrop)
            backdrop_nodes[backdrop_node_count++] = node;
    }
}

static void dom_refresh(void);
static node_t *focused(void);

/* Elements whose attributes changed since the layout, for new styles without a new layout */
#define RESTYLE_LIMIT 32u
static node_t *restyle_nodes[RESTYLE_LIMIT];
static unsigned restyle_count;
static void layout_now(void)
{
    root = 0;
    found = 0;
    hover_link = 0;
    restyle_count = 0;
    if (!document || !view)
        return;
    uint32_t perf_start = app_api->milliseconds();
    if (dom_dirty)
        dom_refresh();
    assign_scopes();
    uint32_t perf_refreshed = app_api->milliseconds();
    int32_t width = view->area.w > 64 ? view->area.w : 64;
    int32_t height = viewport_height();
    int32_t zoom = settings.zoom;
    page_reset_view();
    /* the boxes were in the memory just freed; the styles and animations made before the
       layout must not reach them */
    layout_forget(document);
    page_view(true);
    css_media_t media = {width * 100 / zoom,
                         height * 100 / zoom,
                         zoom,
                         (uint8_t)(settings.serif ? FAMILY_SERIF : FAMILY_SANS),
                         settings.styles,
                         settings.scripts,
                         gui_settings.anim_speed == 0};
    /* The rules are made again only when the sheets or the window changed */
    static css_media_t parsed_media;
    static struct
    {
        const char *text, *url;
        uint32_t size;
    } parsed[SHEET_LIMIT];
    static unsigned parsed_count;
    static const char *parsed_ua;
    bool same = page_sheets_kept() && parsed_ua == ua_sheet && parsed_count == sheet_count &&
                parsed_media.width == media.width && parsed_media.height == media.height &&
                parsed_media.zoom == media.zoom && parsed_media.family == media.family &&
                parsed_media.author_styles == media.author_styles &&
                parsed_media.scripting == media.scripting;
    for (unsigned i = 0; i < sheet_count && same; ++i)
        same = parsed[i].text == sheets[i].text && parsed[i].size == sheets[i].size &&
               parsed[i].url == sheets[i].url;
    if (same)
        css_again();
    else
    {
        page_reset_sheets();
        page_sheets();
        css_begin(&media);
        if (ua_sheet)
            css_add_sheet(ua_sheet, ua_size, ORIGIN_UA, 0);
        for (unsigned i = 0; i < sheet_count && settings.styles; ++i)
            if (sheets[i].text && !sheets[i].shadow)
                css_add_sheet(sheets[i].text, sheets[i].size, ORIGIN_AUTHOR, sheets[i].url);
        scope_parsed = 0;
        page_view(true);
        parsed_media = media;
        parsed_ua = ua_sheet;
        parsed_count = sheet_count;
        for (unsigned i = 0; i < sheet_count; ++i)
        {
            parsed[i].text = sheets[i].text;
            parsed[i].size = sheets[i].size;
            parsed[i].url = sheets[i].url;
        }
    }
    /* Scopes made since the rules were: their sheets are added to them */
    if (scope_parsed < scope_total && settings.styles)
    {
        page_sheets();
        for (uint32_t i = scope_parsed; i < scope_total; ++i)
            for (uint32_t k = 0; k < scopes[i].count; ++k)
                css_add_scoped_sheet(scopes[i].text[k], scopes[i].size[k], ORIGIN_AUTHOR,
                                     scopes[i].base[k], (uint16_t)(i + 1));
        page_view(true);
    }
    scope_parsed = scope_total;
    uint32_t perf_sheets = app_api->milliseconds();
    css_set_state(hover_element, active_element, focused(), target_element);
    css_style_document(document);
    anim_styled(document);
    collect_backdrops();
    uint32_t perf_styled = app_api->milliseconds();
    layout_view_t place = {width, height, zoom};
    root = layout_page(document, &place, &page_width, &page_height);
    page_view(false);
    uint32_t perf_end = app_api->milliseconds();
    dev_log("LAYOUT refresh", 0, perf_refreshed - perf_start);
    dev_log("LAYOUT sheets", same ? "kept" : "parsed", perf_sheets - perf_refreshed);
    dev_log("LAYOUT style", 0, perf_styled - perf_sheets);
    dev_log("LAYOUT boxes", 0, perf_end - perf_styled);
    layout_width = width;
    layout_due = 0;
    laid_out_bytes = page_bytes();
    has_fixed = root && fixed_inside(root->first);
    frame_valid = false;
    relayout_wanted = false;
    laid_out_at = now_ms();
    /* Pictures are fetched for the elements that got boxes. */
    for (uint32_t i = 0; i < image_node_count; ++i)
    {
        node_t *node = image_nodes[i];
        image_t *image = &images[node->picture - 1];
        if (node->box && image->state == IMAGE_IDLE)
            image->state = IMAGE_WANTED;
    }
    for (uint32_t i = 0; i < backdrop_node_count; ++i)
    {
        node_t *node = backdrop_nodes[i];
        for (uint16_t number = node->backdrop, k = 0; k < 2; number = node->maskdrop, ++k)
            if (number && node->box && images[number - 1].state == IMAGE_IDLE)
                images[number - 1].state = IMAGE_WANTED;
    }
    if (root && page_web)
        frames_update(document);
}

/* The frame lies in memory of its own, which the GPU may draw videos into (G7) */
static uint32_t frame_shm;

static void ensure_frame(int32_t w, int32_t h)
{
    if (frame && frame_w == w && frame_h == h)
        return;
    if (frame && frame_shm)
    {
        gfx_gpu_forget(frame);
        (void)app_api->shm_unmap(frame_shm);
    }
    else if (frame)
        heap_free(frame);
    frame = 0;
    frame_shm = 0;
    uint32_t bytes = (uint32_t)w * (uint32_t)h * 4u;
    uintptr_t address = 0;
    int32_t id = bytes ? app_api->shm_create(bytes, 0, &address) : -1;
    if (id >= 0 && address)
    {
        frame = (uint32_t *)address;
        frame_shm = (uint32_t)id;
        gfx_gpu_surface(frame, bytes, frame_shm);
    }
    else
        frame = heap_alloc(bytes);
    frame_w = frame ? w : 0;
    frame_h = frame ? h : 0;
    frame_valid = false;
}

/* Find on page: the part of the found text in the frame gets a yellow mark. */
static void mark_found(int32_t first, int32_t count)
{
    if (!found)
        return;
    const style_t *style = found->box->style;
    const char *text = found->box->text + found->offset;
    uint32_t length = text_length(find_text);
    int32_t left = found->x + ((text_advance(style, text, found_offset) + 32) >> 6) - scroll_x;
    int32_t right =
        found->x + ((text_advance(style, text, found_offset + length) + 32) >> 6) - scroll_x;
    int32_t top = found->y - shown_y(), bottom = found->y + found->h - shown_y();
    if (top < first)
        top = first;
    if (bottom > first + count)
        bottom = first + count;
    if (left < 0)
        left = 0;
    if (right > frame_w)
        right = frame_w;
    for (int32_t y = top; y < bottom; ++y)
        for (int32_t x = left; x < right; ++x)
        {
            uint32_t *pixel = frame + y * frame_w + x;
            *pixel = ((*pixel >> 1) & 0x7F7F7Fu) + 0x7F6A00u;
        }
}

/* A video's picture (alpha 255, in the media process's ring) into the frame: stretched by the GPU,
   bilinear, keeping the frame's clear bytes, where that is faster on this computer, otherwise by
   the page's own sampling (README: Grafika na GPU) */
static gfx_gpu_choice_t video_choice = {.name = "video pictures in the Browser"};

static void video_draw(const canvas_t *c, const picture_t *p, const int32_t clip[4], int32_t x, int32_t y, int32_t w,
                       int32_t h)
{
    int32_t x0 = clip[0] > c->scroll_x ? clip[0] : c->scroll_x, y0 = clip[1] > c->scroll_y ? clip[1] : c->scroll_y;
    int32_t x1 = clip[2] < c->scroll_x + c->width ? clip[2] : c->scroll_x + c->width;
    int32_t y1 = clip[3] < c->scroll_y + c->height ? clip[3] : c->scroll_y + c->height;
    if (x0 >= x1 || y0 >= y1)
        return;
    uint64_t area = (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0), began = gfx_cycles();
    bool measured = area >= 4096u && frame_shm && (gfx_gpu_caps() & GPU_HAS_KEEP);
    if (measured && gfx_gpu_choose(&video_choice))
    {
        gpu_op_t op = {.mode = GPU_OVER_KEEP, .linear = true, .alpha = 255,
                       .x = x - c->scroll_x, .y = y - c->scroll_y, .w = w, .h = h,
                       .sw = (int32_t)p->width, .sh = (int32_t)p->height,
                       .cx = x0 - c->scroll_x, .cy = y0 - c->scroll_y, .cw = x1 - x0, .ch = y1 - y0};
        if (gfx_gpu_source(p->pixels, (int)p->width, (int)p->height, (int)p->width, &op.source) &&
            gfx_gpu_draw(c->pixels, c->width, c->height, c->stride, &op, 1))
        {
            gfx_gpu_measured(&video_choice, true, gfx_cycles() - began, area);
            return;
        }
        measured = false;
    }
    paint_video_picture(p, clip, x, y, w, h);
    if (measured)
        gfx_gpu_measured(&video_choice, false, gfx_cycles() - began, area);
}

/* Paints rows of the frame from the layout. */
static void paint_rows(int32_t first, int32_t count)
{
    if (!frame || count <= 0)
        return;
    canvas_t canvas = {frame + first * frame_w,
                       frame_w,
                       frame_w,
                       count,
                       scroll_x,
                       shown_y() + first,
                       focus_node,
                       caret_on && ui_focused(view),
                       0xFFFFFFu,
                       scroll_x,
                       shown_y() + fixed_top()};
    paint_page(root, &canvas);
    mark_found(first, count);
}

static void paint_chrome(const rect_t *area);

/* Where the time of the main loop goes, for the developer log: dom, animations, pictures and
   sheets, page work, painting */
static uint32_t loop_time[6], loop_ticks, loop_paints, loop_since;

static void paint_view_inner(ui_widget_t *widget);
static void paint_view(ui_widget_t *widget)
{
    uint32_t t0 = app_api->milliseconds();
    paint_view_inner(widget);
    loop_time[5] += app_api->milliseconds() - t0;
    ++loop_paints;
}

static void paint_view_inner(ui_widget_t *widget)
{
    const rect_t *area = &widget->area;
    if (area->w <= 0 || area->h <= 0)
        return;
    ensure_frame(area->w, area->h);
    if (!frame)
    {
        gfx_fill(area->x, area->y, area->w, area->h, 0xFFFFFFu);
        return;
    }
    if (!frame_valid)
    {
        if (root || !document)
            paint_rows(0, frame_h);
        else
            memset(frame, 0xFF, (uint32_t)frame_w * (uint32_t)frame_h * 4u);
        frame_valid = true;
    }
    gfx_blit(area->x, area->y, frame, frame_w, frame_h, frame_w);
    if (!frame_mode)
        paint_chrome(area);
}

/* Repaints the rows of the page that a node covers, such as a field being typed into. */
static void repaint_node(const node_t *node)
{
    const box_t *box = node ? node->box : 0;
    if (!box || !frame || !frame_valid)
        return;
    int32_t top = box->y - shown_y(), bottom = box->y + box->h - shown_y();
    if (top < 0)
        top = 0;
    if (bottom > frame_h)
        bottom = frame_h;
    if (top >= bottom)
        return;
    paint_rows(top, bottom - top);
    /* Only the node's own columns go to the screen: a playing video costs its own pixels */
    int32_t left = box->x - scroll_x - 8, right = box->x + box->w - scroll_x + 8;
    left = left < 0 ? 0 : left;
    right = right > view->area.w ? view->area.w : right;
    if (right <= left)
        return;
    gui_refresh_area(view->area.x + left, view->area.y + top, right - left, bottom - top);
}

static void repaint_all(void)
{
    frame_valid = false;
    if (view)
        ui_refresh(view);
}

/* Repaints rows of the page, from top to bottom */
static void repaint_page_rows(int32_t top, int32_t bottom)
{
    if (!frame || !frame_valid || has_fixed || has_scrolled || top == INT32_MIN ||
        bottom == INT32_MAX)
    {
        repaint_all();
        return;
    }
    top = top - shown_y() < 0 ? 0 : top - shown_y();
    bottom = bottom - shown_y() > frame_h ? frame_h : bottom - shown_y();
    if (top >= bottom)
        return;
    paint_rows(top, bottom - top);
    gui_refresh_area(view->area.x, view->area.y + top, view->area.w, bottom - top);
}

static void update_bars(void);

/* New styles after the pointer, a press, the focus or the target moved to other elements. */
static void update_state(void)
{
    if (!root || !document || page_loading())
    {
        css_set_state(hover_element, active_element, focused(), target_element);
        return;
    }
    page_view(true);
    int result = css_restyle_state(hover_element, active_element, focused(), target_element);
    page_view(false);
    if (result == RESTYLE_LAYOUT || page_bytes() - laid_out_bytes > (4u << 20))
    {
        int32_t x = scroll_x, y = scroll_y;
        layout_now();
        scroll_x = scroll_y = 0;
        scroll_to(x, y);
        update_bars();
        repaint_all();
    }
    else if (result == RESTYLE_PAINT)
        repaint_all();
}

static const node_t *element_of(const node_t *node)
{
    while (node && node->type != NODE_ELEMENT)
        node = node->parent;
    return node;
}

static uint32_t bars_seen; /* when the overlay scroll bars were needed last */

static void update_bars(void)
{
    if (!view || frame_mode)
        return;
    int32_t w = view->area.w, h = view->area.h;
    gui_refresh_area(w - 16, 0, 16, h);
    gui_refresh_area(0, h - 16, w, 16);
}

/* Scrolls to page point (x, y) with lead empty rows above the page. */
static void scroll_set(int32_t x, int32_t y, int32_t new_lead)
{
    if (!root || !view)
        return;
    int32_t w = view->area.w, h = view->area.h;
    int32_t most_x = page_width - w, most_y = page_height - h;
    x = x > most_x ? most_x : x;
    y = y > most_y ? most_y : y;
    x = x < 0 ? 0 : x;
    y = y < 0 ? 0 : y;
    new_lead = y > 0 ? 0 : new_lead;
    new_lead = new_lead > inset() ? inset() : new_lead < 0 ? 0 : new_lead;
    if (x == scroll_x && y == scroll_y && new_lead == lead)
        return;
    int32_t moved = (y - new_lead) - shown_y();
    bool shift = frame && frame_valid && frame_w == w && frame_h == h && x == scroll_x &&
                 !has_fixed && moved > -h && moved < h;
    scroll_x = x;
    scroll_y = y;
    lead = new_lead;
    if (shift && moved > 0)
    {
        memmove(frame, frame + moved * frame_w,
                (uint32_t)(frame_h - moved) * (uint32_t)frame_w * 4u);
        paint_rows(frame_h - moved, moved);
    }
    else if (shift && moved < 0)
    {
        memmove(frame - moved * frame_w, frame,
                (uint32_t)(frame_h + moved) * (uint32_t)frame_w * 4u);
        paint_rows(0, -moved);
    }
    else if (!shift)
        frame_valid = false;
    bars_seen = now_ms();
    update_bars();
    ui_refresh(view);
}

/* Scrolls the page where its scripts or the browser want it; the top of the page shows under
   the toolbar again. */
static void scroll_to(int32_t x, int32_t y)
{
    scroll_set(x, y, y <= 0 ? (scroll_y == 0 ? lead : inset()) : 0);
}

static void fold_bar(bool fold);

/* The reader scrolls: down by any amount folds the toolbar, up opens it. */
static void scroll_by_pixels(int32_t dx, int32_t dy)
{
    if (dy)
        fold_bar(dy > 0);
    int64_t v = (int64_t)inset() - lead + scroll_y + dy;
    v = v < 0 ? 0 : v > (1 << 28) ? (1 << 28) : v;
    int32_t top = inset();
    scroll_set(scroll_x + dx, v > top ? (int32_t)v - top : 0, v < top ? top - (int32_t)v : 0);
}

/* The toolbar: glass over the page

   The page fills the window. The window's own capsules float in its top row; under them float
   Back, Forward, the address (with Reload in it) and the menu, each a pill of frosted glass,
   and the tabs below them when there are two or more. Scrolling down by any amount folds the toolbar on a spring: the buttons go
   and the address flies up into a small pill between the window's capsules. Scrolling up by
   any amount brings it all back. */
#define BAR_TOP 34   /* the toolbar row, under the window's capsules */
#define PILL 32      /* the buttons and the address */
#define TAB_TOP (BAR_TOP + PILL + 6)
#define TAB_PILL 28
#define SMALL_TOP 4  /* the folded address, as high as the window's capsules */
#define SMALL_PILL 22
#define STATUS_MS 4000u

enum
{
    PART_NONE,
    PART_BACK,
    PART_FORWARD,
    PART_ADDRESS,
    PART_RELOAD,
    PART_MENU,
    PART_SMALL,
    PART_TAB,
    PART_TAB_CLOSE,
    PART_TAB_NEW,
    PART_VBAR,
    PART_HBAR
};

typedef struct
{
    rect_t back, forward, address, reload, menu;
    unsigned tools; /* how much the buttons show, 0..256 */
    int rise;       /* how far they went up */
} chrome_t;

static bool bar_small;            /* the toolbar is folded, or folding */
static float bar_at, bar_speed;   /* 0 open, 1 folded; the spring goes a little past */
static bool bar_moving;
static uint32_t bar_time;         /* the last step of the spring */
static bool bar_focus_wanted;     /* the address takes the keys once the toolbar is open */
static char bar_typed[128];       /* typed meanwhile, for the address */
static bool bar_enter;            /* and Enter was pressed */
static int chrome_hover = PART_NONE, chrome_hover_tab = -1;
static int chrome_pressed = PART_NONE, chrome_pressed_tab = -1;
static int32_t drag_from, drag_start; /* dragging a scroll bar: pointer and scroll at the press */
static bool status_drawn, bars_drawn;
static uint32_t *band_pixels;
static uint32_t band_capacity;

static void focus_address(void);
static void menu_at(int x, int y);
static void go_clicked(ui_widget_t *widget);

static int32_t inset(void)
{
    if (frame_mode)
        return 0;
    return tab_count > 1 ? TAB_TOP + TAB_PILL + 6 : BAR_TOP + PILL + 6;
}

static float clamp01(float v)
{
    return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
}

static float absf(float v)
{
    return v < 0.0f ? -v : v;
}

static int mixi(int a, int b, float t)
{
    float v = (float)a + (float)(b - a) * t;
    return (int)(v < 0.0f ? v - 0.5f : v + 0.5f);
}

static uint32_t mix_rgb(uint32_t a, uint32_t b, unsigned t) /* t 0..256: 0 all a */
{
    uint32_t rb = ((a & 0xFF00FFu) * (256u - t) + (b & 0xFF00FFu) * t) >> 8;
    uint32_t g = ((a & 0x00FF00u) * (256u - t) + (b & 0x00FF00u) * t) >> 8;
    return (rb & 0xFF00FFu) | (g & 0x00FF00u);
}

static bool theme_dark(void)
{
    uint32_t c = theme->window;
    return ((c >> 16 & 255u) * 3u + (c >> 8 & 255u) * 6u + (c & 255u)) < 1280u;
}

/* The host of the page, for the folded address */
static void short_address(char *out, uint32_t capacity, bool *secure)
{
    const char *a = shown_address[0] ? shown_address : address;
    *secure = same_nocase(a, 8, "https://");
    const char *rest = a;
    for (const char *p = a; *p && *p != '/'; ++p)
        if (p[0] == ':' && p[1] == '/' && p[2] == '/')
        {
            rest = p + 3;
            break;
        }
    if (rest == a)
    {
        text_copy(out, a, capacity);
        return;
    }
    if (same_nocase(rest, 4, "www."))
        rest += 4;
    uint32_t n = 0;
    while (rest[n] && rest[n] != '/' && rest[n] != ':' && rest[n] != '?' && rest[n] != '#' && n + 1 < capacity)
        ++n;
    memcpy(out, rest, n);
    out[n] = 0;
}

static void chrome_place(chrome_t *c)
{
    int w = view ? view->area.w : WIDTH;
    float p = bar_at;
    char host[96];
    bool secure;
    short_address(host, sizeof(host), &secure);
    int small = gfx_text_width(host) + 34 + (secure ? 14 : 0);
    small = small < 110 ? 110 : small > 2 * GUI_CENTER_HALF - 12 ? 2 * GUI_CENTER_HALF - 12 : small;
    rect_t open = {84, BAR_TOP, w - 84 - 46, PILL};
    rect_t shut = {w / 2 - small / 2, SMALL_TOP, small, SMALL_PILL};
    c->address = (rect_t){mixi(open.x, shut.x, p), mixi(open.y, shut.y, p), mixi(open.w, shut.w, p),
                          mixi(open.h, shut.h, p)};
    if (c->address.y < 0)
        c->address.y = 0;
    if (c->address.h < 14)
        c->address.h = 14;
    float q = clamp01(p * 1.7f); /* the buttons are gone before the address arrives */
    c->tools = (unsigned)((1.0f - q) * 256.0f);
    c->rise = (int)(q * 16.0f);
    c->back = (rect_t){8, BAR_TOP - c->rise, PILL, PILL};
    c->forward = (rect_t){8 + PILL + 6, BAR_TOP - c->rise, PILL, PILL};
    c->menu = (rect_t){w - 8 - PILL, BAR_TOP - c->rise, PILL, PILL};
    int r = c->address.h - 4;
    c->reload = (rect_t){c->address.x + c->address.w - r - 2, c->address.y + 2, r, r};
}

static int tab_width(void)
{
    int room = (view ? view->area.w : WIDTH) - 16 - TAB_PILL - 6;
    int width = tab_count ? room / (int)tab_count - 6 : room;
    return width > TAB_WIDTH ? TAB_WIDTH : width < 40 ? 40 : width;
}

static rect_t tab_rect(const chrome_t *c, int index)
{
    int width = tab_width();
    if (index < 0) /* the + */
        return (rect_t){8 + (int)tab_count * (width + 6), TAB_TOP - c->rise, TAB_PILL, TAB_PILL};
    return (rect_t){8 + index * (width + 6), TAB_TOP - c->rise, width, TAB_PILL};
}

/* The rows the pills and their shadows reach */
static int32_t band_height(void)
{
    return inset() + 6;
}

static int32_t fixed_top(void)
{
    if (frame_mode)
        return 0;
    int32_t safe = mixi(inset(), GUI_TOP_ROW, clamp01(bar_at));
    return lead > safe ? lead : safe;
}

static void chrome_refresh(void)
{
    if (view && !frame_mode)
        gui_refresh_area(0, 0, view->area.w, band_height());
}

static bool status_rect(rect_t *r)
{
    if (!view || frame_mode || !status_text[0])
        return false;
    if (!loading() && !hover_link && now_ms() - status_time >= STATUS_MS)
        return false;
    int w = gfx_text_width(status_text) + 24, most = view->area.w * 2 / 3;
    w = w > most ? most : w < 60 ? 60 : w;
    *r = (rect_t){8, view->area.h - 8 - 26, w, 26};
    return true;
}

static void status_refresh(void)
{
    if (view && !frame_mode)
        gui_refresh_area(0, view->area.h - 48, view->area.w, 48);
}

/* Blur */

static void blur_line(const uint32_t *from, uint32_t *to, int count, int step, int r)
{
    unsigned span = (unsigned)(2 * r + 1), sum[3] = {0, 0, 0};
    for (int i = -r; i <= r; ++i)
    {
        uint32_t c = from[(i < 0 ? 0 : i >= count ? count - 1 : i) * step];
        sum[0] += c & 255u, sum[1] += c >> 8 & 255u, sum[2] += c >> 16 & 255u;
    }
    for (int i = 0; i < count; ++i)
    {
        to[i * step] = (sum[0] / span) | (sum[1] / span) << 8 | (sum[2] / span) << 16;
        int in = i + r + 1 < count ? i + r + 1 : count - 1, out = i - r > 0 ? i - r : 0;
        uint32_t c = from[in * step], d = from[out * step];
        sum[0] += (c & 255u) - (d & 255u);
        sum[1] += (c >> 8 & 255u) - (d >> 8 & 255u);
        sum[2] += (c >> 16 & 255u) - (d >> 16 & 255u);
    }
}

/* Two box blurs in each direction, close to a Gaussian; spare is as large as pixels. */
static void blur(uint32_t *pixels, uint32_t *spare, int w, int h, int r)
{
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int y = 0; y < h; ++y)
            blur_line(pixels + y * w, spare + y * w, w, 1, r);
        for (int x = 0; x < w; ++x)
            blur_line(spare + x, pixels + x, h, w, r);
    }
}

static bool grow(uint32_t **buffer, uint32_t *capacity, uint32_t count)
{
    if (*buffer && *capacity >= count)
        return true;
    heap_free(*buffer);
    *buffer = heap_alloc(count * 4u);
    *capacity = *buffer ? count : 0;
    return *buffer != 0;
}

/* Frosted glass in a rounded shape over the page: what is under it blurred and lightened, a
   soft shadow and a thin light edge; show is 0..256. Draws where gfx draws now, at view
   coordinates. */
static uint32_t *glass_pixels, *glass_spare;
static uint32_t glass_capacity, glass_spare_capacity;

static void glass(rect_t r, unsigned show)
{
    if (!show || r.w <= 2 || r.h <= 2 || !frame)
        return;
    int radius = r.h / 2;
    bool dark = theme_dark();
    gfx_soft_shadow(r.x, r.y + 2, r.w, r.h, radius, 8, (dark ? 70u : 34u) * show / 256u);
    int tw, th;
    uint32_t *target = gfx_target(&tw, &th);
    rect_t clip = gfx_get_clip();
    rect_t cut = rect_intersection(&clip, &r);
    if (cut.w > 0 && cut.h > 0)
    {
        const int R = 7;
        rect_t from = {cut.x - R, cut.y - R, cut.w + 2 * R, cut.h + 2 * R};
        uint32_t count = (uint32_t)(from.w * from.h);
        if (!grow(&glass_pixels, &glass_capacity, count) || !grow(&glass_spare, &glass_spare_capacity, count))
            return;
        for (int y = 0; y < from.h; ++y)
        {
            int sy = from.y + y;
            sy = sy < 0 ? 0 : sy >= frame_h ? frame_h - 1 : sy;
            for (int x = 0; x < from.w; ++x)
            {
                int sx = from.x + x;
                sx = sx < 0 ? 0 : sx >= frame_w ? frame_w - 1 : sx;
                glass_pixels[y * from.w + x] = frame[sy * frame_w + sx] & 0xFFFFFFu;
            }
        }
        blur(glass_pixels, glass_spare, from.w, from.h, R / 2 + 1);
        uint32_t tint = theme->window & 0xFFFFFFu;
        unsigned tint_alpha = dark ? 150u : 170u;
        for (int y = cut.y; y < cut.y + cut.h; ++y)
            for (int x = cut.x; x < cut.x + cut.w; ++x)
            {
                unsigned cover = gfx_soft_cover(x, y, r.x, r.y, r.w, r.h, radius) * show / 256u;
                if (!cover)
                    continue;
                uint32_t c = mix_rgb(glass_pixels[(y - from.y) * from.w + x - from.x], tint, tint_alpha);
                uint32_t *pixel = target + y * tw + x;
                *pixel = mix_rgb(*pixel & 0xFFFFFFu, c, cover);
            }
    }
    gfx_soft_edge(r.x, r.y, r.w, r.h, radius, 0xFFFFFFu, (dark ? 46u : 150u) * show / 256u);
}

/* The page under the toolbar, where the pills go */
static void paint_band(int w, int h)
{
    for (int y = 0; y < h; ++y)
        memcpy(band_pixels + y * w, frame + y * frame_w, (uint32_t)w * 4u);
}

/* Icons, drawn smooth; points in 1/16 pixels from the centre */
static void stroke(int cx, int cy, int x0, int y0, int x1, int y1, uint32_t ink, unsigned alpha)
{
    gfx_soft_line(cx * 16 + 8 + x0, cy * 16 + 8 + y0, cx * 16 + 8 + x1, cy * 16 + 8 + y1, 28, ink, alpha);
}

static void icon_chevron(rect_t r, int way, uint32_t ink, unsigned alpha)
{
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    stroke(cx, cy, way * 48, -96, -way * 48, 0, ink, alpha);
    stroke(cx, cy, -way * 48, 0, way * 48, 96, ink, alpha);
}

static void icon_cross(rect_t r, int size, uint32_t ink, unsigned alpha)
{
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    stroke(cx, cy, -size, -size, size, size, ink, alpha);
    stroke(cx, cy, -size, size, size, -size, ink, alpha);
}

static void icon_reload(rect_t r, uint32_t ink, unsigned alpha)
{
    static const int16_t ring[16][2] = {{1000, 0},   {924, 383},   {707, 707},   {383, 924},
                                        {0, 1000},   {-383, 924},  {-707, 707},  {-924, 383},
                                        {-1000, 0},  {-924, -383}, {-707, -707}, {-383, -924},
                                        {0, -1000},  {383, -924},  {707, -707},  {924, -383}};
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2, radius = 96; /* 6 px */
    for (int i = 1; i < 13; ++i)
        stroke(cx, cy, ring[i][0] * radius / 1000, ring[i][1] * radius / 1000, ring[i + 1][0] * radius / 1000,
               ring[i + 1][1] * radius / 1000, ink, alpha);
    /* the arrow at the end, pointing on round */
    int ex = ring[13][0] * radius / 1000, ey = ring[13][1] * radius / 1000;
    stroke(cx, cy, ex, ey, ex - 64, ey - 40, ink, alpha);
    stroke(cx, cy, ex, ey, ex - 8, ey + 72, ink, alpha);
}

static void icon_dots(rect_t r, uint32_t ink, unsigned alpha)
{
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = -1; i <= 1; ++i)
        gfx_soft_round(cx + i * 6 - 2, cy - 2, 4, 4, 2, ink, alpha);
}

static void icon_lock(int x, int y, uint32_t ink, unsigned alpha)
{
    gfx_soft_edge(x + 2, y, 6, 9, 3, ink, alpha);
    gfx_soft_edge(x + 3, y + 1, 4, 7, 2, ink, alpha / 2);
    gfx_soft_round(x, y + 5, 10, 7, 2, ink, alpha);
}

/* A pill under the pointer or pressed is a little darker */
static void lit(rect_t r, int part, int tab)
{
    if (chrome_hover != part || chrome_hover_tab != tab)
        return;
    bool down = chrome_pressed == part && chrome_pressed_tab == tab;
    gfx_soft_round(r.x, r.y, r.w, r.h, r.h / 2, theme->text, down ? 40u : 18u);
}

static void draw_tools(const chrome_t *c)
{
    uint32_t ink = theme->text, muted = theme->muted;
    unsigned show = c->tools;
    if (show)
    {
        bool back = history_at > 0, forward = history_at + 1 < history_count;
        glass(c->back, show);
        lit(c->back, PART_BACK, -1);
        icon_chevron(c->back, 1, back ? ink : muted, 255u * show / 256u);
        glass(c->forward, show);
        lit(c->forward, PART_FORWARD, -1);
        icon_chevron(c->forward, -1, forward ? ink : muted, 255u * show / 256u);
        glass(c->menu, show);
        lit(c->menu, PART_MENU, -1);
        icon_dots(c->menu, ink, 255u * show / 256u);
        if (tab_count > 1)
        {
            int width = tab_width();
            for (unsigned i = 0; i < tab_count; ++i)
            {
                rect_t t = tab_rect(c, (int)i);
                bool current = i == tab_current;
                glass(t, show);
                if (current)
                    gfx_soft_round(t.x, t.y, t.w, t.h, t.h / 2, theme->accent, 40u * show / 256u);
                lit(t, PART_TAB, (int)i);
                uint32_t color = mix_rgb(theme->window, current ? ink : muted, show);
                gfx_text_fit(t.x + 12, t.y + (t.h - FONT_HEIGHT) / 2, tabs[i].title[0] ? tabs[i].title : "New tab",
                             width - 36, color);
                rect_t close = {t.x + t.w - 24, t.y + 4, t.h - 8, t.h - 8};
                if (chrome_hover == PART_TAB_CLOSE && chrome_hover_tab == (int)i)
                    gfx_soft_round(close.x, close.y, close.w, close.h, close.h / 2, theme->text, 30u);
                icon_cross(close, 52, current ? ink : muted, 230u * show / 256u);
            }
            rect_t plus = tab_rect(c, -1);
            glass(plus, show);
            lit(plus, PART_TAB_NEW, -1);
            int cx = plus.x + plus.w / 2, cy = plus.y + plus.h / 2;
            stroke(cx, cy, -80, 0, 80, 0, ink, 255u * show / 256u);
            stroke(cx, cy, 0, -80, 0, 80, ink, 255u * show / 256u);
        }
    }
    /* The address: the field shows it while the toolbar is open, else it is drawn here */
    rect_t a = c->address;
    glass(a, 256u);
    if (bar_at > 0.5f)
        lit(a, PART_SMALL, -1);
    if (show)
    {
        rect_t r = c->reload;
        lit(r, PART_RELOAD, -1);
        if (loading())
            icon_cross(r, 64, ink, 255u * show / 256u);
        else
            icon_reload(r, ink, 255u * show / 256u);
    }
    if (address_field && !(address_field->flags & UI_HIDDEN))
        return;
    int y = a.y + (a.h - FONT_HEIGHT) / 2;
    float p = clamp01(bar_at);
    if (p < 0.5f)
    {
        unsigned fade = (unsigned)((1.0f - 2.0f * p) * 256.0f);
        gfx_text_fit(a.x + 16, y, address, a.w - 52, mix_rgb(theme->window, ink, fade));
    }
    else
    {
        char host[96];
        bool secure;
        short_address(host, sizeof(host), &secure);
        unsigned fade = (unsigned)((2.0f * p - 1.0f) * 256.0f);
        uint32_t color = mix_rgb(theme->window, ink, fade);
        int width = gfx_text_width(host) + (secure ? 14 : 0);
        width = width > a.w - 20 ? a.w - 20 : width;
        int x = a.x + (a.w - width) / 2;
        if (secure)
        {
            icon_lock(x, a.y + (a.h - 12) / 2, color, 220u * fade / 256u);
            x += 14;
        }
        gfx_text_fit(x, y, host, width - (secure ? 14 : 0), color);
    }
}

/* Thin scroll bars over the page, while it scrolls or under the pointer */
static bool vbar_place(rect_t *track, rect_t *thumb)
{
    if (!root || !view)
        return false;
    int32_t w = view->area.w, h = view->area.h;
    int64_t total = (int64_t)page_height + inset();
    if (total <= h)
        return false;
    int top = GUI_TOP_ROW + 4, bottom = h - 6;
    *track = (rect_t){w - 12, top, 12, bottom - top};
    int length = (int)((int64_t)track->h * h / total);
    length = length < 28 ? 28 : length;
    int64_t v = (int64_t)inset() - lead + scroll_y, most = total - h;
    int at = track->y + (int)((int64_t)(track->h - length) * (v > most ? most : v) / most);
    *thumb = (rect_t){w - 10, at, 8, length};
    return true;
}

static bool hbar_place(rect_t *track, rect_t *thumb)
{
    if (!root || !view || page_width <= view->area.w)
        return false;
    int32_t w = view->area.w, h = view->area.h;
    *track = (rect_t){8, h - 12, w - 28, 12};
    int length = (int)((int64_t)track->w * w / page_width);
    length = length < 28 ? 28 : length;
    int most = page_width - w;
    int at = track->x + (int)((int64_t)(track->w - length) * (scroll_x > most ? most : scroll_x) / most);
    *thumb = (rect_t){at, h - 10, length, 8};
    return true;
}

static unsigned bars_show(void)
{
    if (chrome_pressed == PART_VBAR || chrome_pressed == PART_HBAR || chrome_hover == PART_VBAR ||
        chrome_hover == PART_HBAR)
        return 256u;
    uint32_t age = now_ms() - bars_seen;
    return age < 900u ? 256u : age < 1300u ? (1300u - age) * 256u / 400u : 0u;
}

static void draw_bar(rect_t thumb, bool wide, unsigned show)
{
    if (wide)
    {
        if (thumb.w < thumb.h)
            thumb.x -= 2, thumb.w += 4;
        else
            thumb.y -= 2, thumb.h += 4;
    }
    int radius = thumb.w < thumb.h ? thumb.w / 2 : thumb.h / 2;
    gfx_soft_round(thumb.x, thumb.y, thumb.w, thumb.h, radius, theme_dark() ? 0xFFFFFFu : 0x000000u,
                   (wide ? 150u : 110u) * show / 256u);
    gfx_soft_edge(thumb.x, thumb.y, thumb.w, thumb.h, radius, theme_dark() ? 0x000000u : 0xFFFFFFu, 120u * show / 256u);
}

static void paint_chrome(const rect_t *area)
{
    rect_t clip = gfx_get_clip();
    int w = area->w, bh = band_height() < area->h ? band_height() : area->h;
    rect_t band = {area->x, area->y, w, bh};
    chrome_t c;
    chrome_place(&c);
    if (gfx_visible(&band) && frame && grow(&band_pixels, &band_capacity, (uint32_t)(w * bh)))
    {
        paint_band(w, bh);
        int sw, sh;
        uint32_t *surface = gfx_target(&sw, &sh);
        gfx_draw_into(band_pixels, w, bh);
        rect_t inside = {clip.x - area->x, clip.y - area->y, clip.w, clip.h};
        gfx_set_clip(&inside);
        draw_tools(&c);
        gfx_draw_into(surface, sw, sh);
        gfx_set_clip(&clip);
        gfx_blit(area->x, area->y, band_pixels, w, bh, w);
    }
    rect_t r;
    status_drawn = status_rect(&r);
    if (status_drawn)
    {
        glass(r, 256u);
        gfx_text_fit(r.x + 12, r.y + (r.h - FONT_HEIGHT) / 2, status_text, r.w - 24, theme->text);
    }
    unsigned show = bars_show();
    bars_drawn = show != 0;
    rect_t track, thumb;
    if (show && vbar_place(&track, &thumb))
        draw_bar(thumb, chrome_hover == PART_VBAR || chrome_pressed == PART_VBAR, show);
    if (show && hbar_place(&track, &thumb))
        draw_bar(thumb, chrome_hover == PART_HBAR || chrome_pressed == PART_HBAR, show);
}

/* The spring */

static void address_shown(bool shown)
{
    if (!address_field || shown == !(address_field->flags & UI_HIDDEN))
        return;
    if (!shown && ui_focused(address_field))
        ui_focus(view);
    ui_show(address_field, shown);
    chrome_refresh();
}

static void fold_bar(bool fold)
{
    if (frame_mode || fold == bar_small)
        return;
    bar_small = fold;
    if (fold)
    {
        bar_focus_wanted = bar_enter = false;
        bar_typed[0] = 0;
        address_shown(false);
    }
    if (!bar_moving)
        bar_time = now_ms();
    bar_moving = true;
    gui_set_tick(15);
    chrome_refresh();
}

static void bar_step(uint32_t now)
{
    if (!bar_moving)
        return;
    float target = bar_small ? 1.0f : 0.0f;
    uint32_t elapsed = now - bar_time;
    bar_time = now;
    elapsed = elapsed > 50u ? 50u : elapsed;
    /* a spring a little under critical damping: it goes past and settles, about half a second */
    for (uint32_t step = 0; step < elapsed; step += 2)
    {
        float force = 320.0f * (target - bar_at) - 23.0f * bar_speed;
        bar_speed += force * 0.002f;
        bar_at += bar_speed * 0.002f;
    }
    if (absf(bar_at - target) < 0.004f && absf(bar_speed) < 0.03f)
    {
        bar_at = target;
        bar_speed = 0.0f;
        bar_moving = false; /* animate sets the next tick */
    }
    if (!bar_small && bar_at < 0.12f)
    {
        address_shown(true);
        if (bar_focus_wanted)
        {
            bar_focus_wanted = false;
            focus_address();
            if (bar_typed[0])
            {
                text_copy(address, bar_typed, sizeof(address));
                address_field->caret = address_field->anchor = (int)text_length(address);
                address_field->offset = 0;
                ui_refresh(address_field);
            }
            bar_typed[0] = 0;
            if (bar_enter)
            {
                bar_enter = false;
                go_clicked(0);
            }
        }
    }
    static int32_t fixed_was = -1;
    if (has_fixed && root && fixed_top() != fixed_was)
        repaint_all();
    else
        chrome_refresh();
    fixed_was = fixed_top();
}

/* The mouse over the toolbar, the tabs and the scroll bars */
static int chrome_part(int x, int y, int *tab)
{
    *tab = -1;
    if (frame_mode || !view)
        return PART_NONE;
    rect_t track, thumb;
    if (vbar_place(&track, &thumb) && rect_contains(&track, x, y))
        return PART_VBAR;
    if (hbar_place(&track, &thumb) && rect_contains(&track, x, y))
        return PART_HBAR;
    chrome_t c;
    chrome_place(&c);
    if (bar_small)
        return rect_contains(&c.address, x, y) ? PART_SMALL : PART_NONE;
    if (bar_at > 0.3f)
        return PART_NONE;
    if (rect_contains(&c.back, x, y))
        return PART_BACK;
    if (rect_contains(&c.forward, x, y))
        return PART_FORWARD;
    if (rect_contains(&c.menu, x, y))
        return PART_MENU;
    if (rect_contains(&c.reload, x, y))
        return PART_RELOAD;
    if (rect_contains(&c.address, x, y))
        return PART_ADDRESS;
    if (tab_count > 1)
    {
        rect_t plus = tab_rect(&c, -1);
        if (rect_contains(&plus, x, y))
            return PART_TAB_NEW;
        for (unsigned i = 0; i < tab_count; ++i)
        {
            rect_t t = tab_rect(&c, (int)i);
            if (rect_contains(&t, x, y))
            {
                *tab = (int)i;
                return x >= t.x + t.w - 26 ? PART_TAB_CLOSE : PART_TAB;
            }
        }
    }
    return PART_NONE;
}

static void bar_drag(int part, int x, int y)
{
    rect_t track, thumb;
    if (part == PART_VBAR && vbar_place(&track, &thumb))
    {
        int64_t total = (int64_t)page_height + inset() - view->area.h;
        int room = track.h - thumb.h;
        int64_t v = drag_start + (int64_t)(y - drag_from) * total / (room > 0 ? room : 1);
        v = v < 0 ? 0 : v > total ? total : v;
        int64_t now = (int64_t)inset() - lead + scroll_y;
        if (v != now)
            scroll_by_pixels(0, (int32_t)(v - now));
    }
    else if (part == PART_HBAR && hbar_place(&track, &thumb))
    {
        int room = track.w - thumb.w;
        int32_t sx = drag_start + (int32_t)((int64_t)(x - drag_from) * (page_width - view->area.w) / (room > 0 ? room : 1));
        scroll_set(sx, scroll_y, lead);
    }
}

static bool chrome_mouse(int event, int x, int y)
{
    if (frame_mode || event == UI_MOUSE_WHEEL) /* x is the steps of the wheel */
        return false;
    int tab, part = chrome_part(x, y, &tab);
    if (chrome_pressed != PART_NONE && (event == UI_MOUSE_DRAG || event == UI_MOUSE_MOVE))
    {
        if (chrome_pressed == PART_VBAR || chrome_pressed == PART_HBAR)
            bar_drag(chrome_pressed, x, y);
        int was = chrome_hover;
        chrome_hover = part == chrome_pressed && tab == chrome_pressed_tab ? part : PART_NONE;
        if (was != chrome_hover)
            chrome_refresh();
        return true;
    }
    if (chrome_pressed != PART_NONE && event == UI_MOUSE_RELEASE)
    {
        int pressed = chrome_pressed, pressed_tab = chrome_pressed_tab;
        chrome_pressed = PART_NONE;
        chrome_pressed_tab = -1;
        chrome_refresh();
        update_bars();
        if (part != pressed || tab != pressed_tab)
            return true;
        chrome_t c;
        chrome_place(&c);
        switch (pressed)
        {
        case PART_BACK:
            go_back();
            break;
        case PART_FORWARD:
            go_forward();
            break;
        case PART_RELOAD:
            if (loading())
                stop();
            else
                reload();
            break;
        case PART_MENU:
            menu_at(c.menu.x + c.menu.w - 230, c.menu.y + c.menu.h + 4);
            break;
        case PART_ADDRESS:
            focus_address();
            break;
        case PART_SMALL:
            focus_address();
            break;
        case PART_TAB:
            tab_choose((unsigned)pressed_tab);
            break;
        case PART_TAB_CLOSE:
            tab_close((unsigned)pressed_tab);
            break;
        case PART_TAB_NEW:
            tab_new(settings.home, false);
            break;
        }
        return true;
    }
    if (event == UI_MOUSE_LEAVE)
        part = PART_NONE, tab = -1;
    if (part != chrome_hover || tab != chrome_hover_tab)
    {
        bool bars = chrome_hover == PART_VBAR || chrome_hover == PART_HBAR || part == PART_VBAR || part == PART_HBAR;
        chrome_hover = part;
        chrome_hover_tab = tab;
        chrome_refresh();
        if (bars)
            update_bars();
    }
    if (part == PART_NONE || event == UI_MOUSE_WHEEL || event == UI_MOUSE_LEAVE)
        return false;
    if (event == UI_MOUSE_PRESS || event == UI_MOUSE_DOUBLE)
    {
        chrome_pressed = part;
        chrome_pressed_tab = tab;
        rect_t track, thumb;
        if (part == PART_VBAR && vbar_place(&track, &thumb))
        {
            if (y < thumb.y || y >= thumb.y + thumb.h) /* a page toward the pointer */
                scroll_by_pixels(0, y < thumb.y ? -(view->area.h - 40) : view->area.h - 40);
            drag_from = y;
            drag_start = inset() - lead + scroll_y;
        }
        else if (part == PART_HBAR && hbar_place(&track, &thumb))
        {
            drag_from = x;
            drag_start = scroll_x;
        }
        chrome_refresh();
        update_bars();
    }
    return true;
}

/* <meta http-equiv=refresh content="5; url=..."> goes on after its seconds, up to a minute. */
static void plan_refresh(void)
{
    const char *equiv = atom_lower("http-equiv", 10), *content = atom_lower("content", 7);
    for (node_t *meta = document; meta; meta = next_node(meta))
    {
        if (meta->type != NODE_ELEMENT || meta->tag != TAG_META)
            continue;
        const char *kind = node_attribute(meta, equiv), *value = node_attribute(meta, content);
        if (!kind || !value || !same_nocase(kind, text_length(kind), "refresh"))
            continue;
        uint32_t seconds = 0;
        const char *p = value;
        while (*p >= '0' && *p <= '9')
            seconds = seconds * 10 + (uint32_t)(*p++ - '0');
        while (*p &&
               (*p == '.' || (*p >= '0' && *p <= '9') || *p == ';' || *p == ',' || is_space(*p)))
            ++p;
        if (same_nocase(p, 3, "url"))
            p += 3;
        while (*p && (is_space(*p) || *p == '='))
            ++p;
        char target[ADDRESS_CAPACITY + 1];
        uint32_t used = 0;
        char quote = *p == '"' || *p == '\'' ? *p++ : 0;
        while (*p && *p != quote && used + 1 < sizeof(target))
            target[used++] = *p++;
        target[used] = '\0';
        if (target[0] && seconds <= 60 && resolve(target, refresh_to, sizeof(refresh_to)))
            refresh_at = now_ms() + seconds * 1000u + 1u;
        return;
    }
}

static void fetch_next_image(void);

static void finish_page(void)
{
    waiting = WAIT_NONE;
    loader_request = 0;
    scroll_x = scroll_y = 0;
    lead = inset();
    fold_bar(false);
    layout_now();
    if (restore_scroll >= 0)
        scroll_to(0, restore_scroll);
    else
        scroll_to_fragment();
    restore_scroll = -1;
    update_bars();
    repaint_all();
    plan_refresh();
    announce_done = true;
    fetch_next_image();
    update_tools();
    if (!frame_mode)
        history_record(shown_address, title);
}

/* Pictures */

static image_t *image_of(const node_t *node)
{
    return node->picture && node->picture <= image_count ? &images[node->picture - 1] : 0;
}

static image_t *backdrop_of(const node_t *node)
{
    return node->backdrop && node->backdrop <= image_count ? &images[node->backdrop - 1] : 0;
}

/* The size of a picture that came; set as layout_image_size. */
static bool image_size(const node_t *node, int32_t *width, int32_t *height)
{
    if (node->tag == TAG_VIDEO)
        return video_size(node, width, height);
    const image_t *image = image_of(node);
    if (!image || image->state != IMAGE_READY)
        return false;
    *width = (int32_t)image->picture.width;
    *height = (int32_t)image->picture.height;
    return true;
}

static void drop_scaled(image_t *image)
{
    if (!image->scaled.pixels)
        return;
    scaled_bytes -= image->scaled.width * image->scaled.height * 4u;
    picture_free(&image->scaled);
}

/* A picture for drawing at a size, or as it came for size 0. Copies scaled to their boxes stay
   within SCALED_BUDGET: when it is used up, the others go. Larger ones are not made, and the
   picture is drawn sampled. */
static const picture_t *scaled_pixels(image_t *image, int32_t width, int32_t height)
{
    if (!image || image->state != IMAGE_READY)
        return 0;
    if (width <= 0 || height <= 0)
        return &image->picture;
    picture_t *own = &image->picture, *scaled = &image->scaled;
    if ((int32_t)own->width == width && (int32_t)own->height == height)
        return own;
    if (scaled->pixels && (int32_t)scaled->width == width && (int32_t)scaled->height == height)
        return scaled;
    drop_scaled(image);
    if (width > 4096 || height > 4096 || (uint32_t)width * (uint32_t)height * 4u > SCALED_BUDGET)
        return own;
    uint32_t bytes = (uint32_t)width * (uint32_t)height * 4u;
    for (uint32_t i = 0; i < image_count && scaled_bytes + bytes > SCALED_BUDGET; ++i)
        drop_scaled(&images[i]);
    if (picture_scale(own, (uint32_t)width, (uint32_t)height, scaled) < 0)
        return own;
    scaled_bytes += bytes;
    return scaled;
}

/* Set as paint_picture */
static const picture_t *image_pixels(const node_t *node, int32_t width, int32_t height)
{
    return scaled_pixels(image_of(node), width, height);
}

/* Set as paint_background */
static const picture_t *backdrop_pixels(const node_t *node, int32_t width, int32_t height)
{
    return scaled_pixels(backdrop_of(node), width, height);
}

/* Set as paint_mask */
static const picture_t *mask_pixels(const node_t *node, int32_t width, int32_t height)
{
    image_t *image = node->maskdrop && node->maskdrop <= image_count ? &images[node->maskdrop - 1] : 0;
    return scaled_pixels(image, width, height);
}

static void free_images(void)
{
    for (uint32_t i = 0; i < image_count; ++i)
    {
        picture_free(&images[i].picture);
        picture_free(&images[i].scaled);
    }
    heap_free(images);
    images = 0;
    image_count = 0;
    image_capacity = 0;
    image_nodes = 0; /* page memory */
    image_node_count = 0;
    backdrop_nodes = 0;
    backdrop_node_count = 0;
    picture_bytes = scaled_bytes = 0;
    relayout_wanted = false;
}

static bool shows_picture(const node_t *node)
{
    if (node->type != NODE_ELEMENT || node->foreign)
        return false;
    if (node->tag == TAG_IMG)
        return true;
    const char *type = node->tag == TAG_INPUT ? node_attribute_text(node, "type") : 0;
    return type && same_nocase(type, text_length(type), "image");
}

/* The address of the picture of an element: src, or else the first in srcset. data: addresses
   come back as they are, the others resolved into out. */
static const char *image_source(const node_t *node, char *out, uint32_t capacity)
{
    const char *source = node_attribute_text(node, "src");
    while (source && is_space(*source))
        ++source;
    if (source && same_nocase(source, 5, "data:"))
        return source;
    if (source && *source)
        return resolve(source, out, capacity) ? out : 0;
    const char *set = node_attribute_text(node, "srcset");
    if (!set)
        return 0;
    while (is_space(*set))
        ++set;
    char first[ADDRESS_CAPACITY + 1];
    uint32_t used = 0;
    while (set[used] && !is_space(set[used]) && used + 1 < sizeof(first))
    {
        first[used] = set[used];
        ++used;
    }
    while (used && first[used - 1] == ',')
        --used;
    first[used] = '\0';
    return used && !same_nocase(first, 5, "data:") && resolve(first, out, capacity) ? out : 0;
}

static void collect_images(void)
{
    uint32_t count = 0;
    for (node_t *node = document; node; node = next_node(node))
        count += shows_picture(node);
    /* Room for background pictures too, which come with the styles */
    image_capacity = count + BACKDROP_ROOM < IMAGE_LIMIT ? count + BACKDROP_ROOM : IMAGE_LIMIT;
    images = heap_alloc(image_capacity * (uint32_t)sizeof(image_t));
    image_nodes = count ? page_alloc(count * (uint32_t)sizeof(node_t *)) : 0;
    if (!images || (count && !image_nodes))
    {
        image_capacity = 0;
        return;
    }
    static char url[ADDRESS_CAPACITY + 1];
    for (node_t *node = document; node; node = next_node(node))
    {
        const char *source = shows_picture(node) ? image_source(node, url, sizeof(url)) : 0;
        if (!source)
            continue;
        uint32_t index = 0;
        while (index < image_count && !text_same(images[index].url, source))
            ++index;
        if (index == image_count)
        {
            const char *kept = source == url ? page_text(url, text_length(url)) : source;
            if (image_count == image_capacity || !kept)
                continue;
            images[image_count++] = (image_t){.url = kept};
        }
        node->picture = (uint16_t)(index + 1);
        image_nodes[image_node_count++] = node;
    }
}

/* The next picture to fetch: one in the window first, then in the order of the page. */
static bool next_image(uint32_t *index)
{
    int32_t top = shown_y(), bottom = shown_y() + (view ? view->area.h : 0);
    bool any = false;
    for (uint32_t i = 0; i < image_node_count; ++i)
    {
        const node_t *node = image_nodes[i];
        if (images[node->picture - 1].state != IMAGE_WANTED)
            continue;
        const box_t *box = node->box;
        if (box && box->y < bottom && box->y + box->h > top)
        {
            *index = node->picture - 1u;
            return true;
        }
        if (!any)
            *index = node->picture - 1u;
        any = true;
    }
    for (uint32_t i = 0; i < backdrop_node_count; ++i)
    {
        const node_t *node = backdrop_nodes[i];
        for (uint16_t number = node->backdrop, k = 0; k < 2; number = node->maskdrop, ++k)
        {
            if (!number || images[number - 1].state != IMAGE_WANTED)
                continue;
            const box_t *box = node->box;
            if (box && box->y < bottom && box->y + box->h > top)
            {
                *index = number - 1u;
                return true;
            }
            if (!any)
                *index = number - 1u;
            any = true;
        }
    }
    return any;
}

/* Keeps the scroll place, unlike relayout_keeping_place, as pictures come in from the top. */
static void relayout_for_pictures(void)
{
    int32_t x = scroll_x, y = scroll_y;
    layout_now();
    scroll_x = scroll_y = 0;
    scroll_to(x, y);
    update_bars();
    repaint_all();
}

/* A picture opened by itself: a page with only the picture, which is decoded from the data at
   hand rather than fetched again. */
static bool show_picture(const uint8_t *data, uint32_t size, const char *page_address)
{
    picture_t picture;
    if (picture_decode(data, size, PICTURE_PIXELS, &picture) < 0)
        return false;
    char name[64];
    const char *last = page_address;
    for (const char *p = page_address; *p && *p != '?' && *p != '#'; ++p)
        if (*p == '/')
            last = p + 1;
    uint32_t length = 0;
    for (const char *p = last; *p && *p != '?' && *p != '#' && length + 1 < sizeof(name); ++p)
        if (*p == '%' && hex_digit(p[1]) >= 0 && hex_digit(p[2]) >= 0)
        {
            name[length++] = (char)(hex_digit(p[1]) * 16 + hex_digit(p[2]));
            p += 2;
        }
        else
            name[length++] = *p;
    name[length] = '\0';
    static const char fallback[] =
        "<!DOCTYPE html><title>$NAME ($WIDTH x $HEIGHT)</title><body style=\"margin: 0\">"
        "<img style=\"max-width: 100%\">";
    static const char *const names[] = {"NAME", "WIDTH", "HEIGHT"};
    char width[12], height[12];
    text_append_number(width, picture.width);
    text_append_number(height, picture.height);
    const char *values[] = {name, width, height};
    open_template(WEB_FOLDER "PICTURE.HTM", fallback, names, values, 3, page_address);
    node_t *element = document ? node_find_tag(document, TAG_IMG) : 0;
    images = element ? heap_alloc(sizeof(image_t)) : 0;
    if (!images)
    {
        picture_free(&picture);
        return true;
    }
    images[0] = (image_t){.url = "", .picture = picture, .state = IMAGE_READY};
    image_count = 1;
    picture_bytes = picture.width * picture.height * 4u;
    element->picture = 1;
    relayout_for_pictures();
    return true;
}

/* Whether the layout gave an element the size it gives it with its picture: when the style sets
   its width and height, or when the picture has the size its attributes name, which the layout
   took until the picture came. */
static bool size_known(const node_t *node, const picture_t *picture)
{
    const style_t *style = node->box->style;
    if (style->width.kind == LENGTH_FIXED && style->height.kind == LENGTH_FIXED)
        return true;
    uint32_t width = 0, height = 0;
    const char *w = node_attribute_text(node, "width"), *h = node_attribute_text(node, "height");
    return w && h && text_parse_number(w, &width) && text_parse_number(h, &height) &&
           width == picture->width && height == picture->height;
}

/* A picture came: elements that show it are drawn again, or the page is laid out again when the
   layout took another size for them. */
static void image_shown(uint32_t index)
{
    const image_t *image = &images[index];
    if (image->state != IMAGE_READY)
        return;
    for (uint32_t i = 0; i < image_node_count; ++i)
    {
        const node_t *node = image_nodes[i];
        if (node->picture != index + 1 || !node->box)
            continue;
        if (!size_known(node, &image->picture))
            relayout_wanted = true;
        else if (!relayout_wanted)
            repaint_node(node);
    }
    /* Background pictures take no room: they are only drawn */
    for (uint32_t i = 0; i < backdrop_node_count && !relayout_wanted; ++i)
        if (backdrop_nodes[i]->backdrop == index + 1 || backdrop_nodes[i]->maskdrop == index + 1)
            repaint_node(backdrop_nodes[i]);
}

/* img elements whose picture came or failed get load or error, after the script that set
   their address, as tasks of their own */
static bool pictures_changed;

/* Events for the page from the loop (load of pictures and sheets, animations) go out for
   DISPATCH_BUDGET_MS at most a turn, the rest at the next ones: pages whose handlers take long
   for each of many pictures would keep the window from its user meanwhile */
#define DISPATCH_BUDGET_MS 50u
static bool dispatch_budget_over(uint32_t started)
{
    return app_api->milliseconds() - started >= DISPATCH_BUDGET_MS;
}

static void tell_pictures(void)
{
    /* After scripts changed the page, the list of img elements is made again first */
    if (!pictures_changed || !page_dom || dom_busy() || dom_dirty)
        return;
    pictures_changed = false;
    uint32_t started = app_api->milliseconds();
    for (uint32_t i = 0; i < image_node_count; ++i)
    {
        if (dispatch_budget_over(started))
        {
            pictures_changed = true; /* the rest at the next turn */
            return;
        }
        node_t *node = image_nodes[i];
        uint16_t picture = node->picture;
        if (!picture || node->picture_told == picture || node->tag != TAG_IMG)
            continue;
        uint8_t state = images[picture - 1].state;
        if (state != IMAGE_READY && state != IMAGE_FAILED)
            continue;
        node->picture_told = picture;
        uint32_t handler_started = app_api->milliseconds();
        profile_start();
        dom_dispatch(node, state == IMAGE_READY ? "load" : "error", 0);
        profile_end(handler_started);
    }
}

/* Link elements whose sheet came or failed get load or error, as img elements do; pages
   load sheets with media=print and set media=all when they come. */
static void tell_sheets(void)
{
    if (!page_dom || dom_busy() || dom_dirty)
        return;
    uint32_t started = app_api->milliseconds();
    for (unsigned i = 0; i < sheet_count && !dispatch_budget_over(started); ++i)
    {
        sheet_t *sheet = &sheets[i];
        if (sheet->told || !sheet->node || !sheet->url || sheet->imported ||
            (!sheet->text && sheet->wanted))
            continue;
        sheet->told = true;
        dom_dispatch(sheet->node, sheet->text ? "load" : "error", 0);
        /* The handler may have changed the page and with it this list */
        if (dom_dirty)
            return;
    }
}

/* Pages with many photos (news front pages) get more room for them when the machine has it */
static uint32_t picture_budget(void)
{
    static uint32_t budget;
    if (!budget)
    {
        budget = PICTURE_BUDGET;
        system_stats_t stats;
        if (app_api->system_stats(&stats) && stats.free_kib / 8u > PICTURE_BUDGET / 1024u)
            budget = stats.free_kib / 8u >= PICTURE_BUDGET_MOST / 1024u ? PICTURE_BUDGET_MOST
                                                                        : stats.free_kib / 8u * 1024u;
    }
    return budget;
}

static void image_take(uint32_t index, const uint8_t *data, uint32_t size)
{
    pictures_changed = true;
    image_t *image = &images[index];
    image->state = IMAGE_FAILED;
    uint32_t budget = picture_budget();
    uint32_t room = picture_bytes < budget ? (budget - picture_bytes) / 4u : 0;
    uint32_t limit = room < PICTURE_PIXELS ? room : PICTURE_PIXELS;
    /* No data (an error answer such as 403 or 404 keeps its body's size) is no picture at all,
       and not one for the SVG reader either */
    int32_t result = data && size ? picture_decode(data, size, limit, &image->picture) : PICTURE_DAMAGED;
    if (result == PICTURE_UNKNOWN)
        result = svg_decode(data, size, limit, &image->picture);
    if (data && size && result == 0)
    {
        image->state = IMAGE_READY;
        picture_bytes += image->picture.width * image->picture.height * 4u;
    }
    image_shown(index);
}

/* The bytes of a data: address with base64 or %XX escapes undone, in new memory. */
static uint8_t *data_address(const char *text, uint32_t *size)
{
    const char *comma = text;
    while (*comma && *comma != ',')
        ++comma;
    if (!*comma)
        return 0;
    bool base64 = false;
    for (const char *p = text; p + 7 <= comma && !base64; ++p)
        base64 = same_nocase(p, 7, ";base64");
    const char *p = comma + 1;
    uint8_t *data = heap_alloc(text_length(p) + 1);
    if (!data)
        return 0;
    uint32_t used = 0, bits = 0, count = 0;
    for (; *p; ++p)
    {
        if (base64)
        {
            char c = *p;
            int value = c >= 'A' && c <= 'Z'   ? c - 'A'
                        : c >= 'a' && c <= 'z' ? c - 'a' + 26
                        : c >= '0' && c <= '9' ? c - '0' + 52
                        : c == '+' || c == '-' ? 62
                        : c == '/' || c == '_' ? 63
                                               : -1;
            if (value < 0)
                continue;
            bits = bits << 6 | (uint32_t)value;
            count += 6;
            if (count >= 8)
            {
                count -= 8;
                data[used++] = (uint8_t)(bits >> count);
            }
        }
        else if (*p == '%' && hex_digit(p[1]) >= 0 && hex_digit(p[2]) >= 0)
        {
            data[used++] = (uint8_t)(hex_digit(p[1]) * 16 + hex_digit(p[2]));
            p += 2;
        }
        else
            data[used++] = (uint8_t)*p;
    }
    *size = used;
    return data;
}

static void show_done(void)
{
    char text[96];
    if (page_full())
        text_copy(text, "The page is too large for the memory; it is cut short.", sizeof(text));
    else
    {
        uint32_t spent = now_ms() - load_started;
        char *p = text_append_number(text_append(text, "Done in "), spent / 1000u);
        p = text_append_number(text_append(p, "."), (spent % 1000u) / 100u);
        p = text_append(p, " s");
        if (script_errors)
            text_append(text_append(text_append_number(text_append(p, ", "), script_errors),
                                    script_errors == 1 ? " script error" : " script errors"),
                        " (about:console)");
    }
    show_status(text);
}

/* Fetches the wanted pictures one by one, those from the disk and data: addresses at once. */
static const char *waiting_font;
/* Requests of scripts since the last picture: pages whose scripts keep adding scripts and
   asking for data would otherwise never get their pictures. */
static unsigned script_turns;

static void fetch_next_image(void)
{
    uint32_t index = 0;
    for (;;)
    {
        bool picture_turn = script_turns >= 2;
        if (pending_kind)
            return;
        if (!picture_turn && root && dynamic_next())
        {
            if (loading())
                ++script_turns;
            return;
        }
        /* Fonts before pictures: text shows in the right face sooner */
        const char *font;
        while (!loading() && (font = fonts_wanted()) != 0)
        {
            if (web_address(font))
            {
                if (request(font, WAIT_FONT))
                {
                    waiting_font = font;
                    announce_done = true;
                    show_status("Loading fonts...");
                    return;
                }
                relayout_wanted |= fonts_take(font, 0, 0);
                continue;
            }
            uint32_t size = 0;
            uint8_t *data = same_nocase(font, 5, "data:") ? data_address(font, &size) : 0;
            relayout_wanted |= fonts_take(font, data, size);
            heap_free(data);
        }
        while (!loading() && next_image(&index))
        {
            image_t *image = &images[index];
            uint32_t size = 0;
            uint8_t *data = 0;
            if (web_address(image->url))
            {
                if (request(image->url, WAIT_IMAGE))
                {
                    dev_log("IMGREQ", image->url, index);
                    script_turns = 0;
                    waiting_image = index;
                    announce_done = true;
                    uint32_t done = 0, total = 0;
                    for (uint32_t i = 0; i < image_count; ++i)
                    {
                        total += images[i].state != IMAGE_IDLE;
                        done += images[i].state >= IMAGE_READY;
                    }
                    char text[80];
                    char *p = text_append_number(text_append(text, "Loading pictures: "), done + 1);
                    text_append(text_append_number(text_append(p, " of "), total), "...");
                    show_status(text);
                    return;
                }
            }
            else if (same_nocase(image->url, 5, "data:"))
                data = data_address(image->url, &size);
            else if (image->url[0] == '/')
                data = read_whole(image->url, &size, FILE_LIMIT);
            image_take(index, data, size);
            heap_free(data);
        }
        if (loading())
            return;
        if (picture_turn)
        {
            /* No picture waits: the scripts go on */
            script_turns = 0;
            continue;
        }
        if (!relayout_wanted)
            break;
        /* The new layout may give boxes to more pictures. */
        relayout_for_pictures();
    }
    if (announce_done)
        show_done();
    announce_done = false;
    update_tools();
}

static void dynamic_answer(const loader_body_t *body, const uint8_t *data)
{
    uint32_t started = app_api->milliseconds();
    profile_start();
    dom_script_loaded(waiting_handle, (const char *)data, body->body_size, body->status < 400);
    dev_log("DYNRUN ms", 0, app_api->milliseconds() - started);
    profile_end(started);
    fetch_next_image();
}

static void font_answer(const loader_body_t *body, const uint8_t *data)
{
    relayout_wanted |= fonts_take(waiting_font, body->status < 400 ? data : 0, body->body_size);
    fetch_next_image();
}

static void image_answer(const loader_body_t *body, const uint8_t *data)
{
    uint32_t started = app_api->milliseconds();
    dev_log("IMGGOT bytes", images[waiting_image].url, body->body_size);
    image_take(waiting_image, body->status < 400 ? data : 0, body->body_size);
    dev_log("IMGTOOK ms", 0, app_api->milliseconds() - started);
    fetch_next_image();
}

/* Answers of the loader */

static bool type_starts(const char *type, const char *prefix)
{
    uint32_t length = text_length(prefix);
    for (uint32_t i = 0; i < length; ++i)
        if (!type[i] || ascii_lower(type[i]) != prefix[i])
            return false;
    return true;
}

static const char *answer_headers;
static uint32_t answer_headers_size;

static void page_answer(const loader_body_t *body, const char *url, const char *type,
                        const uint8_t *data)
{
    char disposition[300] = "";
    uint32_t header_at = 0;
    bool attachment = answer_headers &&
                      answer_header(answer_headers, answer_headers_size, "Content-Disposition", &header_at,
                                    disposition, sizeof(disposition)) &&
                      same_nocase(disposition, 10, "attachment");
    bool shown_kind = !type[0] || type_starts(type, "text/") || type_starts(type, "image/") ||
                      type_starts(type, "application/xhtml") || type_starts(type, "application/json") ||
                      type_starts(type, "application/javascript") || type_starts(type, "application/xml");
    if (!frame_mode && body->status < 400 && body->body_size && (attachment || !shown_kind))
    {
        download(url, disposition, data, body->body_size);
        return;
    }
    char shown[ADDRESS_CAPACITY + 1];
    text_copy(shown, url, sizeof(shown));
    if (fragment[0] && !find_fragment(shown) &&
        text_length(shown) + text_length(fragment) + 2 < sizeof(shown))
        text_append(text_append(shown + text_length(shown), "#"), fragment);
    text_copy(history[history_at].address, shown, sizeof(history[history_at].address));
    text_copy(shown_address, shown, sizeof(shown_address));
    set_address(shown);
    if (frame_mode)
    {
        /* The parent learns where the frame is: the address and its origin */
        static char loaded[ADDRESS_CAPACITY + NET_NAME_CAPACITY + 32];
        text_copy(loaded, url, ADDRESS_CAPACITY + 1);
        uint32_t at = text_length(loaded);
        http_url_t u;
        char origin[NET_NAME_CAPACITY + 24] = "null";
        if (http_parse_url(url, &u))
        {
            char *p = text_append(text_append(origin, u.secure ? "https://" : "http://"), u.host);
            if (u.port != (u.secure ? 443 : 80))
                text_append_number(text_append(p, ":"), u.port);
        }
        text_copy(loaded + at + 1, origin, sizeof(loaded) - at - 1);
        (void)frame_send(embedder, FRAME_LOADED, gui_window(), 0, loaded,
                         at + 1 + text_length(origin));
    }
    bool html =
        !type[0] || type_starts(type, "text/html") || type_starts(type, "application/xhtml");
    bool text = type_starts(type, "text/") || type_starts(type, "application/json") ||
                type_starts(type, "application/javascript") || type_starts(type, "application/xml");
    if (body->status >= 400 && !body->body_size)
    {
        char problem[64];
        text_append(text_append_number(text_append(problem, "The server answered with code "),
                                       body->status),
                    ".");
        show_error(shown, problem);
    }
    else if (html || text)
        open_document(data, body->body_size, type, url, !html);
    else if (type_starts(type, "image/"))
    {
        if (!show_picture(data, body->body_size, url))
            show_error(shown, "The picture cannot be shown: it is damaged, too large or of a "
                              "kind the browser does not know, such as SVG.");
    }
    else
    {
        char problem[200];
        char kind[64];
        text_copy(kind, type, sizeof(kind));
        for (char *p = kind; *p; ++p)
            if (*p == ';')
                *p = '\0';
        text_append(
            text_append(text_append(problem, "The browser cannot show files of the type "), kind),
            ".");
        show_error(shown, problem);
    }
}

static void sheet_answer(const loader_body_t *body, const char *url, const char *type,
                         const uint8_t *data)
{
    (void)type;
    sheet_t *sheet = &sheets[waiting_sheet];
    sheet->wanted = false;
    if (body->status < 400 && body->body_size)
    {
        sheet_set(sheet, (const char *)data, body->body_size);
        if (sheet->text)
            sheet_imports(waiting_sheet, url);
    }
    fetch_next_sheet();
}

static void fetch_failed(const char *problem);
static void fetch_answer(uint32_t status, const char *url, const char *headers,
                         uint32_t headers_size, const uint8_t *body, uint32_t size);

/* importScripts: the loader brings a script while the one that asked for it waits */
static bool sync_done;
static char *sync_text;
static uint32_t sync_size;

static void sync_answer(const loader_body_t *body, const uint8_t *data)
{
    sync_done = true;
    if (body->status >= 400)
        return;
    sync_text = heap_alloc(body->body_size + 1);
    if (sync_text)
    {
        memcpy(sync_text, data, body->body_size);
        sync_text[body->body_size] = '\0';
    }
    sync_size = sync_text ? body->body_size : 0;
}

static void message_now(uint32_t sender, const void *data, uint32_t size);

char *browser_load_sync(const char *url, uint32_t *size)
{
    if (loading() || !web_address(url) || !request(url, WAIT_SYNC))
        return 0;
    sync_done = false;
    sync_text = 0;
    static uint8_t received[MSG_SIZE_LIMIT];
    uint32_t until = now_ms() + 30000u;
    while (!sync_done)
    {
        int32_t left = (int32_t)(until - now_ms());
        uint32_t sender = 0;
        int32_t got = left > 0 ? app_api->msg_receive(received, sizeof(received), &sender,
                                                      (uint32_t)left)
                               : 0;
        if (got <= 0)
        {
            loader_cancel();
            break;
        }
        if (sender && sender == loader_pid)
            message_now(sender, received, (uint32_t)got);
        else
            arrived_meanwhile(received, (uint32_t)got, sender);
    }
    char *text = sync_text;
    *size = text ? sync_size : 0;
    sync_text = 0;
    return text;
}

static void loader_failed(const char *problem)
{
    dev_log("NET! failed", problem, waiting);
    outgoing_release();
    uint8_t why = waiting;
    waiting = WAIT_NONE;
    loader_request = 0;
    if (why == WAIT_PAGE)
        show_error(requested, problem);
    else if (why == WAIT_SHEET)
    {
        sheets[waiting_sheet].wanted = false;
        fetch_next_sheet();
    }
    else if (why == WAIT_IMAGE)
    {
        image_take(waiting_image, 0, 0);
        fetch_next_image();
    }
    else if (why == WAIT_FONT)
    {
        relayout_wanted |= fonts_take(waiting_font, 0, 0);
        fetch_next_image();
    }
    else if (why == WAIT_SCRIPT)
    {
        scripts[script_next].wanted = false;
        run_scripts();
    }
    else if (why == WAIT_SYNC)
        sync_done = true;
    else if (why == WAIT_DYNAMIC)
    {
        dom_script_loaded(waiting_handle, 0, 0, false);
        fetch_next_image();
    }
    else if (why == WAIT_FETCH)
    {
        fetch_failed(problem);
        fetch_next_image();
    }
    update_tools();
}

static void frame_message(const void *data, uint32_t size);

/* Messages that came while a script ran and wait for its end, in their order */
typedef struct held
{
    struct held *next;
    uint32_t sender, size;
    uint8_t data[];
} held_t;
static held_t *held_first, *held_last;

static void message_now(uint32_t sender, const void *data, uint32_t size);

static void hold(const void *data, uint32_t size, uint32_t sender)
{
    held_t *h = heap_alloc((uint32_t)sizeof(*h) + size);
    if (!h)
        return;
    h->next = 0;
    h->sender = sender;
    h->size = size;
    memcpy(h->data, data, size);
    if (held_last)
        held_last->next = h;
    else
        held_first = h;
    held_last = h;
}

/* The messages held until now, for 50 ms at most: those that come meanwhile (a frame may post
   message after message) wait for the next turn, so the window still paints and ticks */
static void release_held(void)
{
    held_t *last = held_last;
    uint32_t start = app_api->milliseconds();
    while (held_first && !dom_busy())
    {
        held_t *h = held_first;
        held_first = h->next;
        if (!held_first)
            held_last = 0;
        bool was_last = h == last;
        message_now(h->sender, h->data, h->size);
        heap_free(h);
        if (was_last || app_api->milliseconds() - start >= 50u)
            break;
    }
}

/* A message taken while a script runs or the browser waits for one answer: what needs no
   script is done at once, the window's events go to the GUI library (its keys and mouse wait for
   the end, as in other browsers) and the rest waits. */
static void arrived_meanwhile(const uint8_t *data, uint32_t size, uint32_t sender)
{
    const frame_message_t *m = (const frame_message_t *)data;
    if (frames_service(sender, data, size))
        return;
    if (frame_mode && sender == embedder && size >= 20 && m->type == FRAME_RELEASE)
    {
        frame_released(m->value);
        return;
    }
    bool for_window = sender == 0 || (sender == gui_compositor() &&
                                      !(frame_mode && size >= 4 && m->type >= GUI_EMBED_FIRST));
    if (for_window)
        gui_busy(data, size, sender);
    else
        hold(data, size, sender);
}

/* Called by the engine now and then while a script runs */
static bool script_service(void *data)
{
    (void)data;
    static uint32_t last;
    uint32_t now = now_ms();
    if (now - last < 20u)
        return false;
    last = now;
    static uint8_t received[MSG_SIZE_LIMIT];
    for (unsigned i = 0; i < 64; ++i)
    {
        uint32_t sender = 0;
        int32_t got = app_api->msg_receive(received, sizeof(received), &sender, 0);
        if (got <= 0)
            break;
        arrived_meanwhile(received, (uint32_t)got, sender);
    }
    return false;
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (held_first)
    {
        hold(data, size, sender);
        release_held();
        return;
    }
    message_now(sender, data, size);
}

static void message_now(uint32_t sender, const void *data, uint32_t size)
{
    if (frames_message(sender, data, size) || video_message(sender, data, size))
        return;
    if (frame_mode && sender == embedder)
    {
        frame_message(data, size);
        return;
    }
    const loader_answer_t *answer = data;
    if (!sender || sender != loader_pid || size < sizeof(*answer) || answer->kind != LOADER_ANSWER)
        return;
    if (answer->id != loader_request)
    {
        if (answer->shm)
        {
            loader_release_t release = {LOADER_RELEASE, answer->shm, answer->id};
            (void)app_api->msg_send(loader_pid, &release, sizeof(release));
        }
        return;
    }
    if (answer->result < 0)
    {
        loader_failed(http_error(answer->result));
        return;
    }
    uintptr_t address = 0;
    uint32_t shared_size = 0;
    if (app_api->shm_map(answer->shm, &address, &shared_size) < 0 || !address)
    {
        loader_failed("The answer could not be read.");
        return;
    }
    /* The loader lets go of the memory first, so its next answer cannot take the same id. */
    loader_release_t release = {LOADER_RELEASE, answer->shm, answer->id};
    (void)app_api->msg_send(loader_pid, &release, sizeof(release));
    const loader_body_t *body = (const loader_body_t *)address;
    uint32_t need = (uint32_t)sizeof(*body) + 3;
    bool fits = shared_size >= need && body->url_size < shared_size &&
                body->type_size < shared_size && body->headers_size < shared_size &&
                body->url_size + body->type_size + body->headers_size <= shared_size - need &&
                body->body_size <=
                    shared_size - need - body->url_size - body->type_size - body->headers_size;
    if (!fits)
    {
        (void)app_api->shm_unmap(answer->shm);
        loader_failed("The answer could not be read.");
        return;
    }
    const char *url = (const char *)(body + 1);
    const char *type = url + body->url_size + 1;
    const char *headers = type + body->type_size + 1;
    const uint8_t *bytes = (const uint8_t *)headers + body->headers_size + 1;
    outgoing_release();
    http_url_t answered;
    if (http_parse_url(outgoing.url, &answered) && cookies_allowed(&answered))
        keep_cookies(&answered, headers, body->headers_size);
    if (redirected(body->status, headers, body->headers_size))
    {
        (void)app_api->shm_unmap(answer->shm);
        update_tools();
        return;
    }
    uint8_t why = waiting;
    loader_request = 0;
    waiting = WAIT_NONE;
    dev_log("NET<", url, body->body_size);
    if (why == WAIT_PAGE)
    {
        answer_headers = headers;
        answer_headers_size = body->headers_size;
        page_answer(body, url, type, bytes);
        answer_headers = 0;
    }
    else if (why == WAIT_SHEET)
        sheet_answer(body, url, type, bytes);
    else if (why == WAIT_IMAGE)
        image_answer(body, bytes);
    else if (why == WAIT_FONT)
        font_answer(body, bytes);
    else if (why == WAIT_SCRIPT)
        script_answer(body, bytes);
    else if (why == WAIT_DYNAMIC)
        dynamic_answer(body, bytes);
    else if (why == WAIT_FETCH)
    {
        fetch_answer(body->status, url, headers, body->headers_size, bytes, body->body_size);
        fetch_next_image();
    }
    else if (why == WAIT_SYNC)
        sync_answer(body, bytes);
    (void)app_api->shm_unmap(answer->shm);
    update_tools();
    page_work(false);
}

static void child_ended(uint32_t pid, int32_t code)
{
    if (frames_child_ended(pid))
        return;
    if (video_child_ended(pid))
    {
        (void)app_api->wait((int32_t)pid, &code);
        return;
    }
    (void)app_api->wait((int32_t)pid, &code);
    if (pid != loader_pid)
        return;
    loader_pid = 0;
    if (loader_request)
        loader_failed("The loader of the browser stopped.");
    page_work(false);
}

/* Forms */

static const char *attribute(const node_t *node, const char *name)
{
    return node_attribute_text(node, name);
}

static bool attribute_is(const node_t *node, const char *name, const char *value)
{
    const char *text = attribute(node, name);
    return text && same_nocase(text, text_length(text), value);
}

enum
{
    CONTROL_NONE,
    CONTROL_TEXT,
    CONTROL_CHECK,
    CONTROL_RADIO,
    CONTROL_SUBMIT,
    CONTROL_RESET,
    CONTROL_BUTTON,
    CONTROL_SELECT,
    CONTROL_OTHER
};

static int control_kind(const node_t *node)
{
    if (!node || node->type != NODE_ELEMENT || node->foreign)
        return CONTROL_NONE;
    if (node->tag == TAG_TEXTAREA)
        return CONTROL_TEXT;
    if (node->tag == TAG_SELECT)
        return CONTROL_SELECT;
    if (node->tag == TAG_BUTTON)
        return attribute_is(node, "type", "button")  ? CONTROL_BUTTON
               : attribute_is(node, "type", "reset") ? CONTROL_RESET
                                                     : CONTROL_SUBMIT;
    if (node->tag != TAG_INPUT)
        return CONTROL_NONE;
    static const char *const others[] = {"hidden", "file", "range", "color", "image"};
    if (attribute_is(node, "type", "checkbox"))
        return CONTROL_CHECK;
    if (attribute_is(node, "type", "radio"))
        return CONTROL_RADIO;
    if (attribute_is(node, "type", "submit"))
        return CONTROL_SUBMIT;
    if (attribute_is(node, "type", "reset"))
        return CONTROL_RESET;
    if (attribute_is(node, "type", "button"))
        return CONTROL_BUTTON;
    for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); ++i)
        if (attribute_is(node, "type", others[i]))
            return i == 4 ? CONTROL_SUBMIT : CONTROL_OTHER;
    return CONTROL_TEXT;
}

static node_t *form_of(node_t *node)
{
    for (; node; node = node->parent)
        if (node->type == NODE_ELEMENT && node->tag == TAG_FORM)
            return node;
    return 0;
}

/* The text of a field: what was typed, or what the page put there. */
static const char *field_value(const node_t *node, char *buffer, uint32_t capacity)
{
    if (node->value)
        return node->value;
    if (node->tag == TAG_TEXTAREA)
    {
        node_t *copy = (node_t *)node;
        uint32_t used = 0;
        for (const node_t *child = copy->first; child; child = child->next)
            if (child->type == NODE_TEXT)
                for (uint32_t i = 0; i < child->length && used + 1 < capacity; ++i)
                    buffer[used++] = child->text[i];
        buffer[used] = '\0';
        return buffer[0] == '\n' ? buffer + 1 : buffer;
    }
    const char *value = attribute(node, "value");
    return value ? value : "";
}

static node_t *next_option(node_t *select, node_t *option)
{
    node_t *node = option ? option : select;
    do
    {
        if (node->first && (node == select || node->tag == TAG_OPTGROUP))
            node = node->first;
        else
        {
            while (node != select && !node->next)
                node = node->parent;
            if (node == select)
                return 0;
            node = node->next;
        }
    } while (node->type != NODE_ELEMENT || node->tag != TAG_OPTION);
    return node;
}

static void option_label(const node_t *option, char *text, uint32_t capacity)
{
    const char *label = attribute(option, "label");
    if (label && *label)
        text_copy(text, label, capacity);
    else
        node_text(option, text, capacity);
}

/* Bytes that grow on the heap */
typedef struct
{
    uint8_t *data;
    uint32_t size, capacity;
    bool failed;
} grow_t;

static void grow_put(grow_t *g, const void *part, uint32_t length)
{
    if (g->failed)
        return;
    if (g->size + length + 1 > g->capacity)
    {
        uint32_t capacity = g->capacity ? g->capacity : 1024u;
        while (capacity < g->size + length + 1)
            capacity *= 2;
        uint8_t *bigger = heap_resize(g->data, capacity);
        if (!bigger)
        {
            g->failed = true;
            return;
        }
        g->data = bigger;
        g->capacity = capacity;
    }
    memcpy(g->data + g->size, part, length);
    g->size += length;
    g->data[g->size] = 0;
}

static void grow_text(grow_t *g, const char *text)
{
    grow_put(g, text, text_length(text));
}

/* Percent-encoding of application/x-www-form-urlencoded */
static void grow_encoded(grow_t *g, const char *text)
{
    char part[4 * 64 + 1];
    while (*text)
    {
        char *out = part;
        const char *stop = text;
        for (unsigned n = 0; *stop && n < 64; ++n)
            ++stop;
        char chunk[65];
        memcpy(chunk, text, (uint32_t)(stop - text));
        chunk[stop - text] = '\0';
        encode_part(&out, part + sizeof(part), chunk);
        grow_text(g, part);
        text = stop;
    }
}

/* A name in a multipart header: quotes and line ends are escaped */
static void grow_quoted(grow_t *g, const char *text)
{
    for (; *text; ++text)
        grow_text(g, *text == '"'    ? "%22"
                     : *text == '\r' ? "%0D"
                     : *text == '\n' ? "%0A"
                                     : (char[2]){*text, 0});
}

typedef struct
{
    const char *name;
    char *value; /* heap */
    bool file;
} form_entry_t;

#define FORM_ENTRY_LIMIT 512u

/* The entries a form sends: false when it has a password and goes with POST */
static bool form_entries(node_t *form, node_t *submitter, bool post, form_entry_t *entries,
                         uint32_t *count)
{
    static char buffer[FIELD_CAPACITY];
    char option[256];
    *count = 0;
    for (node_t *node = form->first; node && *count < FORM_ENTRY_LIMIT;
         node = next_inside(node, form))
    {
        int kind = control_kind(node);
        const char *name = kind ? attribute(node, "name") : 0;
        if (!name || !*name || attribute(node, "disabled"))
            continue;
        if (post && attribute_is(node, "type", "password"))
            return false;
        const char *value = 0;
        bool file = false;
        if (kind == CONTROL_TEXT || (kind == CONTROL_OTHER && attribute_is(node, "type", "hidden")))
            value = field_value(node, buffer, sizeof(buffer));
        else if (kind == CONTROL_OTHER && attribute_is(node, "type", "file"))
        {
            value = "";
            file = true;
        }
        else if ((kind == CONTROL_CHECK || kind == CONTROL_RADIO) && node->checked)
        {
            value = attribute(node, "value");
            if (!value)
                value = "on";
        }
        else if (kind == CONTROL_SUBMIT && node == submitter)
        {
            value = attribute(node, "value");
            if (!value)
                value = "";
        }
        else if (kind == CONTROL_SELECT)
        {
            node_t *chosen = 0;
            for (node_t *o = next_option(node, 0); o; o = next_option(node, o))
                if (!chosen || o->checked)
                {
                    chosen = o;
                    if (o->checked)
                        break;
                }
            if (chosen)
            {
                value = attribute(chosen, "value");
                if (!value)
                {
                    option_label(chosen, option, sizeof(option));
                    value = option;
                }
            }
        }
        if (!value)
            continue;
        uint32_t length = text_length(value);
        char *copy = heap_alloc(length + 1);
        if (!copy)
            continue;
        memcpy(copy, value, length + 1);
        entries[(*count)++] = (form_entry_t){name, copy, file};
    }
    return true;
}

/* Sends a form; submitter is the button pressed, if any. Its formaction, formmethod and
   formenctype win over those of the form. */
static void submit(node_t *form, node_t *submitter)
{
    if (!form)
        return;
    const char *method = submitter ? attribute(submitter, "formmethod") : 0;
    if (!method)
        method = attribute(form, "method");
    bool post = method && same_nocase(method, text_length(method), "post");
    if (method && same_nocase(method, text_length(method), "dialog"))
        return;
    const char *enctype = submitter ? attribute(submitter, "formenctype") : 0;
    if (!enctype)
        enctype = attribute(form, "enctype");
    bool multipart = post && enctype && same_nocase(enctype, 19, "multipart/form-data");
    bool plain = post && enctype && same_nocase(enctype, 10, "text/plain");
    char target[ADDRESS_CAPACITY + 1];
    const char *action = submitter ? attribute(submitter, "formaction") : 0;
    if (!action || !*action)
        action = attribute(form, "action");
    if (!resolve(action && *action ? action : shown_address, target, sizeof(target)))
    {
        show_status("The form sends to an address the browser cannot open.");
        return;
    }
    static form_entry_t entries[FORM_ENTRY_LIMIT];
    uint32_t count = 0;
    if (!form_entries(form, submitter, post, entries, &count))
    {
        for (uint32_t i = 0; i < count; ++i)
            heap_free(entries[i].value);
        show_status("This form sends a password with POST, which the browser does not do.");
        return;
    }
    grow_t body = {0};
    char boundary[48] = "----SYtemFormBoundary";
    if (multipart)
    {
        uint8_t random[8];
        app_api->random(random, sizeof(random));
        char *p = boundary + text_length(boundary);
        for (unsigned i = 0; i < sizeof(random); ++i)
            p = text_append_hex(p, random[i], 2);
    }
    for (uint32_t i = 0; i < count; ++i)
    {
        const form_entry_t *e = &entries[i];
        if (multipart)
        {
            grow_text(&body, "--");
            grow_text(&body, boundary);
            grow_text(&body, "\r\nContent-Disposition: form-data; name=\"");
            grow_quoted(&body, e->name);
            grow_text(&body, e->file ? "\"; filename=\"\"\r\nContent-Type: "
                                       "application/octet-stream\r\n\r\n"
                                     : "\"\r\n\r\n");
            grow_text(&body, e->value);
            grow_text(&body, "\r\n");
        }
        else if (plain)
        {
            grow_text(&body, e->name);
            grow_text(&body, "=");
            grow_text(&body, e->value);
            grow_text(&body, "\r\n");
        }
        else
        {
            if (i)
                grow_text(&body, "&");
            grow_encoded(&body, e->name);
            grow_text(&body, "=");
            grow_encoded(&body, e->value);
        }
        heap_free(e->value);
    }
    if (multipart)
    {
        grow_text(&body, "--");
        grow_text(&body, boundary);
        grow_text(&body, "--\r\n");
    }
    if (body.failed)
    {
        heap_free(body.data);
        show_status("The form is too big to send.");
        return;
    }
    if (post && web_address(target))
    {
        heap_free(form_post.body);
        form_post.body = body.data ? body.data : heap_alloc(1);
        form_post.size = body.size;
        if (multipart)
            text_append(text_append(form_post.type, "multipart/form-data; boundary="), boundary);
        else
            text_copy(form_post.type,
                      plain ? "text/plain;charset=UTF-8" : "application/x-www-form-urlencoded",
                      sizeof(form_post.type));
        text_copy(referrer_source, shown_address, sizeof(referrer_source));
        navigate(target, true);
        return;
    }
    /* GET: the entries become the query, which replaces the one of the action */
    char *query = target;
    while (*query && *query != '?' && *query != '#')
        ++query;
    *query = '\0';
    if (body.size && text_length(target) + 1 + body.size < sizeof(target))
        text_append(text_append(query, "?"), (const char *)body.data);
    heap_free(body.data);
    text_copy(referrer_source, shown_address, sizeof(referrer_source));
    navigate(target, true);
}

/* The first submit button of a form, pressed by Enter in its fields. */
static node_t *default_button(node_t *form)
{
    for (node_t *node = form ? form->first : 0; node; node = next_inside(node, form))
        if (control_kind(node) == CONTROL_SUBMIT)
            return node;
    return 0;
}

static void reset_form(node_t *form)
{
    for (node_t *node = form->first; node; node = next_inside(node, form))
    {
        int kind = control_kind(node);
        if (kind == CONTROL_TEXT && node->value)
        {
            static char buffer[FIELD_CAPACITY];
            char *value = node->value;
            node->value = 0;
            text_copy(value, field_value(node, buffer, sizeof(buffer)), node->value_capacity);
            node->value = value;
            node->caret = text_length(value);
        }
        else if (kind == CONTROL_CHECK || kind == CONTROL_RADIO)
            node->checked = attribute(node, "checked") != 0;
        else if (node->type == NODE_ELEMENT && node->tag == TAG_OPTION)
            node->checked = attribute(node, "selected") != 0;
    }
    repaint_all();
}

/* Text fields */

static void focus_field(node_t *node)
{
    node_t *old = focus_node;
    if (old != node)
        focus_moved(old ? old : script_focus, node);
    if (node)
        script_focus = 0;
    if (node && !node->value)
    {
        static char buffer[FIELD_CAPACITY];
        const char *initial = field_value(node, buffer, sizeof(buffer));
        page_view(false);
        char *value = page_alloc(FIELD_CAPACITY);
        if (!value)
            return;
        text_copy(value, initial, FIELD_CAPACITY);
        node->value = value;
        node->value_capacity = FIELD_CAPACITY;
        node->caret = text_length(value);
    }
    focus_node = node;
    focus_sum = node && node->value ? value_sum(node->value) : 0;
    caret_on = true;
    caret_time = now_ms();
    if (old && old != node)
        repaint_node(old);
    if (node)
        repaint_node(node);
    if (old != node)
        update_state();
}

static uint32_t field_limit(const node_t *node)
{
    uint32_t limit = node->value_capacity - 1, wanted;
    const char *most = attribute(node, "maxlength");
    if (most && text_parse_number(most, &wanted) && wanted < limit)
        limit = wanted;
    return limit;
}

static void field_insert(const char *text, uint32_t count)
{
    node_t *node = focus_node;
    if (!node || !node->value || attribute(node, "readonly"))
        return;
    bool area = node->tag == TAG_TEXTAREA;
    uint32_t length = text_length(node->value), limit = field_limit(node);
    uint32_t caret = node->caret > length ? length : node->caret;
    for (uint32_t i = 0; i < count && length < limit; ++i)
    {
        char c = text[i];
        if (c == '\r' || (c == '\n' && !area) || ((uint8_t)c < 0x20 && c != '\n' && c != '\t'))
            continue;
        memmove(node->value + caret + 1, node->value + caret, length - caret + 1);
        node->value[caret++] = c;
        ++length;
    }
    node->caret = caret;
}

static void field_paste(const char *text, unsigned length)
{
    field_insert(text, length);
    caret_on = true;
    caret_time = now_ms();
    repaint_node(focus_node);
}

/* Keys for the text field with the caret; false for keys it leaves to the page. */
static bool field_key(uint8_t key, uint8_t mods)
{
    node_t *node = focus_node;
    char *value = node->value;
    if (!value)
        return false;
    uint32_t length = text_length(value);
    uint32_t caret = node->caret > length ? length : node->caret;
    bool area = node->tag == TAG_TEXTAREA, fixed = attribute(node, "readonly") != 0;
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'v' || key == 'V')
            ui_paste(field_paste);
        else if (key == 'c' || key == 'C')
            ui_copy(value, length);
        else
            return false;
        return true;
    }
    if (mods & KEY_MOD_ALT)
        return false;
    switch (key)
    {
    case '\b':
        if (!fixed && caret)
        {
            uint32_t start = caret - 1;
            while (start && ((uint8_t)value[start] & 0xC0) == 0x80)
                --start;
            memmove(value + start, value + caret, length - caret + 1);
            caret = start;
        }
        break;
    case KEY_DELETE:
        if (!fixed && caret < length)
        {
            uint32_t stop = caret + 1;
            while (stop < length && ((uint8_t)value[stop] & 0xC0) == 0x80)
                ++stop;
            memmove(value + caret, value + stop, length - stop + 1);
        }
        break;
    case KEY_LEFT:
        while (caret && ((uint8_t)value[--caret] & 0xC0) == 0x80)
            ;
        break;
    case KEY_RIGHT:
        if (caret < length)
            for (++caret; caret < length && ((uint8_t)value[caret] & 0xC0) == 0x80;)
                ++caret;
        break;
    case KEY_HOME:
        while (area && caret && value[caret - 1] != '\n')
            --caret;
        caret = area ? caret : 0;
        break;
    case KEY_END:
        while (area && caret < length && value[caret] != '\n')
            ++caret;
        caret = area ? caret : length;
        break;
    case '\n':
        if (!area)
        {
            node_t *form = form_of(node);
            user_submit(form, default_button(form));
            return true;
        }
        node->caret = caret;
        field_insert("\n", 1);
        caret = node->caret;
        break;
    case 27:
        focus_field(0);
        return true;
    default:
        if (key < 0x20 || key >= 0x7F)
            return false;
        node->caret = caret;
        field_insert((const char *)&key, 1);
        caret = node->caret;
        break;
    }
    node->caret = caret;
    caret_on = true;
    caret_time = now_ms();
    repaint_node(node);
    return true;
}

/* Find on page */

static const box_t *next_box(const box_t *box)
{
    if (box->first)
        return box->first;
    while (box && !box->next)
        box = box->parent;
    return box ? box->next : 0;
}

static bool fragment_match(const fragment_t *piece, uint32_t from, uint32_t *at)
{
    const char *text = piece->box->text + piece->offset;
    uint32_t wanted = text_length(find_text);
    for (uint32_t i = from; i + wanted <= piece->length; ++i)
    {
        uint32_t k = 0;
        while (k < wanted && ascii_lower(text[i + k]) == ascii_lower(find_text[k]))
            ++k;
        if (k == wanted)
        {
            *at = i;
            return true;
        }
    }
    return false;
}

static void find_next(void)
{
    if (!root || !find_text[0])
        return;
    const fragment_t *start = found;
    uint32_t start_offset = found ? found_offset + 1 : 0;
    bool passed = !start;
    found = 0;
    for (int round = 0; round < 2 && !found; ++round)
    {
        for (const box_t *box = root; box && !found; box = next_box(box))
            for (const line_t *line = box->lines; line && !found; line = line->next)
                for (const fragment_t *piece = line->first; piece; piece = piece->next)
                {
                    uint32_t from = 0, at;
                    if (piece->kind != FRAGMENT_TEXT || !piece->box->text ||
                        piece->box->style->hidden)
                        continue;
                    if (!passed)
                    {
                        if (piece != start)
                            continue;
                        passed = true;
                        from = start_offset;
                    }
                    if (fragment_match(piece, from, &at))
                    {
                        found = piece;
                        found_offset = at;
                        break;
                    }
                }
        passed = true;
    }
    if (!found)
    {
        show_status("The text is not on this page.");
        repaint_all();
        return;
    }
    int32_t w = view->area.w, h = view->area.h;
    int32_t x = scroll_x, y = shown_y();
    if (found->y < y || found->y + found->h > y + h)
        y = found->y - h / 3;
    if (found->x < x || found->x + 40 > x + w)
        x = found->x - w / 3;
    scroll_to(x, y);
    repaint_all();
    show_status("Found. F3 finds the next one.");
}

static void find_ask(void)
{
    if (!root)
        return;
    char text[FIND_CAPACITY];
    text_copy(text, find_text, sizeof(text));
    if (!gui_prompt("Find", "Find on this page:", text, sizeof(text)) || !text[0])
        return;
    text_copy(find_text, text, sizeof(find_text));
    found = 0;
    find_next();
}

/* Settings that need a new layout */

static void relayout_keeping_place(void)
{
    if (!document || page_loading())
    {
        repaint_all();
        return;
    }
    uint32_t place = page_height > 0 ? (uint32_t)scroll_y * 1000u / (uint32_t)page_height : 0;
    layout_now();
    scroll_x = scroll_y = 0;
    scroll_to(0, (int32_t)((uint32_t)page_height * place / 1000u));
    update_bars();
    repaint_all();
    if (!loading())
        fetch_next_image();
}

static void set_zoom(int32_t zoom)
{
    if (zoom == settings.zoom)
        return;
    settings.zoom = zoom;
    (void)settings_write();
    relayout_keeping_place();
    char text[40];
    text_append(text_append_number(text_append(text, "Zoom "), (uint32_t)zoom), "%");
    show_status(text);
}

static void zoom_step(int direction)
{
    static const int32_t steps[] = {30,  50,  67,  80,  90,  100, 110,
                                    120, 133, 150, 170, 200, 240, 300};
    const unsigned count = sizeof(steps) / sizeof(steps[0]);
    unsigned i = 0;
    while (i + 1 < count && steps[i] < settings.zoom)
        ++i;
    if (direction > 0 && steps[i] <= settings.zoom && i + 1 < count)
        ++i;
    else if (direction < 0 && i > 0)
        --i;
    set_zoom(steps[i]);
}

/* Mouse */

static node_t *link_at(node_t *node)
{
    for (; node; node = node_flat_parent(node))
        if (node->type == NODE_ELEMENT && node->tag == TAG_A && !node->foreign &&
            attribute(node, "href"))
            return node;
    return 0;
}

static bool is_label(const node_t *node)
{
    return node->type == NODE_ELEMENT && node->tag == TAG_OTHER &&
           node->name == atom_lower("label", 5);
}

static node_t *control_at(node_t *node)
{
    for (; node; node = node_flat_parent(node))
        if (control_kind(node) ||
            (node->type == NODE_ELEMENT && node->tag == TAG_SUMMARY && node->parent &&
             node->parent->tag == TAG_DETAILS) ||
            is_label(node))
            return node;
    return 0;
}

static bool link_address(const node_t *link, char *out, uint32_t capacity)
{
    const char *href = link ? attribute(link, "href") : 0;
    return href && resolve(href, out, capacity);
}

static void hover(const node_t *link)
{
    if (link == hover_link)
        return;
    hover_link = link;
    char target[ADDRESS_CAPACITY + 1];
    if (link && link_address(link, target, sizeof(target)))
    {
        show_status(target);
    }
    else if (!link && !loading())
        show_status("");
}

static void follow(const node_t *link)
{
    char target[ADDRESS_CAPACITY + 1];
    const char *href = link ? attribute(link, "href") : 0;
    while (href && is_space(*href))
        ++href;
    if (href && same_nocase(href, 11, "javascript:"))
    {
        run_address(href + 11);
        return;
    }
    if (link_address(link, target, sizeof(target)))
    {
        const char *rel = attribute(link, "rel");
        if (!rel || !has_token(rel, "noreferrer"))
            text_copy(referrer_source, shown_address, sizeof(referrer_source));
        navigate(target, true);
    }
    else
        show_status("The link needs scripts or another program.");
}

static void new_window(const char *target)
{
    if (frame_mode)
    {
        browser_frame_open(target ? target : "");
        return;
    }
    int32_t pid = gui_launch(program_path, target && *target ? target : 0);
    if (pid < 0)
        show_status(gui_error_text(pid));
}

static void toggle_details(node_t *details)
{
    const char *open = atom_lower("open", 4);
    attribute_t **link = &details->attributes;
    while (*link && (*link)->name != open)
        link = &(*link)->next;
    if (*link)
        *link = (*link)->next;
    else
    {
        page_view(false);
        attribute_t *added = page_alloc(sizeof(attribute_t));
        if (!added)
            return;
        added->name = open;
        added->value = page_text("", 0);
        added->next = details->attributes;
        details->attributes = added;
    }
    int32_t x = scroll_x, y = scroll_y;
    layout_now();
    scroll_x = scroll_y = 0;
    scroll_to(x, y);
    update_bars();
    repaint_all();
}

static void choose_option(node_t *select, int x, int y)
{
    enum
    {
        OPTION_LIMIT = 40
    };
    static char labels[OPTION_LIMIT][64];
    gui_menu_item_t items[OPTION_LIMIT] = {{0, 0}};
    node_t *options[OPTION_LIMIT];
    unsigned count = 0;
    for (node_t *o = next_option(select, 0); o && count < OPTION_LIMIT; o = next_option(select, o))
    {
        option_label(o, labels[count], sizeof(labels[count]));
        items[count].label = labels[count];
        items[count].flags = (uint8_t)((o->checked ? MENU_CHECKED : 0) |
                                       (attribute(o, "disabled") ? MENU_DISABLED : 0));
        options[count++] = o;
    }
    if (!count)
        return;
    int chosen = gui_menu(view->area.x + x, view->area.y + y, items, count);
    if (chosen < 0 || (unsigned)chosen >= count)
        return;
    bool many = attribute(select, "multiple") != 0;
    for (unsigned i = 0; i < count; ++i)
        if ((int)i == chosen)
            options[i]->checked = many ? !options[i]->checked : true;
        else if (!many)
            options[i]->checked = false;
    repaint_node(select);
    control_changed(select);
}

static void activate(node_t *node, int x, int y)
{
    if (is_label(node))
    {
        const char *target = attribute(node, "for");
        node_t *control = target && *target ? node_find_id(document, target) : 0;
        for (node_t *inner = node->first; !control && inner; inner = next_inside(inner, node))
            if (control_kind(inner))
                control = inner;
        if (!control || control == node || is_label(control))
            return;
        node = control;
    }
    if (attribute(node, "disabled"))
        return;
    switch (control_kind(node))
    {
    case CONTROL_TEXT:
        focus_field(node);
        break;
    case CONTROL_CHECK:
        node->checked = !node->checked;
        repaint_node(node);
        control_changed(node);
        break;
    case CONTROL_RADIO:
    {
        const char *name = attribute(node, "name");
        node_t *scope = form_of(node);
        for (node_t *other = scope ? scope : document; other && name;
             other = next_inside(other, scope ? scope : document))
            if (other != node && control_kind(other) == CONTROL_RADIO &&
                attribute_is(other, "name", name) && form_of(other) == scope)
                other->checked = false;
        bool was = node->checked;
        node->checked = true;
        repaint_all();
        if (!was)
            control_changed(node);
        break;
    }
    case CONTROL_SUBMIT:
        user_submit(form_of(node), node);
        break;
    case CONTROL_RESET:
        if (form_of(node) && page_event(form_of(node), "reset", 0, 0, 0))
            reset_form(form_of(node));
        break;
    case CONTROL_SELECT:
        choose_option(node, x, y);
        break;
    default:
        if (node->type == NODE_ELEMENT && node->tag == TAG_SUMMARY)
            toggle_details(node->parent);
        break;
    }
}

static void context_menu(node_t *link, int x, int y)
{
    gui_menu_item_t items[] = {
        {"Back\tAlt+Left", (uint8_t)(history_at ? 0 : MENU_DISABLED)},
        {"Forward\tAlt+Right", (uint8_t)(history_at + 1 < history_count ? 0 : MENU_DISABLED)},
        {"Reload\tF5", 0},
        {"Open link in new window", (uint8_t)(MENU_SEPARATOR | (link ? 0 : MENU_DISABLED))},
        {"Copy link address", (uint8_t)(link ? 0 : MENU_DISABLED)},
        {"Copy page address", MENU_SEPARATOR},
        {"Find...\tCtrl+F", 0},
    };
    char target[ADDRESS_CAPACITY + 1];
    switch (gui_menu(view->area.x + x, view->area.y + y, items, sizeof(items) / sizeof(items[0])))
    {
    case 0:
        go_back();
        break;
    case 1:
        go_forward();
        break;
    case 2:
        reload();
        break;
    case 3:
        if (link_address(link, target, sizeof(target)))
            new_window(target);
        break;
    case 4:
        if (link_address(link, target, sizeof(target)))
            ui_copy(target, text_length(target));
        break;
    case 5:
        ui_copy(shown_address, text_length(shown_address));
        break;
    case 6:
        find_ask();
        break;
    default:
        break;
    }
}

/* The node under a point of the page */
static node_t *hit_page(int32_t x, int32_t y)
{
    layout_view_scroll(scroll_x, shown_y() + fixed_top());
    return layout_hit(root, x, y);
}

static void view_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    static node_t *down_element; /* where the button went down, for click */
    static bool double_press;
    static int32_t pointer_x, pointer_y;
    /* The toolbar floats over the page */
    if (chrome_mouse(event, x, y))
        return;
    /* Frames take what happens over them. */
    if (event == UI_MOUSE_LEAVE)
        frames_leave();
    else if (root)
    {
        bool wheel = event == UI_MOUSE_WHEEL;
        if (!wheel)
            pointer_x = x, pointer_y = y;
        if (frames_mouse(pointer_x + scroll_x, pointer_y + shown_y(), gui_buttons(), gui_mods(),
                         (int8_t)(wheel ? x : 0)))
        {
            if (event == UI_MOUSE_PRESS && focus_node)
                focus_field(0);
            return;
        }
    }
    if (event == UI_MOUSE_WHEEL)
    {
        if (hover_element &&
            !page_event((node_t *)hover_element, "wheel", 0, 0, (uint8_t)(x < 0 ? 4 : 5)))
            return;
        /* The box under the pointer scrolls first, Shift turns the wheel sideways */
        bool sideways = (gui_mods() & KEY_MOD_SHIFT) != 0;
        node_t *under = root ? hit_page(pointer_x + scroll_x, pointer_y + shown_y()) : 0;
        node_t *scrolled =
            layout_wheel(under, sideways ? x * 48 : 0, sideways ? 0 : x * 48);
        if (scrolled)
        {
            browser_scrolled();
            page_event(scrolled, "scroll", 0, 0, 0);
        }
        else if (css_window_locked())
            ;
        else if (sideways)
            scroll_by_pixels(x * 48, 0);
        else
            scroll_by_pixels(0, x * 48);
        return;
    }
    if (event == UI_MOUSE_LEAVE)
    {
        hover(0);
        if (hover_element)
            page_event((node_t *)hover_element, "mouseout", 0, 0, 0);
        if (hover_element || active_element)
        {
            hover_element = active_element = 0;
            update_state();
        }
        page_work(true);
        return;
    }
    if (!root)
        return;
    node_t *hit = hit_page(x + scroll_x, y + shown_y());
    node_t *element = (node_t *)element_of(hit);
    if (element != hover_element)
    {
        node_t *old = (node_t *)hover_element;
        hover_element = element;
        update_state();
        if (old)
            page_event(old, "mouseout", x, y - lead, 0);
        if (element)
            page_event(element, "mouseover", x, y - lead, 0);
        if (!root)
            return;
        hit = hit_page(x + scroll_x, y + shown_y());
    }
    switch (event)
    {
    case UI_MOUSE_MOVE:
        hover(link_at(hit));
        if (element)
            page_event(element, "mousemove", x, y - lead, 0);
        break;
    case UI_MOUSE_PRESS:
    case UI_MOUSE_DOUBLE:
    {
        active_element = element;
        update_state();
        double_press = event == UI_MOUSE_DOUBLE;
        down_element = element;
        script_focus = 0;
        bool go = !element || page_event(element, "mousedown", x, y - lead, 1);
        if (!root)
            return;
        hit = hit_page(x + scroll_x, y + shown_y());
        node_t *control = control_at(hit);
        pressed_node = control ? control : link_at(hit);
        if (!go)
            break;
        if (control && control_kind(control) == CONTROL_TEXT && !attribute(control, "disabled"))
            focus_field(control);
        else if (focus_node)
            focus_field(0);
        break;
    }
    case UI_MOUSE_RELEASE:
    {
        node_t *control = control_at(hit);
        node_t *target = control ? control : link_at(hit);
        bool go = true;
        if (element)
        {
            page_event(element, "mouseup", x, y - lead, 0);
            if (element == down_element)
            {
                go = page_event(element, "click", x, y - lead, 0);
                if (double_press)
                    page_event(element, "dblclick", x, y - lead, 0);
            }
        }
        if (go && target && target == pressed_node && in_document(target))
        {
            if (control)
                activate(control, x, y);
            else
                follow(target);
        }
        pressed_node = 0;
        down_element = 0;
        if (active_element)
        {
            active_element = 0;
            update_state();
        }
        break;
    }
    case UI_MOUSE_RIGHT:
        if (!element || page_event(element, "contextmenu", x, y - lead, 2))
            context_menu(link_at(hit), x, y);
        break;
    default:
        break;
    }
    page_work(true);
}

static void middle_click(int x, int y)
{
    if (!root || !view || !rect_contains(&view->area, x, y))
        return;
    node_t *link =
        link_at(hit_page(x - view->area.x + scroll_x, y - view->area.y + shown_y()));
    char target[ADDRESS_CAPACITY + 1];
    if (link_address(link, target, sizeof(target)))
        tab_new(target, true);
}

/* Keys */

/* Text typed at once, such as an emoji from the panel: into the page's field with the caret,
   which then gets an input event with it as the data */
static bool view_typed(ui_widget_t *widget, const char *text)
{
    (void)widget;
    if (bar_focus_wanted) /* the address field is on its way */
    {
        if (text_length(bar_typed) + text_length(text) < sizeof(bar_typed))
            text_append(bar_typed + text_length(bar_typed), text);
        return true;
    }
    node_t *node = focus_node;
    uint32_t count = text_length(text);
    if (frame_mode || !node || !node->value || !in_document(node) ||
        text_length(node->value) + count > field_limit(node))
        return false;
    field_insert(text, count);
    caret_on = true;
    caret_time = now_ms();
    repaint_node(node);
    if (page_dom)
    {
        dom_event_t input = {0};
        input.key = text;
        user_gesture = true;
        dom_dispatch(node, "input", &input);
        user_gesture = false;
        page_work(true);
    }
    return true;
}

static bool view_key(ui_widget_t *widget, uint8_t key, uint8_t mods)
{
    (void)widget;
    if (bar_focus_wanted && !(mods & (KEY_MOD_CTRL | KEY_MOD_ALT)) &&
        (key == '\n' || key == '\b' || (key >= ' ' && key < 127)))
    {
        uint32_t length = text_length(bar_typed);
        if (key == '\n')
            bar_enter = true;
        else if (key == '\b' && length)
            bar_typed[length - 1] = 0;
        return true; /* the text comes on its own */
    }
    /* A frame clicked last gets the keys, but not those of the browser itself. */
    char letter = key >= 'A' && key <= 'Z' ? (char)(key - 'A' + 'a') : (char)key;
    bool own = (mods & KEY_MOD_ALT) || key == KEY_F5 || key == KEY_F6 || key == KEY_F3 ||
               ((mods & KEY_MOD_CTRL) && one_of("lrfno+=-0", letter));
    if (!own && frames_key(key, mods))
        return true;
    if (page_dom && !(mods & KEY_MOD_ALT))
    {
        bool handled = page_key(key, mods);
        page_work(true);
        if (handled)
            return true;
    }
    return view_key_default(key, mods);
}

/* What keys do in the page when its scripts let them */
static bool view_key_default(uint8_t key, uint8_t mods)
{
    if (focus_node && field_key(key, mods))
        return true;
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
        return false;
    int32_t page = view->area.h > 80 ? view->area.h - 40 : 40;
    switch (key)
    {
    case KEY_UP:
        scroll_by_pixels(0, -LINE_STEP);
        break;
    case KEY_DOWN:
        scroll_by_pixels(0, LINE_STEP);
        break;
    case KEY_LEFT:
        scroll_by_pixels(-LINE_STEP, 0);
        break;
    case KEY_RIGHT:
        scroll_by_pixels(LINE_STEP, 0);
        break;
    case KEY_PAGE_UP:
        scroll_by_pixels(0, -page);
        break;
    case KEY_PAGE_DOWN:
        scroll_by_pixels(0, page);
        break;
    case ' ':
        scroll_by_pixels(0, mods & KEY_MOD_SHIFT ? -page : page);
        break;
    case KEY_HOME:
        scroll_by_pixels(0, -(1 << 28));
        break;
    case KEY_END:
        scroll_by_pixels(0, 1 << 28);
        break;
    case '\b':
        go_back();
        break;
    default:
        return false;
    }
    return true;
}

static void focus_address(void)
{
    if (bar_small || (address_field->flags & UI_HIDDEN))
    {
        bar_focus_wanted = true; /* once the toolbar is open */
        fold_bar(false);
        return;
    }
    ui_focus(address_field);
    address_field->anchor = 0;
    address_field->caret = (int)text_length(address);
    ui_refresh(address_field);
}

static void open_file(void)
{
    char path[PATH_CAPACITY] = "/";
    if (!page_web && local_base[0] && !text_starts_with(local_base, WEB_FOLDER))
        text_copy(path, local_base, sizeof(path));
    if (ui_open_file("Open a page", 0, path, sizeof(path)))
        navigate(path, true);
}

static void key(uint8_t key, uint8_t mods)
{
    if (frame_mode)
        return;
    bool ctrl = (mods & KEY_MOD_CTRL) != 0, alt = (mods & KEY_MOD_ALT) != 0;
    char letter = key >= 'A' && key <= 'Z' ? (char)(key - 'A' + 'a') : (char)key;
    if (key == '\n' && !ctrl && !alt && ui_focused(address_field))
        go_clicked(0);
    else if ((ctrl && letter == 'l') || key == KEY_F6)
        focus_address();
    else if (alt && key == KEY_LEFT)
        go_back();
    else if (alt && key == KEY_RIGHT)
        go_forward();
    else if (alt && key == KEY_HOME)
        navigate(settings.home, true);
    else if (key == KEY_F5 || (ctrl && letter == 'r'))
        reload();
    else if (key == 27)
    {
        if (loading())
            stop();
        else if (ui_focused(address_field))
        {
            set_address(shown_address);
            ui_focus(view);
        }
    }
    else if (ctrl && letter == 'f')
        find_ask();
    else if (key == KEY_F3)
        find_next();
    else if (ctrl && (key == '+' || key == '='))
        zoom_step(1);
    else if (ctrl && key == '-')
        zoom_step(-1);
    else if (ctrl && key == '0')
        set_zoom(100);
    else if (ctrl && letter == 'n')
        new_window(settings.home);
    else if (ctrl && letter == 'o')
        open_file();
    else if (ctrl && letter == 't')
    {
        tab_new(settings.home, false);
        focus_address();
    }
    else if (ctrl && letter == 'w')
        tab_close(tab_current);
    else if (ctrl && key == '\t' && tab_count > 1)
        tab_choose((tab_current + ((mods & KEY_MOD_SHIFT) ? tab_count - 1 : 1)) % tab_count);
    else if (ctrl && letter == 'd')
        bookmark_toggle(shown_address, title);
    else if (ctrl && letter == 'b')
        navigate("about:bookmarks", true);
    else if (ctrl && letter == 'h')
        navigate("about:history", true);
    else if (ctrl && letter == 'j')
        navigate("about:downloads", true);
}

/* The toolbar */

static void go_clicked(ui_widget_t *widget)
{
    (void)widget;
    char target[ADDRESS_CAPACITY + 1];
    const char *typed = address;
    while (is_space(*typed))
        ++typed;
    if (same_nocase(typed, 11, "javascript:"))
    {
        /* runs on the page shown, like a javascript: link; the field shows the page again */
        text_copy(target, typed + 11, sizeof(target));
        const char *page = dom_address();
        set_address(page ? page : "");
        ui_focus(view);
        run_address(target);
        return;
    }
    typed_address(address, target, sizeof(target));
    if (!target[0])
        return;
    ui_focus(view);
    navigate(target, true);
}

static void about(void)
{
    gui_alert("About Browser",
              "SYtem Browser shows web pages with HTML and CSS and runs their JavaScript.\n"
              "Fonts: Noto, under the SIL Open Font License (/GUI/Fonts/OFL.TXT).");
}

static void menu_at(int x, int y)
{
    gui_menu_item_t items[] = {
        {"Home page\tAlt+Home", 0},
        {"New tab\tCtrl+T", MENU_SEPARATOR},
        {"Close tab\tCtrl+W", 0},
        {"Bookmark this page\tCtrl+D", MENU_SEPARATOR},
        {"Bookmarks\tCtrl+B", 0},
        {"History\tCtrl+H", 0},
        {"Downloads\tCtrl+J", 0},
        {"New window\tCtrl+N", MENU_SEPARATOR},
        {"Open file...\tCtrl+O", 0},
        {"Find on page...\tCtrl+F", MENU_SEPARATOR},
        {"Zoom in\tCtrl++", MENU_SEPARATOR},
        {"Zoom out\tCtrl+-", 0},
        {"Normal size\tCtrl+0", 0},
        {"Serif font for pages", (uint8_t)(MENU_SEPARATOR | (settings.serif ? MENU_CHECKED : 0))},
        {"Page styles", (uint8_t)(settings.styles ? MENU_CHECKED : 0)},
        {"JavaScript", (uint8_t)(settings.scripts ? MENU_CHECKED : 0)},
        {"Console", 0},
        {"Clear cookies and site data", 0},
        {"Use this page as home page", MENU_SEPARATOR},
        {"Copy page address", 0},
        {"About Browser", MENU_SEPARATOR},
    };
    int chosen = gui_menu(x, y, items, sizeof(items) / sizeof(items[0]));
    if (chosen == 0)
    {
        navigate(settings.home, true);
        return;
    }
    if (chosen > 0)
        --chosen;
    switch (chosen)
    {
    case 0:
        tab_new(settings.home, false);
        focus_address();
        return;
    case 1:
        tab_close(tab_current);
        return;
    case 2:
        bookmark_toggle(shown_address, title);
        return;
    case 3:
        navigate("about:bookmarks", true);
        return;
    case 4:
        navigate("about:history", true);
        return;
    case 5:
        navigate("about:downloads", true);
        return;
    }
    if (chosen >= 6)
        chosen -= 6;
    else
        chosen = -1;
    switch (chosen)
    {
    case 0:
        new_window(settings.home);
        break;
    case 1:
        open_file();
        break;
    case 2:
        find_ask();
        break;
    case 3:
        zoom_step(1);
        break;
    case 4:
        zoom_step(-1);
        break;
    case 5:
        set_zoom(100);
        break;
    case 6:
        settings.serif = !settings.serif;
        (void)settings_write();
        relayout_keeping_place();
        break;
    case 7:
        settings.styles = !settings.styles;
        (void)settings_write();
        if (settings.styles)
            reload(); /* the page's sheets were not fetched */
        else
            relayout_keeping_place();
        break;
    case 8:
        settings.scripts = !settings.scripts;
        (void)settings_write();
        reload(); /* the scripts run, or the page comes back without what they did */
        break;
    case 9:
        navigate(CONSOLE_ADDRESS, true);
        break;
    case 10:
    {
        char question[160];
        text_append(text_append_number(text_append(question, "Remove all "), cookies_count()),
                    " cookies and what sites stored in the browser (localStorage)?");
        if (gui_confirm("Clear cookies and site data", question))
        {
            cookies_clear();
            storage_forget_all();
            show_status("Cookies and site data were removed.");
        }
        break;
    }
    case 11:
        if (shown_address[0] && !text_starts_with(shown_address, WEB_FOLDER) &&
            !text_same(shown_address, CONSOLE_ADDRESS))
        {
            text_copy(settings.home, shown_address, sizeof(settings.home));
            show_status(settings_write() ? "This page is now the home page."
                                         : "The settings could not be saved.");
        }
        break;
    case 12:
        ui_copy(shown_address, text_length(shown_address));
        break;
    case 13:
        about();
        break;
    default:
        break;
    }
}

/* The DOM: what scripts of the page ask of the browser (browser/dom.h) */

static bool in_document(const node_t *node)
{
    return node && node_top(node) == document;
}

static node_t *focused(void)
{
    return focus_node ? focus_node : script_focus;
}

static uint32_t value_sum(const char *text)
{
    uint32_t sum = 2166136261u;
    for (; *text; ++text)
        sum = (sum ^ (uint8_t)*text) * 16777619u;
    return sum;
}

static const char *dom_address(void)
{
    static char text[ADDRESS_CAPACITY + 8];
    if (shown_address[0] != '/')
        return shown_address;
    text_append(text_append(text, "file://"), shown_address);
    return text;
}

/* Addresses from scripts: file: ones become paths. */
static const char *script_target(const char *url)
{
    if (same_nocase(url, 7, "file://"))
        return url + 7;
    if (same_nocase(url, 5, "file:"))
        return url + 5;
    return url;
}

/* Pages from the network may not send their scripts to files of the disk. */
static bool script_may_open(const char *url)
{
    return !page_web || web_address(url) || same_nocase(url, 6, "about:");
}

bool browser_sheet_loaded(const node_t *link)
{
    for (unsigned i = 0; i < sheet_count; ++i)
        if (sheets[i].node == link && sheets[i].url && !sheets[i].imported)
            return sheets[i].text != 0;
    return false;
}

void browser_dom_changed(void)
{
    dom_dirty = true;
}

static void relayout_for_pictures(void);


void browser_restyle(node_t *element)
{
    if (dom_dirty || !root || page_loading())
    {
        dom_dirty = true;
        return;
    }
    /* The parent's subtree: selectors with + and ~ reach the siblings after it */
    node_t *top = element->parent && element->parent->type == NODE_ELEMENT ? element->parent : element;
    for (unsigned i = 0; i < restyle_count; ++i)
        if (restyle_nodes[i] == top)
            return;
    if (restyle_count == RESTYLE_LIMIT)
    {
        dom_dirty = true;
        restyle_count = 0;
        return;
    }
    restyle_nodes[restyle_count++] = top;
}

static void repaint_all(void);

/* New styles for the elements that wait for them; a new layout when their layout changed */
static void restyle_waiting(void)
{
    if (!restyle_count)
        return;
    int result = RESTYLE_NONE;
    if (!dom_dirty && root && document)
    {
        page_view(true);
        for (unsigned i = 0; i < restyle_count && result != RESTYLE_LAYOUT; ++i)
            if (in_document(restyle_nodes[i]))
            {
                int got = css_restyle_node(restyle_nodes[i]);
                result = got > result ? got : result;
            }
        page_view(false);
    }
    restyle_count = 0;
    if (result == RESTYLE_LAYOUT || page_bytes() - laid_out_bytes > (4u << 20))
        dom_dirty = true;
    else if (result == RESTYLE_PAINT)
        repaint_all();
}

bool browser_laid_out(void)
{
    return root && !layout_due;
}

box_t *browser_layout(void)
{
    restyle_waiting();
    if (document && view && (dom_dirty || !root))
    {
        if (root)
            relayout_for_pictures();
        else
            layout_now();
    }
    return root;
}

void browser_view_info(int32_t info[7])
{
    int32_t zoom = settings.zoom;
    info[0] = view ? view->area.w * 100 / zoom : 0;
    info[1] = view ? viewport_height() * 100 / zoom : 0;
    info[2] = scroll_x * 100 / zoom;
    info[3] = scroll_y * 100 / zoom;
    info[4] = page_width * 100 / zoom;
    info[5] = page_height * 100 / zoom;
    info[6] = zoom;
}

void browser_scrolled(void)
{
    has_scrolled = true;
    frame_valid = false;
    if (view)
        ui_refresh(view);
}

void browser_scroll(int32_t x, int32_t y)
{
    int32_t most = 1 << 20;
    x = x < 0 ? 0 : x > most ? most : x;
    y = y < 0 ? 0 : y > most ? most : y;
    browser_layout();
    scroll_to(x * settings.zoom / 100, y * settings.zoom / 100);
}

node_t *browser_focus(void)
{
    return focused();
}

void browser_set_focus(node_t *node)
{
    if (node && control_kind(node) == CONTROL_TEXT && !attribute(node, "disabled"))
        focus_field(node);
    else
    {
        if (focus_node)
            focus_field(0);
        script_focus = node;
        update_state();
    }
}

void browser_navigate(const char *url, bool replace)
{
    url = script_target(url);
    if (!script_may_open(url))
        return;
    text_copy(pending_target, url, sizeof(pending_target));
    pending_kind = replace ? 2 : 1;
}

void browser_reload(void)
{
    pending_kind = 3;
}

void browser_history_go(int32_t delta)
{
    pending_delta = delta;
    pending_kind = 4;
}

void browser_history_state(const char *url, bool replace)
{
    url = script_target(url);
    if (replace || !history_count)
    {
        if (!history_count)
            history_count = 1;
        text_copy(history[history_at].address, url, sizeof(history[history_at].address));
    }
    else
        history_push(url);
    text_copy(shown_address, url, sizeof(shown_address));
    set_address(url);
    update_tools();
}

uint32_t browser_history_length(void)
{
    return history_count;
}

const char *browser_address(void)
{
    return dom_address();
}

const char *browser_referrer(void)
{
    return page_referrer;
}

const char *browser_user_agent(void)
{
    http_url_t url;
    const char *address = dom_address();
    return address && http_parse_url(address, &url) && mobile_host(url.host) ? MOBILE_AGENT
                                                                             : USER_AGENT;
}

uint32_t browser_now(void)
{
    return now_ms();
}

void browser_load_script(uint32_t handle, const char *url)
{
    if (load_count == LOAD_QUEUE)
        return;
    url = script_target(url);
    if (!script_may_open(url) && !same_nocase(url, 5, "data:"))
        return;
    const char *kept = page_text(url, text_length(url));
    if (kept)
    {
        load_queue[load_count].handle = handle;
        load_queue[load_count++].url = kept;
    }
}

bool browser_dialog(int kind, const char *text, const char *initial, char *out, uint32_t capacity)
{
    /* A page that opens dialog after dialog cannot keep the window from the user */
    if (++dialog_count > 30)
        return false;
    dev_log("DIALOG", text, (uint32_t)kind);
    char heading[NET_NAME_CAPACITY + 16];
    text_copy(heading, page_web ? base.host : "The page", sizeof(heading));
    char shown[512];
    title_text(text, shown, sizeof(shown));
    if (kind == 0)
    {
        gui_alert(heading, shown);
        return true;
    }
    if (kind == 1)
        return gui_confirm(heading, shown);
    text_copy(out, initial, capacity);
    return gui_prompt(heading, shown, out, capacity);
}

void browser_open(const char *url)
{
    url = script_target(url);
    if (!user_gesture || !script_may_open(url))
    {
        static const char blocked[] = "A window the page wanted to open was blocked.";
        console_add(2, blocked, sizeof(blocked) - 1);
        return;
    }
    new_window(url);
}

void browser_wake(uint32_t delay)
{
    dom_wake = delay == UINT32_MAX ? 0 : (now_ms() + delay) | 1u;
}

void browser_activate(node_t *node)
{
    node_t *link = link_at(node);
    if (link)
        follow(link);
}

void browser_submit(node_t *form, node_t *submitter)
{
    if (form && in_document(form))
        submit(form, submitter);
}

void browser_report(int level, const char *text, uint32_t length)
{
    console_add(level, text, length);
}

/* Events of the user for the page: false when a script canceled what they do. kind 1 is a
   pressed button, 2 the right one, 4 and 5 the wheel up and down. */
static bool page_event(node_t *target, const char *type, int x, int y, uint8_t kind)
{
    if (!page_dom || !target)
        return true;
    int32_t zoom = settings.zoom;
    dom_event_t event = {x * 100 / zoom,
                         y * 100 / zoom,
                         (uint8_t)(kind == 2   ? 2
                                   : kind >= 4 ? kind
                                               : 0),
                         (uint8_t)(kind == 1   ? 1
                                   : kind == 2 ? 2
                                               : 0),
                         0,
                         0,
                         0,
                         0,
                         0};
    user_gesture = true;
    bool go = dom_dispatch(target, type, &event);
    user_gesture = false;
    return go;
}

static void focus_moved(node_t *from, node_t *to)
{
    if (!page_dom)
        return;
    dom_event_t event = {0};
    if (from && in_document(from))
    {
        if (from->value && value_sum(from->value) != focus_sum)
            dom_dispatch(from, "change", 0);
        event.related = to;
        dom_dispatch(from, "blur", &event);
        dom_dispatch(from, "focusout", &event);
    }
    if (to)
    {
        event.related = from;
        dom_dispatch(to, "focus", &event);
        dom_dispatch(to, "focusin", &event);
    }
}

static void control_changed(node_t *node)
{
    if (!page_dom)
        return;
    dom_dispatch(node, "input", 0);
    dom_dispatch(node, "change", 0);
}

/* A form the user sends: submit for its scripts first */
static void user_submit(node_t *form, node_t *submitter)
{
    if (!form)
        return;
    dom_event_t event = {0};
    event.related = submitter;
    user_gesture = true;
    bool go = !page_dom || dom_dispatch(form, "submit", &event);
    user_gesture = false;
    if (go && in_document(form))
        submit(form, submitter);
}

/* A javascript: link, its source with %XX escapes undone */
static void run_address(const char *source)
{
    if (!settings.scripts || !document || console_shown || !script_engine() || !page_dom)
        return;
    uint32_t length = text_length(source), used = 0;
    char *text = heap_alloc(length + 1);
    if (!text)
        return;
    for (const char *p = source; *p; ++p)
        if (*p == '%' && hex_digit(p[1]) >= 0 && hex_digit(p[2]) >= 0)
        {
            text[used++] = (char)(hex_digit(p[1]) * 16 + hex_digit(p[2]));
            p += 2;
        }
        else
            text[used++] = *p;
    user_gesture = true;
    dom_run_address(text, used);
    user_gesture = false;
    heap_free(text);
}

/* Keys go to the page first: keydown, keypress for characters, then what they do, input for
   a field they changed, and keyup. True when the key was used. */
static bool page_key(uint8_t key, uint8_t mods)
{
    node_t *target = focused();
    if (!target || !in_document(target))
        target = node_find_tag(document, TAG_BODY);
    if (!target)
        return view_key_default(key, mods);
    bool ctrl = (mods & KEY_MOD_CTRL) != 0;
    dom_event_t event = {0};
    event.mods = mods;
    event.key_code = key;
    user_gesture = true;
    /* The keys of the browser with Ctrl stay its own. */
    bool go = dom_dispatch(target, "keydown", &event) || ctrl;
    if (go && !ctrl && key >= 0x20 && key < 0x7F)
        go = dom_dispatch(target, "keypress", &event);
    user_gesture = false;
    bool used = !go;
    if (go && document)
    {
        node_t *field = focus_node;
        uint32_t before = field && field->value ? value_sum(field->value) : 0;
        used = view_key_default(key, mods);
        if (page_dom && field && field == focus_node && field->value &&
            value_sum(field->value) != before)
        {
            char data[2] = {(char)key, '\0'};
            dom_event_t input = {0};
            input.key = key >= 0x20 && key < 0x7F ? data : 0;
            input.key_code = key;
            dom_dispatch(field, "input", &input);
        }
    }
    if (page_dom && in_document(target))
        dom_dispatch(target, "keyup", &event);
    return used;
}

/* After scripts changed the page: the pictures it has now, by their addresses */
static void refresh_images(void)
{
    uint32_t count = 0;
    for (node_t *node = document; node; node = next_node(node))
        count += shows_picture(node);
    node_t **nodes = count ? page_alloc(count * (uint32_t)sizeof(node_t *)) : 0;
    if (!images || (count && !nodes))
        return;
    image_nodes = nodes;
    image_node_count = 0;
    static char url[ADDRESS_CAPACITY + 1];
    for (node_t *node = document; node; node = next_node(node))
    {
        if (!shows_picture(node))
            continue;
        const char *source = image_source(node, url, sizeof(url));
        node->picture = 0;
        if (!source)
            continue;
        uint32_t index = 0;
        while (index < image_count && !text_same(images[index].url, source))
            ++index;
        if (index == image_count)
        {
            if (image_count == image_capacity)
            {
                uint32_t more = image_capacity * 2 + 16;
                more = more < IMAGE_LIMIT ? more : IMAGE_LIMIT;
                image_t *grown = more > image_capacity
                                     ? heap_resize(images, more * (uint32_t)sizeof(image_t))
                                     : 0;
                if (!grown)
                    continue;
                images = grown;
                image_capacity = more;
            }
            const char *kept = source == url ? page_text(url, text_length(url)) : source;
            if (!kept)
                continue;
            images[image_count++] = (image_t){.url = kept};
        }
        node->picture = (uint16_t)(index + 1);
        image_nodes[image_node_count++] = node;
    }
    pictures_changed = true;
}

/* <style> elements that scripts added, changed or took away; linked sheets they add are not
   fetched. */
static void refresh_sheets(void)
{
    static sheet_t fresh[SHEET_LIMIT];
    unsigned count = 0;
    bool changed = false;
    const char *media = atom_lower("media", 5), *rel = atom_lower("rel", 3),
               *href = atom_lower("href", 4), *disabled = atom_lower("disabled", 8);
    for (node_t *node = document; node && count < SHEET_LIMIT;)
    {
        bool skip = false;
        bool shadow = node_tree_host(node) != 0;
        if (node->type == NODE_ELEMENT && !node->foreign &&
            (node->tag == TAG_TEMPLATE || (node->tag == TAG_STYLE && shadow)))
            skip = true; /* inert, or read by the scope of its shadow tree */
        else if (node->type == NODE_ELEMENT && node->tag == TAG_STYLE && !node->foreign)
        {
            skip = true;
            uint32_t size, sum = style_sum(node, &size);
            const sheet_override_t *o = override_of(node, sum, size);
            if (o)
                sum ^= o->serial * 2654435761u;
            unsigned i = 0;
            while (i < sheet_count && (sheets[i].node != node || sheets[i].url))
                ++i;
            if (i < sheet_count && sheets[i].sum == sum && sheets[i].raw_size == size)
                fresh[count++] = sheets[i];
            else
            {
                uint32_t used, raw;
                char *text = style_text(node, &used, &sum, &raw);
                if (text)
                {
                    sheet_t *sheet = &fresh[count++];
                    *sheet = (sheet_t){.node = node, .media = node_attribute(node, media)};
                    sheet_set(sheet, text, used);
                    sheet->sum = sum;
                    sheet->raw_size = size;
                    changed = true;
                }
            }
        }
        else if (node->type == NODE_ELEMENT && node->tag == TAG_LINK)
        {
            unsigned before = count;
            const char *now_media = node_attribute(node, media);
            for (unsigned i = 0; i < sheet_count && count < SHEET_LIMIT; ++i)
                if (sheets[i].node == node)
                {
                    sheet_t *sheet = &fresh[count++];
                    *sheet = sheets[i];
                    /* Pages load sheets with media=none and then set it to all */
                    if (!sheet->imported &&
                        !text_same(sheet->media ? sheet->media : "", now_media ? now_media : ""))
                    {
                        sheet->media = now_media;
                        if (sheet->text)
                            sheet_set(sheet, sheet->text + sheet->wrap,
                                      sheet->size - sheet->wrap - (sheet->wrap ? 1u : 0u));
                        changed = true;
                    }
                }
            const char *relation = node_attribute(node, rel);
            const char *target = node_attribute(node, href);
            char *url;
            if (count == before && relation && target && *target &&
                token_in(relation, "stylesheet") && !token_in(relation, "alternate") &&
                !node_attribute(node, disabled) &&
                (url = page_alloc(ADDRESS_CAPACITY + 1)) != 0 &&
                resolve(target, url, ADDRESS_CAPACITY + 1))
            {
                fresh[count++] = (sheet_t){.node = node,
                                           .url = url,
                                           .media = node_attribute(node, media),
                                           .wanted = true,
                                           .late = true,
                                           .shadow = shadow};
                sheets_late = true;
                changed = true;
            }
        }
        node = skip ? node_walk_after(node, 0) : node_walk_next(node, 0);
    }
    /* document.adoptedStyleSheets: known by the document node and no address */
    const adopting_t *a = adopted_by(0);
    for (uint32_t k = 0; a && k < a->count && count < SHEET_LIMIT; ++k)
    {
        const constructed_t *c = constructed_of(a->ids[k]);
        if (!c || !c->text)
            continue;
        fresh[count++] = (sheet_t){.node = document, .text = c->text, .size = c->size};
    }
    for (unsigned i = 0; i < sheet_count && !changed; ++i)
        changed = i >= count || sheets[i].node != fresh[i].node || sheets[i].text != fresh[i].text;
    if (changed || count != sheet_count)
    {
        memcpy(sheets, fresh, count * sizeof(sheet_t));
        sheet_count = count;
    }
}

/* Before a layout after scripts changed the page */
static void dom_refresh(void)
{
    dom_dirty = false;
    if (focus_node && !in_document(focus_node))
        focus_node = 0;
    if (script_focus && !in_document(script_focus))
        script_focus = 0;
    if (pressed_node && !in_document(pressed_node))
        pressed_node = 0;
    if (hover_element && !in_document(hover_element))
        hover_element = 0;
    if (active_element && !in_document(active_element))
        active_element = 0;
    if (target_element && !in_document(target_element))
        target_element = 0;
    refresh_images();
    if (settings.styles && waiting != WAIT_SHEET)
        refresh_sheets();
    node_t *element = node_find_tag(document, TAG_TITLE);
    char text[sizeof(title)];
    text[0] = '\0';
    if (element)
        node_text(element, text, sizeof(text));
    if (text[0] && !text_same(text, title))
        set_title(text);
}

/* The network of scripts. Requests wait in a queue and go to the loader one by one, before the
   pictures. Other origins see the rules of CORS: the browser sends Origin, asks with OPTIONS
   first for requests that are not simple, and gives the page an answer only when the server
   allows the origin; without CORS (no-cors) the page gets an empty, opaque answer. Pages from
   the network may not read files of the disk. */

#define FETCH_LIMIT 64u
#define FETCH_BODY_LIMIT (4u * 1024u * 1024u)

typedef struct
{
    uint32_t id; /* of DOM.JS; 0 for sendBeacon */
    char *url;   /* heap; also the method, headers and body in the same block */
    char method[12];
    char *headers;
    uint8_t *body;
    uint32_t body_size;
    uint8_t mode, credentials;
    bool manual;
    bool cross;     /* to another origin */
    bool preflight; /* OPTIONS first */
    bool file;      /* a file of the disk, for a page of the disk */
    char origin[ADDRESS_CAPACITY / 4];
} fetch_t;

static fetch_t fetch_queue[FETCH_LIMIT];
static uint32_t fetch_count;
static fetch_t fetch_now; /* the one with the loader */
static bool fetch_busy;

enum
{
    MODE_CORS,
    MODE_NO_CORS,
    MODE_SAME_ORIGIN
};

static void page_origin(char *out, uint32_t capacity)
{
    if (!page_web)
    {
        text_copy(out, "null", capacity);
        return;
    }
    char text[NET_NAME_CAPACITY + 24];
    char *p = text_append(text_append(text, base.secure ? "https://" : "http://"), base.host);
    if (base.port != (base.secure ? 443 : 80))
        text_append_number(text_append(p, ":"), base.port);
    text_copy(out, text, capacity);
}

static bool word_in_list(const char *list, const char *word)
{
    uint32_t length = text_length(word);
    for (const char *p = list; *p;)
    {
        while (*p == ' ' || *p == ',' || *p == '\t')
            ++p;
        const char *start = p;
        while (*p && *p != ',')
            ++p;
        const char *end = p;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t'))
            --end;
        bool same = (uint32_t)(end - start) == length;
        for (uint32_t i = 0; i < length && same; ++i)
            same = ascii_lower(start[i]) == ascii_lower(word[i]);
        if (same)
            return true;
        if ((uint32_t)(end - start) == 1 && *start == '*')
            return true;
    }
    return false;
}

/* Headers a page may not set */
static bool forbidden_header(const char *name, uint32_t length)
{
    static const char *const names[] = {"accept-charset",
                                        "accept-encoding",
                                        "access-control-request-headers",
                                        "access-control-request-method",
                                        "connection",
                                        "content-length",
                                        "cookie",
                                        "cookie2",
                                        "date",
                                        "dnt",
                                        "expect",
                                        "host",
                                        "keep-alive",
                                        "origin",
                                        "referer",
                                        "te",
                                        "trailer",
                                        "transfer-encoding",
                                        "upgrade",
                                        "via",
                                        "user-agent"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (text_length(names[i]) == length && same_nocase(name, length, names[i]))
            return true;
    return (length >= 6 && same_nocase(name, 6, "proxy-")) ||
           (length >= 4 && same_nocase(name, 4, "sec-"));
}

/* Headers that keep a request simple, with values that do */
static bool simple_header(const char *name, uint32_t length, const char *value, uint32_t size)
{
    if ((length == 6 && same_nocase(name, 6, "accept")) ||
        (length == 15 && same_nocase(name, 15, "accept-language")) ||
        (length == 16 && same_nocase(name, 16, "content-language")))
        return size <= 128;
    if (length == 12 && same_nocase(name, 12, "content-type"))
        return same_nocase(value, 33, "application/x-www-form-urlencoded") ||
               same_nocase(value, 19, "multipart/form-data") ||
               same_nocase(value, 10, "text/plain");
    return false;
}

static bool simple_method(const char *method)
{
    return text_same(method, "GET") || text_same(method, "HEAD") || text_same(method, "POST");
}

static void fetch_free(fetch_t *f)
{
    heap_free(f->url);
    f->url = 0;
}

bool browser_fetch(uint32_t id, const char *method, const char *url, const char *headers,
                   const uint8_t *body, uint32_t size, int flags, char *error, uint32_t capacity)
{
    if (fetch_count == FETCH_LIMIT)
    {
        text_copy(error, "Too many requests wait", capacity);
        return false;
    }
    if (size > FETCH_BODY_LIMIT)
    {
        text_copy(error, "The body of the request is too big", capacity);
        return false;
    }
    if (!method[0] || text_length(method) > 10 || text_same_nocase(method, "CONNECT") ||
        text_same_nocase(method, "TRACE") || text_same_nocase(method, "TRACK"))
    {
        text_copy(error, "The method is not allowed", capacity);
        return false;
    }
    fetch_t f = {0};
    f.id = id;
    f.mode = (uint8_t)(flags & 3);
    f.credentials = (uint8_t)((flags >> 2) & 3);
    f.manual = (flags & 16) != 0;
    for (unsigned i = 0; method[i] && i + 1 < sizeof(f.method); ++i)
        f.method[i] = text_upper(method[i]);
    /* GET and the like are written in capitals whatever the page wrote; others stay */
    static const char *const known[] = {"DELETE", "GET", "HEAD", "OPTIONS", "POST", "PUT"};
    bool upper = false;
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); ++i)
        upper |= text_same(f.method, known[i]);
    if (!upper)
        text_copy(f.method, method, sizeof(f.method));
    const char *target = script_target(url);
    http_url_t parsed;
    if (target[0] == '/')
    {
        if (page_web)
        {
            text_copy(error, "Pages from the network may not read files of the disk", capacity);
            return false;
        }
        f.file = true;
    }
    else if (!web_address(target) || !http_parse_url(target, &parsed))
    {
        text_copy(error, "The address is not http:// or https://", capacity);
        return false;
    }
    else
        f.cross = !page_web || !same_origin_url(&parsed, &base);
    if (f.cross && f.mode == MODE_SAME_ORIGIN)
    {
        text_copy(error, "The request goes to another origin", capacity);
        return false;
    }
    if (f.cross && f.mode == MODE_NO_CORS && !simple_method(f.method))
    {
        text_copy(error, "Without CORS only GET, HEAD and POST may go", capacity);
        return false;
    }
    page_origin(f.origin, sizeof(f.origin));
    /* The page's headers, without the forbidden ones; whether they keep the request simple */
    grow_t lines = {0};
    bool simple = simple_method(f.method);
    for (const char *line = headers; *line;)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        const char *colon = line;
        while (colon < end && *colon != ':')
            ++colon;
        uint32_t name_length = (uint32_t)(colon - line);
        const char *value = colon < end ? colon + 1 : end;
        while (value < end && *value == ' ')
            ++value;
        const char *value_end = end;
        while (value_end > value && (value_end[-1] == '\r' || value_end[-1] == ' '))
            --value_end;
        if (colon < end && name_length && !forbidden_header(line, name_length))
        {
            if (!simple_header(line, name_length, value, (uint32_t)(value_end - value)))
                simple = false;
            grow_put(&lines, line, name_length);
            grow_text(&lines, ": ");
            grow_put(&lines, value, (uint32_t)(value_end - value));
            grow_text(&lines, "\r\n");
        }
        line = *end ? end + 1 : end;
    }
    if (f.cross && f.mode == MODE_CORS)
    {
        f.preflight = !simple;
        grow_text(&lines, "Origin: ");
        grow_text(&lines, f.origin);
        grow_text(&lines, "\r\n");
    }
    else if (!f.cross && !simple_method(f.method) && page_web)
    {
        grow_text(&lines, "Origin: ");
        grow_text(&lines, f.origin);
        grow_text(&lines, "\r\n");
    }
    if (page_web)
    {
        /* strict-origin-when-cross-origin, without what follows ? */
        char referrer[ADDRESS_CAPACITY + 1];
        text_copy(referrer, shown_address, sizeof(referrer));
        for (char *q = referrer; *q; ++q)
            if (*q == '#' || *q == '?')
                *q = '\0';
        bool down = base.secure && text_starts_with(target, "http://");
        if (!down)
        {
            grow_text(&lines, "Referer: ");
            grow_text(&lines, f.cross ? f.origin : referrer);
            grow_text(&lines, f.cross ? "/\r\n" : "\r\n");
        }
    }
    uint32_t url_length = text_length(target);
    uint32_t total = url_length + 1 + lines.size + 1 + size + 1;
    f.url = lines.failed ? 0 : heap_alloc(total);
    if (!f.url)
    {
        heap_free(lines.data);
        text_copy(error, "Out of memory", capacity);
        return false;
    }
    memcpy(f.url, target, url_length + 1);
    f.headers = f.url + url_length + 1;
    memcpy(f.headers, lines.data ? (const char *)lines.data : "", lines.size + 1);
    heap_free(lines.data);
    f.body = (uint8_t *)f.headers + text_length(f.headers) + 1;
    if (size)
        memcpy(f.body, body, size);
    f.body_size = size;
    fetch_queue[fetch_count++] = f;
    return true;
}

void browser_fetch_cancel(uint32_t id)
{
    for (uint32_t i = 0; i < fetch_count; ++i)
        if (fetch_queue[i].id == id)
        {
            fetch_free(&fetch_queue[i]);
            memmove(&fetch_queue[i], &fetch_queue[i + 1], (fetch_count - i - 1) * sizeof(fetch_t));
            --fetch_count;
            return;
        }
    if (fetch_busy && fetch_now.id == id)
        fetch_now.id = 0; /* its answer is dropped */
}

/* A new page: requests of the old one go, but beacons stay */
static void fetch_forget_page(void)
{
    uint32_t kept = 0;
    for (uint32_t i = 0; i < fetch_count; ++i)
        if (fetch_queue[i].id == 0 && !fetch_queue[i].preflight && !fetch_queue[i].file)
            fetch_queue[kept++] = fetch_queue[i];
        else
            fetch_free(&fetch_queue[i]);
    fetch_count = kept;
    fetch_now.id = 0;
}

static void fetch_done(void)
{
    fetch_free(&fetch_now);
    fetch_busy = false;
}

static void fetch_failed(const char *problem)
{
    char text[200];
    text_append(text_append(text, "Failed to fetch: "), problem);
    dom_fetched(fetch_now.id, 0, fetch_now.url, "", 0, 0, 0, text);
    fetch_done();
}

/* Whether the answer of another origin lets the page see it */
static bool cors_allows(const char *headers, uint32_t size)
{
    char value[ADDRESS_CAPACITY / 4];
    uint32_t at = 0;
    if (!answer_header(headers, size, "Access-Control-Allow-Origin", &at, value, sizeof(value)))
        return false;
    bool with_cookies = fetch_now.credentials == 2;
    if (text_same(value, "*"))
        return !with_cookies;
    if (!text_same(value, fetch_now.origin))
        return false;
    if (!with_cookies)
        return true;
    at = 0;
    return answer_header(headers, size, "Access-Control-Allow-Credentials", &at, value,
                         sizeof(value)) &&
           text_same(value, "true");
}

static bool preflight_allows(uint32_t status, const char *headers, uint32_t size)
{
    if (status < 200 || status > 299 || !cors_allows(headers, size))
        return false;
    bool with_cookies = fetch_now.credentials == 2;
    static char list[2048];
    uint32_t at = 0;
    list[0] = '\0';
    (void)answer_header(headers, size, "Access-Control-Allow-Methods", &at, list, sizeof(list));
    if (!simple_method(fetch_now.method) &&
        !(word_in_list(list, fetch_now.method) && (!with_cookies || !text_same(list, "*"))))
        return false;
    at = 0;
    list[0] = '\0';
    (void)answer_header(headers, size, "Access-Control-Allow-Headers", &at, list, sizeof(list));
    for (const char *line = fetch_now.headers; *line;)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        const char *colon = line;
        while (colon < end && *colon != ':')
            ++colon;
        char name[64];
        uint32_t length = (uint32_t)(colon - line) < sizeof(name) ? (uint32_t)(colon - line) : 0;
        memcpy(name, line, length);
        name[length] = '\0';
        const char *value = colon + 2 < end ? colon + 2 : end;
        bool own = text_same_nocase(name, "Origin") || text_same_nocase(name, "Referer");
        if (length && !own && !simple_header(name, length, value, (uint32_t)(end - value)) &&
            !(word_in_list(list, name) && !(with_cookies && text_same(list, "*"))))
            return false;
        line = *end ? end + 1 : end;
    }
    return true;
}

/* The headers the page may read: never Set-Cookie, and of other origins only the simple ones
   and those the server exposes. */
static void visible_headers(const char *headers, uint32_t size, grow_t *out)
{
    static char exposed[2048];
    exposed[0] = '\0';
    uint32_t at = 0;
    bool cors = fetch_now.cross;
    if (cors)
        (void)answer_header(headers, size, "Access-Control-Expose-Headers", &at, exposed,
                            sizeof(exposed));
    static const char *const simple[] = {"cache-control", "content-language", "content-length",
                                         "content-type",  "expires",          "last-modified",
                                         "pragma"};
    const char *end_all = headers + size;
    bool first = true;
    for (const char *line = headers; line < end_all;)
    {
        const char *end = line;
        while (end < end_all && *end != '\n')
            ++end;
        const char *colon = line;
        while (colon < end && *colon != ':')
            ++colon;
        uint32_t length = (uint32_t)(colon - line);
        bool keep = first;
        if (!first && colon < end && length)
        {
            keep = !(length == 10 && same_nocase(line, 10, "set-cookie")) &&
                   !(length == 11 && same_nocase(line, 11, "set-cookie2"));
            if (keep && cors)
            {
                bool listed = false;
                for (unsigned i = 0; i < sizeof(simple) / sizeof(simple[0]) && !listed; ++i)
                    listed =
                        text_length(simple[i]) == length && same_nocase(line, length, simple[i]);
                char name[64];
                if (!listed && length < sizeof(name))
                {
                    memcpy(name, line, length);
                    name[length] = '\0';
                    listed = word_in_list(exposed, name) &&
                             !(fetch_now.credentials == 2 && text_same(exposed, "*"));
                }
                keep = listed;
            }
        }
        if (keep)
        {
            uint32_t n = (uint32_t)(end - line);
            while (n && (line[n - 1] == '\r'))
                --n;
            grow_put(out, line, n);
            grow_text(out, "\r\n");
        }
        first = false;
        line = end < end_all ? end + 1 : end;
    }
}

static void fetch_answer(uint32_t status, const char *url, const char *headers,
                         uint32_t headers_size, const uint8_t *body, uint32_t size)
{
    dev_log(fetch_now.preflight ? "FETCH< preflight" : "FETCH<", url, status);
    if (fetch_now.preflight)
    {
        if (!preflight_allows(status, headers, headers_size))
        {
            static const char text[] = "A request to another origin was blocked: the server did "
                                       "not allow it (CORS).";
            console_add(2, text, sizeof(text) - 1);
            fetch_failed("blocked by CORS");
            return;
        }
        /* Now the request itself, first in the queue */
        fetch_now.preflight = false;
        if (fetch_count == FETCH_LIMIT)
            fetch_free(&fetch_queue[--fetch_count]);
        memmove(&fetch_queue[1], &fetch_queue[0], fetch_count * sizeof(fetch_t));
        fetch_queue[0] = fetch_now;
        ++fetch_count;
        fetch_now.url = 0;
        fetch_busy = false;
        return;
    }
    bool redirect = status >= 300 && status <= 399 && fetch_now.manual;
    int type = 0;
    if (fetch_now.cross && fetch_now.mode == MODE_NO_CORS)
        type = 2;
    else if (redirect)
        type = 3;
    else if (fetch_now.cross)
    {
        if (!cors_allows(headers, headers_size))
        {
            static const char text[] = "A request to another origin was blocked: the answer has no "
                                       "Access-Control-Allow-Origin for this page (CORS).";
            console_add(2, text, sizeof(text) - 1);
            fetch_failed("blocked by CORS");
            return;
        }
        type = 1;
    }
    if (type >= 2)
    {
        dom_fetched(fetch_now.id, 0, "", "", 0, 0, type, 0);
        fetch_done();
        return;
    }
    grow_t shown = {0};
    visible_headers(headers, headers_size, &shown);
    dom_fetched(fetch_now.id, status, url, shown.data ? (const char *)shown.data : "", body, size,
                type, 0);
    heap_free(shown.data);
    fetch_done();
}

/* Sends the next request of scripts; those for files of the disk are answered at once. True
   when one went to the loader. */
static bool fetch_next(void)
{
    while (fetch_count && !loading() && !fetch_busy)
    {
        fetch_now = fetch_queue[0];
        --fetch_count;
        memmove(&fetch_queue[0], &fetch_queue[1], fetch_count * sizeof(fetch_t));
        fetch_busy = true;
        if (fetch_now.file)
        {
            uint32_t size = 0;
            uint8_t *data = read_whole(fetch_now.url, &size, FILE_LIMIT);
            if (data)
                dom_fetched(fetch_now.id, 200, dom_address_of(fetch_now.url), "HTTP/1.1 200 OK\r\n",
                            data, size, 0, 0);
            else
                dom_fetched(fetch_now.id, 404, dom_address_of(fetch_now.url),
                            "HTTP/1.1 404 Not Found\r\n", 0, 0, 0, 0);
            heap_free(data);
            fetch_done();
            continue;
        }
        bool sent;
        if (fetch_now.preflight)
        {
            grow_t lines = {0};
            grow_text(&lines, "Origin: ");
            grow_text(&lines, fetch_now.origin);
            grow_text(&lines, "\r\nAccess-Control-Request-Method: ");
            grow_text(&lines, fetch_now.method);
            grow_text(&lines, "\r\n");
            bool any = false;
            for (const char *line = fetch_now.headers; *line;)
            {
                const char *end = line;
                while (*end && *end != '\n')
                    ++end;
                const char *colon = line;
                while (colon < end && *colon != ':')
                    ++colon;
                uint32_t length = (uint32_t)(colon - line);
                const char *value = colon + 2 < end ? colon + 2 : end;
                if (!(length == 6 && same_nocase(line, 6, "origin")) &&
                    !(length == 7 && same_nocase(line, 7, "referer")) &&
                    !simple_header(line, length, value, (uint32_t)(end - value)))
                {
                    grow_text(&lines, any ? "," : "Access-Control-Request-Headers: ");
                    for (uint32_t i = 0; i < length; ++i)
                        grow_put(&lines, (char[1]){ascii_lower(line[i])}, 1);
                    any = true;
                }
                line = *end ? end + 1 : end;
            }
            if (any)
                grow_text(&lines, "\r\n");
            sent = !lines.failed && request_with(fetch_now.url, WAIT_FETCH, "OPTIONS",
                                                 (char *)lines.data, 0, 0, COOKIES_NONE);
            if (lines.failed)
                heap_free(lines.data);
            outgoing.manual = true;
        }
        else
        {
            uint32_t headers_size = text_length(fetch_now.headers);
            char *headers = heap_alloc(headers_size + 1);
            uint8_t *body = fetch_now.body_size ? heap_alloc(fetch_now.body_size) : 0;
            if (headers)
                memcpy(headers, fetch_now.headers, headers_size + 1);
            if (body)
                memcpy(body, fetch_now.body, fetch_now.body_size);
            uint8_t cookies = fetch_now.credentials == 0   ? COOKIES_NONE
                              : fetch_now.id == 0          ? COOKIES_NONE
                              : fetch_now.credentials == 1 ? COOKIES_ORIGIN
                                                           : COOKIES_SITE;
            sent = headers && (body || !fetch_now.body_size) &&
                   request_with(fetch_now.url, WAIT_FETCH, fetch_now.method, headers, body,
                                fetch_now.body_size, cookies);
            if (!sent && (!headers || (!body && fetch_now.body_size)))
            {
                heap_free(headers);
                heap_free(body);
            }
            outgoing.manual = fetch_now.manual;
        }
        if (sent)
            return true;
        fetch_failed("the browser could not start its loader");
    }
    return false;
}

void browser_cookie(const char *set, char *out, uint32_t capacity)
{
    out[0] = '\0';
    http_url_t page;
    if (!page_web || !http_parse_url(shown_address, &page))
        return;
    if (set)
        jar_set(page.host, page.path, page.secure, set, false);
    else
        jar_header(page.host, page.path, page.secure, false, out, capacity);
}

/* Frames */

uint32_t browser_frame_depth(void)
{
    return frame_mode ? frame_depth : 0;
}

const char *browser_frame_program(void)
{
    return program_path;
}

bool browser_frame_address(const node_t *iframe, char *out, uint32_t capacity)
{
    const char *src = attribute(iframe, "src");
    while (src && is_space(*src))
        ++src;
    if (!src || !src[0] || !resolve(src, out, capacity))
        return false;
    return type_starts(out, "http://") || type_starts(out, "https://");
}

void browser_frame_repaint(const node_t *iframe)
{
    repaint_node(iframe);
}

void browser_frame_loaded(node_t *iframe)
{
    if (page_dom && in_document(iframe))
    {
        dom_dispatch(iframe, "load", 0);
        page_work(false);
    }
}

void browser_frame_cookies(const char *url, bool http, char *out, uint32_t capacity)
{
    out[0] = '\0';
    http_url_t u;
    /* Cookies of other sites than the page's are neither sent nor kept. */
    if (page_web && http_parse_url(url, &u) && same_site(u.host, base.host))
        jar_header(u.host, u.path, u.secure, http, out, capacity);
}

void browser_frame_set_cookie(const char *url, const char *lines, bool http)
{
    http_url_t u;
    if (page_web && http_parse_url(url, &u) && same_site(u.host, base.host))
        jar_set(u.host, u.path, u.secure, lines, http);
}

void browser_frame_console(int level, const char *text, uint32_t size)
{
    console_add(level, text, size);
}

void browser_frame_open(const char *url)
{
    if (frame_mode)
        (void)frame_send(embedder, FRAME_OPEN, gui_window(), 0, url, text_length(url));
    else
        new_window(url);
}

/* Whether a postMessage for target may reach this page; sender is the origin it came from. */
static bool message_allowed(const char *target, const char *sender)
{
    char own[NET_NAME_CAPACITY + 24];
    if (text_same(target, "*"))
        return true;
    if (!page_web)
        return false;
    page_origin(own, sizeof(own));
    if (text_same(target, "/"))
        return text_same_nocase(own, sender);
    http_url_t u;
    if (!http_parse_url(target, &u))
        return false;
    char wanted[NET_NAME_CAPACITY + 24];
    char *p = text_append(text_append(wanted, u.secure ? "https://" : "http://"), u.host);
    if (u.port != (u.secure ? 443 : 80))
        text_append_number(text_append(p, ":"), u.port);
    return text_same_nocase(own, wanted);
}

/* target, the sender's origin and the data, each ending in 0 */
static char *post_text(const char *target, const char *origin, const char *data, uint32_t size,
                       uint32_t *length)
{
    uint32_t t = text_length(target), o = text_length(origin);
    char *text = heap_alloc(t + o + size + 3);
    if (!text)
        return 0;
    memcpy(text, target, t + 1);
    memcpy(text + t + 1, origin, o + 1);
    memcpy(text + t + o + 2, data, size);
    text[t + o + 2 + size] = '\0';
    *length = t + o + 2 + size;
    return text;
}

/* postMessage from frames waits in a queue: a frame that posts message after message (ads do)
   would otherwise keep the window's events and the page's own work waiting behind it */
typedef struct posted
{
    struct posted *next;
    node_t *iframe;
    uint32_t size;
    char *origin; /* in data, after the message */
    char data[];
} posted_t;

#define POSTED_LIMIT 4000u

static posted_t *posted_first, *posted_last;
static uint32_t posted_count;

static void posted_clear(void)
{
    while (posted_first)
    {
        posted_t *next = posted_first->next;
        heap_free(posted_first);
        posted_first = next;
    }
    posted_last = 0;
    posted_count = 0;
}

/* Messages for the page, for budget ms at most */
static void posted_deliver(uint32_t budget)
{
    uint32_t start = app_api->milliseconds();
    while (posted_first && page_dom && !dom_busy())
    {
        posted_t *p = posted_first;
        posted_first = p->next;
        if (!posted_first)
            posted_last = 0;
        --posted_count;
        dom_message(p->data, p->size, p->origin, p->iframe ? 0 : 2, p->iframe, "");
        heap_free(p);
        if (app_api->milliseconds() - start >= budget)
            break;
    }
    if (!page_dom)
        posted_clear();
    page_work(false);
}

void browser_frame_message(node_t *iframe, int kind, const char *target, const char *origin,
                           const char *data, uint32_t size)
{
    if (kind == 2 && frame_mode)
    {
        /* On to the top window */
        uint32_t length;
        char *text = post_text(target, origin, data, size, &length);
        if (text)
            (void)frame_send(embedder, FRAME_POST, gui_window(), 2, text, length);
        heap_free(text);
        return;
    }
    if (!page_dom || !message_allowed(target, origin) || posted_count >= POSTED_LIMIT)
        return;
    uint32_t origin_size = text_length(origin) + 1;
    posted_t *p = heap_alloc((uint32_t)sizeof(posted_t) + size + 1 + origin_size);
    if (!p)
        return;
    p->next = 0;
    p->iframe = iframe;
    p->size = size;
    memcpy(p->data, data, size);
    p->data[size] = '\0';
    p->origin = p->data + size + 1;
    memcpy(p->origin, origin, origin_size);
    bool was_empty = !posted_first;
    if (posted_last)
        posted_last->next = p;
    else
        posted_first = p;
    posted_last = p;
    ++posted_count;
    /* A lone message goes at once; more of them wait for the ticks */
    if (was_empty)
        posted_deliver(0);
}

/* post_text with a name in front */
static char *named_post_text(const char *name, const char *target, const char *origin,
                             const char *data, uint32_t size, uint32_t *length)
{
    uint32_t inner = 0;
    char *text = post_text(target, origin, data, size, &inner);
    if (!text)
        return 0;
    uint32_t n = text_length(name);
    char *all = heap_alloc(n + 1 + inner + 1);
    if (all)
    {
        memcpy(all, name, n + 1);
        memcpy(all + n + 1, text, inner + 1);
        *length = n + 1 + inner;
    }
    heap_free(text);
    return all;
}

const char *browser_frame_name(void)
{
    return frame_mode ? frame_name : "";
}

void browser_post_named(const char *name, const char *data, uint32_t size,
                        const char *target_origin)
{
    if (!frame_mode)
        return;
    char origin[NET_NAME_CAPACITY + 24];
    page_origin(origin, sizeof(origin));
    uint32_t length;
    char *text = named_post_text(name, target_origin, origin, data, size, &length);
    if (text)
        (void)frame_send(embedder, FRAME_POST, gui_window(), 4, text, length);
    heap_free(text);
}

void browser_frame_forward(const node_t *iframe, const char *name, const char *target,
                           const char *origin, const char *data, uint32_t size)
{
    node_t *to = 0;
    for (node_t *n = document; n && !to; n = next_node(n))
        if (n->type == NODE_ELEMENT && n->tag == TAG_IFRAME && !n->foreign)
        {
            const char *own = node_attribute_text(n, "name");
            if (own && text_same(own, name))
                to = n;
        }
    if (!to)
        return;
    const char *from = node_attribute_text(iframe, "name");
    uint32_t length;
    char *text = named_post_text(from ? from : "", target, origin, data, size, &length);
    if (text)
        frames_post(to, 5, text, length);
    heap_free(text);
}

void browser_post_message(int kind, node_t *frame, const char *data, uint32_t size,
                          const char *target_origin)
{
    char origin[NET_NAME_CAPACITY + 24];
    page_origin(origin, sizeof(origin));
    uint32_t length;
    char *text = post_text(target_origin, origin, data, size, &length);
    if (!text)
        return;
    if (kind == 0)
        frames_post(frame, 1, text, length);
    else if (frame_mode)
        (void)frame_send(embedder, FRAME_POST, gui_window(), (uint32_t)kind, text, length);
    heap_free(text);
}

/* A Worker: an empty document under the address of its script, which runs as its only one.
   The text of a blob: script came with the address. */
static void worker_open(const char *url, bool module, const char *source, uint32_t size)
{
    static char page[ADDRESS_CAPACITY * 6 + 96];
    heap_free(worker_source);
    worker_source = 0;
    worker_module = module;
    if (source && (worker_source = heap_alloc(size + 1)) != 0)
    {
        memcpy(worker_source, source, size);
        worker_source[size] = '\0';
        worker_source_size = size;
    }
    char *out = text_append(page, "<!DOCTYPE html><title>Worker</title><script");
    if (module)
        out = text_append(out, " type=\"module\"");
    if (module || !worker_source)
    {
        out = text_append(out, " src=\"");
        append_escaped(&out, page + sizeof(page) - 16, url);
        out = text_append(out, "\"");
    }
    out = text_append(out, "></script>");
    text_copy(shown_address, url, sizeof(shown_address));
    text_copy(history[history_at].address, url, sizeof(history[history_at].address));
    fragment[0] = '\0';
    open_document((const uint8_t *)page, (uint32_t)(out - page), "text/html; charset=utf-8", url,
                  false);
}

bool browser_is_worker(void)
{
    return frame_mode && frame_worker;
}

const char *browser_worker_script(bool *module, uint32_t *size)
{
    *module = worker_module;
    *size = worker_source_size;
    return browser_is_worker() ? worker_source : 0;
}

/* A classic Worker of a blob: script: the empty script of its document gets the text */
static void worker_script(void)
{
    if (browser_is_worker() && worker_source && !worker_module && script_count &&
        !scripts[0].url)
    {
        scripts[0].text = page_text(worker_source, worker_source_size);
        scripts[0].size = scripts[0].text ? worker_source_size : 0;
    }
}

uint32_t browser_worker_start(const char *url, bool module, const char *source, uint32_t size)
{
    /* Workers run scripts of the page's own origin only, blob: ones of it too */
    http_url_t u;
    char origin[NET_NAME_CAPACITY + 24];
    bool blob = text_starts_with(url, "blob:");
    const char *address = blob ? url + 5 : url;
    if (!page_web || !http_parse_url(address, &u) || !same_origin_url(&u, &base) ||
        (blob && !source))
        return 0;
    page_origin(origin, sizeof(origin));
    return frames_worker_start(url, origin, module, source, size);
}

void browser_worker_post(uint32_t id, const char *data, uint32_t size)
{
    char origin[NET_NAME_CAPACITY + 24];
    page_origin(origin, sizeof(origin));
    uint32_t length;
    char *text = post_text("*", origin, data, size, &length);
    if (!text)
        return;
    frames_worker_post(id, text, length);
    heap_free(text);
}

void browser_worker_message(uint32_t id, const char *origin, const char *data, uint32_t size)
{
    (void)origin;
    if (page_dom)
    {
        dom_worker_message(id, data, size);
        page_work(false);
    }
}

/* What the embedder sends a frame */
static void frame_message(const void *data, uint32_t size)
{
    const frame_message_t *m = data;
    if (size < 20)
        return;
    if (m->type == FRAME_RELEASE)
    {
        frame_released(m->value);
        return;
    }
    uint32_t length = 0;
    char *text = frame_text(embedder, data, size, &length);
    if (!text)
        return;
    if (m->type == FRAME_GO)
    {
        frame_depth = m->value & ~FRAME_WORKER;
        frame_worker = (m->value & FRAME_WORKER) != 0;
        uint32_t at = text_length(text) + 1;
        text_copy(frame_name, at < length ? text + at : "", sizeof(frame_name));
        if (frame_worker)
        {
            /* address, name, then "module" or "classic" and the text of a blob: script */
            at += (at < length ? text_length(text + at) : 0) + 1;
            const char *kind = at < length ? text + at : "";
            at += text_length(kind) + 1;
            worker_open(text, text_same(kind, "module"), at < length ? text + at : 0,
                        at < length ? length - at : 0);
        }
        else
        {
            /* address, name, then the address of the page the frame is in */
            at += (at < length ? text_length(text + at) : 0) + 1;
            text_copy(referrer_source, at < length ? text + at : "", sizeof(referrer_source));
            navigate(text, true);
        }
    }
    else if (m->type == FRAME_POST)
    {
        /* From the parent, or from another frame of it by the name in front (value 5) */
        const char *from = m->value == 5 ? text : "";
        const char *target = m->value == 5 ? text + text_length(text) + 1 : text;
        uint32_t at = (uint32_t)(target - text);
        if (at < length)
        {
            at += text_length(target) + 1;
            const char *origin = at < length ? text + at : "";
            at += text_length(origin) + 1;
            if (at <= length && page_dom && message_allowed(target, origin))
            {
                dom_message(text + at, length - at, origin, m->value == 5 ? 5 : 1, 0, from);
                page_work(false);
            }
        }
    }
    heap_free(text);
}

bool browser_origin(char *out, uint32_t capacity)
{
    if (page_web)
    {
        page_origin(out, capacity);
        return true;
    }
    if (shown_address[0] == '/')
    {
        text_copy(out, "file://", capacity);
        return true;
    }
    return false;
}

char *browser_decode(const uint8_t *data, uint32_t size, const char *charset)
{
    char type[64];
    text_append(text_append(type, "text/plain;charset="), charset);
    return to_utf8(data, size, type);
}

/* The next script that scripts added: those of the disk and data: run at once. True while the
   loader brings one, or when a script asked to leave the page. */
static bool dynamic_next(void)
{
    while (load_count && !pending_kind && !dom_busy() && !loading())
    {
        uint32_t handle = load_queue[0].handle;
        const char *url = load_queue[0].url;
        --load_count;
        memmove(load_queue, load_queue + 1, load_count * sizeof(load_queue[0]));
        if (web_address(url))
        {
            if (request(url, WAIT_DYNAMIC))
            {
                waiting_handle = handle;
                announce_done = true;
                show_status("Loading a script of the page...");
                return true;
            }
            dom_script_loaded(handle, 0, 0, false);
            continue;
        }
        uint32_t size = 0;
        uint8_t *data = same_nocase(url, 5, "data:") ? data_address(url, &size)
                        : url[0] == '/'              ? read_whole(url, &size, FILE_LIMIT)
                                                     : 0;
        dom_script_loaded(handle, (const char *)data, size, data != 0);
        heap_free(data);
    }
    if (sheets_late && !pending_kind && !dom_busy() && !loading() && waiting != WAIT_SHEET)
        fetch_next_sheet();
    if (!pending_kind && !dom_busy() && !loading())
        fetch_next();
    return pending_kind != 0 || loading();
}

/* What a script asked for that waits until it ends: another page or another place in the
   history. True when the page goes. */
static bool script_done(void)
{
    int kind = pending_kind;
    pending_kind = 0;
    if (kind == 1 || kind == 2)
        text_copy(referrer_source, shown_address, sizeof(referrer_source));
    if (kind == 1)
        navigate(pending_target, true);
    else if (kind == 2)
    {
        if (history_count)
        {
            text_copy(history[history_at].address, pending_target,
                      sizeof(history[history_at].address));
            history[history_at].scroll = 0;
        }
        navigate(pending_target, false);
    }
    else if (kind == 3)
        reload();
    else if (kind == 4)
    {
        int32_t to = (int32_t)history_at + pending_delta;
        if (to < 0 || to >= (int32_t)history_count || to == (int32_t)history_at)
            return false;
        history[history_at].scroll = scroll_y;
        history_at = (unsigned)to;
        navigate(history[history_at].address, false);
    }
    return kind != 0;
}

/* The work scripts leave after each task: leaving the page, a new layout (at once after the
   user did something), scroll and resize for them, the scripts they added and load. */
static void page_work(bool now)
{
    for (unsigned round = 0; round < 4 && document && !dom_busy(); ++round)
    {
        if (script_done())
            return;
        bool ready = root && !page_loading();
        if (ready)
            restyle_waiting();
        if (dom_dirty && ready && (now || now_ms() - laid_out_at >= DOM_RELAYOUT_MS))
            relayout_for_pictures();
        if (ready && page_dom && resize_pending)
        {
            resize_pending = false;
            dom_dispatch(document, "resize", 0);
        }
        if (ready && page_dom && (scroll_x != told_x || scroll_y != told_y))
        {
            told_x = scroll_x;
            told_y = scroll_y;
            dom_dispatch(document, "scroll", 0);
        }
        if (ready && !loading())
            fetch_next_image();
        if (pending_kind)
            continue;
        if (page_dom && modules_ready())
            continue;
        if (ready && page_dom && !load_fired && !loading() && !load_count && !modules_pending &&
            (modules_state == 0 || modules_state == 3))
        {
            load_fired = true;
            dom_document_state(2);
            continue;
        }
        if (frame_mode && ready && !frame_load_told && (load_fired || !page_dom) && !loading())
        {
            /* The iframe gets its load event. */
            frame_load_told = true;
            (void)frame_send(embedder, FRAME_LOADED, gui_window(), 1, "", 0);
        }
        break;
    }
}

/* The window */

static void release_held(void);

/* CSS animations and transitions: their next step, and their events for the page */
static void animate(uint32_t now)
{
    static bool layout_owed;
    bool active = root && document && anim_active();
    bool playing = video_tick(now);
    gui_set_tick(playing ? VIDEO_TICK_MS : bar_moving ? 15u : active ? ANIMATION_MS : 100u);
    if (active)
    {
        int32_t top, bottom;
        int result = anim_step(&top, &bottom);
        if (result == RESTYLE_LAYOUT)
            layout_owed = true;
        else if (result == RESTYLE_PAINT && !layout_owed)
            repaint_page_rows(top, bottom);
    }
    if (layout_owed && root && document && !page_loading() &&
        now - laid_out_at >= ANIMATION_LAYOUT_MS)
    {
        layout_owed = false;
        relayout_for_pictures();
    }
    node_t *target;
    const char *type;
    char name[64];
    uint32_t elapsed;
    uint32_t started = app_api->milliseconds();
    while (!dom_busy() && !dispatch_budget_over(started) &&
           anim_event(&target, &type, name, sizeof(name), &elapsed))
        if (page_dom)
        {
            dom_event_t event = {.key = name, .key_code = elapsed};
            dom_dispatch(target, type, &event);
        }
}

static uint32_t tick_ended;

static void tick(uint32_t now)
{
    if (tick_ended && now - tick_ended >= 1000u)
        dev_log("TICKGAP ms", 0, now - tick_ended);
    /* A frame or a Worker whose page ended goes too */
    process_stats_t stats;
    if (frame_mode && embedder && !app_api->process_stats(embedder, &stats))
    {
        gui_quit();
        return;
    }
    release_held();
    if (layout_due && now - layout_due >= 250u)
    {
        relayout_keeping_place();
        resize_pending = true;
    }
    else if (relayout_wanted && root && !page_loading() && now - laid_out_at >= RELAYOUT_MS)
    {
        relayout_for_pictures();
        if (!loading())
            fetch_next_image();
    }
    if (refresh_at && (int32_t)(now - refresh_at) >= 0 && !loading())
    {
        refresh_at = 0;
        text_copy(history[history_at].address, refresh_to, sizeof(history[history_at].address));
        history[history_at].scroll = 0;
        navigate(refresh_to, false);
    }
    if (focus_node && ui_focused(view) && now - caret_time >= CARET_MS)
    {
        caret_on = !caret_on;
        caret_time = now;
        repaint_node(focus_node);
    }
    if (posted_first)
        posted_deliver(50u);
    uint32_t t1 = app_api->milliseconds();
    loop_time[0] += t1 - now;
    if (dom_wake && (int32_t)(now - dom_wake) >= 0)
    {
        dom_wake = 0;
        profile_start();
        dom_tick();
        uint32_t took = app_api->milliseconds() - now;
        if (took >= 2000u)
            dev_log("TICK ms", 0, took);
        profile_end(now);
    }
    uint32_t t2 = app_api->milliseconds();
    loop_time[1] += t2 - t1;
    animate(now);
    bar_step(now);
    rect_t place;
    if (status_drawn && !status_rect(&place))
        status_refresh();
    if (bars_drawn && bars_show() < 256u)
        update_bars();
    uint32_t t3 = app_api->milliseconds();
    loop_time[2] += t3 - t2;
    tell_pictures();
    tell_sheets();
    /* Text laid out after the page came may want fonts */
    if (fonts_waiting() && !loading() && root)
        fetch_next_image();
    uint32_t t4 = app_api->milliseconds();
    loop_time[3] += t4 - t3;
    /* What sites keep goes to the disk now and then, not at each change */
    static uint32_t saved_at;
    if (now - saved_at >= 3000u)
    {
        saved_at = now;
        cookies_save();
        storage_save();
    }
    page_work(false);
    uint32_t t5 = app_api->milliseconds();
    loop_time[4] += t5 - t4;
    tick_ended = t5;
    if (t5 - now >= 1000u && dev_log_on())
    {
        char line[120], *p = line;
        uint32_t parts[5] = {t1 - now, t2 - t1, t3 - t2, t4 - t3, t5 - t4};
        for (int i = 0; i < 5; ++i)
            p = text_append(text_append_number(p, parts[i]), " ");
        dev_log("SLOWTICK pre/dom/anim/tell/work", line, t5 - now);
    }
    ++loop_ticks;
    if (t5 - loop_since >= 10000u)
    {
        if (dev_log_on())
        {
            char line[160], *p = line;
            static const char *const names[6] = {"pre", "dom", "anim", "tell", "work", "paint"};
            for (int i = 0; i < 6; ++i)
            {
                p = text_append(p, names[i]);
                p = text_append(p, "=");
                p = text_append_number(p, loop_time[i]);
                p = text_append(p, " ");
            }
            p = text_append(p, "paints=");
            p = text_append_number(p, loop_paints);
            dev_log("LOOP", line, loop_ticks);
        }
        loop_since = t5;
        loop_ticks = loop_paints = 0;
        for (int i = 0; i < 6; ++i)
            loop_time[i] = 0;
    }
}

static void resized(void)
{
    if (view && document && view->area.w != layout_width)
        layout_due = now_ms() | 1u;
    frame_valid = false;
    if (root)
        scroll_by_pixels(0, 0);
    update_bars();
}

static void focus_changed(bool focused)
{
    frames_focus(focused);
    if (focus_node)
        repaint_node(focus_node);
}

static void closing(void)
{
    frames_clear();
    video_clear();
    cookies_save();
    storage_save();
    if (loader_pid)
        (void)app_api->kill((int32_t)loader_pid);
    loader_pid = 0;
    gui_quit();
}

/* Data files of the engine, read once. */
static void load_data(void)
{
    uint32_t size;
    char *text = (char *)read_whole(WEB_FOLDER "ENTITIES.TXT", &size, 1u << 20);
    if (text)
        html_set_entities(text, size);
    if ((text = (char *)read_whole(WEB_FOLDER "COLORS.TXT", &size, 1u << 16)))
        css_set_colors(text, size);
    if ((text = (char *)read_whole(WEB_FOLDER "FONTS.TXT", &size, 1u << 16)))
        css_set_font_names(text, size);
    ua_sheet = (char *)read_whole(WEB_FOLDER "DEFAULT.CSS", &ua_size, 1u << 18);
    charsets = (char *)read_whole(WEB_FOLDER "CHARSETS.TXT", &size, 1u << 16);
    fonts_begin(read_font);
    fonts_set_resolver(resolve_from);
}

int main(int argc, char **argv)
{
    if (argc > 1 && text_same(argv[1], LOADER_ARGUMENT))
        return loader_main();
    process_stats_t self;
    bool known = app_api->process_stats(app_api->get_pid(), &self);
    if (known && self.path[0])
        text_copy(program_path, self.path, sizeof(program_path));
    else
        text_copy(program_path, argc > 0 ? argv[0] : "/GUI/Apps/Browser.bin", sizeof(program_path));
    if (argc > 1 && text_same(argv[1], FRAME_ARGUMENT))
    {
        /* A frame: its window is part of the page of the copy that started it. */
        if (!known || !self.parent)
            return 1;
        frame_mode = true;
        embedder = self.parent;
        gui_embed(embedder);
    }
    settings_read();
    load_data();
    layout_image_size = image_size;
    paint_picture = image_pixels;
    paint_frame = frames_picture;
    paint_video = video_picture;
    paint_video_draw = video_draw;
    paint_video_progress = video_progress;
    paint_background = backdrop_pixels;
    paint_mask = mask_pixels;
    gui_spec_t spec = {.title = "Browser",
                       .width = WIDTH,
                       .height = HEIGHT,
                       .min_width = 360,
                       .min_height = 240,
                       .flags = WINDOW_FULL,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (frame_mode)
    {
        spec.width = spec.height = 64;
        spec.flags = 0;
    }
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    /* The page fills the window; the toolbar is drawn over it, the field of the address too */
    view = ui_canvas(0, 0, 0, 0, paint_view, view_mouse);
    view->flags |= UI_OPAQUE;
    view->flags |= UI_FOCUSABLE;
    view->key = view_key;
    view->typed = view_typed;
    address_field = ui_field(84 + 12, BAR_TOP + 3, -(8 + PILL + 6 + 34), address, sizeof(address), 0);
    address_field->flags |= UI_BARE;
    if (frame_mode)
        ui_show(address_field, false);
    lead = inset();
    ui_layout();
    update_tools();
    char first[ADDRESS_CAPACITY + 1] = "";
    for (int i = 1; i < argc; ++i)
    {
        if (i > 1 && text_length(first) + 1 < sizeof(first))
            text_append(first + text_length(first), " ");
        if (text_length(first) + text_length(argv[i]) < sizeof(first))
            text_append(first + text_length(first), argv[i]);
    }
    char target[ADDRESS_CAPACITY + 1];
    typed_address(first[0] ? first : settings.home, target, sizeof(target));
    ui_focus(view);
    if (!frame_mode)
        navigate(target, true);
    anim_clock = now_ms;
    ui_run(&(gui_handlers_t){.key = key,
                             .middle = middle_click,
                             .close = closing,
                             .resize = resized,
                             .focus = focus_changed,
                             .child = child_ended,
                             .message = message,
                             .tick = tick,
                             .tick_ms = 100});
    frames_clear();
    video_clear();
    if (loader_pid)
        (void)app_api->kill((int32_t)loader_pid);
    return 0;
}
