BITS 32
; An example of the old 32-bit formats: SYtem is 64-bit now and refuses it.
ORG 0x400000
; SYB2 compatibility test: needs kl and receives the version 3 table.
db 'SYB2'
dd 2
dd entry - $$
dd program_end - $$
dd program_end - $$
dd 0x400000

entry:
    push ebx
    mov ebx, [esp + 8]        ; app_api_t
    mov eax, good
    cmp dword [ebx], 3
    je .print
    mov eax, bad
.print:
    push eax
    call [ebx + 4]            ; print
    add esp, 4
    push value
    push name
    call [ebx + 108]          ; env_set, handed back to the shell on exit
    add esp, 8
    pop ebx
    xor eax, eax
    ret

good: db 'Legacy SYB2 sees API version 3', 10, 0
bad: db 'Legacy SYB2 sees a wrong API version', 10, 0
name: db 'LEGACY', 0
value: db 'yes', 0
program_end:
