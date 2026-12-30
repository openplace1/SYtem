#ifndef SYTEM_ARCH_H
#define SYTEM_ARCH_H
#include <stdbool.h>
#include <stdint.h>

#define APP_WINDOW_SIZE 0x300000u /* 3 MiB: the image (up to 2 MiB), its BSS and the stack */
#define IRQ_VECTOR 0x20u
/* Vectors 0x30-0x3F: message signalled interrupts (MSI, MSI-X) of devices the kernel drives */
#define MSI_VECTOR 0x30u
#define MSI_VECTORS 16u
#define USER_CODE_SELECTOR 0x1Bu
#define USER_DATA_SELECTOR 0x23u

/* The registers a trap saved (arch.asm); in long mode the processor always pushes the stack
   pointer and stack segment, also for traps in Ring 0. */
typedef struct trap_frame
{
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t vector, error, rip, cs, rflags, user_rsp, user_ss;
} trap_frame_t;

void arch_initialize(void);
/* After the wake-up from S3 (sleep.c) */
void arch_resume(void);
/* Another processor: its task state (all ports closed), and on that processor its GDT, task
   register and the shared IDT */
uintptr_t arch_ap_prepare(void);
void arch_ap_initialize(uintptr_t task);
void arch_set_kernel_stack(uintptr_t top);
/* Opens or closes ports first..last to Ring 3 code. */
void arch_ports(uint32_t first, uint32_t last, bool open);
/* Masks or unmasks one IRQ line at the interrupt controllers; IRQ 0 and 2 stay open. */
void arch_irq_mask(unsigned irq, bool masked);
void arch_pit_line(bool open);
/* Calls handler(slot) when the message of vector MSI_VECTOR + slot comes; false when taken. */
bool arch_msi_handler(unsigned slot, void (*handler)(unsigned slot));
uintptr_t arch_fault_address(void);
void arch_halt(void) __attribute__((noreturn));

/* Assembly: saves callee-saved registers on the current stack and continues on load_rsp. */
void arch_switch(uintptr_t *save_rsp, uintptr_t load_rsp);
/* Assembly entry points for a new process's first switch. */
void arch_user_start(void);
void arch_kernel_start(void);

#endif
