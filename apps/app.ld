ENTRY(app_entry)

SECTIONS
{
    . = APP_BASE;
    .app_header : { KEEP(*(.app_header)) }
    .app_info : { KEEP(*(.app_info)) }
    .text ALIGN(16) : { *(.text*) }
    .rodata ALIGN(16) : { *(.rodata*) }
    .data ALIGN(16) : { *(.data*) }
    __load_end = .;
    .bss ALIGN(16) : { *(COMMON) *(.bss*) }
    __memory_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
    ASSERT(SIZEOF(.app_info) == 0 || ADDR(.app_info) == APP_BASE + 24,
           "the app info block must follow the 24-byte header")
}
