; SYboot's MBR (README: SYboot): the first 440 bytes of a disk. The BIOS loads it at 0x7C00 and
; it loads SYBOOT.BIN from the sectors that LBA and COUNT name (tools/make_usb_image.py writes
; them: the BIOS boot partition) to 0x20000 with the INT 13h extensions, then jumps there with
; the drive in DL, as GRUB's ntldr command does.

bits 16
org 0x7C00

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    cld
    mov [drive], dl
    mov eax, [lba]              ; the packet starts at LBA
    mov [packet.lba], eax
    mov eax, [lba + 4]
    mov [packet.lba + 4], eax
    mov ah, 0x41                ; extensions?
    mov bx, 0x55AA
    int 0x13
    jc no_extensions
    cmp bx, 0xAA55
    jne no_extensions
    mov si, loading
    call say
.next:
    mov ax, [count]
    test ax, ax
    jz .done
    cmp ax, 64
    jbe .part
    mov ax, 64
.part:
    mov [packet.count], ax
    mov si, packet
    mov dl, [drive]
    mov ah, 0x42
    int 0x13
    jc read_error
    mov ax, [packet.count]
    sub [count], ax
    add [packet.lba], ax
    adc word [packet.lba + 2], 0
    adc word [packet.lba + 4], 0
    shl ax, 5                   ; sectors to paragraphs
    add [packet.segment], ax
    jmp .next
.done:
    mov dl, [drive]
    jmp 0x2000:0x0000

no_extensions:
    mov si, old_bios
    jmp stop
read_error:
    mov si, read_failed
stop:
    call say
.halt:
    hlt
    jmp .halt

say:
    lodsb
    test al, al
    jz .end
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    jmp say
.end:
    ret

loading: db "SYboot", 13, 10, 0
old_bios: db "SYboot: no INT 13h extensions", 0
read_failed: db "SYboot: read error", 0
drive: db 0

align 4
packet:
    db 16, 0
.count: dw 0
    dw 0                        ; offset
.segment: dw 0x2000
.lba: dq 0

times 0x1A8 - ($ - $$) db 0
lba: dq 2048                    ; 0x1A8: where SYBOOT.BIN starts (make_usb_image.py)
count: dw 0                     ; 0x1B0: its sectors
times 440 - ($ - $$) db 0
