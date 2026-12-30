#ifndef SYTEM_GPU_RECOVER_H
#define SYTEM_GPU_RECOVER_H
#include <stdbool.h>
#include <stdint.h>

/* When the kernel tries to bring the GPU back after it hung (README: Grafika na GPU, G8;
   RECOVER=ON in /SYSTEM/GPU.CFG). A hang schedules an attempt GPU_RECOVER_DELAYS later; an
   attempt that fails schedules the next, longer wait; after GPU_RECOVER_LIMIT attempts since
   the start the GPU stays off and the processor draws everything, as without recovery. Times
   are milliseconds of the kernel's clock (they may wrap). Pure: tools/tests/test_gpu.c checks it. */

#define GPU_RECOVER_LIMIT 3u

typedef struct
{
    uint32_t hangs;    /* hangs seen */
    uint32_t attempts; /* attempts made */
    uint32_t back;     /* attempts that brought the GPU back */
    uint32_t due;      /* when the next attempt is due, while waiting */
    bool waiting;
    bool given_up;
} gpu_recover_t;

static inline uint32_t gpu_recover_delay(uint32_t attempt)
{
    static const uint32_t delays[GPU_RECOVER_LIMIT] = {2000u, 10000u, 60000u};
    return delays[attempt < GPU_RECOVER_LIMIT ? attempt : GPU_RECOVER_LIMIT - 1u];
}

/* Schedules the next attempt, or gives up: false when none comes */
static inline bool gpu_recover_schedule(gpu_recover_t *r, uint32_t now)
{
    if (r->attempts >= GPU_RECOVER_LIMIT)
    {
        r->waiting = false;
        r->given_up = true;
        return false;
    }
    r->due = now + gpu_recover_delay(r->attempts);
    r->waiting = true;
    return true;
}

/* The GPU hung (once for each hang, not for each failed wait after it) */
static inline bool gpu_recover_hang(gpu_recover_t *r, uint32_t now)
{
    ++r->hangs;
    if (r->given_up)
        return false;
    return r->waiting || gpu_recover_schedule(r, now);
}

/* Whether an attempt is due now */
static inline bool gpu_recover_due(const gpu_recover_t *r, uint32_t now)
{
    return r->waiting && !r->given_up && (int32_t)(now - r->due) >= 0;
}

/* An attempt was made: it worked, or the next is scheduled (false: none comes) */
static inline bool gpu_recover_result(gpu_recover_t *r, bool worked, uint32_t now)
{
    ++r->attempts;
    r->waiting = false;
    if (worked)
    {
        ++r->back;
        return true;
    }
    return gpu_recover_schedule(r, now);
}

#endif
