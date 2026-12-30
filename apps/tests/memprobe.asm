BITS 64
ORG 0x400000
db 'SYB4'
dd 4
dd entry - $$
dd program_end - $$
dd program_end - $$
dd 0x400000

entry:
    mov eax, [0x100000]       ; supervisor-only kernel page
    mov eax, 1
    mov ebx, message
    int 0x80
    mov ax, cs
    and ax, 3
    jz .return
    xor eax, eax
    xor ebx, ebx
    int 0x80
.return:
    xor eax, eax
    ret

message: db 'Kernel memory read succeeded in kl', 10, 0
program_end:
