; The kernel starts in 32-bit protected mode from GRUB (Multiboot 1), builds page tables that
; map the first 4 GiB one to one with 2 MiB pages, switches to long mode and calls kernel_main
; in 64-bit code. vmm_init replaces these tables with the kernel's own. EFER.NXE is set here
; when the processor has NX, so the kernel's tables can keep data from being run.
BITS 32

section .multiboot
align 4
    dd 0x1BADB002                  ; Multiboot v1 magic
    dd 0x00000007                  ; align modules, request memory info and a video mode
    dd -(0x1BADB002 + 0x00000007) ; checksum
    dd 0, 0, 0, 0, 0               ; load addresses: unused (no flag 16, the ELF header counts)
    ; Text mode preferred, a framebuffer accepted: GRUB keeps text unless grub.cfg sets
    ; gfxpayload after the multiboot command (the live USB and installed disks do on BIOS
    ; computers, where only the VBE framebuffer gives the desktop a screen); UEFI gives one
    ; anyway.
    dd 1                           ; mode_type: EGA text
    dd 0, 0, 0                     ; width, height, depth: no preference

section .bss
align 4096
boot_pml4:
    resb 4096
boot_pdpt:
    resb 4096
boot_pd:
    resb 4096 * 4
align 16
stack_bottom:
    resb 16384
global stack_top
stack_top:

section .data
align 8
boot_gdt:
    dq 0
    dq 0x00AF9A000000FFFF          ; 0x08: 64-bit code
    dq 0x00CF92000000FFFF          ; 0x10: data
boot_gdt_pointer:
    dw boot_gdt_pointer - boot_gdt - 1
    dd boot_gdt
no_long_mode:
    db "SYtem needs a 64-bit (x86-64) processor.", 0

section .text
global _start
extern kernel_main

_start:
    cli
    mov esp, stack_top
    mov edi, eax                   ; Multiboot magic
    mov esi, ebx                   ; Multiboot information
    ; long mode available?
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .old
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .old
    mov ebp, edx                   ; bit 20: NX
    ; PML4[0] -> PDPT, PDPT[0..3] -> four page directories of 2 MiB pages
    mov eax, boot_pdpt
    or eax, 3
    mov [boot_pml4], eax
    xor ecx, ecx
.pdpt:
    mov eax, ecx
    shl eax, 12
    add eax, boot_pd
    or eax, 3
    mov [boot_pdpt + ecx * 8], eax
    inc ecx
    cmp ecx, 4
    jb .pdpt
    xor ecx, ecx
.pd:
    mov eax, ecx
    shl eax, 21
    or eax, 0x83                   ; present, writable, 2 MiB
    mov [boot_pd + ecx * 8], eax
    mov eax, ecx
    shr eax, 11                    ; bits 32 and up of the address
    mov [boot_pd + ecx * 8 + 4], eax
    inc ecx
    cmp ecx, 2048
    jb .pd
    mov eax, cr4
    or eax, 0x20                   ; PAE
    mov cr4, eax
    mov eax, boot_pml4
    mov cr3, eax
    mov ecx, 0xC0000080            ; EFER
    rdmsr
    or eax, 0x100                  ; long mode
    test ebp, 1 << 20
    jz .no_nx
    or eax, 0x800                  ; NXE: pages may be marked not executable (vmm.c)
.no_nx:
    wrmsr
    mov eax, cr0
    or eax, 0x80000001             ; paging, protection
    mov cr0, eax
    lgdt [boot_gdt_pointer]
    jmp 0x08:long_start
.old:
    ; tell it on the text screen (BIOS) and stop
    mov esi, no_long_mode
    mov edi, 0xB8000
.print:
    lodsb
    test al, al
    jz .halt
    mov ah, 0x4F
    stosw
    jmp .print
.halt:
    cli
    hlt
    jmp .halt

BITS 64
long_start:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    xor eax, eax
    mov fs, ax
    mov gs, ax
    mov rsp, stack_top
    mov edi, edi                   ; clear the upper halves
    mov esi, esi
    call kernel_main
.halt:
    cli
    hlt
    jmp .halt
