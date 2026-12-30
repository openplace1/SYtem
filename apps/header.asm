BITS 64

; SYB4: the header of 64-bit (x86-64) programs, loaded at APP_BASE. SYB1-SYB3 were the
; 32-bit formats of earlier versions.
section .app_header align=4
extern app_start
extern __load_end
extern __memory_end

db 'SYB4'
dd 4
dd app_start - APP_BASE
dd __load_end - APP_BASE
dd __memory_end - APP_BASE
dd APP_BASE
