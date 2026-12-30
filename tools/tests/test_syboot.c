/* SYboot's logic without the firmware (boot/syboot/syboot_core.c, README: SYboot) */
#include <stdio.h>
#include <string.h>
#include "syboot_core.h"

static int checks, failures;

static void check(int ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
}
static void put32(uint8_t *p, uint32_t v)
{
    put16(p, (uint16_t)v), put16(p + 2, (uint16_t)(v >> 16));
}
static void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v), put32(p + 4, (uint32_t)(v >> 32));
}

/* an ELF64 with program headers at 64: (type, offset, address, file size, memory size) */
static size_t make_elf(uint8_t *out, uint64_t entry, const uint64_t (*segments)[5], unsigned count)
{
    memset(out, 0, 4096);
    memcpy(out, "\x7f" "ELF", 4);
    out[4] = 2, out[5] = 1, out[6] = 1;
    put16(out + 16, 2), put16(out + 18, 62);
    put64(out + 24, entry), put64(out + 32, 64);
    put16(out + 52, 64), put16(out + 54, 56), put16(out + 56, (uint16_t)count);
    for (unsigned i = 0; i < count; ++i)
    {
        uint8_t *h = out + 64 + 56 * i;
        put32(h, (uint32_t)segments[i][0]);
        put64(h + 8, segments[i][1]);
        put64(h + 16, segments[i][2]), put64(h + 24, segments[i][2]);
        put64(h + 32, segments[i][3]), put64(h + 40, segments[i][4]);
    }
    return 4096;
}

static void test_config(void)
{
    syboot_config_t c;
    syboot_config_defaults(&c);
    check(!strcmp(c.kernel, "\\boot\\kernel.elf") && !strcmp(c.module, "\\boot\\system.img") && !c.options[0] &&
              !c.module_set,
          "config: the defaults are GRUB's files");
    const char *text = "# SYboot\r\n\r\nKERNEL=/sytem/k.elf  \r\nOPTIONS=live pio\nMODULE=\n";
    check(syboot_config_parse(&c, text, strlen(text)) == 0 && !strcmp(c.kernel, "\\sytem\\k.elf") &&
              !strcmp(c.options, "live pio") && !c.module[0] && c.module_set,
          "config: keys, comments, CRLF and LF, trailing blanks, / turned to \\, an empty MODULE= is none");
    syboot_config_defaults(&c);
    text = "KERNEL=\\a\nTIMEOUT=3\n";
    check(syboot_config_parse(&c, text, strlen(text)) == 2, "config: an unknown key is refused with its line");
    text = "KERNEL=\n";
    check(syboot_config_parse(&c, text, strlen(text)) == 1, "config: KERNEL= needs a path");
    char longer[200] = "OPTIONS=";
    memset(longer + 8, 'x', 150);
    check(syboot_config_parse(&c, longer, strlen(longer)) == 1, "config: a value too long is refused");
    text = "OPTIONS=a\tb\n";
    check(syboot_config_parse(&c, text, strlen(text)) == 1, "config: control characters are refused");
}

static void test_elf(void)
{
    static uint8_t file[4096];
    syboot_kernel_t k;
    const uint64_t good[3][5] = {{1, 0x100, 0x100000, 0x30, 0x30}, {1, 0x200, 0x101000, 0x100, 0x5000},
                                 {4, 0, 0, 0, 0}};
    size_t size = make_elf(file, 0x101000, good, 3);
    const char *problem = syboot_elf_plan(file, size, &k);
    check(!problem && k.count == 2 && k.low == 0x100000 && k.high == 0x106000 && k.entry == 0x101000 &&
              k.segments[1].memory_size == 0x5000,
          "elf: the loadable segments, their pages and the entry");
    const uint64_t outside[1][5] = {{1, 0xF00, 0x100000, 0x200, 0x200}};
    check(syboot_elf_plan(file, make_elf(file, 0x100000, outside, 1), &k) != 0, "elf: a segment past the file");
    const uint64_t low[1][5] = {{1, 0x100, 0x8000, 0x10, 0x10}};
    check(syboot_elf_plan(file, make_elf(file, 0x8000, low, 1), &k) != 0, "elf: nothing below 1 MiB");
    const uint64_t high[1][5] = {{1, 0x100, 0xFFFFF000ull, 0x10, 0x2000}};
    check(syboot_elf_plan(file, make_elf(file, 0xFFFFF000ull, high, 1), &k) != 0, "elf: nothing past 4 GiB");
    check(syboot_elf_plan(file, make_elf(file, 0x900000, good, 2), &k) != 0, "elf: the entry inside it");
    make_elf(file, 0x101000, good, 2);
    file[18] = 3;
    check(syboot_elf_plan(file, size, &k) != 0, "elf: only x86-64");
    check(syboot_elf_plan(file, 40, &k) != 0, "elf: a short file");
    const uint64_t many[9][5] = {{1, 0, 0x100000, 0, 1}, {1, 0, 0x101000, 0, 1}, {1, 0, 0x102000, 0, 1},
                                 {1, 0, 0x103000, 0, 1}, {1, 0, 0x104000, 0, 1}, {1, 0, 0x105000, 0, 1},
                                 {1, 0, 0x106000, 0, 1}, {1, 0, 0x107000, 0, 1}, {1, 0, 0x108000, 0, 1}};
    check(syboot_elf_plan(file, make_elf(file, 0x100000, many, 9), &k) != 0, "elf: at most 8 segments");
}

static void descriptor(uint8_t *map, unsigned i, uint32_t type, uint64_t start, uint64_t pages)
{
    uint8_t *d = map + i * 48u;
    memset(d, 0, 48);
    put32(d, type);
    put64(d + 8, start);
    put64(d + 24, pages);
}

static void test_memory_map(void)
{
    static uint8_t map[48 * 16];
    /* out of order, neighbours of one kind, loader data, ACPI, a hole, MMIO, an empty one */
    descriptor(map, 0, 7, 0x100000, 0x100);    /* 1 MiB .. 2 MiB conventional */
    descriptor(map, 1, 7, 0, 0x9F);            /* 0 .. 636 KiB */
    descriptor(map, 2, 2, 0x200000, 0x200);    /* loader data, 2 .. 4 MiB: RAM too */
    descriptor(map, 3, 9, 0x400000, 0x10);     /* ACPI tables */
    descriptor(map, 4, 10, 0x410000, 0x10);    /* ACPI NVS */
    descriptor(map, 5, 4, 0x500000, 0x100);    /* boot services data after a hole: RAM */
    descriptor(map, 6, 11, 0xFEC00000, 0x1);   /* MMIO: reserved */
    descriptor(map, 7, 7, 0x600000, 0);        /* empty */
    descriptor(map, 8, 8, 0x700000, 1);        /* unusable */
    multiboot_region_t r[16];
    uint32_t n = syboot_memory_map(map, 9, 48, r, 16);
    check(n == 7 && r[0].address == 0 && r[0].length == 0x9F000 && r[0].type == 1 && r[1].address == 0x100000 &&
              r[1].length == 0x300000 && r[1].type == 1 && r[2].type == 3 && r[3].type == 4 &&
              r[4].address == 0x500000 && r[4].type == 1 && r[5].type == 5 && r[6].type == 2 && r[0].size == 20,
          "memory map: sorted, neighbours joined, UEFI's kinds as Multiboot's, empty ones left out");
    check(syboot_memory_upper(r, n) == 3u * 1024u, "memory map: mem_upper stops at the first hole");
    multiboot_region_t few[3];
    n = syboot_memory_map(map, 9, 48, few, 3);
    check(n == 2 && few[0].address == 0 && few[1].address == 0x100000 && few[1].length == 0x300000,
          "memory map: when it is full the highest regions are left out");
    static uint8_t wide[64 * 2];
    memset(wide, 0, sizeof(wide));
    put32(wide, 7), put64(wide + 8, 0x100000), put64(wide + 24, 2);
    put32(wide + 64, 7), put64(wide + 64 + 8, 0x102000), put64(wide + 64 + 24, 2);
    n = syboot_memory_map(wide, 2, 64, r, 16);
    check(n == 1 && r[0].length == 0x4000, "memory map: descriptors larger than the specification's");
}

static void test_screen_and_line(void)
{
    multiboot_info_t info;
    memset(&info, 0, sizeof(info));
    uint32_t none[3] = {0, 0, 0};
    check(syboot_framebuffer_colors(1, none, &info) && info.red_position == 16 && info.blue_position == 0 &&
              info.green_position == 8 && info.framebuffer_bpp == 32 && info.framebuffer_type == 1,
          "screen: blue, green, red, reserved");
    check(syboot_framebuffer_colors(0, none, &info) && info.red_position == 0 && info.blue_position == 16,
          "screen: red, green, blue, reserved");
    uint32_t masks[3] = {0x0000FF00u, 0x00FF0000u, 0xFF000000u};
    check(syboot_framebuffer_colors(2, masks, &info) && info.red_position == 8 && info.green_position == 16 &&
              info.blue_position == 24 && info.red_size == 8,
          "screen: colours from masks");
    check(!syboot_framebuffer_colors(3, none, &info), "screen: none for a firmware that only copies pictures");
    check(sizeof(multiboot_info_t) == 116 && __builtin_offsetof(multiboot_info_t, framebuffer_addr) == 88 &&
              sizeof(multiboot_region_t) == 24,
          "multiboot: the layout of the specification");
    char line[64];
    syboot_command_line(line, sizeof(line), "\\boot\\kernel.elf", "live pio");
    check(!strcmp(line, "/boot/kernel.elf live pio"), "command line: the kernel's path with / and the options");
    syboot_command_line(line, 8, "\\boot\\kernel.elf", "live");
    check(!strcmp(line, "/boot/k"), "command line: cut to its room");
}

int main(void)
{
    test_config();
    test_elf();
    test_memory_map();
    test_screen_and_line();
    printf("test_syboot: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
