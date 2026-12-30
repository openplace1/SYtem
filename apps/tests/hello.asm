BITS 64
ORG 0x400000

db 'SYB4'
dd 4
dd entry - $$
dd program_end - $$
dd program_end - $$
dd 0x400000

entry:
    mov eax, 1                ; SYS_PRINT
    mov ebx, message
    int 0x80
    mov ax, cs
    and ax, 3
    jz .kernel_return
    mov eax, 0                ; SYS_EXIT
    xor ebx, ebx
    int 0x80
.halt:
    jmp .halt
.kernel_return:
    xor eax, eax
    ret

message: db 'Hello from HELLO.BIN!', 10, 0
program_end:
