#include "bios_core.h"
#include "syboot_core.h"

/* SYboot for BIOS (README: SYboot): SYBOOT.BIN, which GRUB's ntldr command or SYboot's own MBR
   (mbr.asm) loads at 0x20000. In 32-bit protected mode it uses the BIOS through bios_call
   (bios_entry.asm): INT 13h extensions to read the disk it was started from, E820 for the
   memory map, VBE for a linear framebuffer in the panel's size. It finds the FAT32 partition
   with \boot\kernel.elf (GPT or MBR), reads \boot\syboot.cfg as the UEFI SYboot does, loads the
   kernel's ELF at its addresses and the RAM disk right after it, gives the kernel Multiboot 1
   information and starts it with paging off, as GRUB's multiboot command does.

   Below 1 MiB: 0x1000..0x4FFF the Multiboot information, 0x8000..0x8FFF buffers of BIOS
   calls, 0x9000..0xFFF0 the real mode stack, 0x10000..0x1FFFF the buffer of disk reads, from
   0x20000 SYboot itself. The kernel starts the other processors at 0x7000..0xAFFF later, so
   nothing of the information lies there. */

typedef struct
{
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t flags;
} __attribute__((packed)) bios_regs_t;

void bios_call(uint32_t vector, bios_regs_t *regs);
void bios_start_kernel(uint32_t entry, uint32_t info) __attribute__((noreturn));

#define CARRY 1u
#define INFO_ADDRESS 0x1000u
#define INFO_BYTES 0x4000u
#define MAP_OFFSET 1024u
#define MAP_CAPACITY ((INFO_BYTES - MAP_OFFSET) / sizeof(multiboot_region_t))
#define BUFFERS 0x8000u    /* the disk address packet, E820's entry, VBE's blocks */
#define BOUNCE 0x10000u
#define BOUNCE_SECTORS 64u /* 32 KiB: some BIOSes read at most 127 sectors at once */

void *memcpy(void *to, const void *from, size_t count)
{
    uint8_t *t = to;
    const uint8_t *f = from;
    while (count--)
        *t++ = *f++;
    return to;
}

void *memset(void *to, int value, size_t count)
{
    uint8_t *t = to;
    while (count--)
        *t++ = (uint8_t)value;
    return to;
}

static inline void out8(uint16_t port, uint8_t value)
{
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline void out32(uint16_t port, uint32_t value)
{
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint32_t in32(uint16_t port)
{
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline uint8_t in8(uint16_t port)
{
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

/* ------------------------------------------------------------------ text */

static bool screen_text = true; /* false once the VBE mode is set */

static void serial_init(void)
{
    out8(0x3F9, 0x00);
    out8(0x3FB, 0x80);
    out8(0x3F8, 0x01); /* 115200 baud */
    out8(0x3F9, 0x00);
    out8(0x3FB, 0x03);
    out8(0x3FA, 0xC7);
    out8(0x3FC, 0x03);
}

static void put(char c)
{
    for (unsigned spin = 0; spin < 100000u && !(in8(0x3FD) & 0x20u); ++spin)
    {
    }
    out8(0x3F8, (uint8_t)c);
    if (screen_text)
    {
        bios_regs_t r = {.eax = 0x0E00u | (uint8_t)c, .ebx = 0x0007u};
        bios_call(0x10, &r);
    }
}

static void say(const char *text)
{
    for (; *text; ++text)
    {
        if (*text == '\n')
            put('\r');
        put(*text);
    }
}

static void say_hex(uint32_t value)
{
    char text[11] = "0x";
    for (int i = 0; i < 8; ++i)
    {
        unsigned digit = value >> (28 - 4 * i) & 15u;
        text[2 + i] = (char)(digit < 10 ? '0' + digit : 'A' + digit - 10);
    }
    text[10] = '\0';
    say(text);
}

/* An error: the message, a key, then the BIOS tries the next boot device */
static void fail(const char *what, uint32_t code)
{
    if (!screen_text)
    {
        bios_regs_t r = {.eax = 0x0003u}; /* back to text mode */
        bios_call(0x10, &r);
        screen_text = true;
    }
    say("SYboot: ");
    say(what);
    if (code)
    {
        say(" (");
        say_hex(code);
        say(")");
    }
    say("\nPress a key.\n");
    bios_regs_t r = {0};
    bios_call(0x16, &r);
    bios_regs_t next = {0};
    bios_call(0x18, &next);
    for (;;)
        __asm__ volatile("cli; hlt");
}

/* ------------------------------------------------------------------ the disk */

extern uint8_t bios_drive;
static uint32_t disk_error;

typedef struct
{
    uint8_t size, zero;
    uint16_t count, offset, segment;
    uint64_t lba;
} __attribute__((packed)) packet_t;

static bool disk_read(void *context, uint64_t lba, uint32_t count, void *buffer)
{
    (void)context;
    uint8_t *to = buffer;
    while (count)
    {
        uint32_t part = count < BOUNCE_SECTORS ? count : BOUNCE_SECTORS;
        bool done = false;
        for (int tries = 0; tries < 3 && !done; ++tries)
        {
            packet_t *packet = (packet_t *)BUFFERS;
            *packet = (packet_t){.size = 16, .count = (uint16_t)part, .offset = 0, .segment = BOUNCE >> 4, .lba = lba};
            bios_regs_t r = {.eax = 0x4200u, .edx = bios_drive, .esi = BUFFERS, .ds = 0};
            bios_call(0x13, &r);
            done = !(r.flags & CARRY) && !(r.eax & 0xFF00u);
            if (!done)
            {
                disk_error = r.eax >> 8 & 0xFFu;
                bios_regs_t reset = {.edx = bios_drive};
                bios_call(0x13, &reset);
            }
        }
        if (!done)
            return false;
        memcpy(to, (const void *)BOUNCE, part * 512u);
        to += part * 512u;
        lba += part;
        count -= part;
    }
    return true;
}

static bool disk_has_extensions(void)
{
    bios_regs_t r = {.eax = 0x4100u, .ebx = 0x55AAu, .edx = bios_drive};
    bios_call(0x13, &r);
    return !(r.flags & CARRY) && (r.ebx & 0xFFFFu) == 0xAA55u && (r.ecx & 1u);
}

/* ------------------------------------------------------------------ memory */

static syboot_e820_t e820[128];

static uint32_t read_e820(void)
{
    uint32_t count = 0, next = 0;
    do
    {
        syboot_e820_t *entry = (syboot_e820_t *)(BUFFERS + 0x100u);
        memset(entry, 0, 24);
        bios_regs_t r = {.eax = 0xE820u, .ebx = next, .ecx = 24, .edx = 0x534D4150u, .edi = BUFFERS + 0x100u, .es = 0};
        bios_call(0x15, &r);
        if ((r.flags & CARRY) || r.eax != 0x534D4150u)
            break;
        if (entry->length)
            e820[count++] = *entry;
        next = r.ebx;
    } while (next && count < 128);
    return count;
}

/* The first address from from on (in 1 MiB steps) where size bytes of RAM lie below 4 GiB; 0 none */
static uint32_t ram_room(const multiboot_region_t *regions, uint32_t count, uint64_t from, uint64_t size)
{
    from = (from + 0xFFFFFu) & ~0xFFFFFull;
    for (uint32_t i = 0; i < count; ++i)
    {
        const multiboot_region_t *r = &regions[i];
        if (r->type != 1)
            continue;
        uint64_t start = r->address > from ? (r->address + 0xFFFFFu) & ~0xFFFFFull : from;
        if (start + size <= r->address + r->length && start + size <= 0x100000000ull)
            return (uint32_t)start;
    }
    return 0;
}

static bool ram_holds(const multiboot_region_t *regions, uint32_t count, uint64_t start, uint64_t end)
{
    for (uint32_t i = 0; i < count; ++i)
        if (regions[i].type == 1 && regions[i].address <= start && regions[i].address + regions[i].length >= end)
            return true;
    return false;
}

/* ------------------------------------------------------------------ the screen */

static syboot_vbe_mode_t modes[128];

static uint32_t far_pointer(uint32_t value)
{
    return (value >> 16) * 16u + (value & 0xFFFFu);
}

/* What SYboot found for the screen, after its name in the Multiboot boot loader name, which
   the kernel writes to /SYSTEM/LOG.TXT: "screen 1366x768; panel 1366x768 (video BIOS); EDID
   none; VBE 32-bit: 640x480 800x600 ..." */
static char report[200];
static uint32_t report_used;

static void note(const char *text)
{
    while (*text && report_used + 1 < sizeof(report))
        report[report_used++] = *text++;
    report[report_used] = '\0';
}

static void note_number(uint32_t value)
{
    char digits[11];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u));
    char text[11];
    int k = 0;
    while (n)
        text[k++] = digits[--n];
    text[k] = '\0';
    note(text);
}

static void note_size(uint32_t width, uint32_t height)
{
    note_number(width);
    note("x");
    note_number(height);
}

/* The panel's size from the Video BIOS Table of the video BIOS's ROM at 0xC0000 (Intel) */
static bool video_bios_panel(uint32_t *width, uint32_t *height)
{
    const uint8_t *rom = (const uint8_t *)0xC0000u;
    if (rom[0] != 0x55 || rom[1] != 0xAA)
        return false;
    uint32_t size = rom[2] * 512u;
    return syboot_vbt_panel(rom, size && size <= 0x20000u ? size : 0x10000u, width, height);
}

/* The VBE mode for the panel, read but not set; -1 none */
static int choose_mode(uint32_t *count_out)
{
    uint8_t *info = (uint8_t *)(BUFFERS + 0x200u);
    memset(info, 0, 512);
    memcpy(info, "VBE2", 4);
    bios_regs_t r = {.eax = 0x4F00u, .edi = BUFFERS + 0x200u};
    bios_call(0x10, &r);
    if ((r.eax & 0xFFFFu) != 0x004Fu || info[0] != 'V' || info[1] != 'E' || info[2] != 'S' || info[3] != 'A')
        return -1;
    uint16_t version = *(uint16_t *)(info + 4);
    const uint16_t *list = (const uint16_t *)(uintptr_t)far_pointer(*(uint32_t *)(info + 14));
    uint16_t numbers[128];
    uint32_t total = 0;
    for (; total < 128 && list[total] != 0xFFFFu; ++total)
        numbers[total] = list[total]; /* the list may lie in the block the next calls overwrite */
    uint32_t count = 0;
    for (uint32_t i = 0; i < total; ++i)
    {
        uint8_t *m = (uint8_t *)(BUFFERS + 0x400u);
        memset(m, 0, 256);
        bios_regs_t q = {.eax = 0x4F01u, .ecx = numbers[i], .edi = BUFFERS + 0x400u};
        bios_call(0x10, &q);
        if ((q.eax & 0xFFFFu) != 0x004Fu)
            continue;
        /* VBE 3 gives linear modes their own line length */
        uint16_t pitch = version >= 0x300u && *(uint16_t *)(m + 50) ? *(uint16_t *)(m + 50) : *(uint16_t *)(m + 16);
        modes[count++] = (syboot_vbe_mode_t){
            .number = numbers[i], .attributes = *(uint16_t *)m, .pitch = pitch,
            .width = *(uint16_t *)(m + 18), .height = *(uint16_t *)(m + 20), .bpp = m[25], .memory_model = m[27],
            .red_size = m[31], .red_position = m[32], .green_size = m[33], .green_position = m[34],
            .blue_size = m[35], .blue_position = m[36], .framebuffer = *(uint32_t *)(m + 40)};
    }
    /* the panel's size: the video BIOS's table first (a laptop's panel), else EDID */
    uint32_t panel_width = 0, panel_height = 0, edid_width = 0, edid_height = 0;
    bool panel = video_bios_panel(&panel_width, &panel_height);
    uint8_t *edid = (uint8_t *)(BUFFERS + 0x500u);
    memset(edid, 0, 128);
    bios_regs_t e = {.eax = 0x4F15u, .ebx = 1, .edi = BUFFERS + 0x500u};
    bios_call(0x10, &e);
    bool has_edid = (e.eax & 0xFFFFu) == 0x004Fu && syboot_edid_size(edid, &edid_width, &edid_height);
    *count_out = count;
    int chosen = -1;
    if (panel)
        chosen = syboot_vbe_pick(modes, count, panel_width, panel_height);
    if (has_edid && (chosen < 0 || modes[chosen].width != panel_width || modes[chosen].height != panel_height))
    {
        int by_edid = syboot_vbe_pick(modes, count, edid_width, edid_height);
        if (chosen < 0 || (by_edid >= 0 && modes[by_edid].width == edid_width && modes[by_edid].height == edid_height))
            chosen = by_edid;
    }
    if (chosen < 0)
        chosen = syboot_vbe_pick(modes, count, 0, 0);
    note("screen ");
    if (chosen >= 0)
        note_size(modes[chosen].width, modes[chosen].height);
    else
        note("text");
    note("; panel ");
    if (panel)
    {
        note_size(panel_width, panel_height);
        note(" (video BIOS)");
    }
    else
        note("none");
    note("; EDID ");
    if (has_edid)
        note_size(edid_width, edid_height);
    else
        note("none");
    note("; VBE 32-bit:");
    for (uint32_t i = 0; i < count; ++i)
        if (modes[i].bpp == 32 && (modes[i].attributes & 0x99u) == 0x99u)
        {
            note(" ");
            note_size(modes[i].width, modes[i].height);
        }
    return chosen;
}

static bool set_mode(const syboot_vbe_mode_t *mode, multiboot_info_t *info)
{
    bios_regs_t r = {.eax = 0x4F02u, .ebx = 0x4000u | mode->number};
    bios_call(0x10, &r);
    if ((r.eax & 0xFFFFu) != 0x004Fu)
        return false;
    screen_text = false;
    info->framebuffer_addr = mode->framebuffer;
    info->framebuffer_pitch = mode->pitch;
    info->framebuffer_width = mode->width;
    info->framebuffer_height = mode->height;
    info->framebuffer_bpp = 32;
    info->framebuffer_type = 1;
    info->red_position = mode->red_position, info->red_size = mode->red_size;
    info->green_position = mode->green_position, info->green_size = mode->green_size;
    info->blue_position = mode->blue_position, info->blue_size = mode->blue_size;
    info->flags |= MB_FRAMEBUFFER;
    return true;
}

/* ------------------------------------------------------------------ the native mode */

/* The Intel GPU at 00:02.0 (Ironlake: 8086:0042 or 0046, as GPU.DRV); its registers in BAR 0 */
static volatile uint32_t *registers;

static uint32_t pci_read(uint32_t device, uint32_t reg)
{
    out32(0xCF8, 0x80000000u | device << 11 | reg);
    return in32(0xCFC);
}

static uint32_t register_read(uint32_t reg)
{
    return registers[reg / 4u];
}

static void register_write(uint32_t reg, uint32_t value)
{
    registers[reg / 4u] = value;
}

static void about_a_millisecond(void)
{
    for (unsigned i = 0; i < 1000u; ++i)
        out8(0x80, 0); /* a port write takes about a microsecond */
}

/* A 64-bit memory BAR below 4 GiB: its address, else 0 */
static uint32_t memory_bar(uint32_t device, uint32_t reg)
{
    uint32_t low = pci_read(device, reg);
    if (low & 1u)
        return 0;
    if ((low >> 1 & 3u) == 2u && pci_read(device, reg + 4u))
        return 0;
    return low & ~0xFu;
}

/* When VBE had no mode of the panel's size and the GPU's panel fitter scales the VBE mode onto
   it, the same steps as GPU.DRV's native mode (gpu_core.c): the fitter off, the pipe's source
   and the plane's lines in the native size; the pipe must keep running, else all goes back */
/* The GTT: 2 MiB into BAR 0 (Ironlake); 16384 entries map the aperture's first 64 MiB, far more
   than a panel's framebuffer needs */
#define GTT_IN_BAR 0x200000u
#define GTT_ENTRIES 16384u

static bool native_mode(multiboot_info_t *info, const multiboot_region_t *regions, uint32_t region_count)
{
    uint32_t id = pci_read(2, 0);
    if ((id & 0xFFFFu) != 0x8086u || ((id >> 16) != 0x0042u && (id >> 16) != 0x0046u) ||
        pci_read(2, 8) >> 16 != 0x0300u)
        return false; /* not a GPU of GPU.DRV: nothing to say */
    uint32_t mmio = memory_bar(2, 0x10), aperture = memory_bar(2, 0x18);
    if (!(pci_read(2, 4) & 2u) || !mmio || !aperture)
    {
        note("; native mode: the GPU's registers or aperture are not below 4 GiB");
        return false;
    }
    registers = (volatile uint32_t *)(uintptr_t)mmio;
    const uint32_t *gtt = (const uint32_t *)(uintptr_t)(mmio + GTT_IN_BAR);
    const gpu_ops_t ops = {register_read, register_write, about_a_millisecond, 0};
    const char *why[2] = {0, 0};
    for (uint32_t pipe = 0; pipe < 2; ++pipe)
    {
        gpu_pipe_t now;
        gpu_plan_t plan;
        gpu_pipe_mode(&ops, pipe, &now);
        why[pipe] = syboot_native_plan(&now, (uint32_t)info->framebuffer_addr, aperture, gtt, GTT_ENTRIES, regions,
                                       region_count, &plan);
        if (why[pipe])
            continue;
        uint32_t saved[GPU_SAVED];
        gpu_native_save(&ops, pipe, saved);
        memset((void *)(uintptr_t)info->framebuffer_addr, 0, (size_t)plan.stride * plan.height);
        gpu_native_apply(&ops, pipe, &plan);
        if (!gpu_pipe_runs(&ops, pipe, 100) || register_read(pipe ? PIPEBSRC : PIPEASRC) != plan.source)
        {
            gpu_native_restore(&ops, pipe, saved);
            note("; native mode: the pipe did not take it");
            return false;
        }
        info->framebuffer_width = plan.width;
        info->framebuffer_height = plan.height;
        info->framebuffer_pitch = plan.stride;
        note(pipe ? "; pipe B" : "; pipe A");
        note(" native ");
        note_size(plan.width, plan.height);
        note(", the panel fitter off");
        return true;
    }
    /* why not, of the pipe that shows the framebuffer (else of pipe A) */
    static const char other[] = "the pipe does not show the VBE framebuffer";
    const char *reason = why[0];
    bool a_other = true, b_other = why[1] != 0;
    for (unsigned i = 0; why[0] && i < sizeof(other); ++i)
        a_other = a_other && why[0][i] == other[i];
    for (unsigned i = 0; why[1] && i < sizeof(other); ++i)
        b_other = b_other && why[1][i] == other[i];
    if (a_other && why[1] && !b_other)
        reason = why[1];
    note("; native mode: ");
    note(reason);
    return false;
}

/* ------------------------------------------------------------------ the start */

static syboot_fat_t fat;
static syboot_partition_t partitions[SYBOOT_PARTITIONS];
static multiboot_region_t regions[MAP_CAPACITY];

static bool has_word(const char *text, const char *word)
{
    for (const char *p = text; *p; ++p)
    {
        if (p != text && p[-1] != ' ')
            continue;
        unsigned i = 0;
        while (word[i] && p[i] == word[i])
            ++i;
        if (!word[i] && (!p[i] || p[i] == ' '))
            return true;
    }
    return false;
}

void syboot_bios_main(uint32_t drive)
{
    (void)drive;
    serial_init();
    say("SYboot (BIOS)\n");
    if (!disk_has_extensions())
        fail("the BIOS cannot read this disk by sector numbers (INT 13h extensions)", 0);
    /* the partition with the kernel */
    uint32_t count = syboot_partitions(disk_read, 0, partitions, SYBOOT_PARTITIONS);
    syboot_config_t config;
    syboot_config_defaults(&config);
    syboot_file_t file;
    bool found = false;
    for (uint32_t i = 0; i < count && !found; ++i)
        found = syboot_fat_open(&fat, disk_read, 0, partitions[i].start) &&
                (syboot_fat_find(&fat, "\\boot\\syboot.cfg", &file) || syboot_fat_find(&fat, config.kernel, &file));
    if (!found)
        fail(disk_error ? "the disk cannot be read" : "no FAT32 partition of this disk has \\boot\\kernel.elf", disk_error);
    if (syboot_fat_find(&fat, "\\boot\\syboot.cfg", &file))
    {
        static char text[2048];
        if (file.size >= sizeof(text) || !syboot_fat_read(&fat, &file, 0, file.size, text))
            fail("\\boot\\syboot.cfg is too large or cannot be read", 0);
        if (syboot_config_parse(&config, text, file.size))
            fail("\\boot\\syboot.cfg has a line other than KERNEL=, MODULE=, OPTIONS= or #", 0);
    }
    uint32_t entries = read_e820();
    uint32_t region_count = syboot_e820_map(e820, entries, regions, (uint32_t)MAP_CAPACITY);
    if (!region_count)
        fail("the BIOS gives no memory map (E820)", 0);
    /* the kernel: the file somewhere above 16 MiB, then its segments where they belong */
    if (!syboot_fat_find(&fat, config.kernel, &file))
        fail("the kernel is missing", 0);
    say("kernel ");
    say(config.kernel);
    say("\n");
    uint32_t elf_at = ram_room(regions, region_count, 16u << 20, file.size);
    if (!elf_at || !syboot_fat_read(&fat, &file, 0, file.size, (void *)(uintptr_t)elf_at))
        fail("cannot read the kernel", disk_error);
    syboot_kernel_t kernel;
    const char *problem = syboot_elf_plan((const uint8_t *)(uintptr_t)elf_at, file.size, &kernel);
    if (problem)
        fail(problem, 0);
    if (!ram_holds(regions, region_count, kernel.low, kernel.high) || (elf_at < kernel.high && elf_at + file.size > kernel.low))
        fail("the kernel's memory is not free RAM", 0);
    for (unsigned i = 0; i < kernel.count; ++i)
    {
        const syboot_segment_t *s = &kernel.segments[i];
        memcpy((void *)(uintptr_t)s->address, (const uint8_t *)(uintptr_t)elf_at + s->offset, (size_t)s->file_size);
        memset((void *)(uintptr_t)(s->address + s->file_size), 0, (size_t)(s->memory_size - s->file_size));
    }
    uint8_t *page = (uint8_t *)INFO_ADDRESS;
    memset(page, 0, INFO_BYTES);
    multiboot_info_t *info = (multiboot_info_t *)page;
    char *line = (char *)page + 256;
    char *loader_name = (char *)page + 768; /* up to MAP_OFFSET */
    multiboot_module_t *module = (multiboot_module_t *)(page + 576);
    char *module_line = (char *)page + 600;
    memcpy(loader_name, "SYboot-BIOS", 12);
    info->boot_loader_name = (uint32_t)(uintptr_t)loader_name;
    info->flags = MB_LOADER_NAME;
    /* the RAM disk: as low as it goes after the kernel, which keeps every frame below its end */
    if (config.module[0])
    {
        bool there = syboot_fat_find(&fat, config.module, &file);
        if (!there && config.module_set)
            fail("the module is missing", 0);
        if (there)
        {
            say("module ");
            say(config.module);
            say("\n");
            uint32_t at = ram_room(regions, region_count, kernel.high, file.size);
            if (!at)
                fail("no room for the module below 4 GiB", 0);
            if (!syboot_fat_read(&fat, &file, 0, file.size, (void *)(uintptr_t)at))
                fail("cannot read the module", disk_error);
            syboot_command_line(module_line, 64, config.module, "");
            *module = (multiboot_module_t){at, at + file.size, (uint32_t)(uintptr_t)module_line, 0};
            info->mods_count = 1;
            info->mods_addr = (uint32_t)(uintptr_t)module;
            info->flags |= MB_MODULES;
            if (!config.options[0] && !config.module_set)
                memcpy(config.options, "live", 5);
        }
    }
    syboot_command_line(line, 256, config.kernel, config.options);
    info->cmdline = (uint32_t)(uintptr_t)line;
    info->flags |= MB_CMDLINE;
    multiboot_region_t *map = (multiboot_region_t *)(page + MAP_OFFSET);
    memcpy(map, regions, region_count * sizeof(multiboot_region_t));
    info->mmap_addr = (uint32_t)(uintptr_t)map;
    info->mmap_length = region_count * (uint32_t)sizeof(multiboot_region_t);
    info->mem_lower = 640;
    info->mem_upper = syboot_memory_upper(regions, region_count);
    info->flags |= MB_MEMORY_MAP | MB_MEMORY;
    /* the screen: a linear framebuffer, unless the options ask for text */
    uint32_t mode_count = 0;
    bool text_option = has_word(config.options, "text");
    int mode = text_option ? -1 : choose_mode(&mode_count);
    if (text_option)
        note("screen text (the text option)");
    if (mode >= 0)
    {
        say("screen ");
        char size[24], *p = size;
        uint32_t values[2] = {modes[mode].width, modes[mode].height};
        for (int k = 0; k < 2; ++k)
        {
            char digits[8];
            int n = 0;
            uint32_t v = values[k];
            do
                digits[n++] = (char)('0' + v % 10u);
            while ((v /= 10u));
            while (n)
                *p++ = digits[--n];
            *p++ = k ? '\n' : 'x';
        }
        *p = '\0';
        say(size);
    }
    say("starting the kernel\n");
    if (mode >= 0 && !set_mode(&modes[mode], info))
        say("SYboot: the VBE mode could not be set; text mode\n");
    /* the panel's own size when VBE only scales onto it (OPTIONS=vbe keeps the VBE mode) */
    if (mode >= 0 && !screen_text && !has_word(config.options, "vbe") && native_mode(info, regions, region_count))
        say("SYboot: native mode\n");
    if (report_used)
    {
        /* "SYboot-BIOS screen ..." for the log; the kernel shows the first word */
        loader_name[11] = ' ';
        memcpy(loader_name + 12, report, report_used + 1);
    }
    __asm__ volatile("cli");
    bios_start_kernel((uint32_t)kernel.entry, INFO_ADDRESS);
}
