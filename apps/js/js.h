#ifndef JS_JS_H
#define JS_JS_H

/* A JavaScript engine for programs on SYtem, such as the browser: ES2020 and later, numbers
   in software, a heap with a garbage collector and limits of memory and time. */

#include <stdbool.h>
#include <stdint.h>

typedef struct js js_t;

/* Bytes of the C stack the engine may use below the place js_new is called at */
#ifndef JS_STACK
#define JS_STACK (640u << 10)
#endif

/* What the engine asks of the program that embeds it. Any of the functions may be 0. */
typedef struct
{
    void *data; /* passed to each */
    /* console.log and friends: level 0 log, 1 info, 2 warn, 3 error, 4 debug */
    void (*print)(void *data, int level, const char *utf8, uint32_t length);
    /* A clock in milliseconds, for the time limit and performance.now() */
    uint32_t (*clock_ms)(void *data);
    /* Milliseconds since 1970 in UTC, for Date */
    int64_t (*date_now)(void *data);
    /* Minutes to add to UTC for local time at a moment */
    int32_t (*local_offset)(void *data, int64_t utc_ms);
    /* True when the user wants scripts stopped */
    bool (*interrupted)(void *data);
} js_host_t;

/* memory_limit in bytes; time_limit in ms for each run of scripts, 0 for none */
js_t *js_new(const js_host_t *host, uint32_t memory_limit, uint32_t time_limit);
void js_free(js_t *js);

/* Runs a script. False when it threw; error then gets the message, such as
   "TypeError: x is not a function (page.html:12)". */
bool js_run(js_t *js, const char *source, uint32_t length, const char *name, uint32_t line,
            char *error, uint32_t error_capacity);
/* Runs the jobs of promises that wait */
void js_run_jobs(js_t *js);
/* Unicode tables for case mapping, identifiers and regular expressions, from the file that
   tools/make_unicode.py writes; the engine keeps the pointer. */
void js_set_unicode(js_t *js, const uint8_t *data, uint32_t size);
/* Bytes in use by the heap of the engine */
uint32_t js_memory(js_t *js);

/* A sampling profile of the scripts that run (see run.c); on resets it */
void js_profile(js_t *js, bool on);
/* Whether the last run (a script, a call and its jobs) was stopped by the time limit */
bool js_stopped(js_t *js);
/* The time limit for the runs after one was stopped (0: the same) */
void js_limit_after_stop(js_t *js, uint32_t ms);
/* The stacks of uncaught errors go to the console too */
void js_dev_stacks(js_t *js, bool on);
void js_profile_report(js_t *js, void (*line)(void *data, uint32_t hits, uint32_t total, const char *text),
                       void *data, unsigned count);

#endif
