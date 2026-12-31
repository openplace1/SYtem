#ifndef SYTEM_PROCESS_H
#define SYTEM_PROCESS_H
#include "app.h"
#include "environment.h"
#include "process_api.h"
#include "vmm.h"
#include <stdbool.h>
#include <stdint.h>

#define PROCESS_PATH_CAPACITY APP_PATH_CAPACITY
#define PROCESS_ARGS_CAPACITY APP_COMMAND_CAPACITY
#define PROCESS_CWD_CAPACITY APP_PATH_CAPACITY
#define PROCESS_STACK_PAGES 8u /* paths of 1023 bytes are copied on it */

/* Program windows lie below this address. */
#define PROCESS_WINDOW_LIMIT 0x10000000u
/* Memory maps (process_mmap) lie here, above the stack of ELF programs and below shared memory;
   with ASLR they start up to 16 MiB higher. */
#define PROCESS_MAP_BASE 0x30001000u
#define PROCESS_MAP_LIMIT 0x3FFFF000u
#define PROCESS_MAPS 16u

typedef struct
{
    uint32_t start; /* 0: unused */
    uint32_t pages;
    uint32_t flags; /* MMAP_* (process_api.h) */
} process_map_t;

/* Process flags; only the kernel sets them. */
#define PROCESS_KERNEL_LEVEL 0x01u /* kl: runs in Ring 0 */
#define PROCESS_SHELL 0x02u        /* the configured shell; may hand out command tickets */
#define PROCESS_SYSTEM 0x04u       /* protected system component */
#define PROCESS_DETACHED 0x08u     /* freed on exit; nobody waits for it */
#define PROCESS_EXPORT 0x10u       /* gives cwd and environment to the program that ran it */
#define PROCESS_BACKGROUND 0x20u   /* started by spawn, or by a background process */
#define PROCESS_GUI 0x40u          /* belongs to the desktop session; kl programs refused */
#define PROCESS_GUI_CORE 0x80u     /* /GUI/Desktop.bin or /GUI/Core program in the session */
#define PROCESS_NOTIFY 0x100u      /* the parent gets KERNEL_MSG_CHILD when it ends */
#define PROCESS_DRIVER 0x200u      /* a driver from /Drivers/DRIVERS.CFG */
#define PROCESS_NO_NETWORK 0x400u  /* an app of SYStore without Permissions=network, or its child:
                                      no messages to the network driver */

/* Commands that need a line typed at the shell prompt, and Setup. */
enum
{
    TICKET_NONE,
    TICKET_LEVEL,
    TICKET_MOUNT,
    TICKET_KILL,
    TICKET_REBOOT,
    TICKET_HALT,
    TICKET_DRIVER,
    TICKET_NET,
    TICKET_SETUP,  /* /GUI/Apps/Setup.bin, whoever starts it: it may save the network settings */
    TICKET_DRIVERS, /* /GUI/Apps/Drivers.bin, whoever starts it: it may control the drivers */
    TICKET_DISKS,   /* format, fdisk, fsck and install typed at the system shell prompt, and
                       /GUI/Apps/Disks.bin and /GUI/Apps/Install.bin: partitions, formatting */
    TICKET_ACCOUNTS, /* user typed at the system shell prompt and /GUI/Apps/Accounts.bin */
    TICKET_STORE     /* /GUI/Apps/Store.bin, whoever starts it: it installs programs of the
                        repository /Store into /GUI/Apps and removes them again */
};

struct pty;
struct ipc_message;
struct shm_mapping;
struct driver;

typedef struct process
{
    struct process *next;
    struct process *parent;
    uint32_t pid;
    uint32_t parent_pid;
    uint32_t state;
    uint32_t flags;
    bool killed;
    bool released;
    int32_t exit_code;
    uint32_t end_reason;  /* PROCESS_END_* */
    uint32_t end_vector;  /* CPU exception for PROCESS_END_FAULT */
    uint32_t end_address; /* faulting address or instruction */
    uint32_t directory;
    uint32_t window_base;
    uint32_t kernel_stack;
    uintptr_t saved_rsp;
    uint32_t user_pages;
    uint32_t image_end;   /* end of a Ring 3 program's data; its stack guard starts above it */
    uint32_t stack_low;   /* ELF programs: lowest stack address; the guard lies below it */
    uint32_t stack_top;   /* ELF programs: the end of the stack (moved by ASLR) */
    uint32_t heap_start;  /* ELF programs: the heap brk moves, from the end of the segments */
    uint32_t heap_end;
    uint32_t heap_limit;
    bool aslr;            /* ELF programs started with ASLR on */
    uint32_t map_base;    /* lowest address of memory maps; 0 until the first map */
    process_map_t maps[PROCESS_MAPS];
    uint64_t cpu_cycles;
    uint32_t started_ms;
    uint32_t switches;
    uint32_t ran_tick;    /* when it last got the processor */
    uint32_t priority;    /* PROCESS_PRIORITY_*; children start with their parent's */
    bool urgent;          /* a driver with a new interrupt; it runs before the others */
    uint8_t cpu;          /* the processor it belongs to (smp.h); 0xFF: none yet */
    uint32_t affinity;    /* processors it may run on (bit n: processor n); 0: all.
                             Children get their parent's. */
    uint32_t lock_depth;  /* its depth in the kernel lock while it waits (smp.h) */
    uint32_t page_faults;
    uint32_t disk_read_sectors;
    uint32_t disk_written_sectors;
    const void *channel;
    uint32_t wake_tick; /* 0: no timeout */
    uint32_t foreground_child;
    uint8_t command_ticket;
    uint8_t authorization;
    uint16_t account;   /* accounts.h: 0 for the system account; children get their parent's */
    bool account_admin;
    bool login_pending; /* the boot shell asks for a login before its first call */
    struct pty *pty;                  /* pseudo-terminal for console text and keys, or 0 */
    struct driver *driver;            /* the entry of /Drivers/DRIVERS.CFG it runs, or 0 */
    struct ipc_message *inbox;        /* messages, oldest first */
    struct ipc_message *inbox_last;
    uint32_t inbox_count;
    uint8_t inbox_buttons;            /* mouse buttons of the last input posted to it */
    struct shm_mapping *shm_mappings; /* shared memory mapped here, by address */
    uint32_t shm_count;
    uint32_t shm_pages;               /* pages of shared memory this process created */
    environment_t environment;
    char path[PROCESS_PATH_CAPACITY];
    char args[PROCESS_ARGS_CAPACITY];
    char cwd[PROCESS_CWD_CAPACITY];
    uint8_t fpu[512 + 16]; /* fxsave area, at the first 16-byte boundary (process_fpu) */
} process_t;

extern process_t *process_current;

static inline uint8_t *process_fpu(process_t *process)
{
    return (uint8_t *)(((uintptr_t)process->fpu + 15u) & ~(uintptr_t)15u);
}

process_t *process_create(process_t *parent);
void process_insert(process_t *process);
void process_destroy(process_t *process);
process_t *process_find(uint32_t pid);
process_t *process_first(void);
uint32_t process_count(void);
void process_release(process_t *process);
void process_exit(int32_t code) __attribute__((noreturn));
/* Ends the current process with the reason a fault or the kernel found. */
void process_end(int32_t code, uint32_t reason, uint32_t vector, uint32_t address)
    __attribute__((noreturn));
int32_t process_wait(int32_t pid, int32_t *code);
bool process_may_kill(const process_t *caller, const process_t *target);
int32_t process_kill(uint32_t pid);
/* Stops one process with the rules of kill; the programs it started keep running. */
int32_t process_kill_one(uint32_t pid);
int32_t process_set_priority(uint32_t pid, uint32_t priority);
void process_system_stats(system_stats_t *stats);
/* Stops a process and its descendants without a permission check; for the desktop session. */
void process_stop(process_t *target);
bool process_next_info(uint32_t after, process_info_t *info);
bool process_page_fault(uint32_t address, uint32_t error, uint32_t stack);
bool process_stats(uint32_t pid, process_stats_t *stats);
/* Checks that the caller may let the kernel read a buffer, or write it too, and maps its pages
   that come on first use. */
bool process_user_range(uint32_t address, uint32_t size, bool write);
/* Moves the end of an ELF program's heap and returns the new end, or the old one when the
   move is refused; 0 for programs without a heap. */
uintptr_t process_brk(uintptr_t end);
int32_t process_discard(uint32_t address, uint32_t size);
/* Memory maps (src/proc/memory.c). process_mmap gives size bytes of zeroed memory, or of the
   file path from offset on (a private copy read at once; writes stay in memory) when path is
   not 0; returns the address or 0. Maps are never executable. process_munmap removes whole
   pages of maps; 0 or PROCESS_INVALID. */
uintptr_t process_mmap(uint32_t address, uint32_t size, uint32_t flags, const char *path, uint32_t offset);
int32_t process_munmap(uint32_t address, uint32_t size);
/* A copy of the calling ELF or SYB program that shares its pages copy-on-write and returns
   from the same call with 0; the caller gets the child's pid (process_api.h errors below 0). */
struct trap_frame;
int32_t process_fork(const struct trap_frame *frame);
/* Page faults and buffers in maps: the zeroed page of a map, or a copy of a copy-on-write
   page (memory.c); false when the address is no such page. */
bool process_map_page(process_t *process, uint32_t page, bool write);
bool process_copy_on_write(process_t *process, uint32_t page);
/* The pages of address .. address + size all lie in maps of process */
bool process_map_covers(const process_t *process, uint32_t address, uint32_t size);
/* Tells the compositor and the console when memory runs out (pmm's low memory hook) */
void process_memory_init(void);
/* Free frames a process with these flags must leave when it takes program memory. */
uint32_t process_memory_floor(uint32_t flags);
/* Called by the assembly start stubs before a new process runs its first instruction. */
void process_started(void);
/* PAGE_USER for the pages of a Ring 3 program; kl programs run in Ring 0, so their pages are
   the kernel's (SMEP would not let Ring 0 run program pages). */
static inline uint32_t process_page_user(const process_t *process)
{
    return process->flags & PROCESS_KERNEL_LEVEL ? 0 : PAGE_USER;
}

#endif
