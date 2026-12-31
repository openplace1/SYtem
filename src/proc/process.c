#include "accounts.h"
#include "process.h"
#include "smp.h"
#include "arch.h"
#include "console.h"
#include "gui_api.h"
#include "heap.h"
#include "ipc.h"
#include "pmm.h"
#include "pty.h"
#include "scheduler.h"
#include "session.h"
#include "shm.h"
#include "timer.h"
#include "video.h"
#include "fat32.h"
#include "ata.h"
#include "driver.h"
#include "elf.h"
#include "vmm.h"

process_t *process_current;
uint32_t page_faults_total; /* memory.c counts its faults too */
static process_t *processes;
static uint32_t next_pid = 1;
static uint32_t live_count;

static void copy_text(char *target, const char *source, unsigned capacity)
{
    unsigned i = 0;
    while (source[i] && i + 1 < capacity)
    {
        target[i] = source[i];
        ++i;
    }
    target[i] = '\0';
}

_Static_assert(sizeof(process_t) <= HEAP_MAX_OBJECT, "a process must fit one heap object");

process_t *process_create(process_t *parent)
{
    process_t *process = kmalloc(sizeof(process_t));
    if (!process)
        return 0;
    if (parent && !environment_copy(&process->environment, &parent->environment))
    {
        kfree(process);
        return 0;
    }
    while (!next_pid || process_find(next_pid))
        ++next_pid;
    process->pid = next_pid++;
    /* a clean x87 and SSE state: all exceptions masked */
    uint8_t *fpu = process_fpu(process);
    for (unsigned i = 0; i < 512; ++i)
        fpu[i] = 0;
    fpu[0] = 0x7F;
    fpu[1] = 0x03;
    fpu[24] = 0x80;
    fpu[25] = 0x1F;
    process->parent = parent;
    process->parent_pid = parent ? parent->pid : 0;
    process->started_ms = timer_milliseconds();
    process->priority = parent ? parent->priority : PROCESS_PRIORITY_NORMAL;
    process->cpu = 0xFFu;
    process->affinity = parent ? parent->affinity : 0;
    process->account = parent ? parent->account : 0;
    process->account_admin = parent ? parent->account_admin : false;
    copy_text(process->cwd, parent ? parent->cwd : "/", sizeof(process->cwd));
    return process;
}

void process_insert(process_t *process)
{
    process_t **link = &processes;
    while (*link)
        link = &(*link)->next;
    *link = process;
    process->next = 0;
    ++live_count;
}

static void unlink(process_t *process)
{
    for (process_t **link = &processes; *link; link = &(*link)->next)
        if (*link == process)
        {
            *link = process->next;
            --live_count;
            break;
        }
    scheduler_forget(process);
}

/* Frees a process that never ran or has been released; the caller has unlinked it if needed. */
void process_destroy(process_t *process)
{
    if (!process)
        return;
    if (process->kernel_stack)
        pmm_free_run(process->kernel_stack - PHYSMAP_BASE, PROCESS_STACK_PAGES);
    vmm_destroy(process->directory);
    environment_clear(&process->environment);
    kfree(process);
}

process_t *process_find(uint32_t pid)
{
    for (process_t *process = processes; process; process = process->next)
        if (process->pid == pid)
            return process;
    return 0;
}

process_t *process_first(void)
{
    return processes;
}

uint32_t process_count(void)
{
    return live_count;
}

/* Runs on the scheduler stack with the kernel directory active, right after the process exits. */
void process_release(process_t *process)
{
    if (process->kernel_stack)
        pmm_free_run(process->kernel_stack - PHYSMAP_BASE, PROCESS_STACK_PAGES);
    vmm_destroy(process->directory);
    process->kernel_stack = 0;
    process->directory = 0;
    process->user_pages = 0;
    process->released = true;
    if (!process->parent || (process->flags & PROCESS_DETACHED))
    {
        unlink(process);
        kfree(process);
    }
}

static bool descends_from(const process_t *process, const process_t *ancestor)
{
    for (; process; process = process->parent)
        if (process == ancestor)
            return true;
    return false;
}

/* The first run of a process: it leaves the kernel, and the kernel lock, for its program. */
void process_started(void)
{
    if (process_current->killed)
        process_exit(-1);
    smp_leave();
}

void process_exit(int32_t code)
{
    process_end(code, process_current->killed ? PROCESS_END_KILLED : PROCESS_END_EXIT, 0, 0);
}

void process_end(int32_t code, uint32_t reason, uint32_t vector, uint32_t address)
{
    process_t *process = process_current;
    process->exit_code = code;
    process->end_reason = reason;
    process->end_vector = vector;
    process->end_address = address;
    fat32_release(process);
    driver_process_exit(process);
    video_release(process->pid);
    session_process_exit(process);
    pty_detach(process);
    shm_release(process);
    ipc_release(process);
    process_t *parent = process->parent;
    if (parent && (process->flags & PROCESS_NOTIFY))
    {
        kernel_process_t message = {.type = KERNEL_MSG_CHILD, .pid = process->pid, .code = code,
                                    .reason = reason, .vector = vector, .address = address};
        (void)ipc_post(parent, &message, sizeof(message));
    }
    if (parent && (process->flags & PROCESS_EXPORT) && parent->foreground_child == process->pid)
    {
        copy_text(parent->cwd, process->cwd, sizeof(parent->cwd));
        environment_clear(&parent->environment);
        parent->environment = process->environment;
        process->environment = (environment_t){0};
    }
    environment_clear(&process->environment);
    /* Children keep running on their own; finished ones nobody can wait for are freed now. */
    process_t *child = processes;
    while (child)
    {
        process_t *next = child->next;
        if (child->parent == process)
        {
            child->parent = 0;
            if (child->state == PROCESS_STATE_EXITED && child->released)
            {
                unlink(child);
                kfree(child);
            }
        }
        child = next;
    }
    process->state = PROCESS_STATE_EXITED;
    if (parent)
        scheduler_wake(parent);
    scheduler_leave();
}

int32_t process_wait(int32_t pid, int32_t *code)
{
    process_t *self = process_current;
    for (;;)
    {
        process_t *finished = 0;
        bool any = false;
        for (process_t *child = processes; child; child = child->next)
        {
            if (child->parent != self || (child->flags & PROCESS_DETACHED) ||
                (pid > 0 && child->pid != (uint32_t)pid))
                continue;
            any = true;
            if (child->state == PROCESS_STATE_EXITED && child->released)
            {
                finished = child;
                break;
            }
        }
        if (!any)
            return PROCESS_NOT_CHILD;
        if (finished)
        {
            int32_t id = (int32_t)finished->pid;
            if (code)
                *code = finished->exit_code;
            unlink(finished);
            kfree(finished);
            return id;
        }
        if (self->killed)
            process_exit(-1);
        scheduler_block(self, 0);
    }
}

/* PID 1 is never stopped. A program may stop its own descendants and ordinary programs;
   system and kl processes need Ring 0 or the kill command typed at a shell prompt. */
bool process_may_kill(const process_t *caller, const process_t *target)
{
    if (!caller || !target || target->pid <= 1)
        return false;
    if ((caller->flags & PROCESS_KERNEL_LEVEL) || descends_from(target, caller))
        return true;
    if (target->flags & (PROCESS_SYSTEM | PROCESS_KERNEL_LEVEL))
        return caller->authorization == TICKET_KILL && account_admin(caller);
    /* user accounts end only their own programs */
    return account_admin(caller) || target->account == caller->account;
}

void process_stop(process_t *target)
{
    for (process_t *process = processes; process; process = process->next)
        if (process->state != PROCESS_STATE_EXITED && descends_from(process, target))
        {
            process->killed = true;
            if (process->state == PROCESS_STATE_WAITING)
                scheduler_make_ready(process);
        }
}

int32_t process_kill(uint32_t pid)
{
    process_t *target = process_find(pid);
    if (!target || target->state == PROCESS_STATE_EXITED)
        return PROCESS_NO_SUCH;
    if (!process_may_kill(process_current, target))
        return PROCESS_DENIED;
    process_stop(target);
    return 0;
}

int32_t process_kill_one(uint32_t pid)
{
    process_t *target = process_find(pid);
    if (!target || target->state == PROCESS_STATE_EXITED)
        return PROCESS_NO_SUCH;
    if (!process_may_kill(process_current, target))
        return PROCESS_DENIED;
    target->killed = true;
    if (target->state == PROCESS_STATE_WAITING)
        scheduler_make_ready(target);
    return 0;
}

/* Lowering a priority follows the rules of kill. Only system programs raise one again, so a
   program never gets back more than it was given; drivers are system processes only so that
   programs cannot stop them, and get no more than DRIVERS.CFG gives them. */
int32_t process_set_priority(uint32_t pid, uint32_t priority)
{
    process_t *target = process_find(pid);
    const process_t *caller = process_current;
    if (!target || target->state == PROCESS_STATE_EXITED)
        return PROCESS_NO_SUCH;
    if (priority > PROCESS_PRIORITY_LOW)
        return PROCESS_INVALID;
    bool may_raise = (caller->flags & PROCESS_KERNEL_LEVEL) || caller->authorization == TICKET_KILL ||
                     (caller->flags & (PROCESS_SYSTEM | PROCESS_DRIVER)) == PROCESS_SYSTEM;
    if (!process_may_kill(caller, target) || (priority < target->priority && !may_raise))
        return PROCESS_DENIED;
    target->priority = priority;
    return 0;
}

static uint32_t info_flags(const process_t *process)
{
    uint32_t flags = 0;
    if (process->flags & PROCESS_KERNEL_LEVEL)
        flags |= PROCESS_INFO_KL;
    if (process->flags & PROCESS_SHELL)
        flags |= PROCESS_INFO_SHELL;
    if (process->flags & PROCESS_SYSTEM)
        flags |= PROCESS_INFO_SYSTEM;
    if (process->flags & PROCESS_GUI)
        flags |= PROCESS_INFO_GUI;
    if (process->flags & PROCESS_GUI_CORE)
        flags |= PROCESS_INFO_CORE;
    if (process->flags & PROCESS_DRIVER)
        flags |= PROCESS_INFO_DRIVER;
    return flags;
}

/* Its pages, the shared memory it made, its kernel stack and its page tables */
static uint32_t memory_kib(const process_t *process)
{
    return process->released ? 0
                             : (process->user_pages + process->shm_pages + PROCESS_STACK_PAGES +
                                vmm_table_frames(process->directory)) *
                                   4u;
}

bool process_next_info(uint32_t after, process_info_t *info)
{
    process_t *found = 0;
    for (process_t *process = processes; process; process = process->next)
        if (process->pid > after && (!found || process->pid < found->pid))
            found = process;
    if (!found)
        return false;
    *info = (process_info_t){.pid = found->pid,
                             .parent = found->parent ? found->parent->pid : 0,
                             .state = found->state,
                             .flags = info_flags(found),
                             .memory_kib = memory_kib(found)};
    copy_text(info->name, found->path, sizeof(info->name));
    return true;
}

/* Any program may read these, as ps shows the same; the environment stays private. */
bool process_stats(uint32_t pid, process_stats_t *stats)
{
    const process_t *process = process_find(pid);
    if (!process)
        return false;
    uint32_t now = timer_milliseconds();
    *stats = (process_stats_t){.pid = process->pid,
                               .parent = process->parent ? process->parent->pid : 0,
                               .state = process->state,
                               .flags = info_flags(process),
                               .memory_kib = memory_kib(process),
                               .cpu_ms = timer_cycles_to_ms(process->cpu_cycles),
                               .started_ms = process->started_ms,
                               .switches = process->switches,
                               .page_faults = process->page_faults,
                               .disk_read_kib = process->disk_read_sectors / 2u,
                               .disk_written_kib = process->disk_written_sectors / 2u,
                               .inbox = process->inbox_count,
                               .inbox_wait_ms = process->inbox ? now - ipc_sent_ms(process->inbox) : 0,
                               .priority = process->priority};
    copy_text(stats->path, process->path, sizeof(stats->path));
    copy_text(stats->args, process->args, sizeof(stats->args));
    return true;
}

void process_system_stats(system_stats_t *stats)
{
    uint32_t uptime = timer_milliseconds();
    uint32_t idle = timer_cycles_to_ms(scheduler_idle_cycles());
    uint32_t read = 0;
    uint32_t written = 0;
    ata_counters(&read, &written);
    *stats = (system_stats_t){.uptime_ms = uptime,
                              .busy_ms = idle < uptime ? uptime - idle : 0,
                              .switches = scheduler_switches(),
                              .page_faults = page_faults_total,
                              .disk_read_kib = read / 2u,
                              .disk_written_kib = written / 2u,
                              .total_kib = pmm_total_frames() * 4u,
                              .free_kib = pmm_available_frames() * 4u, /* the disk cache counts as free */
                              .processes = process_count()};
}

uint32_t process_memory_floor(uint32_t flags)
{
    return PMM_RESERVE_FRAMES + (flags & PROCESS_BACKGROUND ? PMM_FOREGROUND_FRAMES : 0);
}

static bool map_zero_page(process_t *process, uint32_t page)
{
    uint32_t frame = pmm_alloc_user(process_memory_floor(process->flags));
    if (!frame)
        return false;
    uint32_t *words = phys_to_virt(frame);
    for (unsigned i = 0; i < 1024; ++i)
        words[i] = 0;
    /* Pages that come on demand are data: the stack, the heap, the rest of a SYB window */
    if (!vmm_map(process->directory, page, frame, PAGE_WRITE | PAGE_NOEXEC | process_page_user(process)))
    {
        pmm_free(frame);
        return false;
    }
    ++process->user_pages;
    ++process->page_faults;
    ++page_faults_total;
    return true;
}

_Static_assert(ELF_STACK_GUARD == PROCESS_STACK_GUARD, "one size of stack guard");

/* The unmapped pages that a Ring 3 program's stack runs into: above the data of a SYB
   program, below the stack of an ELF program; 0 for kl programs. */
static uint32_t guard_start(const process_t *process)
{
    return process->stack_low ? process->stack_low - PROCESS_STACK_GUARD : process->image_end;
}

static bool in_guard(const process_t *process, uint32_t address)
{
    uint32_t start = guard_start(process);
    return start && address >= start && address - start < PROCESS_STACK_GUARD;
}

static uint32_t page_up(uint32_t address)
{
    return (address + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

/* Pages a program gets when it first touches them: its whole window, or the heap and the
   stack of an ELF program. */
static bool on_demand(const process_t *process, uint32_t address)
{
    if (process->stack_low)
        return (address >= process->stack_low && address < process->stack_top) ||
               (address >= process->heap_start && address < page_up(process->heap_end));
    return address >= process->window_base && address - process->window_base < APP_WINDOW_SIZE;
}

/* Program memory is allocated on first use; running out of RAM stops only that program. A
   touch of the guard pages stops it too: with the stack near them it ran out of stack. */
bool process_page_fault(uint32_t address, uint32_t error, uint32_t stack)
{
    process_t *process = process_current;
    if (!process)
        return false;
    if (error & 1u)
    {
        /* a write to a copy-on-write page (error bit 1), by the program or the kernel */
        uint32_t entry = vmm_lookup(process->directory, address & ~0xFFFu);
        if (!(error & 2u) || !(entry & PAGE_COW))
            return false;
        if (process_copy_on_write(process, address & ~0xFFFu))
            return true;
        console_print("Out of memory; program stopped.\n");
        process_end(-1, PROCESS_END_MEMORY, 14, address);
    }
    if (process_map_covers(process, address, 1))
    {
        if (process_map_page(process, address & ~0xFFFu, (error & 2u) != 0))
            return true;
        /* a write to a read-only map is a fault; no memory stops the program */
        if (!pmm_user_available(1, process_memory_floor(process->flags)))
        {
            console_print("Out of memory; program stopped.\n");
            process_end(-1, PROCESS_END_MEMORY, 14, address);
        }
        return false;
    }
    if (in_guard(process, address))
    {
        if (stack - guard_start(process) > 2 * PROCESS_STACK_GUARD)
            return false;
        console_print("Stack overflow; program stopped.\n");
        process_end(-1, PROCESS_END_STACK, 14, address);
    }
    if (!on_demand(process, address))
        return false;
    if (map_zero_page(process, address & ~0xFFFu))
        return true;
    console_print("Out of memory; program stopped.\n");
    process_end(-1, PROCESS_END_MEMORY, 14, address);
}

/* The pages of a buffer in memory maps: present, and writable when the kernel will write */
static bool map_range_ready(process_t *process, uint32_t address, uint32_t size, bool write)
{
    for (uint32_t offset = 0; offset < size + (address & 0xFFFu); offset += PAGE_SIZE)
    {
        uint32_t page = (address & ~0xFFFu) + offset;
        uint32_t entry = vmm_lookup(process->directory, page);
        if (!(entry & PAGE_PRESENT))
        {
            if (!process_map_page(process, page, false))
                return false;
            entry = vmm_lookup(process->directory, page);
        }
        if (write && !(entry & PAGE_WRITE) && !((entry & PAGE_COW) && process_copy_on_write(process, page)))
            return false;
    }
    user_access_open();
    return true;
}

/* A buffer must lie in the caller's program memory, a memory map or shared memory, clear of the stack guard;
   the kernel writes only into pages the program may write itself. address + size never wraps:
   both stay below the end of the program's memory. A checked buffer stays valid until the call
   returns, as only the process itself changes its mappings (brk, shared memory) and it waits
   in the call. A buffer that checks out opens program pages to the kernel (SMAP) until the
   call returns. */
bool process_user_range(uint32_t address, uint32_t size, bool write)
{
    process_t *process = process_current;
    if (!process)
        return false;
    uint32_t low = process->stack_low ? ELF_LOWEST : process->window_base;
    uint32_t high = process->stack_low ? process->stack_top : process->window_base + APP_WINDOW_SIZE;
    if (address < low || address > high || size > high - address)
    {
        if (process_map_covers(process, address, size))
            return map_range_ready(process, address, size, write);
        if (!shm_covers(process, address, size))
            return false;
        user_access_open();
        return true;
    }
    uint32_t guard = guard_start(process);
    if (guard && address < guard + PROCESS_STACK_GUARD && address + size > guard)
        return false;
    uint32_t user = process_page_user(process);
    for (uint32_t offset = 0; offset < size + (address & 0xFFFu); offset += PAGE_SIZE)
    {
        uint32_t page = (address & ~0xFFFu) + offset;
        uint32_t entry = vmm_lookup(process->directory, page);
        if (!(entry & PAGE_PRESENT))
        {
            if (!on_demand(process, page) || !map_zero_page(process, page))
                return false;
        }
        else if ((entry & PAGE_USER) != user)
            return false;
        else if (write && !(entry & PAGE_WRITE) && !((entry & PAGE_COW) && process_copy_on_write(process, page)))
            return false;
    }
    user_access_open();
    return true;
}

uintptr_t process_brk(uintptr_t end)
{
    process_t *process = process_current;
    if (!process || !process->stack_low)
        return 0;
    if (end < process->heap_start || end > process->heap_limit)
        return process->heap_end;
    uint32_t old_top = page_up(process->heap_end);
    uint32_t new_top = page_up(end);
    if (new_top > old_top &&
        !pmm_user_available((new_top - old_top) / PAGE_SIZE, process_memory_floor(process->flags)))
        return process->heap_end;
    for (uint32_t page = new_top; page < old_top; page += PAGE_SIZE)
        if (vmm_lookup(process->directory, page) & PAGE_PRESENT)
        {
            vmm_unmap(process->directory, page);
            --process->user_pages;
        }
    if (new_top < old_top) /* page tables the heap no longer uses go back too */
        vmm_prune(process->directory, new_top, old_top);
    process->heap_end = end;
    return end;
}

/* The whole pages of the heap inside address..address+size go back to the system; the heap
   still covers them, so a touch brings a zeroed page again. The heap of a program gives free
   blocks back this way: a browser that left a big page keeps little of it. */
int32_t process_discard(uint32_t address, uint32_t size)
{
    process_t *process = process_current;
    if (!process || !process->stack_low || size > 0xFFFFFFFFu - address)
        return PROCESS_INVALID;
    uint32_t first = page_up(address), last = (address + size) & ~(PAGE_SIZE - 1);
    if (first < process->heap_start || last > page_up(process->heap_end))
        return PROCESS_INVALID;
    for (uint32_t page = first; page < last; page += PAGE_SIZE)
        if (vmm_lookup(process->directory, page) & PAGE_PRESENT)
        {
            vmm_unmap(process->directory, page);
            --process->user_pages;
        }
    return 0;
}
