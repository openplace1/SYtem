BITS 64
ORG 0x400000
db 'SYB4'
dd 4
dd entry - $$
dd program_end - $$
dd program_end - $$
dd 0x400000

entry:
    mov dx, 0x80
    in al, dx                 ; Ring 3 must raise #GP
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

message: db 'I/O access succeeded in kl', 10, 0
program_end:
