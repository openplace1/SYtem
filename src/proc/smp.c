#include "smp.h"
#include "acpi.h"
#include "arch.h"
#include "console.h"
#include "pmm.h"
#include "process.h"
#include "process_api.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

cpu_t smp_cpus[SMP_MAX_CPUS];
uint32_t smp_count = 1;

/* A ticket lock: processors get the kernel in the order they asked for it */
static volatile uint32_t next_ticket, now_serving;
/* a processor was sent a wake message since the last lock break */
static bool woke_one;
static volatile uint32_t tlb_generation;

#define MSR_GS_BASE 0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define MSR_EFER 0xC0000080u
#define AP_STACK_PAGES 4u

/* The start code (arch.asm), copied to conventional memory for each start */
extern const uint8_t smp_trampoline_start[], smp_trampoline_end[];
extern const uint8_t smp_t_tables[], smp_t_efer[], smp_t_cr0[], smp_t_kernel_cr3[], smp_t_cr4[],
    smp_t_stack[], smp_t_cpu[], smp_t_far32[], smp_t_far64[], smp_t_gdtr[], smp_t_gdt[];
extern void smp_t_protected(void);
extern void smp_ap_entry64(void);

static void write_msr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static uint64_t read_msr(uint32_t msr)
{
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return (uint64_t)high << 32 | low;
}

static void taken(cpu_t *cpu);

static void take(void)
{
    uint32_t ticket = __atomic_fetch_add(&next_ticket, 1u, __ATOMIC_RELAXED);
    while (__atomic_load_n(&now_serving, __ATOMIC_ACQUIRE) != ticket)
        __asm__ volatile("pause");
}

static void give(void)
{
    __atomic_store_n(&now_serving, now_serving + 1u, __ATOMIC_RELEASE);
}

void smp_lock_break(void)
{
    if (smp_count == 1)
        return;
    /* a processor just woken for a process asks for the lock within microseconds: it gets it
       now, not at the next pause */
    if (woke_one)
    {
        woke_one = false;
        uint64_t until = timer_cycles() + timer_cycles_per_ms() / 5u;
        while (__atomic_load_n(&next_ticket, __ATOMIC_RELAXED) - now_serving <= 1u && timer_cycles() < until)
            __asm__ volatile("pause");
    }
    if (__atomic_load_n(&next_ticket, __ATOMIC_RELAXED) - now_serving <= 1u)
        return;
    cpu_t *cpu = smp_this();
    cpu->current = process_current;
    give();
    take(); /* interrupts stay disabled: still this processor */
    taken(cpu);
}

bool smp_worth_running_here(const process_t *process)
{
    uint32_t self = smp_this()->index;
    if (process->cpu >= smp_count || process->cpu == self)
        return true;
    /* its own processor was woken for it and takes it when it gets the lock */
    return !smp_cpus[process->cpu].idle;
}

static void flush_all(void)
{
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0\nmov %0, %%cr3" : "=r"(cr3) : : "memory");
}

/* The lock was taken: this processor's process becomes the kernel's current one. */
static void taken(cpu_t *cpu)
{
    process_current = cpu->current;
    uint32_t generation = __atomic_load_n(&tlb_generation, __ATOMIC_ACQUIRE);
    if (cpu->tlb_generation != generation)
    {
        flush_all();
        cpu->tlb_generation = generation;
    }
}

void smp_boot_cpu(void)
{
    cpu_t *cpu = &smp_cpus[0];
    cpu->self = cpu;
    cpu->online = true;
    write_msr(MSR_GS_BASE, (uintptr_t)cpu);
    write_msr(MSR_KERNEL_GS_BASE, 0);
    /* kernel_main holds the lock, as its scheduler loop will */
    take();
    cpu->depth = 1;
}

bool smp_try_enter(void)
{
    cpu_t *cpu = smp_this();
    if (cpu->depth || cpu->kept)
    {
        ++cpu->depth;
        return true;
    }
    /* free when the next ticket is the one being served: taking it means holding the lock */
    uint32_t serving = __atomic_load_n(&now_serving, __ATOMIC_ACQUIRE), expected = serving;
    if (!__atomic_compare_exchange_n(&next_ticket, &expected, serving + 1u, false, __ATOMIC_ACQUIRE,
                                     __ATOMIC_RELAXED))
        return false;
    cpu->depth = 1;
    taken(cpu);
    return true;
}

void smp_enter(void)
{
    cpu_t *cpu = smp_this();
    if (cpu->depth++ == 0 && !cpu->kept)
    {
        take();
        taken(cpu);
    }
}

/* An interrupt that ended a wait (cpu->idle) keeps the lock: the scheduler loop goes on with
   it at once instead of asking again behind the processor that just let it in. */
void smp_leave(void)
{
    cpu_t *cpu = smp_this();
    if (--cpu->depth == 0)
    {
        cpu->current = process_current;
        if (cpu->idle)
            cpu->kept = true;
        else
            give();
    }
}

void smp_kl_return(void)
{
    smp_enter();
}

/* Also called before the processor's own data is set up (the console's framebuffer): only
   the shared count changes, and this processor flushes once more than it needs to. */
void smp_tlb_changed(void)
{
    __atomic_add_fetch(&tlb_generation, 1u, __ATOMIC_RELEASE);
}

void smp_idle_wait(void)
{
    cpu_t *cpu = smp_this();
    vmm_activate(vmm_kernel_directory());
    process_current = 0;
    cpu->current = 0;
    uint32_t depth = cpu->depth;
    cpu->depth = 0;
    __atomic_store_n(&cpu->idle, true, __ATOMIC_RELEASE);
    give();
    /* an interrupt (the timer, a wake message, a device on processor 0) ends the wait */
    __asm__ volatile("sti\nhlt\ncli" ::: "memory");
    if (cpu->kept)
        cpu->kept = false;
    else
        take();
    __atomic_store_n(&cpu->idle, false, __ATOMIC_RELAXED);
    cpu->depth = depth;
    taken(cpu);
}

uint32_t smp_online_mask(void)
{
    return smp_count >= 32 ? 0xFFFFFFFFu : (1u << smp_count) - 1u;
}

uint32_t smp_allowed(const process_t *process)
{
    if ((process->flags & (PROCESS_KERNEL_LEVEL | PROCESS_DRIVER | PROCESS_GUI_CORE)) || process->driver)
        return 1u;
    uint32_t mask = process->affinity ? process->affinity & smp_online_mask() : smp_online_mask();
    return mask ? mask : 1u;
}

/* The processor with the fewest processes to run among those allowed */
static uint32_t least_loaded(uint32_t allowed)
{
    uint32_t load[SMP_MAX_CPUS] = {0};
    for (process_t *process = process_first(); process; process = process->next)
        if ((process->state == PROCESS_STATE_READY || process->state == PROCESS_STATE_RUNNING) &&
            process->cpu < smp_count)
            ++load[process->cpu];
    uint32_t best = 0xFFu;
    for (uint32_t i = 0; i < smp_count; ++i)
        if ((allowed & (1u << i)) && (best == 0xFFu || load[i] < load[best]))
            best = i;
    return best == 0xFFu ? 0 : best;
}

static void wake(uint32_t index)
{
    woke_one = true;
    timer_apic_send(smp_cpus[index].apic_id, SMP_WAKE_VECTOR);
}

/* Interrupts that need no lock: the wake message only ends hlt, and the timer of another
   processor matters only when it ends the time slice of a Ring 3 program (kl programs and
   drivers run on processor 0). Taken without the lock, the woken processor asks for it once,
   in its scheduler loop, instead of twice. */
bool smp_trap_without_lock(uint64_t vector, uint64_t cs)
{
    if (vector == SMP_WAKE_VECTOR || vector == SMP_SPURIOUS_VECTOR)
        return true;
    if (vector != SMP_TIMER_VECTOR)
        return false;
    /* from Ring 3 it may end the time slice: arch_trap tries the lock */
    return (cs & 3u) != 3u; /* waiting in hlt */
}

void smp_ready(process_t *process)
{
    uint32_t allowed = smp_allowed(process);
    if (process->cpu >= smp_count || !(allowed & (1u << process->cpu)))
        process->cpu = (uint8_t)least_loaded(allowed);
    if (smp_count == 1)
        return;
    uint32_t self = smp_this()->index;
    if (process->cpu == self)
        return;
    if (smp_cpus[process->cpu].idle)
    {
        wake(process->cpu);
        return;
    }
    /* its processor is busy: an idle one it may use takes it over */
    for (uint32_t i = 0; i < smp_count; ++i)
        if (i != self && (allowed & (1u << i)) && smp_cpus[i].idle)
        {
            wake(i);
            return;
        }
}

int32_t smp_call(uint32_t op, uint32_t a, uintptr_t b)
{
    process_t *caller = process_current;
    if (op == CPU_INFO)
    {
        if (a >= smp_count)
            return PROCESS_INVALID;
        const cpu_t *cpu = &smp_cpus[a];
        cpu_info_t *info = (cpu_info_t *)b;
        *info = (cpu_info_t){.index = cpu->index,
                             .apic_id = cpu->apic_id,
                             .idle = cpu->idle || (!cpu->current && cpu != smp_this()),
                             .pid = cpu == smp_this() ? caller->pid : (cpu->current ? cpu->current->pid : 0),
                             .switches = cpu->switches,
                             .idle_ms = timer_cycles_to_ms(cpu->idle_cycles)};
        return (int32_t)smp_count;
    }
    if (op == CPU_CURRENT)
        return (int32_t)smp_this()->index;
    process_t *target = a ? process_find(a) : caller;
    if (!target || target->state == PROCESS_STATE_EXITED)
        return PROCESS_NO_SUCH;
    if (op == CPU_GET_AFFINITY)
        return (int32_t)smp_allowed(target);
    if (op != CPU_SET_AFFINITY)
        return PROCESS_INVALID;
    /* the rules of kill; pinned processes stay where they are */
    if (target != caller && !process_may_kill(caller, target))
        return PROCESS_DENIED;
    if ((target->flags & (PROCESS_KERNEL_LEVEL | PROCESS_DRIVER | PROCESS_GUI_CORE)) || target->driver)
        return PROCESS_DENIED;
    uint32_t mask = (uint32_t)b;
    if (!mask || !(mask & smp_online_mask()))
        return PROCESS_INVALID;
    target->affinity = mask;
    /* takes effect at its next start: a running process moves when its time slice ends */
    if (target->state == PROCESS_STATE_READY)
        smp_ready(target);
    if (target == caller && !(mask & (1u << smp_this()->index)))
        scheduler_preempt();
    return 0;
}

/* An application processor, from smp_ap_entry64 on its own stack */
void smp_ap_main(cpu_t *cpu) __attribute__((noreturn));
void smp_ap_main(cpu_t *cpu)
{
    write_msr(MSR_GS_BASE, (uintptr_t)cpu);
    write_msr(MSR_KERNEL_GS_BASE, 0);
    arch_ap_initialize(cpu->tss);
    __asm__ volatile("fninit");
    vmm_pat_init(); /* the same memory types as the first processor */
    timer_ap_start();
    __atomic_store_n(&cpu->online, true, __ATOMIC_RELEASE);
    take();
    cpu->depth = 1;
    taken(cpu);
    scheduler_run_ap();
}

static void wait_ms(uint32_t milliseconds)
{
    uint32_t start = timer_milliseconds();
    while (timer_milliseconds() - start < milliseconds)
        __asm__ volatile("pause");
}

static void put64(uint8_t *base, const uint8_t *field, uint64_t value)
{
    uint8_t *at = base + (field - smp_trampoline_start);
    for (unsigned i = 0; i < 8; ++i)
        at[i] = (uint8_t)(value >> (i * 8));
}

static void put32(uint8_t *base, const uint8_t *field, uint32_t value)
{
    uint8_t *at = base + (field - smp_trampoline_start);
    for (unsigned i = 0; i < 4; ++i)
        at[i] = (uint8_t)(value >> (i * 8));
}

/* The start code and its page tables at low (16 KiB): the first 4 MiB in 2 MiB pages, which
   it runs from until it reaches the kernel's own tables (directory). The processors of
   smp_start and the wake-up from S3 (sleep.c) come through it. */
uint8_t *smp_start_code(uint32_t low, uintptr_t entry64, uint64_t directory)
{
    uint32_t size = (uint32_t)(smp_trampoline_end - smp_trampoline_start);
    uint8_t *code = phys_to_virt(low);
    for (uint32_t i = 0; i < size; ++i)
        code[i] = smp_trampoline_start[i];
    uint64_t *pml4 = phys_to_virt(low + 0x1000u), *pdpt = phys_to_virt(low + 0x2000u), *pd = phys_to_virt(low + 0x3000u);
    for (unsigned i = 0; i < 512; ++i)
        pml4[i] = pdpt[i] = pd[i] = 0;
    pml4[0] = (low + 0x2000u) | 3u;
    pdpt[0] = (low + 0x3000u) | 3u;
    pd[0] = 0x83u;
    pd[1] = 0x200000u | 0x83u;
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0\nmov %%cr4, %1" : "=r"(cr0), "=r"(cr4));
    put64(code, smp_t_tables, low + 0x1000u);
    put64(code, smp_t_efer, read_msr(MSR_EFER) & ~(1ull << 10)); /* LMA is the processor's to set */
    put64(code, smp_t_cr0, cr0);
    put64(code, smp_t_kernel_cr3, directory);
    put64(code, smp_t_cr4, cr4);
    put32(code, smp_t_far32, low + (uint32_t)((const uint8_t *)(uintptr_t)smp_t_protected - smp_trampoline_start));
    put32(code, smp_t_far64, (uint32_t)entry64);
    put32(code, smp_t_gdtr + 2, low + (uint32_t)(smp_t_gdt - smp_trampoline_start));
    return code;
}

static void print_count(uint32_t used, uint32_t found, const char *why)
{
    console_print("Processors: ");
    console_print_u32(used);
    if (used != found)
    {
        console_print(" of ");
        console_print_u32(found);
    }
    console_print(why);
    console_print(".\n");
}

void smp_start(uint32_t low, bool enabled, const char *why_disabled)
{
    uint8_t ids[SMP_MAX_CPUS];
    uint32_t found = acpi_processors(ids, SMP_MAX_CPUS);
    uint32_t own;
    if (found <= 1 || !timer_local_apic(&own))
        return;
    smp_cpus[0].apic_id = own;
    if (!enabled)
    {
        print_count(1, found, why_disabled);
        return;
    }
    if (!low || !timer_cycles_per_ms() || !timer_ap_prepare())
    {
        print_count(1, found, " (no local APIC timer)");
        return;
    }
    uint8_t *code = smp_start_code(low, (uintptr_t)smp_ap_entry64, vmm_kernel_directory());
    for (uint32_t i = 0; i < found && smp_count < SMP_MAX_CPUS; ++i)
    {
        if (ids[i] == own)
            continue;
        cpu_t *cpu = &smp_cpus[smp_count];
        *cpu = (cpu_t){.self = cpu, .index = smp_count, .apic_id = ids[i]};
        uint32_t stack = pmm_alloc_run(AP_STACK_PAGES);
        cpu->tss = arch_ap_prepare();
        if (!stack || !cpu->tss)
            break;
        put64(code, smp_t_stack, PHYSMAP_BASE + stack + AP_STACK_PAGES * PAGE_SIZE);
        put64(code, smp_t_cpu, (uintptr_t)cpu);
        /* INIT, then the start-up message twice (Intel's MultiProcessor Specification) */
        timer_apic_send(ids[i], 0x4500u);
        wait_ms(10);
        for (unsigned tries = 0; tries < 2 && !cpu->online; ++tries)
        {
            timer_apic_send(ids[i], 0x4600u | (low >> 12));
            wait_ms(tries ? 100 : 2);
        }
        for (unsigned waited = 0; waited < 200 && !__atomic_load_n(&cpu->online, __ATOMIC_ACQUIRE); ++waited)
            wait_ms(1);
        if (!cpu->online)
        {
            console_print("Processor with APIC ID ");
            console_print_u32(ids[i]);
            console_print(" did not start.\n");
            continue;
        }
        ++smp_count;
    }
    print_count(smp_count, found, "");
}
