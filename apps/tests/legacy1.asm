BITS 32
; An example of the old 32-bit formats: SYtem is 64-bit now and refuses it.
ORG 0x400000
; SYB1 compatibility test: needs kl and calls the kernel through the version 1 table.
db 'SYB1'
dd 1
dd entry - $$
dd program_end - $$

entry:
    push ebx
    push esi
    push edi
    mov ebx, [esp + 16]       ; app_api_t
    push message
    call [ebx + 4]            ; print
    add esp, 4
    push 1
    push hello_args
    push hello_path
    call [ebx + 24]           ; run_program waits for the child
    add esp, 12
    mov edi, [ebx + 32]       ; cwd, handed back to the shell on exit
    mov esi, new_directory
.copy:
    lodsb
    stosb
    test al, al
    jnz .copy
    pop edi
    pop esi
    pop ebx
    mov eax, 5
    ret

message: db 'Legacy SYB1 running', 10, 0
hello_path: db '/Tests/HELLO.BIN', 0
hello_args: db 'HELLO.BIN', 0
new_directory: db '/System', 0
program_end:
