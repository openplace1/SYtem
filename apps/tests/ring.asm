BITS 64
ORG 0x400000
db 'SYB4'
dd 4
dd entry - $$
dd program_end - $$
dd program_end - $$
dd 0x400000

entry:
    mov ax, cs
    and ax, 3
    cmp ax, 3
    jne .kernel
    mov ebx, app_message
    jmp .print
.kernel:
    mov ebx, kernel_message
.print:
    mov eax, 1
    int 0x80
    mov ax, cs
    and ax, 3
    jz .return
    xor ebx, ebx
    xor eax, eax
    int 0x80
.return:
    xor eax, eax
    ret

app_message: db 'Program ring: app (Ring 3)', 10, 0
kernel_message: db 'Program ring: kl (Ring 0)', 10, 0
program_end:
