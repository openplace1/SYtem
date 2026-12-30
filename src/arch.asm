BITS 64

section .text
extern arch_trap
extern process_started
extern process_exit
extern vmm_smap
extern smp_kl_return
extern smp_ap_main

; Every interrupt and exception: the stub pushed an error code (or 0) and the vector; the
; registers follow, so the stack holds a trap_frame_t (arch.h). Program pages are closed to
; the kernel on entry (SMAP): a program may have set RFLAGS.AC itself, and iretq restores it.
; Coming from Ring 3, swapgs brings the processor's own data to gs:0 (smp.h); the return to
; Ring 3 swaps the program's GS base back.
common_isr:
    test byte [rsp + 24], 3
    jz .from_kernel
    swapgs
.from_kernel:
    cld
    test byte [rel vmm_smap], 1
    jz .smap_closed
    clac
.smap_closed:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    mov rdi, rsp
    call arch_trap
global arch_trap_return
arch_trap_return:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16
    test byte [rsp + 8], 3
    jz .to_kernel
    swapgs
.to_kernel:
    iretq

; void arch_switch(uintptr_t *save_rsp, uintptr_t load_rsp)
; RFLAGS goes with the stack, so a process that blocked inside a system call gets its open or
; closed program pages (AC) back and the next one does not inherit them.
global arch_switch
arch_switch:
    pushfq
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rdi], rsp
    mov rsp, rsi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    popfq
    ret

; bool sleep_enter(void (*enter)(void)): keeps the callee-saved registers and RFLAGS on the
; stack and the stack pointer in sleep_context, then calls enter, which starts S3 and returns
; only when the computer did not sleep (false). After the wake-up the firmware runs the start
; code of smp.c, which comes to sleep_resume64: the registers come back and sleep_enter
; returns true (sleep.c).
section .bss
align 8
global sleep_context
sleep_context: resq 1
section .text
global sleep_enter, sleep_resume64
sleep_enter:
    pushfq
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    mov [rel sleep_context], rsp
    call rdi
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    popfq
    xor eax, eax
    ret

; From the start code after the wake-up: on its page tables (the first 4 MiB), ebx where its
; fields lie. The kernel's tables and CR4 first, then the stack of sleep_enter.
sleep_resume64:
    mov ebx, ebx
    mov rax, [rbx + smp_t_kernel_cr3 - smp_trampoline_start]
    mov rcx, [rbx + smp_t_cr4 - smp_trampoline_start]
    mov cr3, rax
    mov cr4, rcx
    mov rsp, [rel sleep_context]
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    popfq
    mov eax, 1
    ret

; uint64_t aml_stack_call(uint64_t (*function)(void *), void *argument, uintptr_t stack_top)
; Runs function(argument) on another stack: the AML interpreter (power.c) nests deeper than a
; process's kernel stack allows.
global aml_stack_call
aml_stack_call:
    push rbp
    mov rbp, rsp
    mov rax, rdi
    mov rdi, rsi
    mov rsp, rdx
    and rsp, -16
    call rax
    mov rsp, rbp
    pop rbp
    ret

; A new Ring 3 process: its kernel stack holds a trap frame that enters the program.
global arch_user_start
arch_user_start:
    call process_started
    jmp arch_trap_return

; A new kl process: the entry and the program stack follow. kl code reaches the kernel only
; through int 0x80, so it runs with interrupts enabled and can be preempted.
global arch_kernel_start
arch_kernel_start:
    call process_started
    pop rax
    pop rcx
    mov rsp, rcx
    sti
    call rax
    cli
    mov ebx, eax
    call smp_kl_return      ; the kernel lock again, to end the program
    mov edi, ebx
    call process_exit
.halt:
    cli
    hlt
    jmp .halt

%macro NOERR 1
isr%1:
    push qword 0
    push qword %1
    jmp common_isr
%endmacro
%macro ERR 1
isr%1:
    push qword %1
    jmp common_isr
%endmacro
%assign i 0
%rep 67
%if i = 8 || i = 10 || i = 11 || i = 12 || i = 13 || i = 14 || i = 17 || i = 21 || i = 29 || i = 30
ERR i
%else
NOERR i
%endif
%assign i i + 1
%endrep
global isr_syscall
isr_syscall:
    push qword 0
    push qword 0x80
    jmp common_isr
section .rodata
global isr_table
isr_table:
%assign i 0
%rep 67
    dq isr %+ i
%assign i i + 1
%endrep

; The start of the other processors (smp.c). smp_start copies this to a page of conventional
; memory; the start-up message runs it in real mode with CS = that address / 16. It loads its
; own GDT, enters protected mode, turns on PAE, the page tables of smp_t_tables (the first
; 4 MiB in 2 MiB pages) and the boot processor's EFER and CR0, which enters long mode, and
; jumps to smp_ap_entry64 in the kernel. smp_start fills the fields.
section .rodata
BITS 16
global smp_trampoline_start, smp_trampoline_end, smp_t_tables, smp_t_efer, smp_t_cr0
global smp_t_kernel_cr3, smp_t_cr4, smp_t_stack, smp_t_cpu, smp_t_far32, smp_t_far64
global smp_t_gdtr, smp_t_gdt, smp_t_protected
align 16
smp_trampoline_start:
    cli
    cld
    mov ax, cs
    mov ds, ax
    movzx ebx, ax
    shl ebx, 4                      ; where this code lies
    o32 lgdt [smp_t_gdtr - smp_trampoline_start]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword far [smp_t_far32 - smp_trampoline_start]
BITS 32
smp_t_protected:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, cr4
    or eax, 0x20                    ; PAE
    mov cr4, eax
    mov eax, [ebx + smp_t_tables - smp_trampoline_start]
    mov cr3, eax
    mov ecx, 0xC0000080             ; EFER: long mode, NX
    mov eax, [ebx + smp_t_efer - smp_trampoline_start]
    mov edx, [ebx + smp_t_efer - smp_trampoline_start + 4]
    wrmsr
    mov eax, [ebx + smp_t_cr0 - smp_trampoline_start]
    mov cr0, eax                    ; paging on: long mode (compatibility)
    jmp far [ebx + smp_t_far64 - smp_trampoline_start]
align 8
smp_t_tables: dq 0
smp_t_efer: dq 0
smp_t_cr0: dq 0
smp_t_kernel_cr3: dq 0
smp_t_cr4: dq 0
smp_t_stack: dq 0
smp_t_cpu: dq 0
smp_t_far32:
    dd 0
    dw 0x08
smp_t_far64:
    dd 0
    dw 0x18
align 8
smp_t_gdtr:
    dw 31
    dd 0
align 8
smp_t_gdt:
    dq 0
    dq 0x00CF9A000000FFFF           ; 32-bit code
    dq 0x00CF92000000FFFF           ; data
    dq 0x00AF9A000000FFFF           ; 64-bit code
smp_trampoline_end:

; 64-bit code of the start: still on the start's page tables, whose first 4 MiB hold this
; code and the fields (ebx: where they lie). Everything is read first, then the kernel's page
; tables, CR4 and the processor's own stack take over.
section .text
BITS 64
global smp_ap_entry64
smp_ap_entry64:
    mov ebx, ebx
    mov rax, [rbx + smp_t_kernel_cr3 - smp_trampoline_start]
    mov rcx, [rbx + smp_t_cr4 - smp_trampoline_start]
    mov rsp, [rbx + smp_t_stack - smp_trampoline_start]
    mov rdi, [rbx + smp_t_cpu - smp_trampoline_start]
    mov cr3, rax
    mov cr4, rcx
    xor ebp, ebp
    call smp_ap_main
.halt:
    cli
    hlt
    jmp .halt
