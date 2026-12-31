#include "video.h"
#include "console.h"
#include "io.h"
#include "klog.h"
#include "mouse.h"
#include "pmm.h"
#include "process.h"
#include "timer.h"
#include "vmm.h"

#define VBE_INDEX 0x01CE
#define VBE_DATA 0x01CF
#define VBE_ENABLED 0x01u
#define VBE_LINEAR 0x40u
#define VIDEO_MAP_LIMIT DEVICE_GPU_AREA /* the GPU's ring area lies above (vmm.h) */

/* igd.c (not igd.h: its pci.h names collide with the probe below) */
void igd_flip_stop(void);
/* The framebuffer appears at this address in the process that opened the graphics mode. */
#define VIDEO_USER_BASE 0x20000000u

enum
{
    VBE_ID,
    VBE_XRES,
    VBE_YRES,
    VBE_BPP,
    VBE_ENABLE,
    VBE_BANK,
    VBE_VIRTUAL_WIDTH,
    VBE_VIRTUAL_HEIGHT,
    VBE_X_OFFSET,
    VBE_Y_OFFSET,
    VBE_MEMORY_64K
};

/* VGA mode 03h: miscellaneous, 5 sequencer, 25 CRTC, 9 graphics and 21 attribute registers. */
static const uint8_t text_mode[] = {
    0x67, 0x03, 0x00, 0x03, 0x00, 0x02, 0x5F, 0x4F, 0x50, 0x82, 0x55, 0x81, 0xBF, 0x1F, 0x00,
    0x4F, 0x0D, 0x0E, 0x00, 0x00, 0x00, 0x50, 0x9C, 0x0E, 0x8F, 0x28, 0x1F, 0x96, 0xB9, 0xA3,
    0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x0E, 0x00, 0xFF, 0x00, 0x01, 0x02, 0x03, 0x04,
    0x05, 0x14, 0x07, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x0C, 0x00, 0x0F, 0x08,
    0x00};

static volatile uint8_t *const font_plane = (volatile uint8_t *)0xA0000;
static uint8_t font[VIDEO_FONT_SIZE];
static bool font_saved;
static bool active;
static uint32_t owner; /* pid of a kl program, or 0 for the window manager */
static uint32_t owner_directory;
static uint32_t mapped_pages;
static uint32_t kernel_mapping;
static uint16_t mode_width, mode_height; /* of the open graphics mode, for video_resume */

static uint16_t vbe_read(uint16_t index)
{
    outw(VBE_INDEX, index);
    return inw(VBE_DATA);
}

static void vbe_write(uint16_t index, uint16_t value)
{
    outw(VBE_INDEX, index);
    outw(VBE_DATA, value);
}

/* Plane 2 holds the text font; this maps it linearly at A0000h or restores text addressing. */
static void font_access(bool enable)
{
    outw(0x3C4, enable ? 0x0402 : 0x0302);
    outw(0x3C4, enable ? 0x0604 : 0x0204);
    outw(0x3CE, enable ? 0x0204 : 0x0004);
    outw(0x3CE, enable ? 0x0005 : 0x1005);
    outw(0x3CE, enable ? 0x0406 : 0x0E06);
}

void video_init(void)
{
    uint8_t seen = 0;
    if (console_has_framebuffer())
        return; /* UEFI: no VGA font in plane 2 */
    font_access(true);
    for (unsigned glyph = 0; glyph < 256; ++glyph)
        for (unsigned row = 0; row < 16; ++row)
        {
            font[glyph * 16 + row] = font_plane[glyph * 32 + row];
            seen |= font[glyph * 16 + row];
        }
    font_access(false);
    font_saved = seen != 0;
}

static bool adapter_present(void);

static void restore_text(void)
{
    if (console_has_framebuffer() && !adapter_present())
    {
        console_resume(); /* the firmware's mode never changed */
        return;
    }
    if (console_has_framebuffer())
    {
        /* Back to the mode of the boot loader, where the console draws its text */
        uint32_t width, height, bpp;
        console_framebuffer_mode(&width, &height, &bpp);
        vbe_write(VBE_ENABLE, 0);
        vbe_write(VBE_XRES, (uint16_t)width);
        vbe_write(VBE_YRES, (uint16_t)height);
        vbe_write(VBE_BPP, (uint16_t)bpp);
        vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LINEAR);
        console_resume();
        return;
    }
    const uint8_t *value = text_mode;
    vbe_write(VBE_ENABLE, 0);
    outb(0x3C2, *value++);
    for (uint8_t i = 0; i < 5; ++i)
    {
        outb(0x3C4, i);
        outb(0x3C5, *value++);
    }
    outb(0x3D4, 0x11);
    outb(0x3D5, inb(0x3D5) & 0x7F);
    for (uint8_t i = 0; i < 25; ++i)
    {
        outb(0x3D4, i);
        outb(0x3D5, *value++);
    }
    for (uint8_t i = 0; i < 9; ++i)
    {
        outb(0x3CE, i);
        outb(0x3CF, *value++);
    }
    for (uint8_t i = 0; i < 21; ++i)
    {
        (void)inb(0x3DA);
        outb(0x3C0, i);
        outb(0x3C0, *value++);
    }
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);
    if (font_saved)
    {
        font_access(true);
        for (unsigned glyph = 0; glyph < 256; ++glyph)
            for (unsigned row = 0; row < 32; ++row)
                font_plane[glyph * 32 + row] = row < 16 ? font[glyph * 16 + row] : 0;
        font_access(false);
    }
    console_resume();
}

static uint32_t pci_read(uint32_t bus, uint32_t slot, uint32_t offset)
{
    outl(0xCF8, 0x80000000u | bus << 16 | slot << 11 | offset);
    return inl(0xCFC);
}

/* The Bochs/QEMU adapter exposes its linear framebuffer through BAR0 of the PCI display device. */
static uint32_t framebuffer_address(void)
{
    for (uint32_t bus = 0; bus < 256; ++bus)
        for (uint32_t slot = 0; slot < 32; ++slot)
        {
            if ((pci_read(bus, slot, 0) & 0xFFFFu) == 0xFFFFu ||
                pci_read(bus, slot, 8) >> 16 != 0x0300u)
                continue;
            uint32_t bar = pci_read(bus, slot, 0x10);
            if (!(bar & 1u))
                return bar & 0xFFFFFFF0u;
        }
    return 0;
}

/* ---------------------------------------------------------------- write-combining */

/* How fast the display takes writes, in MB/s: one row read once, then written back over itself
   many times (the picture does not change); 0 without a time stamp counter. */
static uint32_t write_speed(uintptr_t row, uint32_t bytes)
{
    static uint32_t copy[4096];
    uint32_t cycles_per_ms = timer_cycles_per_ms();
    if (bytes > sizeof(copy))
        bytes = sizeof(copy);
    bytes &= ~3u;
    if (!cycles_per_ms || !bytes || !timer_cycles())
        return 0;
    for (uint32_t i = 0; i < bytes / 4u; ++i)
        copy[i] = ((volatile const uint32_t *)row)[i];
    enum { ROUNDS = 64 };
    uint64_t start = timer_cycles();
    for (unsigned round = 0; round < ROUNDS; ++round)
    {
        uintptr_t n = bytes / 4u;
        void *to = (void *)row;
        const void *from = copy;
        __asm__ volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
    }
    __asm__ volatile("sfence" ::: "memory"); /* the gathered lines go out before the time is read */
    uint64_t cycles = timer_cycles() - start;
    if (!cycles)
        return 0;
    /* bytes per millisecond / 1000 = MB/s */
    return (uint32_t)((uint64_t)bytes * ROUNDS * cycles_per_ms / cycles / 1000u);
}

static char speed_note[120];

static char *note_put(char *out, const char *text)
{
    while (*text && out < speed_note + sizeof(speed_note) - 1)
        *out++ = *text++;
    *out = 0;
    return out;
}

static char *note_number(char *out, uint32_t value)
{
    char digits[11];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) && n < 10);
    char text[11];
    for (int i = 0; i < n; ++i)
        text[i] = digits[n - 1 - i];
    text[n] = 0;
    return note_put(out, text);
}

/* The desktop's framebuffer in the kernel, write-combining when the processor has PAT. The first
   time, the speed of writes before and after goes into a note for the log (video_log_speed). */
static bool map_kernel(uint64_t base, uint32_t size, uint32_t offset, uint32_t pitch)
{
    if (!vmm_map_device(0, base, size))
        return false;
    kernel_mapping = size;
    static bool measured;
    uint32_t before = measured ? 0 : write_speed(DEVICE_BASE + offset, pitch);
    bool combined = vmm_device_write_combine(0, size);
    if (!measured)
    {
        measured = true;
        char *out = note_number(note_put(speed_note, "Display writes: "), before);
        if (combined)
            out = note_number(note_put(out, " MB/s before, "), write_speed(DEVICE_BASE + offset, pitch));
        note_put(out, combined ? " MB/s write-combining" : " MB/s (no PAT, no write-combining)");
    }
    return true;
}

void video_log_speed(void)
{
    if (!speed_note[0])
        return;
    klog_add("Video", speed_note);
    speed_note[0] = 0;
}

static void unmap_framebuffer(void)
{
    for (uint32_t page = 0; page < mapped_pages; ++page)
        vmm_unmap(owner_directory, VIDEO_USER_BASE + page * PAGE_SIZE);
    mapped_pages = 0;
    vmm_unmap_device(0, kernel_mapping);
    kernel_mapping = 0;
}

/* Device pages are marked shared, so destroying the address space never frees them. They are
   write-combining when the processor can. */
static bool map_framebuffer(uint32_t directory, uint32_t base, uint32_t size)
{
    owner_directory = directory;
    uint32_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint32_t flags = PAGE_WRITE | PAGE_USER | PAGE_SHARED | (vmm_write_combining() ? PAGE_WRITE_COMBINE : 0);
    for (mapped_pages = 0; mapped_pages < pages; ++mapped_pages)
        if (!vmm_map(directory, VIDEO_USER_BASE + mapped_pages * PAGE_SIZE, base + mapped_pages * PAGE_SIZE, flags))
        {
            unmap_framebuffer();
            return false;
        }
    return true;
}

static bool adapter_present(void)
{
    uint16_t id = vbe_read(VBE_ID);
    return id >= 0xB0C2u && id <= 0xB0CFu && framebuffer_address();
}

/* The framebuffer of the firmware (UEFI GOP), for computers without the Bochs adapter */
static bool firmware_display(void)
{
    uint32_t width, height, bpp;
    if (!console_has_framebuffer())
        return false;
    console_framebuffer_mode(&width, &height, &bpp);
    return (bpp == 32 || bpp == 24) && width >= 640 && height >= 480;
}

bool video_available(void)
{
    return adapter_present() || firmware_display();
}

static video_info_t firmware_info;

/* The one mode of the firmware's framebuffer: a kl program must ask for exactly it (32 bits),
   the desktop takes it whatever it asks for. */
static bool firmware_mode(process_t *process, uint32_t width, uint32_t height, video_info_t *info)
{
    uint32_t physical, pitch, w, h, bpp;
    if (!info || !firmware_display() || !console_framebuffer_place(&physical, &pitch))
        return false;
    console_framebuffer_mode(&w, &h, &bpp);
    if (active)
    {
        if (owner || process)
            return false;
        *info = firmware_info; /* the desktop asks for another size: it stays */
        return true;
    }
    if (process && (width != w || height != h || bpp != 32))
        return false;
    uint32_t offset = physical & 0xFFFu;
    uint32_t size = pitch * h;
    if (size + offset > VIDEO_MAP_LIMIT)
        return false;
    console_suspend();
    bool mapped;
    if (process)
        mapped = map_framebuffer(process->directory, physical - offset, size + offset);
    else
        mapped = map_kernel(physical - offset, size + offset, offset, pitch);
    if (!mapped)
    {
        console_resume();
        return false;
    }
    active = true;
    owner = process ? process->pid : 0;
    firmware_info = (video_info_t){.width = w,
                                   .height = h,
                                   .pitch = pitch,
                                   .bpp = bpp,
                                   .framebuffer = (process ? VIDEO_USER_BASE : DEVICE_BASE) + offset,
                                   .size = size};
    *info = firmware_info;
    mouse_enable(w, h);
    return true;
}

/* Sets the mode and maps the framebuffer into a kl process or, without one, into the kernel.
   The kernel may change the mode of a display it already owns. */
static bool open_mode(process_t *process, uint32_t width, uint32_t height, video_info_t *info)
{
    if (!adapter_present())
        return firmware_mode(process, width, height, info);
    bool remode = active && !owner && !process;
    if ((active && !remode) || !info || !adapter_present() || width < 320 || width > 1920 ||
        width % 8 || height < 200 || height > 1200)
        return false;
    uint32_t base = framebuffer_address();
    uint32_t memory = vbe_read(VBE_MEMORY_64K) * 65536u;
    if (memory && memory < width * height * 4u)
        return false;
    if (remode)
    {
        vmm_unmap_device(0, kernel_mapping);
        kernel_mapping = 0;
    }
    else
        console_suspend();
    /* The same mode again (the boot screen hands the display to the desktop): it stays as it
       is, picture and all, so nothing blinks. */
    if (!remode || vbe_read(VBE_XRES) != width || vbe_read(VBE_YRES) != height || vbe_read(VBE_BPP) != 32)
    {
        vbe_write(VBE_ENABLE, 0);
        vbe_write(VBE_XRES, (uint16_t)width);
        vbe_write(VBE_YRES, (uint16_t)height);
        vbe_write(VBE_BPP, 32);
        vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LINEAR);
    }
    uint32_t pitch = vbe_read(VBE_VIRTUAL_WIDTH) * 4u;
    uint32_t page = pitch * height;
    /* A kl program may keep a second page for double buffering; the kernel needs one. */
    uint32_t size = memory && process ? memory : page;
    if (size > 2 * page)
        size = 2 * page;
    if (size > VIDEO_MAP_LIMIT)
        size = VIDEO_MAP_LIMIT;
    bool mapped = false;
    if (vbe_read(VBE_XRES) == width && vbe_read(VBE_YRES) == height && vbe_read(VBE_BPP) == 32 &&
        pitch >= width * 4u && size >= page)
    {
        if (process)
            mapped = map_framebuffer(process->directory, base, size);
        else
            mapped = map_kernel(base, size, 0, pitch);
    }
    if (!mapped)
    {
        active = false;
        mouse_disable();
        restore_text();
        return false;
    }
    active = true;
    mode_width = (uint16_t)width;
    mode_height = (uint16_t)height;
    owner = process ? process->pid : 0;
    *info = (video_info_t){.width = width,
                           .height = height,
                           .pitch = pitch,
                           .bpp = 32,
                           .framebuffer = process ? VIDEO_USER_BASE : DEVICE_BASE,
                           .size = size};
    mouse_enable(width, height);
    return true;
}

bool video_adapter(void)
{
    return adapter_present();
}

/* After S3 the adapter is back in text mode: the graphics mode again, or the text mode with
   its font. */
void video_resume(void)
{
    if (!active)
    {
        restore_text();
        return;
    }
    if (!adapter_present() || !mode_width)
        return; /* a firmware framebuffer: the firmware set it up again, or nobody can */
    uint16_t width = mode_width, height = mode_height;
    vbe_write(VBE_ENABLE, 0);
    vbe_write(VBE_XRES, width);
    vbe_write(VBE_YRES, height);
    vbe_write(VBE_BPP, 32);
    vbe_write(VBE_ENABLE, VBE_ENABLED | VBE_LINEAR);
    /* the reset left the adapter in monochrome addressing and the attribute controller
       without its palette source: the screen stays blank until both come back (as in
       restore_text) */
    outb(0x3C2, (uint8_t)(inb(0x3CC) | 1u));
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);
    mouse_enable(width, height);
}

/* Ring 3 programs draw through windows; only kl programs may own the display hardware. */
bool video_open(uint32_t width, uint32_t height, video_info_t *info)
{
    process_t *process = process_current;
    return process && (process->flags & PROCESS_KERNEL_LEVEL) &&
           open_mode(process, width, height, info);
}

bool video_mode_kernel(uint32_t width, uint32_t height, video_info_t *info)
{
    return open_mode(0, width, height, info);
}

bool video_firmware_resize(uint32_t width, uint32_t height, uint32_t pitch)
{
    uint32_t physical, old_pitch;
    if (adapter_present() || !firmware_display() || !console_framebuffer_place(&physical, &old_pitch) ||
        (active && owner) || width < 640 || height < 480 || width > 4096 || height > 4096 || pitch < width * 4u)
        return false;
    igd_flip_stop(); /* the buffers had the old size; the desktop opens the display again */
    uint32_t offset = physical & 0xFFFu;
    uint32_t size = pitch * height;
    if (size + offset > VIDEO_MAP_LIMIT)
        return false;
    console_framebuffer(physical, pitch, width, height, 32);
    if (!active)
        return true;
    vmm_unmap_device(0, kernel_mapping);
    kernel_mapping = 0;
    if (!map_kernel(physical - offset, size + offset, offset, pitch))
        return false;
    firmware_info.width = width;
    firmware_info.height = height;
    firmware_info.pitch = pitch;
    firmware_info.size = size;
    mouse_enable(width, height);
    return true;
}

bool video_kernel_span(uint32_t bytes)
{
    uint32_t physical, pitch;
    if (!active || owner || adapter_present() || !firmware_display() || !console_framebuffer_place(&physical, &pitch) ||
        physical % PAGE_SIZE || bytes < firmware_info.size || bytes > VIDEO_MAP_LIMIT)
        return false;
    if (bytes == kernel_mapping)
        return true;
    vmm_unmap_device(0, kernel_mapping);
    kernel_mapping = 0;
    if (map_kernel(physical, bytes, 0, pitch))
        return true;
    (void)map_kernel(physical, firmware_info.size, 0, pitch); /* the one buffer again; it fitted before */
    return false;
}

bool video_kernel_buffer(uint64_t physical, uint32_t width, uint32_t height, uint32_t pitch, video_info_t *info)
{
    uint32_t size = pitch * height;
    if (!active || owner || adapter_present() || !firmware_display() || physical % PAGE_SIZE ||
        size > VIDEO_MAP_LIMIT || pitch < width * 4u)
        return false;
    vmm_unmap_device(0, kernel_mapping);
    kernel_mapping = 0;
    if (!map_kernel(physical, size, 0, pitch))
    {
        video_kernel_firmware();
        return false;
    }
    *info = (video_info_t){.width = width, .height = height, .pitch = pitch, .bpp = 32,
                           .framebuffer = DEVICE_BASE, .size = size};
    mouse_enable(width, height);
    return true;
}

void video_kernel_firmware(void)
{
    uint32_t physical, pitch;
    if (!active || owner || !console_framebuffer_place(&physical, &pitch))
        return;
    vmm_unmap_device(0, kernel_mapping);
    kernel_mapping = 0;
    uint32_t offset = physical & 0xFFFu;
    if (map_kernel(physical - offset, firmware_info.size + offset, offset, pitch))
        mouse_enable(firmware_info.width, firmware_info.height);
}

void video_close(void)
{
    if (!active)
        return;
    igd_flip_stop(); /* the plane shows the framebuffer the console draws on */
    active = false;
    mouse_disable();
    unmap_framebuffer();
    restore_text();
}

void video_release(uint32_t pid)
{
    if (active && owner && owner == pid)
        video_close();
}

extern const unsigned console_font_size;
extern const uint8_t console_font[VIDEO_FONT_SIZE];

const uint8_t *video_text_font(void)
{
    if (font_saved)
        return font;
    return console_font_size == VIDEO_FONT_SIZE ? console_font : 0;
}

bool video_font(uint8_t glyphs[VIDEO_FONT_SIZE])
{
    const uint8_t *source = video_text_font();
    if (!source || !glyphs)
        return false;
    for (unsigned i = 0; i < VIDEO_FONT_SIZE; ++i)
        glyphs[i] = source[i];
    return true;
}
