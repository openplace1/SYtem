#ifndef BROWSER_FRAMES_H
#define BROWSER_FRAMES_H

/* Frames of pages: each iframe with an address shows a page that another copy of the browser
   (BROWSER.BIN -frame) loads, lays out and runs with its own scripts and memory. That copy
   opens its window with gui_embed, so the page that has the iframe speaks the compositor's
   protocol for it: it maps the pixels, draws them in the box of the iframe and passes it the
   mouse and the keys. A Worker is such a copy too, with a window nobody sees and a script
   instead of a page. Beside that protocol the two copies send each other frame_message_t:
   the address to show, postMessage, and cookies, which only the window of its own keeps. */

#include "browser/engine.h"
#include "gui.h"

#define FRAME_ARGUMENT "-frame"
#define FRAME_LIMIT 8u           /* frames of one page */
#define FRAME_DATA (8u << 20)    /* bytes of one message, cookies or a postMessage */
#define FRAME_WORKER 0x40000000u /* in the value of FRAME_GO: the copy runs a Worker's script */

enum
{
    FRAME_GO = GUI_EMBED_FIRST, /* to a frame: show text, the address, a 0 and the name of the
                                   window; value: the windows above */
    FRAME_POST,                 /* text: target origin, sender origin, data, each ending in 0;
                                   value to the parent: 1 for it, 2 for the top window, 4 for
                                   its frame with the name in front; value to a frame: 1 from
                                   the parent, 5 from the parent's frame with the name in
                                   front */
    FRAME_LOADED,               /* to the parent: text, the address of the frame's document,
                                   a 0 and its origin */
    FRAME_COOKIES,              /* to the parent: text, an address, for its Cookie header
                                   (value 1 with HttpOnly ones); the answer has the header */
    FRAME_SET_COOKIE,           /* to the parent: text, an address, a 0 and Set-Cookie lines;
                                   value 1 when they came over HTTP, not document.cookie */
    FRAME_OPEN,                 /* to the parent: text, an address for a new window */
    FRAME_CONSOLE,              /* to the parent: text, a line for its console; value: level */
    FRAME_RELEASE               /* value: the shared memory of a message, mapped and read */
};

#define FRAME_INLINE (MSG_SIZE_LIMIT - 20u)

typedef struct
{
    uint32_t type;
    uint32_t window; /* the frame's window, given by the page that shows it */
    uint32_t value;
    uint32_t shm;  /* 0: the text follows in the message */
    uint32_t size; /* bytes of text */
    char text[FRAME_INLINE];
} frame_message_t;

/* Sends a message with size bytes of text to pid, in shared memory when it is long; false when
   it could not. */
bool frame_send(uint32_t pid, uint32_t type, uint32_t window, uint32_t value, const void *text,
                uint32_t size);
/* The text of a message from sender as a heap copy that ends in a 0 (its size in *size), or
   0 when it is damaged or too long. */
char *frame_text(uint32_t sender, const void *data, uint32_t size, uint32_t *text_size);
/* A FRAME_RELEASE from a peer: the shared memory of a message can go. */
void frame_released(uint32_t shm);

/* The page that shows frames */

/* After a layout: frames start, move, change size or address, or stop with their iframes. */
void frames_update(node_t *document);
/* Stops all frames, as when the page goes. */
void frames_clear(void);
/* Messages and ended children of frames; false when they are not of a frame. */
bool frames_message(uint32_t sender, const void *data, uint32_t size);
/* While a script runs: the messages of frames that need no script (their windows, cookies,
   the console) are handled at once; false for the rest, which wait. */
bool frames_service(uint32_t sender, const void *data, uint32_t size);
bool frames_child_ended(uint32_t pid);
/* The pixels a frame shows in its iframe, for paint.c; 0 when it shows none yet. */
const picture_t *frames_picture(const node_t *node);
/* Mouse and keys: x and y on the page; true when a frame took them. */
bool frames_mouse(int32_t x, int32_t y, uint8_t buttons, uint8_t mods, int8_t wheel);
void frames_leave(void);
bool frames_key(uint8_t key, uint8_t mods);
void frames_focus(bool focused);
/* postMessage from the page to the frame of an iframe element; text as in FRAME_POST, value 1
   or 5 */
void frames_post(const node_t *iframe, uint32_t value, const char *text, uint32_t size);
/* The origin of the document a frame shows, "" while unknown */
const char *frames_origin(const node_t *iframe);
/* Workers: one starts with the address of its script and gives an id, 0 when it cannot. The
   text of a blob: script comes along. */
uint32_t frames_worker_start(const char *url, const char *origin, bool module,
                             const char *source, uint32_t size);
void frames_worker_post(uint32_t id, const char *text, uint32_t size);
void frames_worker_stop(uint32_t id);

/* What frames.c asks of browser.c */
void browser_frame_repaint(const node_t *iframe); /* new pixels: draw the iframe again */
void browser_frame_loaded(node_t *iframe);        /* the frame's page loaded */
void browser_frame_cookies(const char *url, bool http, char *out, uint32_t capacity);
void browser_frame_set_cookie(const char *url, const char *lines, bool http);
/* A postMessage from a frame: kind 1 for this window, 2 for the top one (iframe is 0 when it
   came from further down); target is the origin it is meant for, origin the sender's. */
void browser_frame_message(node_t *iframe, int kind, const char *target, const char *origin,
                           const char *data, uint32_t size);
/* A postMessage from the frame of iframe to the frame of this page named name */
void browser_frame_forward(const node_t *iframe, const char *name, const char *target,
                           const char *origin, const char *data, uint32_t size);
void browser_frame_open(const char *url);
/* A postMessage from the copy that runs the Worker id */
void browser_worker_message(uint32_t id, const char *origin, const char *data, uint32_t size);
void browser_frame_console(int level, const char *text, uint32_t size);
const char *browser_frame_program(void);
bool browser_frame_address(const node_t *iframe, char *out, uint32_t capacity);

#endif
