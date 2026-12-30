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
    jne .request
    mov eax, 18               ; SYS_WRITE_FILE
    mov ebx, policy_file
    mov ecx, bad_policy
    mov edx, bad_policy_end - bad_policy
    int 0x80
    cmp eax, 13               ; FAT32_PERMISSION
    jne .request
    mov eax, 1
    mov ebx, protected_message
    int 0x80
    mov eax, 10               ; SYS_MOUNT_FIRST must be unavailable to Ring 3 apps
    int 0x80
    test eax, eax
    jnz .request
    mov eax, 1
    mov ebx, mount_message
    int 0x80
.request:
    mov eax, 30               ; SYS_LEVEL_SET
    mov ebx, target_file
    mov ecx, 1                ; kl
    int 0x80
    test eax, eax
    jz .denied
    mov ebx, accepted_message
    jmp .print
.denied:
    mov ebx, denied_message
.print:
    mov eax, 1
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

policy_file: db '/LEVELS.CFG', 0
target_file: db '/Tests/RING.BIN', 0
bad_policy: db '/Tests/RING.BIN=KL', 10
bad_policy_end:
protected_message: db 'Protected policy write denied', 10, 0
mount_message: db 'Unapproved mount denied', 10, 0
accepted_message: db 'Level request accepted', 10, 0
denied_message: db 'Level request denied', 10, 0
program_end:
