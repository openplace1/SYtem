; SYboot's last step (README: SYboot): after ExitBootServices, from UEFI's long mode into
; 32-bit protected mode without paging, as Multiboot 1 starts a kernel (EAX the magic, EBX the
; information, flat 32-bit segments, interrupts off). The code is copied into a page below
; 1 MiB, which UEFI maps one to one, and only uses addresses relative to itself until paging is
; off. Called as trampoline(entry in RDI, information in RSI, stack top in RDX) with the System V
; convention.
BITS 64
section .text
global syboot_trampoline_start
global syboot_trampoline_end

syboot_trampoline_start:
    cli
    ; PCID and CET may not stay on while paging goes off
    mov rax, cr4
    and rax, ~((1 << 17) | (1 << 23))
    mov cr4, rax
    ; the GDT's pointer on the firmware's stack: this page may be read-only while paging is on
    lea rax, [rel gdt]
    sub rsp, 16
    mov [rsp + 2], rax
    mov word [rsp], 23
    lgdt [rsp]
    lea rax, [rel compatibility]
    push 0x08
    push rax
    o64 retf

BITS 32
compatibility:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov eax, cr0
    and eax, 0x7FFFFFFF                 ; paging off: long mode ends
    mov cr0, eax
    mov ecx, 0xC0000080                 ; EFER: LME off
    rdmsr
    and eax, ~(1 << 8)
    wrmsr
    xor eax, eax
    mov cr4, eax                        ; as a BIOS leaves it: the kernel turns on what it needs
    mov cr3, eax
    mov esp, edx                        ; a stack below 1 MiB until the kernel has its own
    mov eax, 0x2BADB002
    mov ebx, esi
    jmp edi

align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF               ; 0x08: 32-bit code, 4 GiB
    dq 0x00CF92000000FFFF               ; 0x10: data, 4 GiB
syboot_trampoline_end:
