/* SYBOOT.BIN (boot/syboot/bios.c): loaded at 0x20000, bios_entry.asm's section first */
OUTPUT_FORMAT(elf32-i386)
ENTRY(bios_base)
SECTIONS
{
    . = 0x20000;
    .entry : { *(.entry) }
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    __bss_start = .;
    .bss : { *(.bss .bss.*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.eh_frame) *(.note*) *(.comment) }
}
