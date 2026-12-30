#ifndef SYTEM_PROCESS_API_H
#define SYTEM_PROCESS_API_H
#include <stdint.h>

/* Negative results of spawn, wait and kill. */
enum
{
    PROCESS_NOT_FOUND = -1,
    PROCESS_TOO_LARGE = -2,
    PROCESS_READ_ERROR = -3,
    PROCESS_INVALID = -4,
    PROCESS_SYB_32BIT = -5, /* SYB1-SYB3: a program of the 32-bit SYtem */
    PROCESS_NO_MEMORY = -6,
    PROCESS_DENIED = -7,
    PROCESS_NO_SUCH = -8,
    PROCESS_NOT_CHILD = -9,
    PROCESS_NEEDS_TEXT = -10, /* kl program started from the desktop */
    PROCESS_NO_DESKTOP = -11, /* the call needs a running desktop session */
    PROCESS_BUSY = -12,       /* a desktop session is already running, or an inbox is full */
    PROCESS_NO_DISPLAY = -13, /* no Bochs/QEMU display adapter or too little video memory */
    PROCESS_ELF_32BIT = -14,
    PROCESS_ELF_DYNAMIC = -15,     /* needs an interpreter and shared libraries */
    PROCESS_ELF_TLS = -16,         /* uses thread-local storage */
    PROCESS_ELF_UNSUPPORTED = -17, /* not a static x86-64 executable that fits program memory */
    PROCESS_ELF_KL = -18,          /* ELF programs run only at app level */
    PROCESS_DRIVER_FILE = -19,     /* a file in /Drivers; drivers start only from DRIVERS.CFG */
    PROCESS_NO_FORK = -20,         /* process_fork: kl programs, drivers, the desktop's own
                                      programs and programs with shared memory cannot fork */
    PROCESS_NO_SLEEP = -21,        /* power(POWER_SUSPEND): S3 is off in BOOT.CFG or unknown */
    PROCESS_NO_GPU = -22           /* gpu(GPU_DRAW): no GPU draws for programs: draw with the processor */
};

/* mmap flags (version 15). Maps are never executable. */
#define MMAP_WRITE 0x01u /* the program may write the pages (else they are read-only) */
#define MMAP_FIXED 0x02u /* exactly at the address given (page aligned, inside the map area) */

/* app_api->cpu (API version 16): the processors and which of them a process may use */
enum
{
    CPU_INFO,         /* a: index, b: cpu_info_t * -> how many processors run, or PROCESS_INVALID */
    CPU_SET_AFFINITY, /* a: pid (0: the caller), b: mask of processors (bit n: processor n) */
    CPU_GET_AFFINITY, /* a: pid (0: the caller) -> the mask */
    CPU_CURRENT       /* -> the index of the processor the caller runs on */
};

typedef struct
{
    uint32_t index;
    uint32_t apic_id;
    uint32_t idle;     /* 1: waiting with nothing to run */
    uint32_t pid;      /* the process it runs (0: none) */
    uint32_t switches; /* how many times it started a process */
    uint32_t idle_ms;  /* time spent waiting since the start */
} cpu_info_t;

enum
{
    PROCESS_STATE_READY = 1,
    PROCESS_STATE_RUNNING,
    PROCESS_STATE_WAITING,
    PROCESS_STATE_EXITED
};

#define PROCESS_INFO_KL 0x01u
#define PROCESS_INFO_SHELL 0x02u
#define PROCESS_INFO_SYSTEM 0x04u
#define PROCESS_INFO_GUI 0x08u  /* belongs to the desktop session */
#define PROCESS_INFO_CORE 0x10u /* /GUI/Desktop.bin or a /GUI/Core program */
#define PROCESS_INFO_DRIVER 0x20u /* a driver (driver_api.h) */

/* spawn flags: a detached child is freed when it exits and cannot be waited for. The parent
   of a SPAWN_NOTIFY child gets a KERNEL_MSG_CHILD message when the child ends (gui_api.h);
   it still collects the exit code with wait. */
#define SPAWN_DETACHED 0x01u
#define SPAWN_NOTIFY 0x04u

/* Pages left unmapped above a Ring 3 program's data, so a stack that grows too far stops the
   program instead of overwriting the data. */
#define PROCESS_STACK_GUARD 0x8000u

/* Why a process ended (kernel_process_t.reason). */
enum
{
    PROCESS_END_EXIT,   /* it returned or called exit */
    PROCESS_END_KILLED, /* kill, End task, or the end of the desktop stopped it */
    PROCESS_END_FAULT,  /* CPU exception; vector and address tell which */
    PROCESS_END_MEMORY, /* no RAM was left for memory it touched */
    PROCESS_END_STACK   /* its stack grew into the guard pages above its data */
};

typedef struct
{
    uint32_t pid;
    uint32_t parent;
    uint32_t state;
    uint32_t flags;
    uint32_t memory_kib;
    char name[64];
} process_info_t;

/* A low priority process runs when no normal one is ready, and at least every 250 ms. */
#define PROCESS_PRIORITY_NORMAL 0u
#define PROCESS_PRIORITY_LOW 1u

/* process_stats: one process, version 9. Times count only while a time stamp counter exists. */
typedef struct
{
    uint32_t pid;
    uint32_t parent;
    uint32_t state;
    uint32_t flags;         /* PROCESS_INFO_* */
    uint32_t memory_kib;    /* its pages, shared memory it made and its kernel stack */
    uint32_t cpu_ms;        /* processor time, in the kernel on its behalf too */
    uint32_t started_ms;    /* milliseconds since boot when it started */
    uint32_t switches;      /* times it got the processor */
    uint32_t page_faults;   /* pages it got on first touch */
    uint32_t disk_read_kib;
    uint32_t disk_written_kib;
    uint32_t inbox;         /* messages waiting for it */
    uint32_t inbox_wait_ms; /* age of the oldest of them; 0 when none wait */
    uint32_t priority;      /* PROCESS_PRIORITY_* */
    char path[128];
    char args[64];
} process_stats_t;

/* system_stats: the whole system, version 9. */
typedef struct
{
    uint32_t uptime_ms;
    uint32_t busy_ms;          /* time the processor ran anything; uptime_ms when unknown */
    uint32_t switches;
    uint32_t page_faults;
    uint32_t disk_read_kib;
    uint32_t disk_written_kib;
    uint32_t total_kib;
    uint32_t free_kib;
    uint32_t processes;
} system_stats_t;

typedef struct
{
    uint32_t total_kib;
    uint32_t free_kib;
    uint32_t processes;
} memory_info_t;

#endif
