/* SYboot for BIOS without a BIOS (boot/syboot/bios_core.c): E820, partitions, FAT32, VBE.
   test_syboot_bios GPT.img MBR.img, the disks of tools/make_syboot_disk.py */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bios_core.h"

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

static unsigned reads;

static bool file_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    ++reads;
    FILE *f = context;
    return fseek(f, (long)(lba * 512u), SEEK_SET) == 0 && fread(buffer, 512, count, f) == count;
}

static void test_e820(void)
{
    /* unsorted, a reserved hole inside RAM, an unknown type, a zero length, RAM touching RAM */
    const syboot_e820_t in[] = {
        {0x100000, 0x7FF00000, 1}, {0, 0x9FC00, 1}, {0x9FC00, 0x400, 2}, {0xF0000, 0x10000, 2},
        {0x20000000, 0x100000, 2}, {0x7FFF0000, 0x10000, 3}, {0x80000000, 0x1000, 12}, {0x5000, 0, 2},
        {0x80001000, 0x1000, 1}, {0x80002000, 0x1000, 1},
    };
    multiboot_region_t out[16];
    uint32_t n = syboot_e820_map(in, sizeof(in) / sizeof(in[0]), out, 16);
    check(n == 9, "e820: nine regions");
    check(out[0].address == 0 && out[0].length == 0x9FC00 && out[0].type == 1 && out[1].type == 2 &&
              out[2].address == 0xF0000 && out[3].address == 0x100000 && out[3].length == 0x1FF00000 &&
              out[4].address == 0x20000000 && out[4].type == 2 && out[5].address == 0x20100000 &&
              out[5].length == 0x7FFF0000 - 0x20100000,
          "e820: sorted, a reserved hole cuts RAM");
    check(out[6].type == 3 && out[7].type == 2 && out[7].address == 0x80000000 && out[8].address == 0x80001000 &&
              out[8].length == 0x2000 && out[8].type == 1,
          "e820: ACPI kept, an unknown type is reserved, RAM neighbours joined");
    check(syboot_e820_map(in, sizeof(in) / sizeof(in[0]), out, 3) == 3 && out[2].address == 0xF0000,
          "e820: capacity keeps the lowest");
    check(syboot_memory_upper(out, syboot_e820_map(in, sizeof(in) / sizeof(in[0]), out, 16)) == (0x20000000 - 0x100000) / 1024,
          "e820: mem_upper stops at the first hole above 1 MiB");
}

static uint8_t expect_system(uint32_t i)
{
    return (uint8_t)((i * 7 + (i >> 8)) & 255);
}

static void test_disk(const char *path, uint32_t partition_count, const char *what)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        check(0, what);
        return;
    }
    syboot_partition_t parts[SYBOOT_PARTITIONS];
    uint32_t n = syboot_partitions(file_read, f, parts, SYBOOT_PARTITIONS);
    char text[120];
    snprintf(text, sizeof(text), "%s: the FAT partition, not the BIOS boot one", what);
    check(n == partition_count && parts[0].sectors == 80u * 2048u, text);
    static syboot_fat_t fat;
    snprintf(text, sizeof(text), "%s: a FAT32 volume", what);
    check(n && syboot_fat_open(&fat, file_read, f, parts[0].start), text);
    syboot_file_t file;
    static uint8_t data[1500000];
    snprintf(text, sizeof(text), "%s: \\boot\\kernel.elf in lower case, all of it", what);
    bool ok = syboot_fat_find(&fat, "\\boot\\kernel.elf", &file) && file.size == 300001 && !file.directory &&
              syboot_fat_read(&fat, &file, 0, file.size, data);
    for (uint32_t i = 0; ok && i < 300001; ++i)
        ok = data[i] == (uint8_t)((i * 13 + 5) & 255);
    check(ok, text);
    snprintf(text, sizeof(text), "%s: /BOOT/SYSTEM.IMG at odd offsets and sizes", what);
    ok = syboot_fat_find(&fat, "/BOOT/SYSTEM.IMG", &file) && file.size == 1500000;
    static const uint32_t pieces[][2] = {{0, 1}, {511, 2}, {512, 512}, {1000, 70000}, {4095, 1}, {1499999, 1}, {0, 1500000}, {123457, 999999}};
    for (unsigned k = 0; ok && k < sizeof(pieces) / sizeof(pieces[0]); ++k)
    {
        memset(data, 0xA5, sizeof(data));
        ok = syboot_fat_read(&fat, &file, pieces[k][0], pieces[k][1], data);
        for (uint32_t i = 0; ok && i < pieces[k][1]; ++i)
            ok = data[i] == expect_system(pieces[k][0] + i);
        ok = ok && (pieces[k][1] == sizeof(data) || data[pieces[k][1]] == 0xA5);
    }
    check(ok, text);
    snprintf(text, sizeof(text), "%s: past the end, missing files and folders are refused", what);
    check(!syboot_fat_read(&fat, &file, 1499999, 2, data) && !syboot_fat_find(&fat, "\\boot\\nothere.elf", &file) &&
              !syboot_fat_find(&fat, "\\nothere\\kernel.elf", &file) && !syboot_fat_find(&fat, "\\readme.txt\\x", &file) &&
              !syboot_fat_find(&fat, "\\boot\\toolongname.elf", &file) && syboot_fat_find(&fat, "README.TXT", &file) &&
              file.size == 19,
          text);
    snprintf(text, sizeof(text), "%s: big reads go many sectors at once", what);
    syboot_fat_find(&fat, "\\boot\\system.img", &file);
    reads = 0;
    syboot_fat_read(&fat, &file, 0, file.size, data);
    check(reads < 100, text);
    fclose(f);
}

static void test_vbe(void)
{
    syboot_vbe_mode_t modes[] = {
        {0x100, 0x9B, 640, 480, 640, 8, 4, 0xE0000000, 0, 0, 0, 0, 0, 0},
        {0x118, 0x9B, 1024, 768, 4096, 32, 6, 0xE0000000, 16, 8, 8, 8, 0, 8},
        {0x115, 0x9B, 800, 600, 3200, 32, 6, 0xE0000000, 16, 8, 8, 8, 0, 8},
        {0x160, 0x9B, 1366, 768, 5504, 32, 6, 0xE0000000, 16, 8, 8, 8, 0, 8},
        {0x161, 0x1B, 1280, 800, 5120, 32, 6, 0xE0000000, 16, 8, 8, 8, 0, 8}, /* no linear framebuffer */
        {0x162, 0x9B, 1600, 900, 6400, 24, 6, 0xE0000000, 16, 8, 8, 8, 0, 8},
    };
    check(syboot_vbe_pick(modes, 6, 1366, 768) == 3, "vbe: the panel's size");
    check(syboot_vbe_pick(modes, 6, 1280, 800) == 1 && syboot_vbe_pick(modes, 6, 1600, 900) == 1 &&
              syboot_vbe_pick(modes, 6, 0, 0) == 1,
          "vbe: 1024x768 without a linear framebuffer or 32 bits in the panel's size");
    check(syboot_vbe_pick(modes + 2, 1, 0, 0) == 0 && syboot_vbe_pick(modes, 1, 0, 0) == -1, "vbe: 800x600, else none");
    uint8_t edid[128] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
    uint8_t *t = edid + 54;
    t[0] = 0x26, t[1] = 0x1B, t[2] = 0x56, t[4] = 0x50, t[5] = 0x00, t[7] = 0x30;
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i)
        sum = (uint8_t)(sum + edid[i]);
    edid[127] = (uint8_t)(0u - sum);
    uint32_t w = 0, h = 0;
    check(syboot_edid_size(edid, &w, &h) && w == 1366 && h == 768, "edid: the first detailed timing");
    edid[127] ^= 1;
    check(!syboot_edid_size(edid, &w, &h), "edid: a wrong checksum is refused");
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8);
}

/* A video BIOS with a VBT at 0x301: panel type 2 of 16, its detailed timing (unless dtd is
   false) and fp_timing; offsets from the BIOS_DATA_BLOCK or from block 42's data */
static uint32_t make_vbt(uint8_t *rom, bool from_block, bool dtd, uint32_t width, uint32_t height)
{
    memset(rom, 0xEE, 8192);
    rom[0] = 0x55, rom[1] = 0xAA, rom[2] = 16;
    uint8_t *vbt = rom + 0x301;
    memcpy(vbt, "$VBT IRONLAKE      ", 20);
    put16(vbt + 22, 48);
    vbt[28] = 48, vbt[29] = vbt[30] = vbt[31] = 0;
    uint8_t *bdb = vbt + 48;
    memcpy(bdb, "BIOS_DATA_BLOCK ", 16);
    put16(bdb + 16, 160);
    put16(bdb + 18, 22);
    uint32_t at = 22;
    bdb[at] = 2, put16(bdb + at + 1, 5), memset(bdb + at + 3, 0, 5), at += 8; /* an unrelated block */
    bdb[at] = 40, put16(bdb + at + 1, 4), bdb[at + 3] = 2, bdb[at + 4] = bdb[at + 5] = bdb[at + 6] = 0, at += 7;
    uint8_t *pointers = bdb + at + 3;
    bdb[at] = 41, put16(bdb + at + 1, 145), at += 3 + 145;
    uint32_t data_at = at + 3, entry = 46 + 18 + 10;
    bdb[at] = 42, put16(bdb + at + 1, 16 * entry);
    uint8_t *data = bdb + data_at;
    memset(data, 0, 16 * entry);
    pointers[0] = 16;
    for (uint32_t i = 0; i < 16; ++i)
    {
        uint32_t fp = (from_block ? 0 : data_at) + i * entry;
        uint8_t *p = pointers + 1 + i * 9;
        put16(p, fp), p[2] = 46, put16(p + 3, fp + 46), p[5] = 18, put16(p + 6, fp + 64), p[8] = 10;
        put16(data + i * entry, i == 2 ? width : 1024);
        put16(data + i * entry + 2, i == 2 ? height : 768);
        uint8_t *t = data + i * entry + 46;
        uint32_t w = i == 2 ? width : 1024, h = i == 2 ? height : 768;
        if (dtd || i != 2)
            t[0] = 0x26, t[1] = 0x1B, t[2] = (uint8_t)w, t[4] = (uint8_t)(w >> 8 << 4), t[5] = (uint8_t)h,
            t[7] = (uint8_t)(h >> 8 << 4);
    }
    at += 3 + 16 * entry;
    put16(bdb + 20, at);
    put16(vbt + 24, 48 + at);
    return 8192;
}

static void test_vbt(void)
{
    static uint8_t rom[8192];
    uint32_t w = 0, h = 0;
    uint32_t size = make_vbt(rom, false, true, 1366, 768);
    check(syboot_vbt_panel(rom, size, &w, &h) && w == 1366 && h == 768, "vbt: panel type 2's timing, offsets from the BDB");
    size = make_vbt(rom, true, true, 1600, 900);
    check(syboot_vbt_panel(rom, size, &w, &h) && w == 1600 && h == 900, "vbt: offsets from block 42");
    size = make_vbt(rom, false, false, 1280, 800);
    check(syboot_vbt_panel(rom, size, &w, &h) && w == 1280 && h == 800, "vbt: fp_timing without a detailed timing");
    make_vbt(rom, false, true, 1366, 768);
    check(!syboot_vbt_panel(rom, 0x301 + 60, &w, &h), "vbt: a table past the end of the ROM is refused");
    rom[0x301 + 48 + 22 + 8 + 3] = 16;
    check(!syboot_vbt_panel(rom, size, &w, &h), "vbt: a panel type out of range is refused");
    memset(rom, 0, sizeof(rom));
    check(!syboot_vbt_panel(rom, sizeof(rom), &w, &h), "vbt: none in a ROM without $VBT");
}

static void test_native(void)
{
    /* the GTT maps 8 MiB of stolen memory at 0x3E000000 from the aperture's start */
    static uint32_t gtt[4096];
    for (uint32_t i = 0; i < 2048; ++i)
        gtt[i] = (0x3E000000u + i * 4096u) | 1u;
    const multiboot_region_t ram[] = {{20, 0, 0x9FC00, 1}, {20, 0x100000, 0x3DF00000, 1}, {20, 0x3E000000, 0x2000000, 2}};
    /* the Toshiba's pipe A under SYboot: 1366x768 sent, 1024x768 scaled, at the framebuffer */
    gpu_pipe_t pipe = {.active = true, .fitted = true, .plane = true, .width = 1366, .height = 768, .htotal = 1526,
                       .vtotal = 790, .source_width = 1024, .source_height = 768, .stride = 4096, .surface = 0};
    gpu_plan_t plan;
    const uint32_t fb = 0xD0000000u;
    check(!syboot_native_plan(&pipe, fb, fb, gtt, 4096, ram, 3, &plan) && plan.width == 1366 && plan.height == 768 &&
              plan.stride == 5504 && plan.source == (1365u << 16 | 767u),
          "native: 1366x768 with 5504-byte lines");
    pipe.surface = 0x100000;
    check(!syboot_native_plan(&pipe, fb + 0x100000u, fb, gtt, 4096, ram, 3, &plan) &&
              syboot_native_plan(&pipe, fb, fb, gtt, 4096, ram, 3, &plan),
          "native: only the pipe that shows the VBE framebuffer");
    pipe.surface = 0;
    gtt[700] = 0;
    check(syboot_native_plan(&pipe, fb, fb, gtt, 4096, ram, 3, &plan) != 0, "native: a hole in the GTT is refused");
    gtt[700] = (0x3E000000u + 700u * 4096u) | 1u;
    const multiboot_region_t all_ram[] = {{20, 0x100000, 0x7FF00000, 1}};
    check(syboot_native_plan(&pipe, fb, fb, gtt, 4096, all_ram, 1, &plan) != 0, "native: RAM behind the GTT is refused");
    check(syboot_native_plan(&pipe, fb, fb, gtt, 900, ram, 3, &plan) != 0, "native: not past the GTT's end");
    pipe.fitted = false;
    check(syboot_native_plan(&pipe, fb, fb, gtt, 4096, ram, 3, &plan) != 0, "native: nothing when nothing is scaled");
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    test_e820();
    test_disk(argv[1], 1, "gpt");
    test_disk(argv[2], 1, "mbr");
    test_vbe();
    test_vbt();
    test_native();
    printf("test_syboot_bios: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
