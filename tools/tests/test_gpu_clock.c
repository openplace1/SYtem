/* The clock of the Ironlake GPU (src/drivers/gpu_clock.c) against a model of the hub's
   registers: MEMSWCTL finishes a command after a few reads, MEMSTAT shows the P-state asked */
#include <stdio.h>
#include <string.h>
#include "gpu_clock.h"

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

typedef struct
{
    uint32_t memmodectl, vidstart, memstat;
    uint32_t pxvfreq[16];
    uint16_t memswctl;
    int busy_reads; /* reads of MEMSWCTL before a started command finishes; -1 never */
    int pending;
    uint32_t log[64][2];
    unsigned writes;
    uint32_t waited_us;
} hub_t;

static void note(hub_t *h, uint32_t reg, uint32_t value)
{
    if (h->writes < 64)
    {
        h->log[h->writes][0] = reg;
        h->log[h->writes][1] = value;
    }
    ++h->writes;
}

static uint32_t read32(void *context, uint32_t reg)
{
    hub_t *h = context;
    if (reg == GPU_CLOCK_MEMMODECTL)
        return h->memmodectl;
    if (reg == GPU_CLOCK_VIDSTART)
        return h->vidstart;
    if (reg == GPU_CLOCK_MEMSTAT)
        return h->memstat;
    if (reg >= GPU_CLOCK_PXVFREQ(0) && reg <= GPU_CLOCK_PXVFREQ(15))
        return h->pxvfreq[(reg - GPU_CLOCK_PXVFREQ(0)) / 4u];
    return 0;
}

static void write32(void *context, uint32_t reg, uint32_t value)
{
    hub_t *h = context;
    note(h, reg, value);
    if (reg == GPU_CLOCK_MEMMODECTL)
        h->memmodectl = value;
    if (reg == GPU_CLOCK_VIDSTART)
        h->vidstart = value;
}

static uint16_t read16(void *context, uint32_t reg)
{
    hub_t *h = context;
    if (reg != GPU_CLOCK_MEMSWCTL)
        return 0;
    if ((h->memswctl & GPU_CLOCK_CMD_STS) && h->pending >= 0 && h->pending-- == 0)
    {
        h->memswctl &= (uint16_t)~GPU_CLOCK_CMD_STS;
        h->memstat = (uint32_t)((h->memswctl >> GPU_CLOCK_FREQ_SHIFT) & 15u) << 3;
    }
    return h->memswctl;
}

static void write16(void *context, uint32_t reg, uint16_t value)
{
    hub_t *h = context;
    note(h, reg, value);
    if (reg == GPU_CLOCK_MEMSWCTL)
    {
        h->memswctl = value;
        if (value & GPU_CLOCK_CMD_STS)
            h->pending = h->busy_reads;
    }
}

static void delay_us(void *context, uint32_t us)
{
    ((hub_t *)context)->waited_us += us;
}

/* a range P1 (fastest) to P6, start P4, P-state n at 133.333 * (12 - n) / 2 MHz */
static void hub_init(hub_t *h)
{
    memset(h, 0, sizeof(*h));
    h->memmodectl = 4u << 8 | 1u << 4 | 6u;
    for (uint32_t n = 0; n < 16; ++n)
        h->pxvfreq[n] = (0x20u + n) << 24 | (12u - n) << 16 | 0u << 12 | 2u;
    h->memstat = 6u << 3;
    h->busy_reads = 2;
}

static gpu_clock_io_t io_of(hub_t *h)
{
    return (gpu_clock_io_t){read32, write32, read16, write16, delay_us, h};
}

int main(void)
{
    check(gpu_clock_khz(10u << 16 | 0u << 12 | 2u) == 666665u && gpu_clock_khz(9u << 16 | 1u << 12 | 1u) == 599998u &&
              gpu_clock_khz(5u << 16) == 0,
          "kHz of PXVFREQ: 133333 times the divider over pre << post, 0 without pre");

    hub_t h;
    hub_init(&h);
    gpu_clock_io_t io = io_of(&h);
    gpu_clock_t c;
    check(gpu_clock_begin(&c, &io, GPU_CLOCK_AUTO, 1000) && c.state == GPU_CLOCK_READY && c.fast == 1 && c.slow == 6 &&
              c.start == 4 && c.before == 6,
          "begin: the range of MEMMODECTL and the P-state before");
    check(c.khz[1] == 733331u && c.khz[6] == 399999u && c.khz[0] == 0 && c.khz[7] == 0, "begin: kHz of the range only");
    check(h.vidstart == 0x24u && (h.memmodectl & GPU_CLOCK_SWMODE_EN) && (h.memmodectl & 0xFFFu) == 0x416u,
          "begin: VIDSTART from the start's PXVFREQ, then software mode with the range kept");
    unsigned vid_at = 99, mode_at = 99;
    for (unsigned i = 0; i < h.writes && i < 64; ++i)
    {
        if (h.log[i][0] == GPU_CLOCK_VIDSTART && vid_at == 99)
            vid_at = i;
        if (h.log[i][0] == GPU_CLOCK_MEMMODECTL && mode_at == 99)
            mode_at = i;
    }
    check(vid_at < mode_at, "begin: VIDSTART is written before the software mode");
    check(gpu_clock_now(&io) == 1 && c.current == 1, "begin: the fastest P-state is in use");
    unsigned last = h.writes - 1;
    check(h.log[last - 1][0] == GPU_CLOCK_MEMSWCTL &&
              h.log[last - 1][1] == (GPU_CLOCK_CMD_CHFREQ | 1u << 8 | GPU_CLOCK_SFCAVM) &&
              h.log[last][1] == (h.log[last - 1][1] | GPU_CLOCK_CMD_STS),
          "set: the CHFREQ command first, then the same with STS");

    /* AUTO: slowest after a second without work, fastest again with work */
    gpu_clock_tick(&c, &io, GPU_CLOCK_AUTO, 1500);
    check(c.current == 1, "tick: still fast half a second after work");
    gpu_clock_tick(&c, &io, GPU_CLOCK_AUTO, 2100);
    (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL);
    check(c.current == 6 && gpu_clock_now(&io) == 6, "tick: slowest after a second without work");
    gpu_clock_busy(&c, &io, 2200);
    (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL);
    check(c.current == 1 && gpu_clock_now(&io) == 1, "busy: fastest at once");
    /* a command still running: the change waits for the next call */
    h.busy_reads = -1;
    gpu_clock_tick(&c, &io, GPU_CLOCK_AUTO, 4000);
    unsigned before = h.writes;
    gpu_clock_busy(&c, &io, 4001);
    check(c.current == 6 && h.writes == before, "busy: nothing is written while a command runs");
    h.busy_reads = 2;
    h.pending = 0; /* the running command finishes at the next read */
    gpu_clock_busy(&c, &io, 4002);
    (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL);
    check(c.current == 1, "busy: the change comes once the command finished");
    /* FAST stays fast */
    gpu_clock_tick(&c, &io, GPU_CLOCK_FAST, 9000);
    check(c.current == 1 && c.mode == GPU_CLOCK_FAST, "FAST: no slowing down");
    check(!gpu_clock_set(&c, &io, 0) && !gpu_clock_set(&c, &io, 7), "set: only P-states of the range");
    gpu_clock_end(&c, &io);
    (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL), (void)read16(&h, GPU_CLOCK_MEMSWCTL);
    check(c.state == GPU_CLOCK_OFF && gpu_clock_now(&io) == 6, "end: the slowest, as Linux leaves it");

    /* BIOS, no range, stuck */
    hub_init(&h);
    before = h.writes;
    check(!gpu_clock_begin(&c, &io, GPU_CLOCK_BIOS, 0) && c.state == GPU_CLOCK_OFF && h.writes == before,
          "BIOS: no register is written");
    h.memmodectl = 0x300u | 5u << 4 | 5u;
    check(!gpu_clock_begin(&c, &io, GPU_CLOCK_AUTO, 0) && c.state == GPU_CLOCK_NO_RANGE && h.writes == 0,
          "no range: nothing written");
    hub_init(&h);
    h.memswctl = GPU_CLOCK_CMD_STS;
    h.pending = -1;
    check(!gpu_clock_begin(&c, &io, GPU_CLOCK_AUTO, 0) && c.state == GPU_CLOCK_STUCK && h.waited_us >= 10000u &&
              h.waited_us < 20000u,
          "stuck: a command that never finishes is waited for 10 ms, then left");
    gpu_clock_busy(&c, &io, 5);
    gpu_clock_tick(&c, &io, GPU_CLOCK_AUTO, 5000);
    check(c.state == GPU_CLOCK_STUCK, "stuck: busy and tick do nothing");
    printf("test_gpu_clock: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
