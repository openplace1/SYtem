#ifndef BROWSER_DOM_H
#define BROWSER_DOM_H

/* The DOM of a page for its scripts. dom.c gives scripts natives over the nodes of the page;
   the classes scripts see (Node, Element, Event, window...) are JavaScript in /GUI/Web/DOM.JS,
   which gets the natives as its argument, so that pages never see them. */

#include "browser/engine.h"
#include "js/js.h"

/* What the DOM asks of the browser; browser.c has them. Sizes are CSS pixels. */
void browser_dom_changed(void);
/* The text of a file of /GUI/Web in heap memory the caller frees; 0 when it cannot be read */
char *browser_web_file(const char *name, uint32_t *size);          /* nodes, attributes or text changed: a new layout soon */
box_t *browser_layout(void);
/* A layout was made since the page or the window changed size */
bool browser_laid_out(void);
/* An attribute of an element in the document changed that only its style, and the styles
   after it, may depend on */
void browser_restyle(node_t *element);             /* the layout, made current first; 0 when there is none */
void browser_view_info(int32_t info[7]); /* viewport width, height, scroll x, y, page width,
                                            height, zoom percent */
void browser_scroll(int32_t x, int32_t y);
void browser_scrolled(void); /* an element scrolled what it holds: paint again */
bool browser_sheet_loaded(const node_t *link); /* the sheet of a link element came */
/* The CSSOM: the text a link's sheet came with or scripts gave a style element, or 0 */
const char *browser_sheet_source(const node_t *node, uint32_t *size);
/* The whole text of a style element's sheet after insertRule or deleteRule */
void browser_sheet_override(const node_t *node, const char *text, uint32_t size);
/* Sheets of scripts (new CSSStyleSheet) by the number DOM.JS gives them: their text, and the
   ones the document (root 0) or a shadow root adopted, in order */
void browser_constructed_sheet(uint32_t id, const char *text, uint32_t size);
void browser_adopt(const node_t *root, const uint32_t *ids, uint32_t count);
node_t *browser_focus(void);
void browser_set_focus(node_t *node); /* 0 takes the focus away */
void browser_navigate(const char *url, bool replace);
void browser_reload(void);
void browser_history_go(int32_t delta);
void browser_history_state(const char *url, bool replace); /* pushState: the same document */
uint32_t browser_history_length(void);
const char *browser_address(void); /* of the document */
const char *browser_referrer(void);
const char *browser_user_agent(void);
uint32_t browser_now(void);                                 /* a clock in milliseconds */
void browser_load_script(uint32_t handle, const char *url); /* then dom_script_loaded */
/* kind 0 alert, 1 confirm, 2 prompt; true for OK. prompt's answer goes to out. */
bool browser_dialog(int kind, const char *text, const char *initial, char *out, uint32_t capacity);
void browser_open(const char *url);
void browser_wake(uint32_t delay);   /* dom_tick after delay ms; UINT32_MAX for never */
void browser_activate(node_t *node); /* the default action of a click */
void browser_submit(node_t *form, node_t *submitter);
void browser_report(int level, const char *text, uint32_t length);
/* The network of scripts: XMLHttpRequest, fetch and sendBeacon. headers are lines "Name: value\r\n"
   that the browser filters; flags: the mode (0 cors, 1 no-cors, 2 same-origin), the credentials
   << 2 (0 omit, 1 same-origin, 2 include) and 16 for redirects the page sees itself. id 0 wants
   no answer. False with the reason in error; otherwise dom_fetched answers later. */
bool browser_fetch(uint32_t id, const char *method, const char *url, const char *headers,
                   const uint8_t *body, uint32_t size, int flags, char *error, uint32_t capacity);
void browser_fetch_cancel(uint32_t id);
/* postMessage: data is the message cloned to text by DOM.JS. kind 0 goes to the frame shown by
   the iframe element frame, 1 to the parent window, 2 to the top one. The receiver drops it
   unless its origin matches target_origin ("*" for any, "/" for the sender's own). */
void browser_post_message(int kind, node_t *frame, const char *data, uint32_t size,
                          const char *target_origin);
/* How many windows embed this one: 0 for a page in a window of its own */
uint32_t browser_frame_depth(void);
/* window.name of a frame; postMessage to the frame of the parent named name */
const char *browser_frame_name(void);
void browser_post_named(const char *name, const char *data, uint32_t size,
                        const char *target_origin);
/* Workers: this copy runs one; another starts for a script of the page's origin and gives an id
   (0 when it cannot); a message goes to one. */
bool browser_is_worker(void);
/* importScripts: the script at url as a heap text, 0 when it could not be had */
char *browser_load_sync(const char *url, uint32_t *size);
/* module: the script is a module; source: the text of a blob: script of the page, or 0 */
uint32_t browser_worker_start(const char *url, bool module, const char *source, uint32_t size);
/* In a Worker: whether its script is a module, and the text of a blob: one (0 when none) */
const char *browser_worker_script(bool *module, uint32_t *size);
/* The module scripts of the page without async have run: DOMContentLoaded may come; with all,
   the async ones too, so the load event may come */
void browser_modules_done(bool all);
void browser_worker_post(uint32_t id, const char *data, uint32_t size);
/* document.cookie: set is 0 to read them into out */
void browser_cookie(const char *set, char *out, uint32_t capacity);
/* The origin of the document for its storage, such as https://example.com; false when it has
   none */
bool browser_origin(char *out, uint32_t capacity);
/* Text in a charset as UTF-8 on the heap; 0 when it is UTF-8 already or the charset unknown */
char *browser_decode(const uint8_t *data, uint32_t size, const char *charset);

/* Starts the DOM in the engine of a page with the source of DOM.JS; false when it failed. */
bool dom_start(js_t *js, node_t *document, const char *source, uint32_t size);
void dom_stop(void);
/* True while a script runs, when nothing may run another one */
bool dom_busy(void);

typedef struct
{
    int32_t x, y; /* in the viewport, CSS pixels */
    uint8_t button;
    uint8_t buttons;
    uint8_t mods; /* the GUI's MOD_ bits */
    const char *key;
    const char *code;
    uint32_t key_code;
    node_t *related;
} dom_event_t;

/* An event from the user; false when a listener canceled it. */
bool dom_dispatch(node_t *target, const char *type, const dom_event_t *event);
void dom_tick(void); /* timers and animation frames that are due */
void dom_script_loaded(uint32_t handle, const char *text, uint32_t length, bool ok);
/* A script of the parser, in document order */
void dom_run_script(node_t *script, const char *text, uint32_t length, const char *name);
/* The module scripts of the page, in document order; DOM.JS fetches their graphs and runs
   them, then browser_modules_done comes */
typedef struct
{
    node_t *node;
    const char *src;  /* the src attribute, or 0 for a module in the page */
    const char *text; /* of a module in the page */
    uint32_t size;
    bool async;
} dom_module_t;
void dom_run_modules(const dom_module_t *list, uint32_t count);
/* An import map of the page */
void dom_import_map(const char *text, uint32_t size);
/* 1 interactive (DOMContentLoaded), 2 complete (load) */
void dom_document_state(int state);
/* javascript: addresses */
void dom_run_address(const char *source, uint32_t length);
/* The answer to browser_fetch. type: 0 basic, 1 cors, 2 opaque, 3 opaque redirect. error is 0
   or why it failed; headers start with the status line. */
void dom_fetched(uint32_t id, uint32_t status, const char *url, const char *headers,
                 const uint8_t *body, uint32_t size, int type, const char *error);
/* A postMessage for the page from origin: kind 1 from the parent window, 0 from the frame of
   the iframe element frame, 2 from another window (event.source is null) */
/* A postMessage to this window: kind 0 from the frame of an iframe, 1 from the parent, 2 from
   a window further down, 5 from the frame of the parent with the name from */
void dom_message(const char *data, uint32_t size, const char *origin, int kind, node_t *frame,
                 const char *from);
/* A message from the Worker id */
void dom_worker_message(uint32_t id, const char *data, uint32_t size);
/* The node of a handle that scripts know, 0 when none */
node_t *dom_node(uint32_t handle);

#endif
