ENTRY(_start)

SECTIONS
{
    . = 1M;

    .multiboot ALIGN(4) : { KEEP(*(.multiboot)) }
    .text ALIGN(4K) : { __text_start = .; *(.text*) }
    __text_end = ALIGN(4K);
    .rodata ALIGN(4K) : { *(.rodata*) }
    __rodata_end = ALIGN(4K);
    .data ALIGN(4K) : { *(.data*) }
    .bss ALIGN(4K) : { *(COMMON) *(.bss*) }
    __kernel_end = .;

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
