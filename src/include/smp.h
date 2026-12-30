#ifndef SYTEM_SMP_H
#define SYTEM_SMP_H
#include <stdbool.h>
#include <stdint.h>

/* Several processors (src/proc/smp.c).

   The kernel runs under one big lock: a processor takes it when it enters the kernel (an
   interrupt, an exception or a system call: arch_trap) and gives it back when it returns to a
   program, or while it waits with nothing to run. Programs run on all processors at once;
   kernel code, which keeps interrupts disabled and was written for one processor, runs on one
   at a time. The lock counts how deep each processor is in the kernel, so an exception inside
   a system call does not take it twice; a process that waits inside the kernel keeps its depth
   and gets it back on whichever processor resumes it.

   process_current and the other kernel globals belong to whoever holds the lock: taking the
   lock loads the processor's own current process, giving it back stores it.

   Each processor finds its own data at gs:0. The kernel's GS base is swapped with the
   program's by swapgs on every entry from and return to Ring 3 (arch.asm).

   Rules that keep the rest of the kernel unchanged:
   * Drivers, kl programs and the desktop's own programs (/GUI/Core) run only on processor 0:
     the I/O permission bitmap of drivers lives in its task state, kl code was written for one
     processor, and the compositor owns the framebuffer mapping.
   * A processor holds the page tables of a process only while it runs it (or holds the lock
     right after); waiting with nothing to run it switches to the kernel's own. So a process
     that ended elsewhere never leaves freed page tables loaded here.
   * Changes to the kernel's shared mappings (the device window) count a generation; a
     processor that finds a newer one when it takes the lock flushes its TLB first. */

#define SMP_MAX_CPUS 16u
#define SMP_WAKE_VECTOR 0x40u     /* "something to run": only wakes a waiting processor */
#define SMP_TIMER_VECTOR 0x41u    /* the local APIC timer of the other processors */
#define SMP_SPURIOUS_VECTOR 0x42u /* their spurious interrupt vector */
#define SMP_VECTORS_END 0x43u     /* vectors below this have stubs in arch.asm */

struct process;

typedef struct cpu
{
    struct cpu *self; /* gs:0 */
    uint32_t index;
    uint32_t apic_id;
    uint32_t depth;                /* how deep this processor is in the kernel (lock held when > 0) */
    struct process *current;       /* the process it runs, kept while the lock is elsewhere */
    uintptr_t scheduler_rsp;       /* its scheduler loop, while a process runs */
    struct process *last_run;
    bool slice_over;
    uint32_t slice_start;
    uint32_t tlb_generation;
    volatile bool idle;   /* waiting in hlt without the lock */
    bool kept;            /* an interrupt that ended the wait kept the lock for the loop */
    volatile bool online; /* started and running its scheduler */
    uint32_t switches;
    uint64_t idle_cycles;
    uintptr_t tss; /* its task state (arch.c) */
} cpu_t;

extern cpu_t smp_cpus[SMP_MAX_CPUS];
extern uint32_t smp_count; /* processors running the scheduler */
/* Writes the real-mode start code at low (16 KiB below 1 MiB); it enters long mode with the
   page tables directory and jumps to entry64. */
uint8_t *smp_start_code(uint32_t low, uintptr_t entry64, uint64_t directory);

/* This processor's data */
static inline cpu_t *smp_this(void)
{
    cpu_t *cpu;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(cpu));
    return cpu;
}

/* The boot processor, before any interrupt can come: its data, GS base and the lock. */
void smp_boot_cpu(void);
/* Starts the other processors of the MADT. low: a free 16 KiB of conventional memory for the
   start code. enabled: false for SMP=0 in BOOT.CFG or the boot option nosmp. */
void smp_start(uint32_t low, bool enabled, const char *why_disabled);
/* Entry and exit of arch_trap; process_started gives the lock up for a new process. */
void smp_enter(void);
/* The lock without waiting: false when another processor holds it */
bool smp_try_enter(void);
void smp_leave(void);
/* Interrupts arch_trap handles without the lock (only their end of interrupt) */
bool smp_trap_without_lock(uint64_t vector, uint64_t cs);
/* A kl program's code returned: back into the kernel to end it */
void smp_kl_return(void);
/* A shared kernel mapping changed: every other processor flushes its TLB before it touches
   kernel memory again */
void smp_tlb_changed(void);
/* Long kernel work at a safe point (scheduler_pause): a processor waiting for the lock gets it
   for a moment, as another process would on one processor. */
void smp_lock_break(void);
/* Whether giving up this processor for a ready process makes sense: false when the process
   belongs to another processor that was woken for it */
bool smp_worth_running_here(const struct process *process);
/* The scheduler loop waits for an interrupt without the lock. */
void smp_idle_wait(void);
/* process became ready: the processor it belongs to (or another idle one it may use) is woken. */
void smp_ready(struct process *process);
/* The processors a process may run on (bits); drivers, kl and core desktop programs: 1 */
uint32_t smp_allowed(const struct process *process);
uint32_t smp_online_mask(void);
/* SYS_CPU */
int32_t smp_call(uint32_t op, uint32_t a, uintptr_t b);
#endif
