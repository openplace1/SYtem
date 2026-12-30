/* The JavaScript engine (apps/js): the input is a script, run with a memory limit of 32 MiB
   and a time limit of 200 ms, then the jobs of its promises. Scripts that throw are fine;
   only faults of the engine count. */
#define _POSIX_C_SOURCE 200809L
#include "js/js.h"
#include <stddef.h>
#include <time.h>

static uint32_t clock_ms(void *data)
{
    (void)data;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)(now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

static int64_t date_now(void *data)
{
    (void)data;
    return 1764000000000;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 64 * 1024)
        return 0;
    js_host_t host = {.clock_ms = clock_ms, .date_now = date_now};
    js_t *js = js_new(&host, 32u << 20, 200);
    if (!js)
        return 0;
    char error[256];
    (void)js_run(js, (const char *)data, (uint32_t)size, "fuzz.js", 1, error, sizeof(error));
    js_run_jobs(js);
    js_free(js);
    return 0;
}
