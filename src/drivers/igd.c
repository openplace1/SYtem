#include "igd.h"
#include "input.h"
#include "console.h"
#include "flip.h"
#include "gpu_ring.h"
#include "gpu_3d.h"
#include "gpu_clock.h"
#include "gpu_draw.h"
#include "gpu_extend.h"
#include "gpu_recover.h"
#include "gpu_sim.h"
#include "gtt_space.h"
#include "klog.h"
#include "pmm.h"
#include "process_api.h"
#include "session.h"
#include "timer.h"
#include "video.h"
#include "vmm.h"

#define REGISTERS_OFFSET (DEVICE_REGISTERS + 6u * 1024u * 1024u)
#define GGC_DWORD 0x50u /* graphics control (GGC, 16 bits at 0x52) of the host bridge 0:0.0 */
/* The GTT, the table that maps the aperture to memory: on Ironlake 2 MiB into BAR 0, one dword
   a 4 KiB page. The kernel maps it after the registers and only reads it. */
#define GTT_OFFSET (DEVICE_REGISTERS + 7u * 1024u * 1024u)
#define GTT_IN_BAR (2u * 1024u * 1024u)
#define GTT_LIMIT (1024u * 1024u)

/* The primary planes of pipes A and B (B is 0x1000 further) and the cursors */
#define DSPCNTR(pipe) (0x70180u + (pipe) * 0x1000u)
#define DSPLINOFF(pipe) (0x70184u + (pipe) * 0x1000u)
#define DSPSURF(pipe) (0x7019Cu + (pipe) * 0x1000u)
#define DSPSURFLIVE(pipe) (0x701ACu + (pipe) * 0x1000u)
#define DSPSTRIDE(pipe) (0x70188u + (pipe) * 0x1000u)
#define DSPTILEOFF(pipe) (0x701A4u + (pipe) * 0x1000u)
#define DSP_GAMMA (1u << 30) /* through the pipe's palette, which only the firmware set for A */
#define PIPECONF(pipe) (0x70008u + (pipe) * 0x1000u)
#define PIPE_ON 0x80000000u
#define MIRROR_WAIT_MS 4u /* the longest wait for pipe B to leave the buffer drawn next */
#define DSP_ENABLE 0x80000000u
#define DSP_TILED (1u << 10) /* X-tiled: the blits here are for linear surfaces */
#define PIPEASRC 0x6001Cu /* the panel's desktop size: (width - 1) << 16 | (height - 1) */
#define CURABASE 0x70084u
#define CURBBASE 0x700C4u

static const pci_device_t *card;
static uint32_t gtt_bytes;
static void clock_busy(void); /* the GPU's clock, below */
static void clock_end(void);

static volatile uint32_t *at(uint32_t reg)
{
    return (volatile uint32_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + reg);
}

/* Display, PCH and GT interrupts: masked, disabled and cleared (as Linux's ilk_irq_reset);
   the live state registers (SDEISR, which GPU.DRV reads for hotplug) still follow the ports. */
#define PCI_COMMAND_INTX_DISABLE 0x400u
#define DEIMR 0x44004u
#define DEIIR 0x44008u
#define DEIER 0x4400Cu
#define GTIMR 0x44014u
#define GTIIR 0x44018u
#define GTIER 0x4401Cu
#define SDEIMR 0xC4004u
#define SDEIIR 0xC4008u
#define SDEIER 0xC400Cu

static char *put_text(char *out, char *end, const char *text);
static char *put_number(char *out, char *end, uint32_t value, bool hex);

static void interrupts_off(void)
{
    uint32_t de = *at(DEIER), gt = *at(GTIER), sde = *at(SDEIER), pending = *at(DEIIR);
    static const uint32_t groups[3][3] = {{DEIMR, DEIER, DEIIR}, {GTIMR, GTIER, GTIIR}, {SDEIMR, SDEIER, SDEIIR}};
    for (unsigned i = 0; i < 3; ++i)
    {
        *at(groups[i][0]) = 0xFFFFFFFFu;
        *at(groups[i][1]) = 0;
        /* twice: the IIR may hold a second event behind the first */
        *at(groups[i][2]) = *at(groups[i][2]);
        *at(groups[i][2]) = *at(groups[i][2]);
    }
    char line[160], *end = line + sizeof(line);
    char *out = put_number(put_text(line, end, "GPU interrupts: off (the firmware left DEIER "), end, de, true);
    out = put_number(put_text(out, end, ", GTIER "), end, gt, true);
    out = put_number(put_text(out, end, ", SDEIER "), end, sde, true);
    out = put_number(put_text(out, end, ", DEIIR "), end, pending, true);
    put_text(out, end, ")");
    klog_add("Video", line);
}

bool igd_attach(const pci_device_t *device)
{
    if (card || !igd_supported(device->vendor, device->device) || (device->bars[0] & 1u) ||
        device->sizes[0] < IGD_REGISTERS_SIZE)
        return false;
    uint64_t physical = device->bars[0] & ~0xFu;
    if ((device->bars[0] & 6u) == 4u)
        physical |= (uint64_t)device->bars[1] << 32;
    if (!physical || physical >> 32 || !vmm_map_registers(REGISTERS_OFFSET, physical, IGD_REGISTERS_SIZE))
        return false;
    uint32_t command = pci_read(device, PCI_COMMAND) & 0xFFFFu;
    /* No interrupts from the GPU: nothing here handles them (the kernel polls), yet the
       firmware may leave the display's on. A monitor's hotplug then latches in SDEIIR and holds
       the PCI line up, which another device shares: its driver finds nothing, enables the
       line again, and the interrupt comes back at once, over and over. */
    pci_write(device, PCI_COMMAND, command | PCI_COMMAND_MEMORY | PCI_COMMAND_INTX_DISABLE);
    card = device;
    interrupts_off();
    uint32_t entries = device->sizes[2] / 1024u; /* 4 bytes for each 4 KiB of the aperture */
    gtt_bytes = 0;
    if (entries && entries <= GTT_LIMIT && device->sizes[0] >= GTT_IN_BAR + entries &&
        vmm_map_registers(GTT_OFFSET, physical + GTT_IN_BAR, entries))
        gtt_bytes = entries;
    return true;
}

static void surfaces_end(void);
static void extend_end(void);

void igd_detach(void)
{
    if (!card)
        return;
    extend_end();
    (void)igd_mirror(false);
    igd_flip_allow(false, false, false);
    surfaces_end(); /* before the GTT goes away */
    clock_end();
    vmm_unmap_device(REGISTERS_OFFSET, IGD_REGISTERS_SIZE);
    if (gtt_bytes)
        vmm_unmap_device(GTT_OFFSET, gtt_bytes);
    gtt_bytes = 0;
    card = 0;
}

/* ------------------------------------------------------------------ page flipping */

/* The graphics memory the firmware took (GGC bits 7:4 of the host bridge) in MiB; 0 unknown */
static uint32_t stolen_mib(void)
{
    const pci_device_t *bridge = pci_find(0x8086u, 0x0044u);
    uint32_t ggc = bridge ? pci_read(bridge, GGC_DWORD) >> 16 : 0;
    static const uint16_t stolen[16] = {0, 1, 4, 8, 16, 32, 48, 64, 128, 256, 96, 160, 224, 352};
    return stolen[(ggc >> 4) & 0xFu];
}


static bool flip_wanted, flipping;
static uint32_t flip_pipe, flip_pitch, flip_step;
/* The extended desktop (igd_extend, below): flipping stays off while it is on */
static bool extended;

/* Mirroring (igd_mirror): plane B shows what plane A shows, also each flip */
static bool mirror_on;
static uint32_t mirror_waits, mirror_wait_tenths_most;

/* The plane shows offset from the next vblank, and so does the mirror */
static void show_surface(uint32_t offset)
{
    *at(DSPSURF(flip_pipe)) = offset;
    if (mirror_on && flip_pipe == 0)
        *at(DSPSURF(1)) = offset;
}
static flip_state_t flip;

/* ------------------------------------------------------------------ 2D acceleration */

/* gpu_ring.h: the ring, the status page and the scratch squares right after the flipping
   buffers. accel_wanted comes from GPU.DRV (ACCEL=ON); a failure turns it off until restart. */
static bool accel_wanted, accel_broken, accel_on, accel_tested;
static accel_t accel;
static accel_ops_t accel_ops;
static uint32_t accel_state; /* igd_info page 2: 0 not tried, 1 on, 2 off after a failure, 3 no room */
static uint32_t drawn;       /* the flipping buffers drawn whole since flipping began */
static uint64_t accel_bytes_gpu, accel_bytes_cpu;
static uint64_t accel_wait_cycles, accel_wait_most, accel_cpu_cycles; /* frames with GPU copies */
static uint32_t accel_frames, accel_gpu_frames;
/* The 3D pipeline (gpu_3d.h, stage G2 of README: Grafika na GPU): started and tested after the
   RAM probe when GPU.DRV allows it (3D=ON) */
static bool render_wanted;
static render_t render;
static bool draw_works; /* the pipeline passed, RAM is snooped and the GPU's writes reach the processor */
static uint32_t draw_state; /* igd_info page 5: 0 not tried, 1 works, 2 no snooped RAM, 3 writes not seen, 4 hung */
static uint32_t render_state; /* igd_info page 4: 0 not tried, 1 works, 2 wrong pixels, 3 hung */
static uint32_t draw_requests; /* GPU_DRAW requests drawn */
static bool draw_all; /* GPU.CFG DRAW=ALL */

static uint32_t accel_read(void *context, uint32_t reg)
{
    (void)context;
    return *(volatile uint32_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + reg);
}

static void accel_write(void *context, uint32_t reg, uint32_t value)
{
    (void)context;
    *(volatile uint32_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + reg) = value;
}

static uint64_t accel_cycles(void *context)
{
    (void)context;
    return timer_cycles();
}

/* A log line with numbers: text, then value as decimal or hexadecimal, then more text */
static char *put_text(char *out, char *end, const char *text)
{
    while (*text && out < end - 1)
        *out++ = *text++;
    *out = 0;
    return out;
}

static char *put_number(char *out, char *end, uint32_t value, bool hex)
{
    char digits[12];
    int n = 0;
    do
    {
        uint32_t digit = hex ? value & 15u : value % 10u;
        digits[n++] = (char)(digit < 10u ? '0' + digit : 'A' + digit - 10u);
        value = hex ? value >> 4 : value / 10u;
    } while (value && n < 11);
    if (hex)
        out = put_text(out, end, "0x");
    while (n && out < end - 1)
        *out++ = digits[--n];
    *out = 0;
    return out;
}

static const char *accel_why(uint32_t error)
{
    switch (error)
    {
    case ACCEL_NO_RING:
        return "the ring registers did not take the ring";
    case ACCEL_TIMEOUT:
        return "the engine did not finish (hang)";
    case ACCEL_WRONG:
        return "the self-test read back other pixels";
    case ACCEL_FULL:
        return "the ring stayed full";
    case ACCEL_BAD_RANGE:
        return "a command left the checked memory";
    case ACCEL_NOT_IDLE:
        return "the render engine did not stop";
    default:
        return "unknown";
    }
}

/* Turns acceleration off for this boot and says why, with the engine's registers */
/* RC6 (GPU.CFG RC6=ON): asked for, and what became of it; every tick (half a second) looks
   whether the engine sleeps */
static bool rc6_wanted;
static uint32_t rc6_state; /* 0 off, 1 on, 2 off after a failure (it stays off) */
static uint32_t rc6_looks, rc6_asleep;

/* G8: bringing the GPU back after a hang at work (RECOVER=ON in GPU.CFG, gpu_recover.h) */
static bool recover_wanted;
static gpu_recover_t recover;
static bool draw_was_working; /* programs' drawing worked before (its test passed) */

static void accel_fail(const char *when)
{
    bool at_work = accel_on; /* it ran: a hang while drawing, not a failed start */
    if (rc6_state == 1)
    {
        klog_add("Video", "GPU RC6: it was on when the GPU failed; it stays off until the next start");
        rc6_state = 2;
    }
    static char line[200];
    char *end = line + sizeof(line), *out = put_text(line, end, "GPU acceleration off: ");
    out = put_text(put_text(put_text(out, end, when), end, ": "), end, accel_why(accel.error));
    klog_add("Video", line);
    static const char *const names[8] = {" HEAD=", " TAIL=", " CTL=", " ACTHD=", " IPEHR=", " INSTDONE=", " EIR=", " ESR="};
    out = put_text(line, end, accel.error == ACCEL_WRONG ? "GPU self-test pixel" : "GPU registers:");
    if (accel.error == ACCEL_WRONG)
    {
        out = put_number(put_text(out, end, " x="), end, accel.hang[0], false);
        out = put_number(put_text(out, end, " y="), end, accel.hang[1], false);
        out = put_number(put_text(out, end, " read "), end, accel.hang[2], true);
        out = put_number(put_text(out, end, " instead of "), end, accel.hang[3], true);
    }
    else
        for (unsigned i = 0; i < 8; ++i)
            out = put_number(put_text(out, end, names[i]), end, accel.hang[i], true);
    klog_add("Video", line);
    accel_stop(&accel);
    accel_on = false;
    if (at_work && recover_wanted && gpu_recover_hang(&recover, timer_milliseconds()))
    {
        /* the processor draws everything until the attempt (draw_works off, igd_gpu_draw says
           PROCESS_NO_GPU) */
        draw_works = false;
        accel_state = 4;
        out = put_text(line, end, "GPU recovery: the processor draws everything; attempt ");
        out = put_number(out, end, recover.attempts + 1u, false);
        out = put_number(put_text(out, end, " of "), end, GPU_RECOVER_LIMIT, false);
        put_text(put_number(put_text(out, end, " in "), end, gpu_recover_delay(recover.attempts) / 1000u, false), end,
                 " s (a reset of the render engine)");
        klog_add("Video", line);
        return;
    }
    accel_broken = true;
    accel_state = 2;
}

/* An attempt to bring the GPU back: the render and media domains reset, the ring set up
   again, the self-test, then the 3D pipeline's states if programs' drawing worked before */
static void recover_now(void)
{
    uint32_t now = timer_milliseconds();
    int error = accel_recover(&accel, &accel_ops);
    if (error == ACCEL_OK)
        error = accel_self_test(&accel);
    bool worked = error == ACCEL_OK;
    static char line[160];
    char *end = line + sizeof(line), *out;
    if (worked)
    {
        if (render_wanted && render_state == 1)
        {
            draw_works = draw_was_working && render_start(&render, &accel) == RENDER_OK;
            if (draw_works)
                draw_state = 1;
        }
        accel_on = true;
        accel_state = 1;
        (void)gpu_recover_result(&recover, true, now);
        out = put_text(line, end, "GPU recovery: the GPU is back after a hang (attempt ");
        out = put_number(out, end, recover.attempts, false);
        put_text(put_number(put_text(out, end, " of "), end, GPU_RECOVER_LIMIT, false), end,
                 draw_works ? "), with drawing for programs" : ")");
        klog_add("Video", line);
        return;
    }
    accel_stop(&accel);
    bool again = gpu_recover_result(&recover, false, now);
    out = put_text(line, end, "GPU recovery: attempt ");
    out = put_number(out, end, recover.attempts, false);
    out = put_text(put_text(put_text(out, end, " failed: "), end, accel_why(error)), end,
                   again ? "; it tries again later" : "; it gives up, the processor draws everything");
    klog_add("Video", line);
    if (!again)
    {
        accel_broken = true;
        accel_state = 2;
    }
}

/* Called with every frame and the GPU.DRV's tick: an attempt when one is due */
static void recover_tick(void)
{
    if (recover_wanted && flipping && accel_wanted && !accel_broken && gpu_recover_due(&recover, timer_milliseconds()))
        recover_now();
}

static uint32_t mbps(uint64_t bytes, uint64_t cycles)
{
    uint64_t per_ms = timer_cycles_per_ms();
    uint64_t us = per_ms ? cycles * 1000u / per_ms : 0u;
    return us ? (uint32_t)(bytes / us) : 0u;
}

/* ------------------------------------------------------------------ RAM for the GPU */

/* The GTT after the firmware's graphics memory: the kernel maps pages of RAM there for the GPU
   (gtt_space.h). Entries given back point at a zeroed scratch page, as in i915, so a late
   read of the GPU finds zeros instead of someone's memory. */
#define GTT_GUARD_PAGES 1u
static gtt_space_t gtt_space;
static uint32_t gtt_scratch;     /* physical */
static bool gtt_ready;
static uint32_t gtt_ram_type;    /* GTT_TYPE_SNOOPED or GTT_TYPE_UNCACHED as the probe found */
static bool gtt_ram_works;
static uint32_t probe_mbps[3];   /* snooped, uncached with clflush, clflush alone */

static volatile uint32_t *gtt_entries(void)
{
    return (volatile uint32_t *)(uintptr_t)(DEVICE_BASE + GTT_OFFSET);
}

static bool gtt_setup(void)
{
    if (gtt_ready)
        return true;
    uint32_t aperture_pages = card->sizes[2] / GTT_PAGE, entries = gtt_bytes / 4u;
    uint32_t end = aperture_pages < entries ? aperture_pages : entries;
    uint32_t start = stolen_mib() * (1024u * 1024u / GTT_PAGE);
    if (!gtt_bytes || !start || start >= end)
        return false;
    gtt_scratch = pmm_alloc();
    if (!gtt_scratch)
        return false;
    uint32_t *zero = phys_to_virt(gtt_scratch);
    for (uint32_t i = 0; i < GTT_PAGE / 4u; ++i)
        zero[i] = 0;
    /* Every entry of the space points at the scratch page before the first mapping, as i915
       clears its GTT: the firmware leaves them as it likes, and a read a little past a surface
       (the display's prefetch at the end of a 1920x1080 buffer of exactly 2025 pages) through
       such an entry froze the laptop */
    volatile uint32_t *entry = gtt_entries();
    uint32_t scratch = gtt_entry(gtt_scratch, GTT_TYPE_UNCACHED), valid = 0;
    for (uint32_t i = start; i < end; ++i)
    {
        valid += entry[i] & 1u;
        entry[i] = scratch;
    }
    (void)entry[end - 1u];
    char text[120], *out = text, *text_end = text + sizeof(text);
    out = put_number(put_text(out, text_end, "GTT: "), text_end, end - start, false);
    out = put_number(put_text(out, text_end, " entries after the firmware's memory point at a zeroed page now; "), text_end, valid, false);
    put_text(out, text_end, " of them were valid before");
    klog_add("Video", text);
    gtt_space_init(&gtt_space, start, end);
    gtt_ready = true;
    return true;
}

/* Maps frames (physical pages) for the GPU: the first page of the GTT, 0 when there is no room */
static uint32_t gtt_map(const uint32_t *frames, uint32_t count, uint32_t type)
{
    if (!gtt_setup())
        return 0;
    /* one more page that stays the scratch page: what reads past the end finds zeros, not the
       next mapping */
    uint32_t first = gtt_space_take(&gtt_space, count + GTT_GUARD_PAGES);
    if (!first)
        return 0;
    volatile uint32_t *entry = gtt_entries() + first;
    for (uint32_t i = 0; i < count; ++i)
        entry[i] = gtt_entry(frames[i], type);
    for (uint32_t i = count; i < count + GTT_GUARD_PAGES; ++i)
        entry[i] = gtt_entry(gtt_scratch, GTT_TYPE_UNCACHED);
    (void)entry[count + GTT_GUARD_PAGES - 1u]; /* the writes reach the GTT before the GPU is told */
    return first;
}

static void gtt_unmap(uint32_t first)
{
    uint32_t count = gtt_space_pages(&gtt_space, first);
    if (!count)
        return;
    volatile uint32_t *entry = gtt_entries() + first;
    for (uint32_t i = 0; i < count; ++i)
        entry[i] = gtt_entry(gtt_scratch, GTT_TYPE_UNCACHED);
    (void)entry[count - 1];
    gtt_space_give(&gtt_space, first);
}

/* accel_ops_t.readable: bytes [first, end) lie in one piece the kernel mapped */
static bool gtt_readable(void *context, uint32_t first, uint32_t end)
{
    (void)context;
    for (uint32_t i = 0; gtt_ready && i < gtt_space.count; ++i)
    {
        uint64_t low = (uint64_t)gtt_space.used[i].first * GTT_PAGE;
        uint64_t high = low + (uint64_t)gtt_space.used[i].pages * GTT_PAGE;
        if (first >= low && end <= high)
            return true;
    }
    return false;
}

static uint32_t probe_value(uint32_t kind, uint32_t dword)
{
    return (dword * 2654435761u) ^ (kind ? 0xA5C3F00Fu : 0x3C5A0FF0u);
}

/* One way of letting the GPU read RAM: 1 MiB of pages mapped with type, written by the
   processor (flushed from its caches when the type is not snooped), copied by the GPU into a
   scratch square and read back. MB/s of the copy (with the flush), 0 when pixels differ. */
static uint32_t probe_kind(const uint32_t *frames, uint32_t pages, uint32_t kind, uint32_t *flush_mbps,
                           const char **why)
{
    uint32_t type = kind ? GTT_TYPE_UNCACHED : GTT_TYPE_SNOOPED;
    for (uint32_t page = 0; page < pages; ++page)
    {
        uint32_t *words = phys_to_virt(frames[page]);
        for (uint32_t i = 0; i < GTT_PAGE / 4u; ++i)
            words[i] = probe_value(kind, page * (GTT_PAGE / 4u) + i);
    }
    volatile uint32_t *square = (volatile uint32_t *)(accel_ops.area + ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES);
    for (uint32_t i = 0; i < ACCEL_SQUARE_BYTES / 4u; ++i)
        square[i] = 0x5A5AA5A5u;
    __asm__ volatile("sfence" ::: "memory");
    uint64_t begin = timer_cycles();
    if (kind)
    {
        for (uint32_t page = 0; page < pages; ++page)
        {
            uint8_t *bytes = phys_to_virt(frames[page]);
            for (uint32_t at = 0; at < GTT_PAGE; at += 64u)
                __asm__ volatile("clflush (%0)" : : "r"(bytes + at) : "memory");
        }
        __asm__ volatile("mfence" ::: "memory");
        *flush_mbps = mbps((uint64_t)pages * GTT_PAGE, timer_cycles() - begin);
    }
    uint32_t first = gtt_map(frames, pages, type);
    if (!first)
    {
        *why = "no room in the GTT";
        return 0;
    }
    uint32_t list[ACCEL_COPY_DWORDS];
    uint32_t n = accel_copy(&accel_ops, list, accel_ops.area_gtt + ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES,
                            ACCEL_SQUARE_PITCH, 0, 0, ACCEL_SQUARE, ACCEL_SQUARE, first * GTT_PAGE, ACCEL_SQUARE_PITCH, 0, 0);
    uint32_t seqno = n ? accel_submit(&accel, list, n) : 0;
    bool done = seqno && accel_wait(&accel, seqno, 100) == ACCEL_OK;
    uint64_t spent = timer_cycles() - begin;
    gtt_unmap(first);
    if (!n)
    {
        *why = "the copy left the checked memory";
        return 0;
    }
    if (!done)
    {
        *why = "the GPU did not finish";
        return 0;
    }
    for (uint32_t y = 0; y < ACCEL_SQUARE; y += 3u)
        for (uint32_t x = (y * 5u) % 7u; x < ACCEL_SQUARE; x += 7u)
            if (square[y * ACCEL_SQUARE + x] != probe_value(kind, y * ACCEL_SQUARE + x))
            {
                *why = "the GPU read other values";
                return 0;
            }
    return mbps((uint64_t)pages * GTT_PAGE, spent);
}

static char *put_probe(char *out, char *end, const char *name, uint32_t speed, const char *why)
{
    out = put_text(out, end, name);
    if (speed)
        return put_text(put_number(out, end, speed, false), end, " MB/s");
    return put_text(put_text(put_text(out, end, "no ("), end, why), end, ")");
}

/* Whether the GPU reads RAM through the GTT, snooped or after clflush, and how fast: the
   stages after this one (surfaces of windows, the 3D pipeline's state) build on it */
static void accel_probe(void)
{
    static char line[240];
    char *end = line + sizeof(line);
    enum { PAGES = 256 };
    static uint32_t frames[PAGES];
    uint32_t got = 0;
    while (got < PAGES && (frames[got] = pmm_alloc()) != 0)
        ++got;
    const char *why_snooped = "", *why_uncached = "";
    if (got < PAGES || !gtt_setup())
    {
        put_text(put_text(line, end, "GPU memory: no probe of RAM through the GTT: "), end,
                 got < PAGES ? "no memory" : "the GTT has no room after the graphics memory");
        klog_add("Video", line);
    }
    else
    {
        probe_mbps[0] = probe_kind(frames, PAGES, 0, &probe_mbps[2], &why_snooped);
        probe_mbps[1] = probe_kind(frames, PAGES, 1, &probe_mbps[2], &why_uncached);
        gtt_ram_works = probe_mbps[0] || probe_mbps[1];
        gtt_ram_type = probe_mbps[0] ? GTT_TYPE_SNOOPED : GTT_TYPE_UNCACHED;
        char *out = put_text(line, end, "GPU memory: the GPU reads RAM through the GTT: snooped ");
        out = put_probe(out, end, "", probe_mbps[0], why_snooped);
        out = put_probe(out, end, ", uncached after clflush ", probe_mbps[1], why_uncached);
        out = put_number(put_text(out, end, " (clflush alone "), end, probe_mbps[2], false);
        put_text(out, end, gtt_ram_works ? (probe_mbps[0] ? " MB/s); using snooped" : " MB/s); using clflush")
                                         : " MB/s); RAM is not used for the GPU");
        klog_add("Video", line);
    }
    while (got)
        pmm_free(frames[--got]);
    if (accel.ready == false)
        accel_fail("the RAM probe");
}

/* ------------------------------------------------------------------ surfaces for programs */

/* Stage G3 (gpu_draw.h): programs' shared memory mapped into the GTT, snooped, so the 3D
   pipeline reads and draws it coherently with the processor's caches. Mappings stay until the
   memory is freed (igd_shm_gone) or room is needed (the least recently used goes first). */
#define SURFACES 48u
typedef struct
{
    uint32_t shm, first, pages; /* first: the GTT page; 0 when the slot is free */
    uint32_t used;              /* surface_clock when a request last used it */
} surface_t;
static surface_t surfaces[SURFACES];
static uint32_t surface_clock;

static bool gtt_writable(void *context, uint32_t first, uint32_t end)
{
    (void)context;
    for (uint32_t i = 0; i < SURFACES; ++i)
    {
        uint64_t low = (uint64_t)surfaces[i].first * GTT_PAGE, high = low + (uint64_t)surfaces[i].pages * GTT_PAGE;
        if (surfaces[i].first && first >= low && end <= high)
            return true;
    }
    return false;
}

/* Waits until the GPU has finished all it was given (before pages leave the GTT) */
static void gpu_idle(void)
{
    if (accel.ready && accel.seqno)
        (void)accel_wait(&accel, accel.seqno, 100);
}

static void surface_drop(surface_t *s)
{
    if (!s->first)
        return;
    gpu_idle();
    gtt_unmap(s->first);
    *s = (surface_t){0};
}

/* Drawing for programs stops: no request is taken and no surface stays in the GTT */
static void surfaces_end(void)
{
    draw_works = false;
    for (uint32_t i = 0; i < SURFACES; ++i)
        surface_drop(&surfaces[i]);
}

void igd_shm_gone(uint32_t shm)
{
    for (uint32_t i = 0; i < SURFACES; ++i)
        if (surfaces[i].first && surfaces[i].shm == shm)
            surface_drop(&surfaces[i]);
}

/* The GTT page where shm's pages are mapped, mapping them if needed; 0 when no room is left
   even after dropping surfaces this request does not use */
static uint32_t surface_map(uint32_t shm, const uint32_t *frames, uint32_t pages)
{
    surface_t *free_slot = 0;
    for (uint32_t i = 0; i < SURFACES; ++i)
    {
        if (surfaces[i].first && surfaces[i].shm == shm && surfaces[i].pages == pages)
        {
            surfaces[i].used = surface_clock;
            return surfaces[i].first;
        }
        if (!surfaces[i].first && !free_slot)
            free_slot = &surfaces[i];
    }
    for (;;)
    {
        uint32_t first = free_slot ? gtt_map(frames, pages, GTT_TYPE_SNOOPED) : 0;
        if (first)
        {
            session_trace("gpu surface mapped: shm pages first", shm, pages, first);
            *free_slot = (surface_t){.shm = shm, .first = first, .pages = pages, .used = surface_clock};
            return first;
        }
        /* make room: the least recently used surface this request has not used */
        surface_t *oldest = 0;
        for (uint32_t i = 0; i < SURFACES; ++i)
            if (surfaces[i].first && surfaces[i].used != surface_clock && (!oldest || surfaces[i].used < oldest->used))
                oldest = &surfaces[i];
        if (!oldest)
            return 0;
        surface_drop(oldest);
        if (!free_slot)
            free_slot = oldest;
    }
}

/* What the processor and the GPU do with RAM, measured once: whether simple copies and fills
   are worth giving to the GPU (stretching and blending always are) */
static uint32_t draw_copy_mbps[2], draw_fill_mbps[2]; /* [0] GPU, [1] processor */
static bool draw_copies, draw_fills;
static uint32_t test_failed[3]; /* the write test: byte, read, wanted */

#define TEST_PAGES 256u /* 1 MiB each for the source and the target */
#define TEST_WIDTH 509u /* rows of 2036 bytes, as wide windows have (not a multiple of 64) */
#define TEST_HEIGHT 500u
#define TEST_OFFSET 4u /* the first pixel one pixel into the memory */

static uint32_t *test_word(const uint32_t *frames, uint32_t index)
{
    return (uint32_t *)phys_to_virt(frames[index / 1024u]) + index % 1024u;
}

static uint32_t speed(uint64_t bytes, uint64_t cycles)
{
    return mbps(bytes, cycles ? cycles : 1u);
}

/* The GPU copies a megabyte the processor wrote (through its caches) into one whose lines the
   processor holds dirty, and the processor reads the copy: snooping works both ways. Then
   both copy and fill it four times, timed. */
static bool surfaces_test(void)
{
    static uint32_t frames[2u * TEST_PAGES];
    uint32_t got = 0;
    while (got < 2u * TEST_PAGES && (frames[got] = pmm_alloc()) != 0)
        ++got;
    bool ok = got == 2u * TEST_PAGES;
    uint32_t first = ok ? gtt_map(frames, 2u * TEST_PAGES, GTT_TYPE_SNOOPED) : 0;
    ok = first != 0;
    if (ok)
    {
        surfaces[0] = (surface_t){.shm = 0, .first = first, .pages = 2u * TEST_PAGES, .used = 0}; /* writable */
        for (uint32_t page = 0; page < TEST_PAGES; ++page)
        {
            uint32_t *source = phys_to_virt(frames[page]), *target = phys_to_virt(frames[TEST_PAGES + page]);
            for (uint32_t i = 0; i < GTT_PAGE / 4u; ++i)
            {
                source[i] = 0x01000193u * (page * 1024u + i + 7u) ^ 0x5A00A5u;
                target[i] = 0x11111111u;
            }
        }
        render_surface_t from = {first * GTT_PAGE + TEST_OFFSET, TEST_WIDTH * 4u, TEST_WIDTH, TEST_HEIGHT};
        render_surface_t to = {(first + TEST_PAGES) * GTT_PAGE + TEST_OFFSET, TEST_WIDTH * 4u, TEST_WIDTH, TEST_HEIGHT};
        render_op_t copies[4], fills[4];
        for (unsigned i = 0; i < 4; ++i)
        {
            copies[i] = (render_op_t){.mode = RENDER_COPY, .w = TEST_WIDTH, .h = TEST_HEIGHT, .source = from,
                                      .sw = TEST_WIDTH, .sh = TEST_HEIGHT};
            fills[i] = (render_op_t){.mode = RENDER_COPY, .solid = true, .color = 0x00406080u + i, .w = TEST_WIDTH,
                                     .h = TEST_HEIGHT};
        }
        ok = render_draw(&render, &to, copies, 1, 50) == RENDER_OK;
        /* the pixels are copied (the rows lie one after another), nothing around them is */
        uint32_t begin_word = TEST_OFFSET / 4u, end_word = begin_word + TEST_WIDTH * TEST_HEIGHT;
        for (uint32_t i = 0; ok && i < TEST_PAGES * 1024u; ++i)
        {
            uint32_t got = *test_word(frames + TEST_PAGES, i);
            uint32_t want = i >= begin_word && i < end_word ? *test_word(frames, i) : 0x11111111u;
            ok = got == want;
            if (!ok)
            {
                test_failed[0] = i * 4u;
                test_failed[1] = got;
                test_failed[2] = want;
            }
        }
        uint64_t begin = timer_cycles();
        ok = ok && render_draw(&render, &to, copies, 4, 100) == RENDER_OK;
        draw_copy_mbps[0] = speed(4u * TEST_WIDTH * TEST_HEIGHT * 4u, timer_cycles() - begin);
        begin = timer_cycles();
        ok = ok && render_draw(&render, &to, fills, 4, 100) == RENDER_OK;
        draw_fill_mbps[0] = speed(4u * TEST_WIDTH * TEST_HEIGHT * 4u, timer_cycles() - begin);
        /* the processor, page by page as the frames lie (as rows of a surface would) */
        begin = timer_cycles();
        for (unsigned k = 0; k < 4; ++k)
            for (uint32_t page = 0; page < TEST_PAGES; ++page)
            {
                const uint32_t *source = phys_to_virt(frames[page]);
                uint32_t *target = phys_to_virt(frames[TEST_PAGES + page]);
                uintptr_t count = GTT_PAGE / 4u;
                __asm__ volatile("rep movsl" : "+D"(target), "+S"(source), "+c"(count) : : "memory");
            }
        draw_copy_mbps[1] = speed(4u * TEST_PAGES * GTT_PAGE, timer_cycles() - begin);
        begin = timer_cycles();
        for (unsigned k = 0; k < 4; ++k)
            for (uint32_t page = 0; page < TEST_PAGES; ++page)
            {
                uint32_t *target = phys_to_virt(frames[TEST_PAGES + page]);
                uintptr_t count = GTT_PAGE / 4u;
                uint32_t color = 0x00406080u + k;
                __asm__ volatile("rep stosl" : "+D"(target), "+c"(count) : "a"(color) : "memory");
            }
        draw_fill_mbps[1] = speed(4u * TEST_PAGES * GTT_PAGE, timer_cycles() - begin);
        surfaces[0] = (surface_t){0};
        gpu_idle();
        gtt_unmap(first);
    }
    while (got)
        pmm_free(frames[--got]);
    return ok;
}

static void surfaces_begin(void)
{
    if (!gtt_ram_works || gtt_ram_type != GTT_TYPE_SNOOPED)
    {
        draw_state = 2;
        klog_add("Video", "GPU drawing for programs: off, the GPU does not read RAM snooped");
        return;
    }
    if (!surfaces_test())
    {
        draw_state = render.ready ? 3 : 4;
        static char failed[200];
        char *end = failed + sizeof(failed);
        char *out = put_text(failed, end, "GPU drawing for programs: off, the processor did not see what the GPU wrote into RAM (byte ");
        out = put_number(out, end, test_failed[0], false);
        out = put_number(put_text(out, end, " of the target read 0x"), end, test_failed[1], true);
        put_text(put_number(put_text(out, end, " instead of 0x"), end, test_failed[2], true), end, ")");
        klog_add("Video", render.ready ? failed : "GPU drawing for programs: off, the GPU hung writing RAM");
        if (!render.ready)
            accel_fail("the RAM write test");
        return;
    }
    draw_works = true;
    draw_state = 1;
    draw_was_working = true;
    draw_copies = draw_copy_mbps[0] > draw_copy_mbps[1];
    draw_fills = draw_fill_mbps[0] > draw_fill_mbps[1];
    static char line[220];
    char *end = line + sizeof(line);
    char *out = put_text(line, end, "GPU drawing for programs: on; in RAM the GPU copies ");
    out = put_number(out, end, draw_copy_mbps[0], false);
    out = put_number(put_text(out, end, " MB/s (the processor "), end, draw_copy_mbps[1], false);
    out = put_number(put_text(out, end, "), fills "), end, draw_fill_mbps[0], false);
    out = put_number(put_text(out, end, " MB/s (the processor "), end, draw_fill_mbps[1], false);
    out = put_text(out, end, "); the GPU stretches and blends");
    put_text(out, end, draw_copies ? (draw_fills ? ", copies and fills" : " and copies") : (draw_fills ? " and fills" : ""));
    klog_add("Video", line);
}

/* One surface of a request: checked against the shared memory, mapped; false when wrong */
static int32_t request_surface(const gpu_surface_t *s, bool write, igd_frames_fn frames_of, void *who,
                               render_surface_t *out)
{
    const uint32_t *frames;
    uint32_t pages;
    if (!frames_of(who, s->shm, write, &frames, &pages))
        return PROCESS_DENIED;
    if (!render_surface_fits(s, pages))
        return PROCESS_INVALID;
    uint32_t first = surface_map(s->shm, frames, pages);
    if (!first)
        return PROCESS_NO_MEMORY;
    *out = (render_surface_t){first * GTT_PAGE + s->offset, s->pitch, s->width, s->height};
    return 0;
}

/* BOOT.CFG GPUSIM=ON or ALL (gpu_sim.h): without this GPU the processor draws programs' GPU
   requests as the pipeline would, through the frames of their shared memory */
static uint32_t sim_mode; /* 0 off, 1 on, 2 all */

void igd_gpu_simulate(uint32_t mode)
{
    sim_mode = mode;
}

typedef struct
{
    const uint32_t *frames;
} sim_memory_t;

static uint32_t *sim_at(void *context, uint32_t offset)
{
    const sim_memory_t *memory = context;
    return (uint32_t *)phys_to_virt(memory->frames[offset / GTT_PAGE]) + offset % GTT_PAGE / 4u;
}

static int32_t sim_surface(const gpu_surface_t *s, bool write, igd_frames_fn frames_of, void *who, sim_memory_t *memory,
                           gpu_sim_surface_t *out)
{
    uint32_t pages;
    if (!frames_of(who, s->shm, write, &memory->frames, &pages))
        return PROCESS_DENIED;
    if (!render_surface_fits(s, pages))
        return PROCESS_INVALID;
    *out = (gpu_sim_surface_t){.at = sim_at, .context = memory, .surface = *s};
    return 0;
}

static int32_t sim_draw(const gpu_draw_t *request, igd_frames_fn frames_of, void *who)
{
    if (!request->count || request->count > GPU_DRAW_OPS)
        return PROCESS_INVALID;
    static sim_memory_t target_memory, source_memory;
    gpu_sim_surface_t target, source = {0};
    int32_t error = sim_surface(&request->target, true, frames_of, who, &target_memory, &target);
    for (uint32_t i = 0; !error && i < request->count; ++i)
    {
        const gpu_op_t *op = &request->ops[i];
        if (!op->solid)
            error = sim_surface(&op->source, false, frames_of, who, &source_memory, &source);
        if (!error && gpu_sim_op(&target, &source, op) != 0)
            error = PROCESS_INVALID;
    }
    if (!error && !draw_requests++)
        klog_add("Video", sim_mode == 2 ? "GPU drawing for programs: drawn by the processor as the GPU would (GPUSIM=ALL)"
                                        : "GPU drawing for programs: drawn by the processor as the GPU would (GPUSIM=ON)");
    return error;
}

int32_t igd_gpu_draw(const gpu_draw_t *request, igd_frames_fn frames_of, void *who)
{
    if ((!draw_works || !render.ready || !accel.ready) && sim_mode)
        return sim_draw(request, frames_of, who);
    if (!draw_works || !render.ready || !accel.ready)
        return PROCESS_NO_GPU;
    if (!request->count || request->count > GPU_DRAW_OPS)
        return PROCESS_INVALID;
    ++surface_clock;
    render_surface_t target;
    int32_t error = request_surface(&request->target, true, frames_of, who, &target);
    if (error)
        return error;
    static render_op_t ops[GPU_DRAW_OPS];
    for (uint32_t i = 0; i < request->count; ++i)
    {
        const gpu_op_t *in = &request->ops[i];
        if (!render_op_from(in, &ops[i]))
            return PROCESS_INVALID;
        if (!ops[i].solid && (error = request_surface(&in->source, false, frames_of, who, &ops[i].source)) != 0)
            return error;
    }
    clock_busy();
    session_trace("gpu draw: w h ops", target.width, target.height, request->count);
    int result = render_draw(&render, &target, ops, request->count, 100);
    session_trace("gpu draw done: result pitch gtt", (uint32_t)result, target.pitch, target.gtt);
    if (result == RENDER_OK)
    {
        ++draw_requests;
        return 0;
    }
    if (result == RENDER_HANG)
    {
        draw_works = false;
        draw_state = 4;
        accel_fail("drawing for a program");
        return PROCESS_NO_GPU;
    }
    return result == RENDER_BAD_OP ? PROCESS_INVALID : PROCESS_DENIED;
}

static uint32_t lens_requests; /* GPU_LENS requests drawn */
static bool lens_off;           /* GPU.CFG LENS=OFF */

int32_t igd_gpu_lens(const gpu_lens_t *request, igd_frames_fn frames_of, void *who)
{
    render_op_t op;
    if (!render_lens_from(request, &op))
        return PROCESS_INVALID;
    if ((!draw_works || !render.ready || !accel.ready) && sim_mode)
    {
        static sim_memory_t target_memory, source_memory, map_memory;
        gpu_sim_surface_t target, source, map;
        int32_t error = sim_surface(&request->target, true, frames_of, who, &target_memory, &target);
        if (!error)
            error = sim_surface(&request->source, false, frames_of, who, &source_memory, &source);
        if (!error)
            error = sim_surface(&request->map, false, frames_of, who, &map_memory, &map);
        if (!error && gpu_sim_lens(&target, &source, &map, request) != 0)
            error = PROCESS_INVALID;
        if (!error && !lens_requests++)
            klog_add("Video", "GPU lenses for programs: drawn by the processor as the GPU would (GPUSIM)");
        return error;
    }
    if (!draw_works || !render.ready || !accel.ready)
        return PROCESS_NO_GPU;
    if (render.modes_off >> RENDER_LENS & 1u)
        return PROCESS_INVALID;
    ++surface_clock;
    render_surface_t target;
    int32_t error = request_surface(&request->target, true, frames_of, who, &target);
    if (!error)
        error = request_surface(&request->source, false, frames_of, who, &op.source);
    if (!error)
        error = request_surface(&request->map, false, frames_of, who, &op.map);
    if (error)
        return error;
    clock_busy();
    session_trace("gpu lens: w h, 0", target.width, target.height, 0);
    int result = render_draw(&render, &target, &op, 1, 100);
    session_trace("gpu lens done: result pitch gtt", (uint32_t)result, target.pitch, target.gtt);
    if (result == RENDER_OK)
    {
        if (!lens_requests++)
            klog_add("Video", "GPU lenses for programs: the first one is drawn by the GPU");
        return 0;
    }
    if (result == RENDER_HANG)
    {
        draw_works = false;
        draw_state = 4;
        accel_fail("drawing a lens for a program");
        return PROCESS_NO_GPU;
    }
    return result == RENDER_BAD_OP ? PROCESS_INVALID : PROCESS_DENIED;
}

int32_t igd_gpu_info(uint32_t info[4])
{
    uint32_t kib = 0, count = 0;
    for (uint32_t i = 0; i < SURFACES; ++i)
        if (surfaces[i].first)
        {
            kib += surfaces[i].pages * 4u;
            ++count;
        }
    if (!draw_works && sim_mode)
    {
        info[0] = 1;
        info[1] = info[2] = 0;
        info[3] = GPU_HAS_TINT | GPU_HAS_INVERT | GPU_HAS_CLEAR | GPU_HAS_BLUR | GPU_HAS_KEEP | (lens_off ? 0u : GPU_HAS_LENS) |
                  (sim_mode == 2 ? GPU_EVERYTHING : 0u);
        return 0;
    }
    info[0] = draw_works ? 1u : 0u;
    info[1] = kib;
    info[2] = count;
    info[3] = (draw_copies ? GPU_FASTER_COPIES : 0u) | (draw_fills ? GPU_FASTER_FILLS : 0u) |
              (render.modes_off >> RENDER_TINT & 1u ? 0u : GPU_HAS_TINT) |
              (render.modes_off >> RENDER_INVERT & 1u ? 0u : GPU_HAS_INVERT) |
              (render.modes_off >> RENDER_CLEAR & 1u ? 0u : GPU_HAS_CLEAR) |
              (render.modes_off >> RENDER_KEEP & 1u ? 0u : GPU_HAS_KEEP) |
              (render.modes_off >> RENDER_BLUR_ROWS & 1u ? 0u : GPU_HAS_BLUR) |
              (render.modes_off >> RENDER_LENS & 1u ? 0u : GPU_HAS_LENS) | (draw_all ? GPU_EVERYTHING : 0u);
    return 0;
}

void igd_draw_everything(bool all)
{
    draw_all = all;
}

static bool blur_off; /* GPU.CFG BLUR=OFF */

void igd_blur_off(bool off)
{
    blur_off = off;
}

void igd_lens_off(bool off)
{
    lens_off = off;
}

/* The 3D pipeline's start and self-test; a hang stops the ring (and with it all acceleration) */
static void render_begin(void)
{
    static char line[200];
    char *end = line + sizeof(line), *out;
    if (blur_off)
        render.modes_off |= 1u << RENDER_BLUR_ROWS | 1u << RENDER_BLUR_COLUMNS; /* kept by render_start */
    if (lens_off)
        render.modes_off |= 1u << RENDER_LENS;
    int result = render_start(&render, &accel);
    if (result == RENDER_OK)
        result = render_self_test(&render);
    if (result == RENDER_OK)
    {
        render_state = 1;
        out = put_text(line, end, "GPU 3D pipeline: ready, its self-test passed (fills, copies, alpha, fades, scaling), fills ");
        put_text(put_number(out, end, render.fill_mbps, false), end, " MB/s");
        klog_add("Video", line);
        if (render.modes_off)
        {
            out = put_text(line, end, "GPU 3D pipeline:");
            if (render.modes_off >> RENDER_TINT & 1u)
                out = put_text(out, end, " tinting off");
            if (render.modes_off >> RENDER_INVERT & 1u)
                out = put_text(out, end, " inverting off");
            if (render.modes_off >> RENDER_CLEAR & 1u)
                out = put_text(out, end, " clear-over off");
            if (render.modes_off >> RENDER_KEEP & 1u)
                out = put_text(out, end, " alpha-keeping off");
            if (render.modes_off >> RENDER_BLUR_ROWS & 1u)
                out = put_text(out, end, " blur off");
            if (render.modes_off >> RENDER_LENS & 1u)
                out = put_text(out, end, " lens off");
            out = put_number(put_text(out, end, " (checks 9, 10, 11: x="), end, render.extra_x, false);
            out = put_number(put_text(out, end, " y="), end, render.extra_y, false);
            out = put_number(put_text(out, end, " read "), end, render.extra_got, true);
            put_text(put_number(put_text(out, end, " instead of "), end, render.extra_want, true), end, ")");
            klog_add("Video", line);
        }
        else
            klog_add("Video", "GPU 3D pipeline: tinting, inverting, clear-over, alpha-keeping, blur and the glass lens work (checks 9, 10, 11)");
        surfaces_begin();
        return;
    }
    if (result == RENDER_HANG)
    {
        render_state = 3;
        klog_add("Video", "GPU 3D pipeline: its self-test hung");
        accel_fail("the 3D self-test");
        return;
    }
    render_state = 2;
    out = put_number(put_text(line, end, "GPU 3D pipeline off: error "), end, (uint32_t)result, false);
    out = put_number(put_text(out, end, ", check "), end, render.failed_check, false);
    out = put_number(put_text(out, end, " at x="), end, render.failed_x, false);
    out = put_number(put_text(out, end, " y="), end, render.failed_y, false);
    out = put_number(put_text(out, end, " read "), end, render.failed_got, true);
    put_number(put_text(out, end, " instead of "), end, render.failed_want, true);
    klog_add("Video", line);
}

/* ------------------------------------------------------------------ the GPU's clock */

static gpu_clock_t gpu_clock;
static uint32_t clock_mode = GPU_CLOCK_AUTO; /* GPU.CFG CLOCK= */
static bool clock_tried;

static uint32_t clock_read32(void *context, uint32_t reg)
{
    (void)context;
    return *at(reg);
}

static void clock_write32(void *context, uint32_t reg, uint32_t value)
{
    (void)context;
    *at(reg) = value;
}

static uint16_t clock_read16(void *context, uint32_t reg)
{
    (void)context;
    return *(volatile uint16_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + reg);
}

static void clock_write16(void *context, uint32_t reg, uint16_t value)
{
    (void)context;
    *(volatile uint16_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + reg) = value;
}

static void clock_delay(void *context, uint32_t us)
{
    (void)context;
    uint64_t per_ms = timer_cycles_per_ms(), start = timer_cycles();
    if (!per_ms)
    {
        for (volatile uint32_t spin = 0; spin < us * 1000u; ++spin)
        {
        }
        return;
    }
    while ((timer_cycles() - start) * 1000u < (uint64_t)us * per_ms)
        __asm__ volatile("pause");
}

static const gpu_clock_io_t clock_io = {clock_read32, clock_write32, clock_read16, clock_write16, clock_delay, 0};

static char *put_mhz(char *out, char *end, uint32_t p)
{
    out = put_number(put_text(out, end, "P"), end, p, false);
    if (p < 16u && gpu_clock.khz[p])
        out = put_text(put_number(put_text(out, end, " ("), end, (gpu_clock.khz[p] + 500u) / 1000u, false), end, " MHz)");
    return out;
}

/* Once, before the self-tests: only the mobile Ironlake has the hub's software P-states (as in
   Linux, IS_IRONLAKE_M) */
static void clock_begin(void)
{
    if (clock_tried)
        return;
    clock_tried = true;
    static char line[220];
    char *end = line + sizeof(line), *out;
    if (clock_mode == GPU_CLOCK_BIOS)
    {
        klog_add("Video", "GPU clock: left to the firmware (CLOCK=BIOS in /SYSTEM/GPU.CFG)");
        return;
    }
    if (card->device != 0x0046u)
    {
        klog_add("Video", "GPU clock: left to the firmware (no software P-states on this GPU)");
        return;
    }
    bool ready = gpu_clock_begin(&gpu_clock, &clock_io, clock_mode, timer_milliseconds());
    if (!ready)
    {
        out = put_text(line, end, gpu_clock.state == GPU_CLOCK_NO_RANGE ? "GPU clock: left to the firmware (MEMMODECTL gives no range)"
                                                                        : "GPU clock: left to the firmware (a P-state command did not finish)");
        out = put_number(put_text(out, end, ", in use P"), end, gpu_clock.before, false);
        klog_add("Video", line);
        return;
    }
    out = put_text(line, end, "GPU clock: software P-states ");
    out = put_mhz(out, end, gpu_clock.fast);
    out = put_text(out, end, " fastest to ");
    out = put_mhz(out, end, gpu_clock.slow);
    out = put_number(put_text(out, end, " slowest; the firmware had P"), end, gpu_clock.before, false);
    out = put_number(put_text(out, end, ", now P"), end, gpu_clock_now(&clock_io), false);
    put_text(out, end, clock_mode == GPU_CLOCK_FAST ? " (CLOCK=FAST: always the fastest)"
                                                    : " (CLOCK=AUTO: the fastest while drawing, the slowest after 1 s)");
    klog_add("Video", line);
}

/* RC6 (GPU.CFG RC6=ON, its state above accel_fail) */

static void rc6_begin(void)
{
    if (!rc6_wanted || rc6_state == 2 || !accel.ready || accel.rc6)
        return;
    int error = accel_rc6_start(&accel);
    if (error != ACCEL_OK)
    {
        rc6_state = 2;
        accel_fail("switching to RC6's render context");
        return;
    }
    rc6_state = 1;
    klog_add("Video", "GPU RC6: on (RC6=ON in GPU.CFG): the render engine sleeps while it is idle");
}

static void rc6_end(void)
{
    if (accel.rc6)
        accel_rc6_stop(&accel);
    if (rc6_state == 1)
        rc6_state = 0;
}

void igd_gpu_rc6(bool on)
{
    rc6_wanted = on;
    if (!card)
        return;
    if (on)
        rc6_begin();
    else
        rc6_end();
}

void igd_gpu_clock(uint32_t mode)
{
    if (mode > GPU_CLOCK_BIOS)
        return;
    recover_tick();
    if (accel.rc6)
    {
        ++rc6_looks;
        rc6_asleep += accel_rc6_asleep(&accel);
    }
    if (!clock_tried)
        clock_mode = mode;
    else if (card)
        gpu_clock_tick(&gpu_clock, &clock_io, mode, timer_milliseconds());
}

static void clock_end(void)
{
    gpu_clock_end(&gpu_clock, &clock_io);
    clock_tried = false;
}

static void clock_busy(void)
{
    if (gpu_clock.state == GPU_CLOCK_READY)
        gpu_clock_busy(&gpu_clock, &clock_io, timer_milliseconds());
}

_Static_assert(ACCEL_AREA_BYTES <= DEVICE_GPU_AREA_SIZE, "the GPU's area fits its window");

/* The ring after the flipping buffers (offset area_gtt in the aperture, mapped at area) */
static void accel_begin(uint32_t first, uint32_t total)
{
    accel_on = false;
    if (!accel_wanted || accel_broken)
        return;
    /* The processor reaches the area through its own window, not through the display's
       mapping: the extended desktop maps its buffer there instead of the flipping buffers, and
       a buffer smaller than them left the ring unmapped (the laptop froze at the next request
       of a program; a bigger one let the ring's writes land in the picture) */
    uint64_t area_physical = (uint64_t)(card->bars[2] & ~0xFu) + first + total;
    if (!vmm_map_device(DEVICE_GPU_AREA, area_physical, ACCEL_AREA_BYTES))
        return;
    (void)vmm_device_write_combine(DEVICE_GPU_AREA, ACCEL_AREA_BYTES);
    accel_ops = (accel_ops_t){.read = accel_read, .write = accel_write, .cycles = accel_cycles,
                              .cycles_per_ms = timer_cycles_per_ms(),
                              .area = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + DEVICE_GPU_AREA),
                              .area_gtt = first + total, .low = first, .high = first + total + ACCEL_AREA_BYTES,
                              .readable = gtt_readable, .writable = gtt_writable};
    if (!accel_ops.cycles_per_ms)
        return;
    /* the engine fetches commands from memory: it must be a bus master */
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    if (!(command & PCI_COMMAND_MASTER))
        pci_write(card, PCI_COMMAND, command | PCI_COMMAND_MASTER);
    /* G8: after a hang the engine may still be busy; only the reset of the planned attempt
       (recover_tick, with the area set here) starts it again */
    if (recover.waiting)
    {
        accel_state = 4;
        return;
    }
    if (accel_start(&accel, &accel_ops) != ACCEL_OK)
    {
        accel_fail("starting the ring");
        return;
    }
    if (!accel_tested)
    {
        clock_begin();
        if (accel_self_test(&accel) != ACCEL_OK)
        {
            accel_fail("self-test");
            return;
        }
        accel_tested = true;
        static char line[160];
        char *end = line + sizeof(line);
        char *out = put_text(line, end, "GPU acceleration: render ring ready, self-test passed, copies ");
        out = put_text(put_number(out, end, accel.copy_mbps, false), end, " MB/s in graphics memory");
        klog_add("Video", line);
        accel_probe();
        if (!accel.ready)
            return;
        if (render_wanted)
        {
            render_begin();
            if (!accel.ready)
                return;
        }
    }
    else if (render_state == 1)
        /* the area may lie elsewhere now: the states go there again */
        draw_works = render_wanted && draw_state == 1 && render_start(&render, &accel) == RENDER_OK;
    accel_on = true;
    accel_state = 1;
    rc6_begin();
}

static uint32_t micro(uint64_t cycles)
{
    uint32_t per_ms = timer_cycles_per_ms();
    return per_ms ? (uint32_t)(cycles * 1000u / per_ms) : 0u;
}

/* After 600 frames: how much of the copying the GPU did, and how long the processor waited */
static void accel_note(bool gpu)
{
    if (gpu)
        clock_busy();
    accel_gpu_frames += gpu;
    if (++accel_frames != 600u)
        return;
    uint64_t all = accel_bytes_gpu + accel_bytes_cpu;
    static char line[160];
    char *end = line + sizeof(line);
    char *out = put_text(line, end, "GPU acceleration: the GPU copied ");
    out = put_number(out, end, all ? (uint32_t)(accel_bytes_gpu * 100u / all) : 0u, false);
    out = put_text(put_number(put_text(out, end, "% of the pixels of 600 frames ("), end,
                              (uint32_t)(accel_bytes_gpu >> 20), false), end, " MiB by the GPU, ");
    out = put_text(put_number(out, end, (uint32_t)(accel_bytes_cpu >> 20), false), end, " MiB by the processor)");
    klog_add("Video", line);
    uint32_t frames = accel_gpu_frames ? accel_gpu_frames : 1u;
    out = put_text(line, end, "GPU acceleration: in ");
    out = put_number(out, end, accel_gpu_frames, false);
    out = put_number(put_text(out, end, " frames with GPU copies the processor copied for "), end,
                     micro(accel_cpu_cycles) / frames, false);
    out = put_number(put_text(out, end, " us and then waited "), end, micro(accel_wait_cycles) / frames, false);
    out = put_number(put_text(out, end, " us for the GPU (at most "), end, micro(accel_wait_most), false);
    put_text(out, end, " us)");
    klog_add("Video", line);
}

static bool overlaps(const flip_rect_t *rect, const flip_rect_t *others, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (rect->left < others[i].right && others[i].left < rect->right && rect->top < others[i].bottom &&
            others[i].top < rect->bottom)
            return true;
    return false;
}

static void copy_rect(uintptr_t buffer, const uint8_t *image, uint32_t width, const flip_rect_t *rect)
{
    uintptr_t count = (uintptr_t)(rect->right - rect->left);
    accel_bytes_cpu += (uint64_t)count * (uint64_t)(rect->bottom - rect->top) * 4u;
    for (int32_t y = rect->top; y < rect->bottom; ++y)
    {
        void *to = (void *)(buffer + (uint32_t)y * flip_pitch + (uint32_t)rect->left * 4u);
        const void *from = image + ((uint32_t)y * width + (uint32_t)rect->left) * 4u;
        uintptr_t n = count;
        __asm__ volatile("rep movsl" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
    }
}

/* The GPU failed: acceleration goes off and the processor takes what the GPU had to copy,
   from the compositor's image, with the frame's own rectangles */
static uint32_t accel_give_back(const flip_rect_t *older, uint32_t count, uint32_t target, flip_rect_t *list,
                                uint32_t parts)
{
    accel_fail("copying between the flipping buffers");
    for (uint32_t i = 0; i < count; ++i)
        flip_damage(&flip, older[i].left, older[i].top, older[i].right - older[i].left, older[i].bottom - older[i].top);
    for (uint32_t i = 0; i < parts; ++i) /* taken already: they go back too */
        flip_damage(&flip, list[i].left, list[i].top, list[i].right - list[i].left, list[i].bottom - list[i].top);
    return flip_take(&flip, target, list);
}

void igd_flip_allow(bool allowed, bool accelerate, bool render3d)
{
    flip_wanted = allowed;
    accel_wanted = allowed && accelerate;
    render_wanted = accel_wanted && render3d;
    if (!render_wanted)
        surfaces_end();
    if (!accel_wanted && accel_on)
    {
        accel_stop(&accel);
        accel_on = false;
    }
    if (!allowed)
        igd_flip_stop();
}

void igd_flip_stop(void)
{
    rc6_end(); /* its pages lie in the area after the flipping buffers */
    if (!flipping)
        return;
    flipping = false;
    drawn = 0;
    show_surface(flip.offset[0]); /* the firmware's framebuffer, at the next vblank */
}

static bool refuse(const char *why)
{
    klog_add("Video", why);
    return false;
}

/* A plane or a cursor that shows memory inside [from, to) of the aperture */
static bool used_elsewhere(uint32_t pipe, uint32_t from, uint32_t to)
{
    uint32_t other = pipe ^ 1u;
    uint32_t surface = *at(DSPSURF(other)) & ~0xFFFu;
    if ((*at(DSPCNTR(other)) & DSP_ENABLE) && surface >= from && surface < to)
        return true;
    for (uint32_t i = 0; i < 2; ++i)
    {
        uint32_t cursor = *at(i ? CURBBASE : CURABASE) & ~0xFFFu;
        if (cursor && cursor >= from && cursor < to)
            return true;
    }
    return false;
}

bool igd_flip_begin(void)
{
    if (!card || !flip_wanted || flipping || extended)
        return flipping;
    if (!gtt_bytes)
        return refuse("Page flipping off: the GTT is not mapped");
    uint32_t aperture = card->bars[2] & ~0xFu, aperture_size = card->sizes[2];
    uint32_t physical = 0, pitch = 0, width = 0, height = 0, bpp = 0;
    if (!console_framebuffer_place(&physical, &pitch))
        return refuse("Page flipping off: no framebuffer of the firmware");
    console_framebuffer_mode(&width, &height, &bpp);
    if (bpp != 32 || !aperture || physical < aperture || physical - aperture >= aperture_size ||
        physical % 4096u)
        return refuse("Page flipping off: the framebuffer is not a 32-bit one at a page of the aperture");
    uint32_t first = physical - aperture;
    uint32_t pipe = 2;
    for (uint32_t p = 0; p < 2 && pipe == 2; ++p)
        if ((*at(DSPCNTR(p)) & DSP_ENABLE) && (*at(DSPSURF(p)) & ~0xFFFu) == first && !*at(DSPLINOFF(p)))
            pipe = p;
    if (pipe == 2)
        return refuse("Page flipping off: no plane shows the framebuffer from its start");
    uint32_t bytes = pitch * height, step = flip_buffer_bytes(bytes);
    uint64_t total = (uint64_t)step * FLIP_BUFFERS;
    if ((uint64_t)first + total > aperture_size || total > DEVICE_GPU_AREA)
        return refuse("Page flipping off: no room for three buffers in the aperture");
    /* the firmware maps its graphics memory from the aperture's start: the buffers stay in it */
    if ((uint64_t)first + total > (uint64_t)stolen_mib() * 1024u * 1024u)
        return refuse("Page flipping off: the graphics memory (GGC) is too small for three buffers");
    /* Every page of the three buffers must be graphics memory the firmware mapped in one run
       from the framebuffer's (its stolen memory), and none of it RAM the kernel hands out */
    const uint32_t *entries = (const uint32_t *)(uintptr_t)(DEVICE_BASE + GTT_OFFSET) + first / 4096u;
    uint64_t memory = 0;
    if ((uint64_t)first / 4096u + total / 4096u > gtt_bytes / 4u ||
        !flip_gtt_linear(entries, (uint32_t)(total / 4096u), &memory))
        return refuse("Page flipping off: the GTT does not map graphics memory behind the framebuffer");
    if (pmm_is_ram(memory, memory + total))
        return refuse("Page flipping off: the memory behind the framebuffer is RAM of the system");
    if (used_elsewhere(pipe, first + step, (uint32_t)(first + total)))
        return refuse("Page flipping off: another plane or a cursor uses that memory");
    /* the acceleration's area right after: the same checks, else flipping goes on without it */
    uint64_t room = total + ACCEL_AREA_BYTES;
    uint64_t room_memory = 0;
    bool area = accel_wanted && !accel_broken && !(*at(DSPCNTR(pipe)) & DSP_TILED) && (uint64_t)first + room <= aperture_size &&
                (uint64_t)first + room <= (uint64_t)stolen_mib() * 1024u * 1024u &&
                (uint64_t)first / 4096u + room / 4096u <= gtt_bytes / 4u &&
                flip_gtt_linear(entries, (uint32_t)(room / 4096u), &room_memory) && room_memory == memory &&
                !pmm_is_ram(memory, memory + room) && !used_elsewhere(pipe, (uint32_t)(first + total), (uint32_t)(first + room));
    if (accel_wanted && !accel_broken && !area)
    {
        klog_add("Video", "GPU acceleration off: no checked graphics memory after the flipping buffers");
        accel_state = 3;
    }
    if (!video_kernel_span((uint32_t)total)) /* the area has its own window (accel_begin) */
        return refuse("Page flipping off: the buffers could not be mapped");
    flip_setup(&flip, width, height, first, bytes);
    drawn = 0; /* buffer 0, the firmware's framebuffer, was not drawn by the flipping: never a
                  source of the GPU's copies until it is */
    if (area)
        accel_begin(first, (uint32_t)total);
    flip_pipe = pipe;
    flip_pitch = pitch;
    flip_step = step;
    flipping = true;
    klog_add("Video", pipe ? "Page flipping: three buffers in graphics memory, pipe B"
                           : "Page flipping: three buffers in graphics memory, pipe A");
    return true;
}

/* The GTT address of the compositor's image for the GPU's copies to the screen, 0 when the
   processor copies */
static uint32_t present_source(uint32_t width, uint32_t height, uint32_t shm, igd_frames_fn frames_of, void *who)
{
    const uint32_t *frames;
    uint32_t pages;
    if (!draw_works || !accel_on || !frames_of || !frames_of(who, shm, false, &frames, &pages) ||
        (uint64_t)pages * GTT_PAGE < (uint64_t)width * height * 4u)
        return 0;
    ++surface_clock;
    uint32_t first = surface_map(shm, frames, pages);
    return first ? first * GTT_PAGE : 0;
}

int igd_flip_present(const uint8_t *image, uint32_t width, uint32_t height, const display_rect_t *rects,
                     uint32_t count, uint32_t shm, igd_frames_fn frames_of, void *who)
{
    if (!flipping)
        return 0;
    if (width != flip.width || height != flip.height)
    {
        igd_flip_stop();
        return -1;
    }
    recover_tick();
    int target = flip_pick(&flip, *at(DSPSURFLIVE(flip_pipe)));
    if (target < 0)
    {
        igd_flip_stop();
        klog_add("Video", "Page flipping off: the plane shows something else");
        return -1;
    }
    /* The mirror's pipe has its own vblank: it may still show the buffer pipe A left, the one
       drawn next. Its next vblank is at most a frame away. */
    if (mirror_on && flip_pipe == 0 && (*at(DSPSURFLIVE(1)) & ~0xFFFu) == flip.offset[target])
    {
        uint64_t start = timer_cycles(), per_ms = timer_cycles_per_ms();
        while ((*at(DSPSURFLIVE(1)) & ~0xFFFu) == flip.offset[target] && (*at(PIPECONF(1)) & PIPE_ON) &&
               timer_cycles() - start < per_ms * MIRROR_WAIT_MS)
            __asm__ volatile("pause");
        uint32_t ms = per_ms ? (uint32_t)((timer_cycles() - start) * 10u / per_ms) : 0; /* tenths */
        ++mirror_waits;
        if (ms > mirror_wait_tenths_most)
            mirror_wait_tenths_most = ms;
    }
    /* With acceleration, what the target missed from earlier frames comes from the buffer
       drawn last (it has all of them) by the GPU, and only this frame's changes from the
       compositor's image by the processor */
    static flip_rect_t older[FLIP_STALE], list[FLIP_STALE];
    uint32_t older_count = 0;
    bool gpu = accel_on && (drawn & (1u << flip.pending)) && flip.pending != (uint32_t)target;
    if (gpu)
        older_count = flip_take(&flip, (uint32_t)target, older);
    for (uint32_t i = 0; i < count; ++i)
    {
        display_rect_t rect = rects[i]; /* read once: the compositor's memory */
        flip_damage(&flip, rect.x, rect.y, rect.width, rect.height);
    }
    uint32_t parts = flip_take(&flip, (uint32_t)target, list);
    uintptr_t buffer = DEVICE_BASE + (uintptr_t)target * flip_step;
    uint32_t seqno = 0;
    uint64_t gpu_bytes = 0;
    uint32_t source = present_source(width, height, shm, frames_of, who);
    bool gpu_frame = false;
    if (source)
    {
        /* Stage G3: the GPU copies everything, what the buffer missed from the buffer drawn
           last, then (after a flush, so the newer pixels come last) the frame's rectangles from
           the compositor's image in RAM, and the processor waits */
        static uint32_t commands[2u * FLIP_STALE * ACCEL_COPY_DWORDS + 2u];
        uint32_t n = 0;
        bool made_all = true;
        for (uint32_t i = 0; made_all && i < older_count; ++i)
        {
            uint32_t w = (uint32_t)(older[i].right - older[i].left), h = (uint32_t)(older[i].bottom - older[i].top);
            uint32_t made = accel_copy(&accel_ops, commands + n, flip.offset[target], flip_pitch, (uint32_t)older[i].left,
                                       (uint32_t)older[i].top, w, h, flip.offset[flip.pending], flip_pitch,
                                       (uint32_t)older[i].left, (uint32_t)older[i].top);
            made_all = made != 0;
            n += made;
            gpu_bytes += (uint64_t)w * h * 4u;
        }
        if (older_count)
            commands[n++] = MI_FLUSH;
        for (uint32_t i = 0; made_all && i < parts; ++i)
        {
            uint32_t w = (uint32_t)(list[i].right - list[i].left), h = (uint32_t)(list[i].bottom - list[i].top);
            uint32_t made = accel_copy(&accel_ops, commands + n, flip.offset[target], flip_pitch, (uint32_t)list[i].left,
                                       (uint32_t)list[i].top, w, h, source, width * 4u, (uint32_t)list[i].left,
                                       (uint32_t)list[i].top);
            made_all = made != 0;
            n += made;
            gpu_bytes += (uint64_t)w * h * 4u;
        }
        uint64_t before = timer_cycles();
        seqno = made_all && n ? accel_submit(&accel, commands, n) : 0;
        bool done = seqno && accel_wait(&accel, seqno, 20) == ACCEL_OK;
        uint64_t waited = timer_cycles() - before;
        accel_wait_cycles += waited;
        if (waited > accel_wait_most)
            accel_wait_most = waited;
        if (done)
            accel_bytes_gpu += gpu_bytes;
        else if (n)
        {
            /* the processor takes it all from the image (the GPU is off now) */
            parts = accel_give_back(older, older_count, (uint32_t)target, list, parts);
            for (uint32_t i = 0; i < parts; ++i)
                copy_rect(buffer, image, width, &list[i]);
        }
        gpu_frame = done;
        parts = 0;
    }
    else if (older_count)
    {
        static uint32_t commands[FLIP_STALE * ACCEL_COPY_DWORDS];
        uint32_t n = 0;
        for (uint32_t i = 0; i < older_count; ++i)
        {
            uint32_t w = (uint32_t)(older[i].right - older[i].left), h = (uint32_t)(older[i].bottom - older[i].top);
            uint32_t made = accel_copy(&accel_ops, commands + n, flip.offset[target], flip_pitch, (uint32_t)older[i].left,
                                       (uint32_t)older[i].top, w, h, flip.offset[flip.pending], flip_pitch,
                                       (uint32_t)older[i].left, (uint32_t)older[i].top);
            if (!made)
            {
                n = 0;
                break;
            }
            n += made;
            gpu_bytes += (uint64_t)w * h * 4u;
        }
        seqno = n ? accel_submit(&accel, commands, n) : 0;
        if (!seqno)
        {
            accel.error = n ? ACCEL_FULL : ACCEL_BAD_RANGE;
            parts = accel_give_back(older, older_count, (uint32_t)target, list, parts);
        }
    }
    /* While the GPU copies, the processor copies the frame's rectangles that overlap none of
       the GPU's; those that do wait for it, so the newer pixels come last */
    uint64_t begin = timer_cycles(), waited = 0;
    static bool later[FLIP_STALE];
    for (uint32_t i = 0; i < parts; ++i)
    {
        later[i] = seqno && overlaps(&list[i], older, older_count);
        if (!later[i])
            copy_rect(buffer, image, width, &list[i]);
    }
    if (seqno)
    {
        uint64_t before = timer_cycles();
        if (accel_wait(&accel, seqno, 20) == ACCEL_OK)
            accel_bytes_gpu += gpu_bytes;
        else
        {
            parts = accel_give_back(older, older_count, (uint32_t)target, list, parts);
            for (uint32_t i = 0; i < parts; ++i)
                later[i] = true;
        }
        waited = timer_cycles() - before;
        for (uint32_t i = 0; i < parts; ++i)
            if (later[i])
                copy_rect(buffer, image, width, &list[i]);
        accel_wait_cycles += waited;
        if (waited > accel_wait_most)
            accel_wait_most = waited;
        accel_cpu_cycles += timer_cycles() - begin - waited;
    }
    __asm__ volatile("sfence" ::: "memory"); /* the frame is in memory before the plane takes it */
    show_surface(flip.offset[target]);
    flip.pending = (uint32_t)target;
    drawn |= 1u << target;
    if (accel_on && !accel.ready) /* a copy hung: accel_wait stopped the ring */
        accel_fail("copying a frame");
    if (accel_on)
        accel_note(older_count != 0 || gpu_frame);
    return 1;
}

int32_t igd_gpu_recover(bool on)
{
    recover_wanted = on;
    return 0;
}

/* The hang test (README: Grafika na GPU, G8): a batch that jumps to itself keeps the render
   engine busy for ever, as a real hang would; the wait times out and recovery begins */
int32_t igd_gpu_hang_test(void)
{
    if (!recover_wanted || !accel_on || !accel.ready)
        return PROCESS_DENIED;
    volatile uint32_t *spin = (volatile uint32_t *)(accel_ops.area + ACCEL_SCRATCH_OFFSET);
    uint32_t address = accel_ops.area_gtt + ACCEL_SCRATCH_OFFSET;
    spin[0] = MI_BATCH_BUFFER_START;
    spin[1] = address;
    __asm__ volatile("sfence" ::: "memory");
    klog_add("Video", "GPU recovery: the hang test gives the render engine a batch that never ends");
    const uint32_t start[2] = {MI_BATCH_BUFFER_START, address};
    uint32_t seqno = accel_submit(&accel, start, 2);
    if (!seqno || accel_wait(&accel, seqno, 50) == ACCEL_OK)
    {
        klog_add("Video", "GPU recovery: the hang test did not hang the engine");
        return PROCESS_INVALID;
    }
    accel_fail("the hang test");
    return 0;
}

bool igd_flipping(void)
{
    return flipping;
}

int32_t igd_read(uint32_t reg, uint32_t *value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (reg % 4u || reg >= IGD_REGISTERS_SIZE)
        return PROCESS_DENIED;
    *value = *at(reg);
    return 0;
}

int32_t igd_mirror(bool on)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (!on)
    {
        if (mirror_on || (*at(DSPCNTR(1)) & DSP_ENABLE))
        {
            *at(DSPCNTR(1)) = *at(DSPCNTR(1)) & ~DSP_ENABLE;
            *at(DSPSURF(1)) = *at(DSPSURF(1)); /* the plane takes it at the next vblank */
        }
        if (mirror_on)
            klog_add("Video", "Mirroring: off");
        mirror_on = false;
        return 0;
    }
    /* plane A shows the desktop (and flips, if anything does); pipe B runs */
    if ((flipping && flip_pipe != 0) || !(*at(DSPCNTR(0)) & DSP_ENABLE) || !(*at(PIPECONF(1)) & PIPE_ON))
        return PROCESS_INVALID;
    *at(DSPCNTR(1)) = *at(DSPCNTR(0)) & ~DSP_GAMMA;
    *at(DSPSTRIDE(1)) = *at(DSPSTRIDE(0));
    *at(DSPLINOFF(1)) = *at(DSPLINOFF(0));
    *at(DSPTILEOFF(1)) = *at(DSPTILEOFF(0));
    *at(DSPSURF(1)) = *at(DSPSURF(0)); /* last: the plane takes all at the next vblank */
    if (!mirror_on)
        klog_add("Video", flipping ? "Mirroring: plane B shows the desktop and follows the page flips"
                                   : "Mirroring: plane B shows the desktop");
    mirror_on = true;
    return 0;
}

/* ------------------------------------------------------------------ the extended desktop */

/* GPU.DRV started pipe B in the monitor's own mode (no panel fitter); the kernel gives both
   planes one wide buffer of RAM through the GTT (gpu_extend.h). The processor writes it through
   the aperture, write-combining, and the display reads it uncached. Page flipping and the
   mirror stop meanwhile; the session's compositor opens the display again at the new size. */
static uint32_t extend_frames[EXTEND_PAGES_LIMIT];
static uint32_t extend_first; /* the buffer's first page in the GTT */
static extend_plan_t extend;
static video_info_t extend_video;
static uint32_t extend_saved[5]; /* plane A as it was: DSPCNTR, DSPSTRIDE, DSPLINOFF, DSPTILEOFF, DSPSURF */
static uint32_t extend_failures;

static void extend_free(uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        pmm_free(extend_frames[i]);
}

/* Both planes leave the buffer before its pages go: plane A shows the firmware's framebuffer
   again, plane B goes dark, and a frame later the GTT forgets the pages */
static void extend_end(void)
{
    if (!extended)
        return;
    *at(DSPCNTR(1)) = *at(DSPCNTR(1)) & ~DSP_ENABLE;
    *at(DSPSURF(1)) = 0;
    *at(DSPCNTR(0)) = extend_saved[0];
    *at(DSPSTRIDE(0)) = extend_saved[1];
    *at(DSPLINOFF(0)) = extend_saved[2];
    *at(DSPTILEOFF(0)) = extend_saved[3];
    *at(DSPSURF(0)) = extend_saved[4];
    uint32_t start = timer_milliseconds();
    while (timer_milliseconds() - start < 50u) /* two frames even at 50 Hz */
        __asm__ volatile("pause");
    video_kernel_firmware();
    gtt_unmap(extend_first);
    extend_free(extend.pages);
    extended = false;
    klog_add("Video", "Extended desktop: off");
}

int32_t igd_extend(uint32_t layout, uint32_t width, uint32_t height, bool plane_a_off)
{
    if (!card)
        return PROCESS_NO_SUCH;
    extend_end();
    if (!layout)
        return 0;
    if (!(*at(DSPCNTR(0)) & DSP_ENABLE) || !(*at(PIPECONF(1)) & PIPE_ON) || !gtt_bytes)
        return PROCESS_INVALID;
    uint32_t source = *at(PIPEASRC);
    if (!extend_plan((source >> 16) + 1u, (source & 0xFFFFu) + 1u, width, height, layout - 1u, &extend) ||
        extend.bytes > DEVICE_GPU_AREA)
        return PROCESS_INVALID;
    uint32_t got = 0;
    while (got < extend.pages && (extend_frames[got] = pmm_alloc()) != 0)
        ++got;
    if (got < extend.pages)
    {
        extend_free(got);
        ++extend_failures;
        klog_add("Video", "Extended desktop: not enough memory for the wide buffer");
        return PROCESS_NO_MEMORY;
    }
    uint32_t first = gtt_map(extend_frames, extend.pages, GTT_TYPE_UNCACHED);
    if (!first)
    {
        extend_free(extend.pages);
        ++extend_failures;
        klog_add("Video", "Extended desktop: no room in the GTT for the wide buffer");
        return PROCESS_NO_MEMORY;
    }
    igd_flip_stop();
    (void)igd_mirror(false);
    uint64_t aperture = card->bars[2] & ~0xFu;
    if (!video_kernel_buffer(aperture + (uint64_t)first * GTT_PAGE, extend.width, extend.height, extend.pitch,
                             &extend_video))
    {
        gtt_unmap(first);
        extend_free(extend.pages);
        ++extend_failures;
        klog_add("Video", "Extended desktop: the wide buffer cannot be mapped");
        return PROCESS_INVALID;
    }
    /* black before the planes show it (the compositor draws the whole picture next) */
    for (uint32_t y = 0; y < extend.height; ++y)
    {
        uint32_t *row = (uint32_t *)(uintptr_t)(extend_video.framebuffer + (uintptr_t)y * extend.pitch);
        for (uint32_t x = 0; x < extend.width; ++x)
            row[x] = 0;
    }
    extend_first = first;
    extend_saved[0] = *at(DSPCNTR(0));
    extend_saved[1] = *at(DSPSTRIDE(0));
    extend_saved[2] = *at(DSPLINOFF(0));
    extend_saved[3] = *at(DSPTILEOFF(0));
    extend_saved[4] = *at(DSPSURF(0));
    uint32_t control = extend_saved[0] & ~DSP_TILED;
    /* only the monitor: plane A keeps scanning the buffer's top left corner for the dark panel
       (a plane turned off while its pipe runs froze the laptop; plane_a_off tries that again) */
    *at(DSPCNTR(0)) = extend.layout == EXTEND_MONITOR && plane_a_off ? control & ~DSP_ENABLE : control;
    *at(DSPSTRIDE(0)) = extend.pitch;
    *at(DSPLINOFF(0)) = extend.layout == EXTEND_MONITOR ? 0 : extend.offset_a;
    *at(DSPTILEOFF(0)) = 0;
    *at(DSPSURF(0)) = first * GTT_PAGE; /* last: the plane takes all at the next vblank */
    *at(DSPCNTR(1)) = control & ~DSP_GAMMA;
    *at(DSPSTRIDE(1)) = extend.pitch;
    *at(DSPLINOFF(1)) = extend.offset_b;
    *at(DSPTILEOFF(1)) = 0;
    *at(DSPSURF(1)) = first * GTT_PAGE;
    extended = true;
    char text[120], *end = text + sizeof(text);
    char *out = put_number(put_text(text, end, "Extended desktop: "), end, extend.width, false);
    out = put_number(put_text(out, end, "x"), end, extend.height, false);
    out = put_number(put_text(out, end, " in RAM through the GTT ("), end, extend.pages * 4u, false);
    put_text(out, end, extend.layout == EXTEND_LEFT      ? " KiB), the monitor left of the panel"
                       : extend.layout == EXTEND_MONITOR ? " KiB), only the monitor"
                                                         : " KiB), the monitor right of the panel");
    klog_add("Video", text);
    return 0;
}

bool igd_extended(struct video_info *video, gui_screens_t *screens)
{
    if (!extended)
        return false;
    if (video)
        *video = extend_video;
    if (screens)
        *screens = extend.screens;
    return true;
}

int32_t igd_write(uint32_t reg, uint32_t value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (!igd_writable(reg))
        return PROCESS_DENIED;
    *at(reg) = value;
    return 0;
}

int32_t igd_info(uint32_t page, uint32_t result[4])
{
    if (!card)
        return PROCESS_NO_SUCH;
    uint32_t aperture = card->bars[2] & ~0xFu;
    if (page == 11)
    {
        result[0] = recover_wanted | (uint32_t)recover.waiting << 1 | (uint32_t)recover.given_up << 2;
        result[1] = recover.hangs;
        result[2] = recover.attempts;
        result[3] = recover.back;
        return 0;
    }
    if (page == 10)
    {
        result[0] = extended;
        result[1] = extended ? extend.width << 16 | extend.height : 0;
        result[2] = extended ? extend.pages : 0;
        result[3] = extend_failures;
        return 0;
    }
    if (page == 8)
    {
        result[0] = mirror_on;
        result[1] = mirror_waits;
        result[2] = mirror_wait_tenths_most;
        result[3] = flipping;
        return 0;
    }
    if (page == 0)
    {
        result[0] = (uint32_t)card->vendor << 16 | card->device;
        result[1] = card->sizes[2] / (1024u * 1024u);
        result[2] = IGD_REGISTERS_SIZE;
        result[3] = stolen_mib();
        return 0;
    }
    if (page == 1)
    {
        uint32_t physical = 0, pitch = 0, width = 0, height = 0, bpp = 0;
        bool known = console_framebuffer_place(&physical, &pitch);
        console_framebuffer_mode(&width, &height, &bpp);
        result[0] = known && aperture && physical >= aperture && physical - aperture < card->sizes[2]
                        ? physical - aperture
                        : ~0u;
        result[1] = width;
        result[2] = height;
        result[3] = pitch;
        return 0;
    }
    if (page == 3)
    {
        result[0] = gtt_ram_works ? gtt_ram_type + 1u : 0u; /* 0 no RAM for the GPU, 1 uncached, 4 snooped */
        result[1] = probe_mbps[0];
        result[2] = probe_mbps[1];
        result[3] = probe_mbps[2];
        return 0;
    }
    if (page == 5)
    {
        result[0] = draw_state;
        result[1] = draw_copy_mbps[0];
        result[2] = draw_copy_mbps[1];
        result[3] = draw_requests;
        return 0;
    }
    if (page == 6)
    {
        uint32_t info[4];
        (void)igd_gpu_info(info);
        result[0] = draw_fill_mbps[0];
        result[1] = draw_fill_mbps[1];
        result[2] = info[1];
        result[3] = info[2];
        return 0;
    }
    if (page == 9)
    {
        result[0] = input_idle_ms();
        result[1] = rc6_state | (accel.rc6 ? 0x100u : 0u);
        result[2] = rc6_asleep;
        result[3] = rc6_looks;
        return 0;
    }
    if (page == 7)
    {
        uint32_t now = gpu_clock.state == GPU_CLOCK_READY || gpu_clock.state == GPU_CLOCK_NO_RANGE ? gpu_clock_now(&clock_io) : 0u;
        result[0] = gpu_clock.state | clock_mode << 8 | (gpu_clock.changes > 0xFFFFu ? 0xFFFFu : gpu_clock.changes) << 16;
        result[1] = gpu_clock.fast | (uint32_t)gpu_clock.slow << 8 | (uint32_t)gpu_clock.current << 16 | now << 24;
        result[2] = gpu_clock.khz[gpu_clock.fast & 15u];
        result[3] = gpu_clock.khz[gpu_clock.slow & 15u];
        return 0;
    }
    if (page == 4)
    {
        result[0] = render_state;
        result[1] = render.error;
        result[2] = render.fill_mbps;
        result[3] = render.failed_check;
        return 0;
    }
    if (page == 2)
    {
        result[0] = accel_state;
        result[1] = accel.error;
        result[2] = accel.copy_mbps;
        uint64_t all = accel_bytes_gpu + accel_bytes_cpu;
        result[3] = all ? (uint32_t)(accel_bytes_gpu * 100u / all) : 0u;
        return 0;
    }
    return PROCESS_INVALID;
}
