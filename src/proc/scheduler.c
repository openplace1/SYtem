#include "scheduler.h"
#include "arch.h"
#include "console.h"
#include "driver.h"
#include "input.h"
#include "pmm.h"
#include "power.h"
#include "timer.h"
#include "session.h"
#include "smp.h"
#include "video.h"
#include "vmm.h"

/* Each processor runs this loop on a stack of its own (smp.h): its scheduler_rsp, last_run,
   time slice and idle time are in its cpu_t. A ready process belongs to one processor (its
   cpu field, given by smp_ready to the least loaded one it may use); a processor runs its own
   first and takes over the others' when it has none. */
static uint32_t switch_count;
static uint32_t sleep_channel; /* only its address: nothing wakes it, the timeout does */
#define SLICE_TICKS SCHEDULER_SLICE_TICKS

static void catch_up(void);

void scheduler_initialize(void)
{
    __asm__ volatile("fninit");
}

void scheduler_make_ready(process_t *process)
{
    process->state = PROCESS_STATE_READY;
    process->channel = 0;
    process->wake_tick = 0;
    smp_ready(process);
}

static bool may_run(const process_t *process, const cpu_t *cpu)
{
    return process->state == PROCESS_STATE_READY && (smp_allowed(process) & (1u << cpu->index));
}

/* A low priority process waits while normal ones are ready, but not longer than this. */
#define LOW_WAIT_TICKS (TIMER_HZ / 4u)

/* own: only those that belong to cpu */
static process_t *next_ready(process_t *start, bool low, const cpu_t *cpu, bool own)
{
    process_t *candidate = start;
    while (candidate)
    {
        if (may_run(candidate, cpu) && (candidate->priority == PROCESS_PRIORITY_LOW) == low &&
            (!own || candidate->cpu == cpu->index))
            return candidate;
        candidate = candidate->next ? candidate->next : process_first();
        if (candidate == start)
            break;
    }
    return 0;
}

/* Round robin over the process list, starting after the process that ran last. A driver
   with a new interrupt goes first, once for each interrupt, then the compositor whenever it
   is ready, so devices, the pointer and windows respond at once. */
static process_t *pick(cpu_t *cpu)
{
    for (process_t *process = process_first(); process; process = process->next)
        if (process->urgent && may_run(process, cpu))
        {
            process->urgent = false;
            return process;
        }
    process_t *compositor = session_compositor();
    if (compositor && may_run(compositor, cpu))
        return compositor;
    process_t *start = cpu->last_run && cpu->last_run->next ? cpu->last_run->next : process_first();
    for (int own = 1; own >= 0; --own)
    {
        process_t *normal = next_ready(start, false, cpu, own);
        process_t *low = next_ready(start, true, cpu, own);
        if (low && (!normal || timer_ticks() - low->ran_tick >= LOW_WAIT_TICKS))
            return low;
        if (normal)
            return normal;
    }
    return 0;
}

/* Another process this processor could run instead of the current one */
static bool other_ready(void)
{
    const cpu_t *cpu = smp_this();
    for (process_t *process = process_first(); process; process = process->next)
        if (process != process_current && may_run(process, cpu) && smp_worth_running_here(process))
            return true;
    return false;
}

/* Each process keeps its x87 and SSE registers; the kernel itself uses neither. */
static void enter_scheduler(void)
{
    process_t *process = process_current;
    uint8_t *fpu = process_fpu(process);
    __asm__ volatile("fxsave64 (%0)" : : "r"(fpu) : "memory");
    /* its depth in the kernel goes with it, to whichever processor resumes it */
    process->lock_depth = smp_this()->depth;
    arch_switch(&process->saved_rsp, smp_this()->scheduler_rsp);
    smp_this()->depth = process->lock_depth;
    __asm__ volatile("fxrstor64 (%0)" : : "r"(fpu) : "memory");
}

/* The average over the processors, so idle time stays a share of the time that passed */
uint64_t scheduler_idle_cycles(void)
{
    uint64_t total = 0;
    for (uint32_t i = 0; i < smp_count; ++i)
        total += smp_cpus[i].idle_cycles;
    return total / smp_count;
}

uint32_t scheduler_switches(void)
{
    return switch_count;
}

void scheduler_forget(const process_t *process)
{
    for (uint32_t i = 0; i < smp_count; ++i)
        if (smp_cpus[i].last_run == process)
            smp_cpus[i].last_run = 0;
}

/* The scheduler loop of each processor; processor 0 also polls the drivers and stops the
   system when the shell has ended. It holds the kernel lock except while it waits. */
static void __attribute__((noreturn)) run(bool boot)
{
    for (;;)
    {
        cpu_t *cpu = smp_this();
        if (boot)
        {
            process_t *shell = process_find(1);
            if (!shell || shell->state == PROCESS_STATE_EXITED)
            {
                video_close();
                console_print("Shell exited.\n");
                arch_halt();
            }
            drivers_poll();
        }
        process_t *next = pick(cpu);
        if (!next)
        {
            /* Nothing to run: the timer interrupt wakes the processor TIMER_HZ times a second,
               a wake message from another processor sooner. */
            uint64_t idle_from = timer_cycles();
            smp_idle_wait();
            cpu->idle_cycles += timer_cycles() - idle_from;
            continue;
        }
        cpu->last_run = next;
        process_current = next;
        cpu->current = next;
        next->cpu = (uint8_t)cpu->index;
        next->state = PROCESS_STATE_RUNNING;
        arch_set_kernel_stack(next->kernel_stack + PROCESS_STACK_PAGES * PAGE_SIZE);
        vmm_activate(next->directory);
        if (cpu->index == 0)
            drivers_switch(next);
        ++next->switches;
        ++switch_count;
        ++cpu->switches;
        next->ran_tick = timer_ticks();
        cpu->slice_start = timer_ticks();
        cpu->slice_over = false;
        uint32_t depth = cpu->depth;
        uint64_t from = timer_cycles();
        arch_switch(&cpu->scheduler_rsp, next->saved_rsp);
        next->cpu_cycles += timer_cycles() - from;
        cpu = smp_this();
        cpu->depth = depth;
        process_current = 0;
        cpu->current = 0;
        /* An exited process gives its memory back before anything else runs. */
        if (next->state == PROCESS_STATE_EXITED && !next->released)
        {
            vmm_activate(vmm_kernel_directory());
            process_release(next);
        }
    }
}

void scheduler_run(void)
{
    run(true);
}

void scheduler_run_ap(void)
{
    run(false);
}

void scheduler_yield(void)
{
    process_current->state = PROCESS_STATE_READY;
    smp_ready(process_current);
    enter_scheduler();
}

void scheduler_pause(void)
{
    if (!process_current)
        return;
    catch_up();
    smp_lock_break();
    if (other_ready())
        scheduler_yield();
}

void scheduler_block(const void *channel, uint32_t timeout_ticks)
{
    process_t *process = process_current;
    uint32_t wake_tick = timer_ticks() + timeout_ticks;
    process->channel = channel;
    process->wake_tick = timeout_ticks ? (wake_tick ? wake_tick : 1) : 0;
    process->state = PROCESS_STATE_WAITING;
    enter_scheduler();
}

void scheduler_wake(const void *channel)
{
    for (process_t *process = process_first(); process; process = process->next)
        if (process->state == PROCESS_STATE_WAITING && process->channel == channel)
            scheduler_make_ready(process);
}

void scheduler_sleep(uint32_t milliseconds)
{
    uint32_t ticks = (milliseconds + TIMER_MILLISECONDS_PER_TICK - 1) / TIMER_MILLISECONDS_PER_TICK;
    uint32_t until = timer_ticks() + (ticks ? ticks : 1);
    /* The clock runs on while the kernel works, so the time left is read once: read twice it
       could reach 0 in between, which would mean no time limit at all. */
    for (int32_t left; (left = (int32_t)(until - timer_ticks())) > 0 && !process_current->killed;)
        scheduler_block(&sleep_channel, (uint32_t)left);
}

void scheduler_leave(void)
{
    enter_scheduler();
    arch_halt();
}

/* Input and waits that ended; the timer interrupt does this, and so does a pause in long
   kernel work, which keeps interrupts disabled. */
static void catch_up(void)
{
    input_pump();
    uint32_t now = timer_ticks();
    for (process_t *process = process_first(); process; process = process->next)
        if (process->state == PROCESS_STATE_WAITING && process->wake_tick &&
            (int32_t)(now - process->wake_tick) >= 0)
            scheduler_make_ready(process);
}

void scheduler_tick(bool in_program)
{
    timer_tick();
    power_tick();
    catch_up();
    cpu_t *cpu = smp_this();
    if (in_program && timer_ticks() - cpu->slice_start >= SLICE_TICKS)
        cpu->slice_over = true;
}

void scheduler_tick_ap(bool in_program)
{
    cpu_t *cpu = smp_this();
    if (in_program && timer_ticks() - cpu->slice_start >= SLICE_TICKS)
        cpu->slice_over = true;
}

void scheduler_preempt(void)
{
    smp_this()->slice_over = true;
}

void scheduler_return_to_program(void)
{
    if (process_current->killed)
        process_exit(-1);
    cpu_t *cpu = smp_this();
    /* a process whose affinity left this processor moves at once */
    if (!(smp_allowed(process_current) & (1u << cpu->index)))
        cpu->slice_over = true;
    if (cpu->slice_over)
    {
        cpu->slice_over = false;
        if (other_ready() || !(smp_allowed(process_current) & (1u << cpu->index)))
            scheduler_yield();
        if (process_current->killed)
            process_exit(-1);
    }
}
