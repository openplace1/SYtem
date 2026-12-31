#include "bootscreen.h"
#include "arch.h"
#include "console.h"
#include "driver.h"
#include "io.h"
#include "klog.h"
#include "process.h"
#include "random.h"
#include "scheduler.h"
#include "smp.h"
#include "pmm.h"
#include "timer.h"
#include "video.h"
#include "vmm.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct __attribute__((packed))
{
    uint16_t limit;
    uint64_t base;
} descriptor_pointer_t;

typedef struct __attribute__((packed))
{
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t attributes;
    uint16_t offset_middle;
    uint32_t offset_high;
    uint32_t reserved;
} gate_t;

/* The I/O permission bitmap follows the task state: a clear bit lets Ring 3 code use that
   port. All bits stay set except the ports of the driver that runs (drivers_switch). */
typedef struct __attribute__((packed))
{
    uint32_t reserved0;
    uint64_t rsp0;
    uint64_t rsp1;
    uint64_t rsp2;
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap;
    uint8_t ports[65536 / 8];
    uint8_t end; /* the processor reads one byte past the bitmap; it must be 0xFF */
} tss_t;

extern void *isr_table[SMP_VECTORS_END];
extern void isr_syscall(void);
extern void syscall_dispatch(trap_frame_t *frame);

/* null, kernel code and data, user code and data, the task state (two entries); one for each
   processor, as the task state's busy bit lives in it */
static uint64_t gdt[7] __attribute__((aligned(8)));
static uint64_t ap_gdts[SMP_MAX_CPUS][7] __attribute__((aligned(8)));
static gate_t idt[256];
/* The boot processor's task state: drivers run only there (smp.h), so only its I/O
   permission bitmap opens ports. The others get theirs from arch_ap_prepare, all closed. */
static tss_t tss;
/* Bit n set: IRQ n is masked. Only the timer runs until a driver enables its interrupt. */
static uint16_t irq_masked = 0xFFFEu;

void arch_set_kernel_stack(uintptr_t top)
{
    ((tss_t *)smp_this()->tss)->rsp0 = top;
}

void arch_ports(uint32_t first, uint32_t last, bool open)
{
    for (uint32_t port = first; port <= last && port < 65536u; ++port)
    {
        if (open)
            tss.ports[port / 8] &= (uint8_t)~(1u << (port % 8));
        else
            tss.ports[port / 8] |= (uint8_t)(1u << (port % 8));
    }
}

/* The second controller reaches the processor through IRQ 2 of the first, so that line is
   open while any of IRQ 8-15 is. */
void arch_irq_mask(unsigned irq, bool masked)
{
    if (irq >= 16 || irq == 0 || irq == 2)
        return;
    if (masked)
        irq_masked |= (uint16_t)(1u << irq);
    else
        irq_masked &= (uint16_t)~(1u << irq);
    uint16_t value = irq_masked;
    if ((value & 0xFF00u) == 0xFF00u)
        value |= 1u << 2;
    else
        value &= (uint16_t)~(1u << 2);
    outb(0x21, (uint8_t)value);
    outb(0xA1, (uint8_t)(value >> 8));
}

/* IRQ 0 of the PIT: closed when the local APIC timer takes its place. */
void arch_pit_line(bool open)
{
    if (open)
        irq_masked &= (uint16_t)~1u;
    else
        irq_masked |= 1u;
    outb(0x21, (uint8_t)irq_masked);
}

static uint64_t segment(uint64_t base, uint32_t limit, uint8_t access, uint8_t flags)
{
    return (limit & 0xffffu) | ((base & 0xffffu) << 16) | (((base >> 16) & 0xffu) << 32) |
           ((uint64_t)access << 40) | ((uint64_t)((limit >> 16) & 15u) << 48) |
           ((uint64_t)(flags & 15u) << 52) | (((base >> 24) & 0xffu) << 56);
}

static void gate(unsigned vector, void *handler, uint8_t attributes)
{
    uintptr_t address = (uintptr_t)handler;
    idt[vector].offset_low = (uint16_t)address;
    idt[vector].selector = 8;
    idt[vector].ist = 0;
    idt[vector].attributes = attributes;
    idt[vector].offset_middle = (uint16_t)(address >> 16);
    idt[vector].offset_high = (uint32_t)(address >> 32);
    idt[vector].reserved = 0;
}

/* Moves IRQ 0-15 to vectors 0x20-0x2F and leaves only the timer unmasked. */
static void remap_pic(void)
{
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, IRQ_VECTOR);
    outb(0xA1, IRQ_VECTOR + 8);
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);
    outb(0x21, 0xFE);
    outb(0xA1, 0xFF);
}

static void close_ports(tss_t *task)
{
    task->iomap = (uint16_t)__builtin_offsetof(tss_t, ports);
    for (unsigned i = 0; i < sizeof(task->ports); ++i)
        task->ports[i] = 0xFF;
    task->end = 0xFF;
}

/* Loads a processor's GDT with its task state, reloads the segments and the IDT */
static void load_tables(uint64_t *table, tss_t *task)
{
    table[0] = 0;
    table[1] = segment(0, 0xfffff, 0x9a, 0xa); /* 64-bit code */
    table[2] = segment(0, 0xfffff, 0x92, 0xc);
    table[3] = segment(0, 0xfffff, 0xfa, 0xa);
    table[4] = segment(0, 0xfffff, 0xf2, 0xc);
    uint64_t tss_base = (uint64_t)(uintptr_t)task;
    table[5] = segment(tss_base, sizeof(tss_t) - 1, 0x89, 0);
    table[6] = tss_base >> 32;
    descriptor_pointer_t gdtr = {7 * sizeof(uint64_t) - 1, (uint64_t)(uintptr_t)table};
    /* the GS base survives: only a selector load from Ring 3 would change it */
    __asm__ volatile("lgdt %0\n"
                     "pushq $0x08\n"
                     "leaq 1f(%%rip), %%rax\n"
                     "pushq %%rax\n"
                     "lretq\n"
                     "1: mov $0x10, %%ax\n"
                     "mov %%ax, %%ds\nmov %%ax, %%es\nmov %%ax, %%ss\n"
                     "mov $0x28, %%ax\nltr %%ax" : : "m"(gdtr) : "rax", "memory");
    descriptor_pointer_t idtr = {sizeof(idt) - 1, (uint64_t)(uintptr_t)idt};
    __asm__ volatile("lidt %0" : : "m"(idtr) : "memory");
}

uintptr_t arch_ap_prepare(void)
{
    uint32_t pages = (uint32_t)((sizeof(tss_t) + PAGE_SIZE - 1) / PAGE_SIZE);
    uint32_t frame = pmm_alloc_run(pages);
    if (!frame)
        return 0;
    tss_t *task = phys_to_virt(frame);
    uint8_t *bytes = (uint8_t *)task;
    for (uint32_t i = 0; i < sizeof(tss_t); ++i)
        bytes[i] = 0;
    close_ports(task);
    return (uintptr_t)task;
}

void arch_ap_initialize(uintptr_t task)
{
    load_tables(ap_gdts[smp_this()->index], (tss_t *)task);
}

void arch_initialize(void)
{
    close_ports(&tss);
    smp_cpus[0].tss = (uintptr_t)&tss;
    gdt[1] = segment(0, 0xfffff, 0x9a, 0xa); /* 64-bit code */
    gdt[2] = segment(0, 0xfffff, 0x92, 0xc);
    gdt[3] = segment(0, 0xfffff, 0xfa, 0xa);
    gdt[4] = segment(0, 0xfffff, 0xf2, 0xc);
    uint64_t tss_base = (uint64_t)(uintptr_t)&tss;
    gdt[5] = segment(tss_base, sizeof(tss) - 1, 0x89, 0);
    gdt[6] = tss_base >> 32;
    descriptor_pointer_t gdtr = {sizeof(gdt) - 1, (uint64_t)(uintptr_t)gdt};
    __asm__ volatile("lgdt %0\n"
                     "pushq $0x08\n"
                     "leaq 1f(%%rip), %%rax\n"
                     "pushq %%rax\n"
                     "lretq\n"
                     "1: mov $0x10, %%ax\n"
                     "mov %%ax, %%ds\nmov %%ax, %%es\nmov %%ax, %%ss\n"
                     "xor %%eax, %%eax\nmov %%ax, %%fs\nmov %%ax, %%gs\n"
                     "mov $0x28, %%ax\nltr %%ax" : : "m"(gdtr) : "rax", "memory");
    for (unsigned i = 0; i < SMP_VECTORS_END; ++i)
        gate(i, isr_table[i], 0x8e);
    gate(0x80, isr_syscall, 0xee);
    descriptor_pointer_t idtr = {sizeof(idt) - 1, (uint64_t)(uintptr_t)idt};
    __asm__ volatile("lidt %0" : : "m"(idtr) : "memory");
    remap_pic();
    /* The x87 unit is used directly (no emulation) and reports errors as exception 16; programs
       use SSE, whose state the scheduler saves with fxsave. */
    uint64_t cr0, cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 | 0x22u) & ~(uint64_t)0x0Cu;
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0));
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    cr4 |= 0x600u; /* OSFXSR, OSXMMEXCPT */
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4));
}

/* After S3: the tables, the gates and the PIC again, with the lines open as before */
void arch_resume(void)
{
    uint16_t masked = irq_masked;
    arch_initialize();
    irq_masked = masked;
    uint16_t value = masked;
    if ((value & 0xFF00u) == 0xFF00u)
        value |= 1u << 2;
    else
        value &= (uint16_t)~(1u << 2);
    outb(0x21, (uint8_t)value);
    outb(0xA1, (uint8_t)(value >> 8));
}

uintptr_t arch_fault_address(void)
{
    uintptr_t address;
    __asm__ volatile("mov %%cr2, %0" : "=r"(address));
    return address;
}

void arch_halt(void)
{
    for (;;)
        __asm__ volatile("cli; hlt");
}

static bool spurious(unsigned irq)
{
    if (irq != 7 && irq != 15)
        return false;
    uint16_t port = irq == 7 ? 0x20 : 0xA0;
    outb(port, 0x0B);
    if (inb(port) & 0x80)
        return false;
    if (irq == 15)
        outb(0x20, 0x20);
    return true;
}

/* Other interrupts belong to drivers: the line stays masked until the driver has handled its
   device and calls irq_enable. */
static void interrupt_request(unsigned irq, bool in_program)
{
    if (spurious(irq))
        return;
    random_interrupt(irq);
    if (irq)
        arch_irq_mask(irq, true);
    if (irq >= 8)
        outb(0xA0, 0x20);
    outb(0x20, 0x20);
    if (irq == 0)
    {
        timer_interrupt_done();
        scheduler_tick(in_program);
    }
    else
        drivers_interrupt(irq);
}

static void (*msi_handlers[MSI_VECTORS])(unsigned slot);

bool arch_msi_handler(unsigned slot, void (*handler)(unsigned slot))
{
    if (slot >= MSI_VECTORS || msi_handlers[slot])
        return false;
    msi_handlers[slot] = handler;
    return true;
}

/* A device message: the local APIC delivered it, so it gets the end of interrupt. */
static void message_interrupt(unsigned slot)
{
    timer_interrupt_done();
    if (msi_handlers[slot])
        msi_handlers[slot](slot);
}

/* Where it happened, for whoever reads the log */
static void print_where(uint64_t rip, uint64_t address)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[] = "  at 0x0000000000000000, address 0x0000000000000000\n";
    for (unsigned i = 0; i < 16; ++i)
    {
        text[22 - i] = digits[(rip >> (i * 4)) & 15u];
        text[50 - i] = digits[(address >> (i * 4)) & 15u];
    }
    console_print(text);
}

/* A program that a CPU exception stops gets a line in /System/LOG.TXT with the place in its
   code (its code is not moved, so the address names a function of the program file). */
static void log_where(const process_t *process, uint64_t vector, uint64_t rip, uint64_t address)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[] = "stopped by CPU exception 00 at 0x0000000000000000, address 0x0000000000000000";
    text[25] = (char)('0' + vector / 10 % 10);
    text[26] = (char)('0' + vector % 10);
    for (unsigned i = 0; i < 16; ++i)
    {
        text[48 - i] = digits[(rip >> (i * 4)) & 15u];
        text[76 - i] = digits[(address >> (i * 4)) & 15u];
    }
    char name[KLOG_NAME_CAPACITY];
    klog_program(process, name);
    klog_add(name, text);
}

static void exception(const trap_frame_t *frame)
{
    if ((frame->cs & 3u) != 3)
        bootscreen_end(); /* the kernel stops: its text must show */
    console_print("CPU exception ");
    console_print_u32(frame->vector);
    process_t *process = process_current;
    uint64_t address = frame->vector == 14 ? arch_fault_address() : frame->rip;
    if ((frame->cs & 3u) == 3)
    {
        console_print(process && process->driver ? " in driver; driver stopped.\n"
                                                 : " in app; program stopped.\n");
        print_where(frame->rip, address);
        log_where(process, frame->vector, frame->rip, address);
        process_end(-1, PROCESS_END_FAULT, (uint32_t)frame->vector, (uint32_t)address);
    }
    /* The kernel ran or touched a page of a Ring 3 program outside a checked system call
       buffer: SMEP or SMAP stopped it. The program whose call it was is stopped, not the
       system (error bit 0: page present; bit 2 clear: Ring 0; bit 4: instruction fetch). */
    if (frame->vector == 14 && process && !(process->flags & PROCESS_KERNEL_LEVEL) && address >= USER_BASE &&
        address < USER_LIMIT && (frame->error & 5u) == 1u &&
        (vmm_lookup(process->directory, (uint32_t)address) & PAGE_USER))
    {
        console_print(frame->error & 16u ? " (SMEP: kernel ran program code); program stopped.\n"
                                         : " (SMAP: kernel touched program memory); program stopped.\n");
        print_where(frame->rip, address);
        process_end(-1, PROCESS_END_FAULT, (uint32_t)frame->vector, (uint32_t)address);
    }
    /* A kl program that faults in its own code is stopped; a fault in the kernel is fatal. */
    if (process && (process->flags & PROCESS_KERNEL_LEVEL) && frame->rip >= process->window_base &&
        frame->rip - process->window_base < APP_WINDOW_SIZE)
    {
        console_print(" in kl program; program stopped.\n");
        process_end(-1, PROCESS_END_FAULT, (uint32_t)frame->vector, (uint32_t)address);
    }
    video_close();
    console_print(" in kernel; halted.\n");
    print_where(frame->rip, address); /* where, for a report (nm build/kernel.elf) */
    arch_halt();
}

void arch_trap(trap_frame_t *frame)
{
    if (smp_trap_without_lock(frame->vector, frame->cs))
    {
        if (frame->vector != SMP_SPURIOUS_VECTOR)
            timer_interrupt_done();
        return;
    }
    /* A timer interrupt that stopped a Ring 3 program while another processor works in the
       kernel does not wait for it: each tick would wait for the next pause of that work, the
       next tick would be due by then, and the program would hardly run. It counts the tick
       and ends the time slice; waits that ran out are woken by the holder's next pause
       (scheduler_pause) or the next tick that gets the lock. */
    bool timer = frame->vector == IRQ_VECTOR || frame->vector == SMP_TIMER_VECTOR;
    if (timer && (frame->cs & 3u) == 3u && smp_count > 1)
    {
        if (!smp_try_enter())
        {
            if (frame->vector == IRQ_VECTOR)
            {
                outb(0x20, 0x20);
                timer_tick();
            }
            timer_interrupt_done();
            scheduler_tick_ap(true);
            return;
        }
    }
    else
        smp_enter();
    /* Kernel code keeps interrupts disabled except in the idle loop, where no process is
       current; any other trap with them enabled interrupted a program (Ring 3 or a kl program). */
    bool in_program =
        (frame->cs & 3u) == 3 || (process_current && (frame->rflags & 0x200u));
    if (frame->vector == SMP_WAKE_VECTOR)
        timer_interrupt_done();
    else if (frame->vector == SMP_TIMER_VECTOR)
    {
        timer_interrupt_done();
        scheduler_tick_ap(in_program);
    }
    else if (frame->vector == SMP_SPURIOUS_VECTOR)
        ;
    else if (frame->vector == 0x80)
    {
        syscall_dispatch(frame);
        user_access_close();
    }
    else if (frame->vector >= IRQ_VECTOR && frame->vector < IRQ_VECTOR + 16)
        interrupt_request(frame->vector - IRQ_VECTOR, in_program);
    else if (frame->vector >= MSI_VECTOR && frame->vector < MSI_VECTOR + MSI_VECTORS)
        message_interrupt((unsigned)(frame->vector - MSI_VECTOR));
    else if (frame->vector != 14 || arch_fault_address() > 0xFFFFFFFFu ||
             !process_page_fault((uint32_t)arch_fault_address(), (uint32_t)frame->error,
                                 (uint32_t)frame->user_rsp))
        exception(frame);
    if (process_current && (in_program || frame->vector == 0x80))
        scheduler_return_to_program();
    smp_leave();
}
