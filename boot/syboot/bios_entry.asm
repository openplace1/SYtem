; SYboot for BIOS (README: SYboot): the start in real mode and the way back to it for BIOS
; calls. GRUB's ntldr command, or SYboot's own MBR (mbr.asm), loads SYBOOT.BIN at 0x20000 and
; jumps to its first byte in real mode with the BIOS drive in DL. This section is linked first,
; at 0x20000 (bios.ld), so in real mode with CS = DS = 0x2000 a label's offset is label - base.
;
;   void syboot_bios_main(uint32_t drive)          the C part, in 32-bit protected mode
;   void bios_call(uint32_t vector, bios_regs_t *r)  int vector in real mode with r's registers
;   void bios_start_kernel(entry, info)            jumps to the kernel (paging stays off)

BASE equ 0x20000
LOADER_SEG equ 0x2000
RM_STACK equ 0xFFF0 ; real mode stack: 0x0000:0x9000..0xFFF0

section .entry progbits alloc exec write
bits 16
global bios_base
bios_base:
    cli
    jmp LOADER_SEG:(.normal - bios_base) ; CS may be 0 with IP 0x20000 or 0x2000 with IP 0
.normal:
    mov ax, LOADER_SEG
    mov ds, ax
    mov es, ax
    xor ax, ax
    mov ss, ax
    mov sp, RM_STACK
    mov [drive - bios_base], dl
    ; A20: the BIOS first, then the fast gate of port 0x92
    sti
    mov ax, 0x2401
    int 0x15
    cli
    in al, 0x92
    test al, 2
    jnz .a20
    or al, 2
    and al, 0xFE
    out 0x92, al
.a20:
    lgdt [gdt_pointer - bios_base]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword 0x08:protected

bits 32
protected:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, stack_top
    ; bss to zero
    extern __bss_start, __bss_end
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    cld
    rep stosb
    movzx eax, byte [drive]
    push eax
    extern syboot_bios_main
    call syboot_bios_main
.halt:
    cli
    hlt
    jmp .halt

; bios_regs_t: eax ebx ecx edx esi edi ebp, ds es, flags (out)
REG_EAX equ 0
REG_EBX equ 4
REG_ECX equ 8
REG_EDX equ 12
REG_ESI equ 16
REG_EDI equ 20
REG_EBP equ 24
REG_DS equ 28
REG_ES equ 30
REG_FLAGS equ 32
REG_SIZE equ 36

global bios_call
bios_call:
    pushad
    mov eax, [esp + 36]          ; vector
    mov [int_vector + 1], al
    mov esi, [esp + 40]          ; regs
    mov [regs_pointer], esi
    mov edi, regs
    mov ecx, REG_SIZE
    cld
    rep movsb
    mov [saved_esp], esp
    sidt [saved_idt]
    jmp 0x18:(.pm16 - bios_base)  ; 16-bit protected mode, code at base 0x20000
bits 16
.pm16:
    mov ax, 0x20
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov eax, cr0
    and al, 0xFE
    mov cr0, eax
    jmp LOADER_SEG:(.real - bios_base)
.real:
    mov ax, LOADER_SEG
    mov ds, ax
    xor ax, ax
    mov ss, ax
    mov sp, RM_STACK
    lidt [real_idt - bios_base]
    mov eax, [regs - bios_base + REG_EAX]
    mov ebx, [regs - bios_base + REG_EBX]
    mov ecx, [regs - bios_base + REG_ECX]
    mov edx, [regs - bios_base + REG_EDX]
    mov esi, [regs - bios_base + REG_ESI]
    mov edi, [regs - bios_base + REG_EDI]
    mov ebp, [regs - bios_base + REG_EBP]
    push word [regs - bios_base + REG_DS]
    mov es, [regs - bios_base + REG_ES]
    pop ds
    sti
int_vector:
    int 0x00                      ; the vector is written above
    cli
    push ds
    push eax
    mov ax, LOADER_SEG
    mov ds, ax
    pop eax
    mov [regs - bios_base + REG_EAX], eax
    mov [regs - bios_base + REG_EBX], ebx
    mov [regs - bios_base + REG_ECX], ecx
    mov [regs - bios_base + REG_EDX], edx
    mov [regs - bios_base + REG_ESI], esi
    mov [regs - bios_base + REG_EDI], edi
    mov [regs - bios_base + REG_EBP], ebp
    pop word [regs - bios_base + REG_DS]
    mov [regs - bios_base + REG_ES], es
    pushfd
    pop dword [regs - bios_base + REG_FLAGS]
    lgdt [gdt_pointer - bios_base]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    jmp dword 0x08:.back
bits 32
.back:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, [saved_esp]
    lidt [saved_idt]
    mov esi, regs
    mov edi, [regs_pointer]
    mov ecx, REG_SIZE
    cld
    rep movsb
    popad
    ret

global bios_start_kernel
bios_start_kernel:
    mov ecx, [esp + 4]            ; entry
    mov ebx, [esp + 8]            ; Multiboot information
    mov eax, 0x2BADB002
    jmp ecx

align 8
gdt:
    dq 0
    dq 0x00CF9A000000FFFF         ; 0x08 code, 32-bit, flat
    dq 0x00CF92000000FFFF         ; 0x10 data, flat
    dq 0x00009A020000FFFF         ; 0x18 code, 16-bit, base 0x20000
    dq 0x000092000000FFFF         ; 0x20 data, 16-bit, base 0
gdt_end:
gdt_pointer:
    dw gdt_end - gdt - 1
    dd gdt
real_idt:
    dw 0x3FF
    dd 0
saved_idt:
    dw 0
    dd 0
align 4
saved_esp: dd 0
regs_pointer: dd 0
regs: times REG_SIZE db 0
global bios_drive
bios_drive:
drive: db 0

section .bss
align 16
stack: resb 65536
stack_top:
