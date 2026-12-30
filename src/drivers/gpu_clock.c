#include "gpu_clock.h"

/* As Linux's i915 does for Ironlake (gt/intel_rps.c, gen5_rps_enable and __gen5_rps_set),
   without its interrupt-driven governor: SYtem knows when it gives the GPU work. */

uint32_t gpu_clock_khz(uint32_t pxvfreq)
{
    uint32_t divider = (pxvfreq >> 16) & 0x3Fu, post = (pxvfreq >> 12) & 3u, pre = pxvfreq & 7u;
    return pre ? divider * 133333u / (pre << post) : 0u;
}

uint32_t gpu_clock_now(const gpu_clock_io_t *io)
{
    return (io->read32(io->context, GPU_CLOCK_MEMSTAT) >> 3) & 0x1Fu;
}

/* Up to 10 ms for a command of MEMSWCTL to finish */
static bool command_done(const gpu_clock_io_t *io)
{
    for (uint32_t waited = 0; waited < 10000u; waited += 10u)
    {
        if (!(io->read16(io->context, GPU_CLOCK_MEMSWCTL) & GPU_CLOCK_CMD_STS))
            return true;
        io->delay_us(io->context, 10u);
    }
    return false;
}

bool gpu_clock_set(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t p)
{
    if (clock->state != GPU_CLOCK_READY || p < clock->fast || p > clock->slow)
        return false;
    if (io->read16(io->context, GPU_CLOCK_MEMSWCTL) & GPU_CLOCK_CMD_STS)
        return false; /* the last change still runs: the next call tries again */
    uint16_t command = (uint16_t)(GPU_CLOCK_CMD_CHFREQ | p << GPU_CLOCK_FREQ_SHIFT | GPU_CLOCK_SFCAVM);
    io->write16(io->context, GPU_CLOCK_MEMSWCTL, command);
    (void)io->read16(io->context, GPU_CLOCK_MEMSWCTL);
    io->write16(io->context, GPU_CLOCK_MEMSWCTL, (uint16_t)(command | GPU_CLOCK_CMD_STS));
    if (clock->current != p)
        ++clock->changes;
    clock->current = (uint8_t)p;
    return true;
}

bool gpu_clock_begin(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t mode, uint32_t now_ms)
{
    *clock = (gpu_clock_t){.mode = mode, .busy_ms = now_ms};
    if (mode == GPU_CLOCK_BIOS)
        return false;
    uint32_t control = io->read32(io->context, GPU_CLOCK_MEMMODECTL);
    clock->fast = (uint8_t)(control >> 4 & 15u);
    clock->slow = (uint8_t)(control & 15u);
    clock->start = (uint8_t)(control >> 8 & 15u);
    clock->before = (uint8_t)gpu_clock_now(io);
    if (clock->slow <= clock->fast)
    {
        clock->state = GPU_CLOCK_NO_RANGE;
        return false;
    }
    for (uint32_t p = clock->fast; p <= clock->slow; ++p)
        clock->khz[p] = gpu_clock_khz(io->read32(io->context, GPU_CLOCK_PXVFREQ(p)));
    uint32_t vid = io->read32(io->context, GPU_CLOCK_PXVFREQ(clock->start)) >> 24 & 0x7Fu;
    io->write32(io->context, GPU_CLOCK_VIDSTART, vid);
    (void)io->read32(io->context, GPU_CLOCK_VIDSTART);
    io->write32(io->context, GPU_CLOCK_MEMMODECTL, control | GPU_CLOCK_SWMODE_EN);
    if (!command_done(io))
    {
        clock->state = GPU_CLOCK_STUCK;
        return false;
    }
    io->delay_us(io->context, 1000u);
    clock->state = GPU_CLOCK_READY;
    clock->current = 0xFFu;
    clock->changes = 0;
    if (!gpu_clock_set(clock, io, clock->fast) || !command_done(io))
    {
        clock->state = GPU_CLOCK_STUCK;
        return false;
    }
    return true;
}

void gpu_clock_busy(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t now_ms)
{
    clock->busy_ms = now_ms;
    if (clock->state == GPU_CLOCK_READY && clock->current != clock->fast)
        (void)gpu_clock_set(clock, io, clock->fast);
}

void gpu_clock_tick(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t mode, uint32_t now_ms)
{
    if (clock->state != GPU_CLOCK_READY)
        return;
    if (mode != GPU_CLOCK_BIOS)
        clock->mode = mode;
    if (clock->mode == GPU_CLOCK_FAST || now_ms - clock->busy_ms < GPU_CLOCK_IDLE_MS)
    {
        if (clock->current != clock->fast)
            (void)gpu_clock_set(clock, io, clock->fast);
    }
    else if (clock->current != clock->slow)
        (void)gpu_clock_set(clock, io, clock->slow);
}

void gpu_clock_end(gpu_clock_t *clock, const gpu_clock_io_t *io)
{
    /* as Linux leaves it: the slowest, the software mode stays on */
    if (clock->state == GPU_CLOCK_READY && command_done(io))
        (void)gpu_clock_set(clock, io, clock->slow);
    clock->state = GPU_CLOCK_OFF;
}
