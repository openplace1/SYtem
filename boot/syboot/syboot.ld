/* SYboot (README: SYboot): one block from 0x1000, which tools/make_efi.py turns into the
   .text section of a PE32+ image at that address (the rest of the headers fit below it) */
ENTRY(efi_main)
SECTIONS
{
    . = 0x1000;
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    /DISCARD/ : { *(.eh_frame*) *(.note*) *(.comment) }
}
