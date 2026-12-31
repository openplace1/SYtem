/* The logic of GPU.DRV (apps/drivers/gpu_core.c) and the kernel's register rules for it
   (src/drivers/igd_rules.c) against a simulated Ironlake chip: GMBUS that answers with the EDID
   of a 1366x768 panel on the panel's pins and with a NAK elsewhere, the backlight PWM, a pipe
   whose panel fitter scales 1024x768 onto the panel, and its frame counter.
       build/tools/test_gpu */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "drivers/gpu.h"
#include "flip.h"
#include "gpu_3d.h"
#include "gpu_sim.h"
#include "gpu_programs.h"
#include "gpu_ring.h"
#include "gpu_recover.h"
#include "gtt_space.h"
#include "gpu_extend.h"
#include "igd.h"

#define REGISTERS (1u << 20)

static uint32_t regs[REGISTERS / 4];
static unsigned failures, checks;
static const uint8_t *edid_of_pin[8];
static uint32_t stream_at, stream_end, stream_pin;
static bool active, nak, counting;
static uint32_t frame;

static void check(bool ok, const char *what);

/* Page flipping (src/drivers/flip.c): the buffer to draw, the rectangles each buffer misses */
static void test_flip(void)
{
    static flip_state_t state;
    uint32_t bytes = 5504u * 768u; /* 1366x768, stride 5504 */
    flip_setup(&state, 1366, 768, 0x40000u, bytes);
    uint32_t step = flip_buffer_bytes(bytes);
    check(step % FLIP_ALIGN == 0 && step >= bytes && state.offset[1] == 0x40000u + step &&
              state.offset[2] == 0x40000u + 2u * step,
          "flip: three buffers one aligned step apart");
    check(state.stale_count[0] == 0 && state.stale_count[1] == 1 && state.stale[2][0].right == 1366 &&
              state.stale[2][0].bottom == 768,
          "flip: the shown buffer is whole, the others need everything");
    /* the first frame goes to buffer 1 while 0 shows */
    int pick = flip_pick(&state, state.offset[0]);
    check(pick == 1, "flip: draws into a buffer that does not show");
    flip_damage(&state, 10, 20, 30, 40);
    static flip_rect_t list[FLIP_STALE];
    uint32_t n = flip_take(&state, 1, list);
    check(n == 1 && list[0].right == 1366, "flip: buffer 1 takes the whole screen once");
    check(state.stale_count[0] == 1 && state.stale[0][0].left == 10 && state.stale[0][0].bottom == 60,
          "flip: buffer 0 misses the changed rectangle");
    check(state.stale_count[2] == 1, "flip: a rectangle inside the whole screen adds nothing");
    state.pending = 1;
    /* the vblank has not come: 0 still shows, 1 waits: 2 is free */
    check(flip_pick(&state, state.offset[0]) == 2, "flip: neither the shown nor the waiting buffer");
    state.pending = 2;
    check(flip_pick(&state, state.offset[1] | 0x4u) == 0, "flip: 1 shows, 2 waits: 0 (low bits ignored)");
    check(flip_pick(&state, state.offset[0]) == 1, "flip: 0 shows, 2 waits (1 replaced before its vblank): 1");
    check(flip_pick(&state, 0x123000u) == -1, "flip: the plane shows something else");
    /* clipping, empty rectangles and huge values that must not wrap */
    flip_take(&state, 0, list);
    flip_damage(&state, -50, -50, 100, 100);
    flip_damage(&state, 2000, 10, 10, 10);
    flip_damage(&state, 5, 5, 0, 10);
    flip_damage(&state, 0x7FFFFFF0, 0x7FFFFFF0, 0x7FFFFFF0, 0x7FFFFFF0);
    n = flip_take(&state, 0, list);
    check(n == 1 && list[0].left == 0 && list[0].top == 0 && list[0].right == 50 && list[0].bottom == 50,
          "flip: rectangles clip to the screen, empty ones vanish");
    /* more than fit merge into one around them all */
    for (int i = 0; i < (int)FLIP_STALE + 3; ++i)
        flip_damage(&state, i * 40, i * 20, 8, 8);
    n = flip_take(&state, 0, list);
    check(n <= FLIP_STALE && n >= 1, "flip: the list never overflows");
    bool covered = false;
    for (uint32_t i = 0; i < n; ++i)
        covered = covered || (list[i].left <= 0 && list[i].top <= 0 &&
                              list[i].right >= ((int)FLIP_STALE + 2) * 40 + 8 && list[i].bottom >= ((int)FLIP_STALE + 2) * 20 + 8);
    bool last_kept = false;
    for (uint32_t i = 0; i < n; ++i)
        last_kept = last_kept || (list[i].left <= ((int)FLIP_STALE + 2) * 40 && list[i].right >= ((int)FLIP_STALE + 2) * 40 + 8);
    check(covered || last_kept, "flip: merged rectangles still cover every change");
    check(flip_take(&state, 0, list) == 0 && flip_take(&state, 7, list) == 0, "flip: taken once; no buffer 7");

    /* GTT entries: valid bit, address bits 35:32 in bits 7:4, one run of pages */
    check(flip_gtt_address(0x7E000001u) == 0x7E000000ull && flip_gtt_address(0x7E000000u) == ~0ull &&
              flip_gtt_address(0x12345031u) == 0x312345000ull,
          "flip: GTT entries decode");
    uint32_t entries[4] = {0x7E000001u, 0x7E001001u, 0x7E002001u, 0x7E003001u};
    uint64_t first = 0;
    check(flip_gtt_linear(entries, 4, &first) && first == 0x7E000000ull, "flip: a run of graphics memory");
    entries[2] = 0x10000001u;
    check(!flip_gtt_linear(entries, 4, &first), "flip: a page elsewhere breaks the run");
    entries[2] = 0x7E002000u;
    check(!flip_gtt_linear(entries, 4, &first), "flip: an invalid entry breaks the run");
    check(!flip_gtt_linear(entries, 0, &first), "flip: no pages, no run");
}

static void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* 2D acceleration (src/drivers/gpu_ring.c) against a simulated render engine: the ring, the
   status page and the blitter's fills and copies on a memory that is the acceleration area. */
#define SIM_GTT 0x00C40000u
static uint8_t sim_area[ACCEL_AREA_BYTES];
static uint32_t sim_regs[0x100];
static uint64_t sim_clock;
static bool sim_hang, sim_ignore_start, sim_shift_copy, sim_busy;
static uint32_t sim_bad, sim_commands, sim_noops;

static uint32_t *rcs_at(uint32_t gtt, bool *ok)
{
    if (gtt < SIM_GTT || gtt + 4u > SIM_GTT + ACCEL_AREA_BYTES)
    {
        *ok = false;
        return (uint32_t *)sim_area;
    }
    return (uint32_t *)(sim_area + (gtt - SIM_GTT));
}

static bool sim3d_batch(uint32_t at);

static uint32_t sim_rstdbyctl, sim_context; /* RSTDBYCTL; the address MI_SET_CONTEXT gave */
/* GDSR: a domain's reset ends at once (it clears RESET_ENABLE) unless sim_reset_stuck; the
   render domain's reset stops the engine: no hang, not busy, the ring registers empty */
static uint32_t sim_gdsr, sim_render_resets, sim_media_resets;
static bool sim_reset_stuck;

static uint32_t rcs_reg(uint32_t reg)
{
    if (reg == ILK_GDSR)
        return sim_reset_stuck ? sim_gdsr : sim_gdsr & ~ILK_GRDOM_RESET_ENABLE;
    if (reg == RSTDBYCTL) /* the engine sleeps with a power context, unless told to stay out */
        return (sim_rstdbyctl & ~RSX_STATUS_MASK) |
               ((sim_regs[(RCS_PWRCTXA - 0x2000u) / 4u] & PWRCTX_EN) && !(sim_rstdbyctl & RCX_SW_EXIT) ? RSX_STATUS_RC6
                                                                                                    : RSX_STATUS_ON);
    return sim_regs[(reg - 0x2000u) / 4u];
}

/* Runs the ring from HEAD to TAIL as the engine would */
static void rcs_run(void)
{
    uint32_t start = rcs_reg(RCS_START), head = rcs_reg(RCS_HEAD) & RING_HEAD_MASK, tail = rcs_reg(RCS_TAIL);
    uint32_t size = (rcs_reg(RCS_CTL) & 0x1FF000u) + 4096u;
    if (!(rcs_reg(RCS_CTL) & RING_VALID) || sim_hang)
        return;
    while (head != tail)
    {
        bool ok = true;
        uint32_t *cmd = rcs_at(start + head, &ok);
        uint32_t dw = cmd[0], length = 1;
        uint32_t client = dw >> 29;
        if (client == 0)
        {
            uint32_t op = dw >> 23 & 0x3Fu;
            if (op == 0x00 && dw == MI_NOOP)
                ++sim_noops;
            else if (op == 0x04 || op == 0x02 || op == 0x0B) /* flushes, MI_SUSPEND_FLUSH */
                ;
            else if (dw == MI_SET_CONTEXT)
            {
                length = 2;
                sim_context = cmd[1];
                bool context_ok = true;
                (void)rcs_at(cmd[1] & ~0xFFFu, &context_ok);
                ok = context_ok && (cmd[1] & MI_MM_SPACE_GTT) && (cmd[1] & MI_RESTORE_INHIBIT);
            }
            else if (dw == (0x31u << 23 | 2u << 6 | 1u << 8)) /* MI_BATCH_BUFFER_START */
            {
                length = 2;
                ok = sim3d_batch(cmd[1]);
            }
            else if (dw == MI_STORE_DWORD_INDEX)
            {
                length = 3;
                bool hws_ok = true;
                *rcs_at(rcs_reg(RCS_HWS_PGA) + (cmd[1] & 0xFFCu), &hws_ok) = cmd[2];
                ok &= hws_ok;
            }
            else
                ok = false;
        }
        else if (dw == XY_COLOR_BLT || dw == XY_SRC_COPY_BLT)
        {
            bool copy = dw == XY_SRC_COPY_BLT;
            length = copy ? 8u : 6u;
            uint32_t br13 = cmd[1], pitch = br13 & 0xFFFFu;
            uint32_t x1 = cmd[2] & 0xFFFFu, y1 = cmd[2] >> 16, x2 = cmd[3] & 0xFFFFu, y2 = cmd[3] >> 16;
            if ((br13 >> 24 & 3u) != 3u || (br13 >> 16 & 0xFFu) != (copy ? 0xCCu : 0xF0u) || x2 <= x1 || y2 <= y1)
                ok = false;
            for (uint32_t y = y1; ok && y < y2; ++y)
                for (uint32_t x = x1; ok && x < x2; ++x)
                {
                    uint32_t value = cmd[5];
                    if (copy)
                    {
                        uint32_t sx = (cmd[5] & 0xFFFFu) + (x - x1) + (sim_shift_copy ? 1u : 0u), sy = (cmd[5] >> 16) + (y - y1);
                        value = *rcs_at(cmd[7] + sy * cmd[6] + sx * 4u, &ok);
                    }
                    *rcs_at(cmd[4] + y * pitch + x * 4u, &ok) = value;
                }
        }
        else
            ok = false;
        if (!ok)
        {
            ++sim_bad;
            sim_hang = true;
            break;
        }
        ++sim_commands;
        head = (head + length * 4u) % size;
    }
    sim_regs[(RCS_HEAD - 0x2000u) / 4u] = head;
}

static uint32_t rcs_read(void *context, uint32_t reg)
{
    (void)context;
    if (reg == RCS_MI_MODE)
        return rcs_reg(reg) | (sim_busy ? 0u : MI_MODE_IDLE);
    return rcs_reg(reg);
}

static void rcs_write(void *context, uint32_t reg, uint32_t value)
{
    (void)context;
    if (reg == RSTDBYCTL)
    {
        sim_rstdbyctl = value & ~RSX_STATUS_MASK;
        return;
    }
    if (reg == ILK_GDSR)
    {
        sim_gdsr = value;
        if ((value & ILK_GRDOM_RESET_ENABLE) && !sim_reset_stuck && (value & 6u) == ILK_GRDOM_RENDER)
        {
            ++sim_render_resets;
            sim_hang = sim_busy = false;
            sim_regs[(RCS_HEAD - 0x2000u) / 4u] = sim_regs[(RCS_TAIL - 0x2000u) / 4u] = 0;
            sim_regs[(RCS_CTL - 0x2000u) / 4u] = 0;
        }
        if ((value & ILK_GRDOM_RESET_ENABLE) && !sim_reset_stuck && (value & 6u) == ILK_GRDOM_MEDIA)
            ++sim_media_resets;
        return;
    }
    uint32_t *slot = &sim_regs[(reg - 0x2000u) / 4u];
    if (reg == RCS_MI_MODE) /* masked: the high half says which bits change */
        *slot = (*slot & ~(value >> 16)) | (value & (value >> 16) & 0xFFFFu);
    else if (reg == RCS_START && sim_ignore_start)
        ;
    else
        *slot = value;
    if (reg == RCS_TAIL)
        rcs_run();
}

/* The 3D pipeline (src/drivers/gpu_3d.c) on a simulated Gen5 pipeline: batches are read
   command by command with the lengths and fields of the Gen4/5 formats, the states are
   decoded from memory where the pointers say, and each RECTLIST is drawn as the pipeline
   would: texture coordinates at the pixel centres, the sampler's filter and clamping, the
   colour calculator's blend factors. A command, length or state it does not expect hangs it. */
static struct
{
    bool selected, based, depth, elements, urb, drawing, vertices;
    uint32_t general, surface, instruction, wm, cc, sf, vs, table, vb_start, vb_end, vb_pitch, clip_w, clip_h;
    uint32_t constant[4]; /* float bits: red, green, blue, alpha */
    bool urb_after_pointers;
} p3;
static uint32_t sim3d_primitives, sim3d_flushes, sim3d_batches;
static bool sim3d_wrong; /* blends wrongly: the self-test must notice */
static bool sim3d_wrong_tint; /* only tinting is wrong: only it goes off */
static bool sim3d_coarse; /* bilinear sampling 1/64 pixel off, as Ironlake's sampler measured */

static float sim_float(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static uint32_t *sim3d_at(uint32_t gtt, bool *ok)
{
    return rcs_at(gtt, ok);
}

static bool sim3d_program_is(uint32_t address, const uint32_t *program, uint32_t dwords)
{
    bool ok = true;
    for (uint32_t i = 0; i < dwords && ok; ++i)
        ok = *sim3d_at(address + i * 4u, &ok) == program[i] && ok;
    return ok;
}

typedef struct
{
    uint32_t base, width, height, pitch;
    uint32_t keep; /* channels not written (blue, green, red, alpha bits) */
} sim_surface_t;

static bool sim3d_surface(uint32_t offset, sim_surface_t *s)
{
    bool ok = true;
    uint32_t *ss = sim3d_at(p3.surface + offset, &ok);
    if (!ok || (ss[0] >> 29) != 1u || (ss[0] >> 18 & 0x1FFu) != 0x0C0u || ss[3] & 3u)
        return false;
    s->keep = ss[0] >> 14 & 0xFu; /* the colour buffer's write disables: blue, green, red, alpha */
    s->base = ss[1];
    s->width = (ss[2] >> 6 & 0x1FFFu) + 1u;
    s->height = (ss[2] >> 19) + 1u;
    s->pitch = (ss[3] >> 3 & 0x1FFFFu) + 1u;
    return true;
}

static uint32_t sim3d_texel(const sim_surface_t *s, int32_t x, int32_t y, bool *ok)
{
    x = x < 0 ? 0 : x >= (int32_t)s->width ? (int32_t)s->width - 1 : x;
    y = y < 0 ? 0 : y >= (int32_t)s->height ? (int32_t)s->height - 1 : y;
    return *sim3d_at(s->base + (uint32_t)y * s->pitch + (uint32_t)x * 4u, ok);
}

/* k: the channel (0 blue, 1 green, 2 red, 3 alpha) */
static float sim3d_factor(uint32_t factor, unsigned k, const float *src, const float *constant, bool *ok)
{
    static const unsigned order[4] = {2, 1, 0, 3}; /* the constant's dwords are red, green, blue, alpha */
    switch (factor)
    {
    case 0x01: return 1.0f;
    case 0x03: return src[3];
    case 0x07: return constant[order[k]];
    case 0x08: return constant[3];
    case 0x11: return 0.0f;
    case 0x12: return 1.0f - src[k];
    case 0x13: return 1.0f - src[3];
    case 0x18: return 1.0f - constant[3];
    default: *ok = false; return 0.0f;
    }
}

typedef struct
{
    const uint32_t *line;
    int32_t at;
} line_ctx_t;

static uint32_t line_texel(const void *context, int32_t d)
{
    const line_ctx_t *c = context;
    return c->line[c->at + d];
}

/* An execution unit of Ironlake for the pixel shaders (tools/eu_programs.py): it runs the
   program's words as the hardware would, for the instructions the programs use (align1,
   direct registers; mov, add, mul, line, mac; SEND to the sampler and the render target),
   16 pixels per thread, so the programs themselves are tested, not a copy of what they mean.
   An instruction or field it does not know fails the primitive. */
typedef struct
{
    uint8_t grf[128 * 32], mrf[16 * 32];
    double acc[16];
    uint32_t most_grf;            /* the highest general register the program touched */
    int32_t px[16], py[16];       /* the pixels of the thread */
    bool live[16];                /* inside the rectangle and the drawing rectangle */
    float out[16][4];             /* what the render target write got: b g r a */
    bool wrote;
} sim_eu_t;

static uint32_t eu_bits(const uint32_t *in, unsigned hi, unsigned lo)
{
    uint32_t value = 0;
    for (unsigned b = hi + 1; b-- > lo;)
        value = value << 1 | (in[b / 32] >> (b % 32) & 1u);
    return value;
}

static unsigned eu_size(uint32_t type)
{
    return type == 7 || type <= 1 ? 4 : type <= 3 ? 2 : 1;
}

static uint8_t *eu_byte(sim_eu_t *eu, uint32_t file, uint32_t offset, unsigned size, bool *ok)
{
    if (file == 1 && offset + size <= sizeof(eu->grf))
    {
        eu->most_grf = offset / 32u > eu->most_grf ? offset / 32u : eu->most_grf;
        return eu->grf + offset;
    }
    if (file == 2 && offset + size <= sizeof(eu->mrf))
        return eu->mrf + offset;
    *ok = false;
    return eu->grf;
}

static double eu_load(const uint8_t *at, uint32_t type)
{
    switch (type)
    {
    case 0: { uint32_t v; memcpy(&v, at, 4); return v; }
    case 1: { int32_t v; memcpy(&v, at, 4); return v; }
    case 2: { uint16_t v; memcpy(&v, at, 2); return v; }
    case 3: { int16_t v; memcpy(&v, at, 2); return v; }
    case 4: return *at;
    case 5: return (int8_t)*at;
    default: { float v; memcpy(&v, at, 4); return v; }
    }
}

static void eu_store(uint8_t *at, uint32_t type, double value)
{
    switch (type)
    {
    case 0: case 1: { int64_t i = (int64_t)value; uint32_t v = (uint32_t)i; memcpy(at, &v, 4); break; }
    case 2: case 3: { int64_t i = (int64_t)value; uint16_t v = (uint16_t)i; memcpy(at, &v, 2); break; }
    case 4: case 5: *at = (uint8_t)(int64_t)value; break;
    default: { float v = (float)value; memcpy(at, &v, 4); }
    }
}

/* Source n (0 or 1) of channel i */
static double eu_source(sim_eu_t *eu, const uint32_t *in, unsigned n, unsigned i, unsigned shift, bool *ok)
{
    uint32_t file = n ? eu_bits(in, 43, 42) : eu_bits(in, 38, 37), type = n ? eu_bits(in, 46, 44) : eu_bits(in, 41, 39);
    if (file == 3)
    {
        if (!n)
            *ok = false; /* the programs keep immediates in source 1 */
        if (type == 6) /* V: eight signed nibbles */
        {
            int32_t nibble = (int32_t)(in[3] >> (4 * (i % 8u)) & 0xFu);
            return nibble >= 8 ? nibble - 16 : nibble;
        }
        if (type == 7)
            return sim_float(in[3]);
        return type == 1 ? (double)(int32_t)in[3] : (double)in[3];
    }
    unsigned base = n ? 96 : 64;
    if (eu_bits(in, base + 15, base + 15))
        *ok = false; /* indirect */
    uint32_t sub = eu_bits(in, base + 4, base), nr = eu_bits(in, base + 12, base + 5);
    uint32_t hs = eu_bits(in, base + 17, base + 16), w = eu_bits(in, base + 20, base + 18), vs = eu_bits(in, base + 24, base + 21);
    unsigned size = eu_size(type), width = 1u << w, hstride = hs ? 1u << (hs - 1u) : 0, vstride = vs ? 1u << (vs - 1u) : 0;
    uint32_t offset = nr * 32u + sub + (shift + (i / width) * vstride + (i % width) * hstride) * size;
    double value = eu_load(eu_byte(eu, file, offset, size, ok), type);
    if (eu_bits(in, base + 13, base + 13))
        value = fabs(value);
    if (eu_bits(in, base + 14, base + 14))
        value = -value;
    return value;
}

static void eu_dest(sim_eu_t *eu, const uint32_t *in, unsigned i, bool compressed, double value, bool *ok)
{
    uint32_t file = eu_bits(in, 33, 32), type = eu_bits(in, 36, 34);
    if (file == 0)
        return; /* null */
    if (eu_bits(in, 63, 63))
        *ok = false;
    uint32_t sub = eu_bits(in, 52, 48), nr = eu_bits(in, 60, 53), hs = eu_bits(in, 62, 61);
    unsigned size = eu_size(type), hstride = hs ? 1u << (hs - 1u) : 1u, element = i;
    if (file == 2 && (nr & 0x80u))
    {
        nr &= 0x7Fu; /* COMPR4: the second half four registers on */
        if (compressed && i >= 8)
        {
            nr += 4;
            element = i - 8;
        }
    }
    if (type == 7)
        value = (float)value;
    eu_store(eu_byte(eu, file, nr * 32u + sub + element * hstride * size, size, ok), type, value);
}

static void sim3d_sample(const uint32_t *wm, uint32_t binding, uint32_t index, float u, float t, float c[4], bool *ok)
{
    uint32_t *sampler = sim3d_at(p3.general + (wm[4] & ~0x1Fu) + index * 16u, ok);
    uint32_t filter = sampler[0] >> 14 & 7u;
    uint32_t *table = sim3d_at(p3.surface + p3.table, ok);
    sim_surface_t texture;
    if (!*ok || filter != (sampler[0] >> 17 & 7u) || filter > 1u || (sampler[1] & 0x1FFu) != (2u | 2u << 3 | 2u << 6) ||
        !sim3d_surface(table[binding], &texture))
    {
        *ok = false;
        return;
    }
    float fx = u * (float)texture.width, fy = t * (float)texture.height;
    if (filter == 0)
    {
        uint32_t p = sim3d_texel(&texture, (int32_t)floorf(fx), (int32_t)floorf(fy), ok);
        for (unsigned k = 0; k < 4; ++k)
            c[k] = (float)(p >> (8 * k) & 0xFFu) / 255.0f;
        return;
    }
    float gx = fx - 0.5f - (sim3d_coarse ? 1.0f / 64.0f : 0.0f), gy = fy - 0.5f - (sim3d_coarse ? 1.0f / 64.0f : 0.0f);
    int32_t ix = (int32_t)floorf(gx), iy = (int32_t)floorf(gy);
    float ax = gx - (float)ix, ay = gy - (float)iy;
    uint32_t q[4] = {sim3d_texel(&texture, ix, iy, ok), sim3d_texel(&texture, ix + 1, iy, ok),
                     sim3d_texel(&texture, ix, iy + 1, ok), sim3d_texel(&texture, ix + 1, iy + 1, ok)};
    for (unsigned k = 0; k < 4; ++k)
    {
        float a = (float)(q[0] >> (8 * k) & 0xFFu), b = (float)(q[1] >> (8 * k) & 0xFFu);
        float d = (float)(q[2] >> (8 * k) & 0xFFu), e = (float)(q[3] >> (8 * k) & 0xFFu);
        c[k] = ((a * (1 - ax) + b * ax) * (1 - ay) + (d * (1 - ax) + e * ax) * ay) / 255.0f;
    }
}

static uint32_t sim3d_eu_instructions;

/* SEND: the sampler or the render target; true at the end of the thread */
static bool eu_send(sim_eu_t *eu, const uint32_t *in, const uint32_t *wm, bool *ok)
{
    uint32_t sfid = eu_bits(in, 95, 92), desc = in[3], base = eu_bits(in, 27, 24);
    uint32_t mlen = desc >> 25 & 0xFu, rlen = desc >> 20 & 0x1Fu, function = desc & 0x7FFFFu;
    bool eot = desc >> 31 & 1u;
    if (eot != (eu_bits(in, 90, 90) != 0) || !(desc >> 19 & 1u) || eu_bits(in, 38, 37) != 1 || eu_bits(in, 76, 69) != 0)
    {
        *ok = false; /* the programs send with a header from g0 */
        return true;
    }
    memcpy(eu->mrf + base * 32u, eu->grf, 32); /* the implied move of g0 */
    if (sfid == 2)
    {
        if (eot || mlen != 5 || rlen != 8 || (function >> 12 & 0xFu) != 0 || (function >> 16 & 3u) != 2 ||
            eu_bits(in, 33, 32) != 1)
        {
            *ok = false;
            return true;
        }
        uint32_t dst = eu_bits(in, 60, 53);
        for (unsigned i = 0; i < 16; ++i)
        {
            float u, t, c[4] = {0, 0, 0, 0};
            memcpy(&u, eu->mrf + (base + 1u) * 32u + i * 4u, 4);
            memcpy(&t, eu->mrf + (base + 3u) * 32u + i * 4u, 4);
            if (eu->live[i])
                sim3d_sample(wm, function & 0xFFu, function >> 8 & 0xFu, u, t, c, ok);
            static const unsigned order[4] = {2, 1, 0, 3}; /* red, green, blue, alpha back */
            for (unsigned k = 0; k < 4; ++k)
                memcpy(eu_byte(eu, 1, (dst + 2u * k) * 32u + i * 4u, 4, ok), &c[order[k]], 4);
        }
        return false;
    }
    if (sfid == 5)
    {
        if (!eot || mlen != 10 || rlen || (function >> 12 & 7u) != 4 || (function >> 8 & 7u) != 0 ||
            (function & 0xFFu) != 0 || memcmp(eu->mrf + (base + 1u) * 32u, eu->grf + 32, 32))
        {
            *ok = false; /* a SIMD16 write of entry 0 with g1 as the header's second register */
            return true;
        }
        /* red, green, blue, alpha of pixels 0..7 in four registers, then those of 8..15 */
        for (unsigned i = 0; i < 16; ++i)
        {
            static const unsigned order[4] = {2, 1, 0, 3};
            for (unsigned k = 0; k < 4; ++k)
                memcpy(&eu->out[i][order[k]], eu->mrf + (base + 2u + (i >= 8 ? 4u : 0u) + k) * 32u + (i % 8u) * 4u, 4);
        }
        eu->wrote = true;
        return true;
    }
    *ok = false;
    return true;
}

/* Runs the program at address for one thread; false when it did something unknown */
static bool sim3d_run(sim_eu_t *eu, uint32_t address, const uint32_t *wm)
{
    bool ok = true;
    for (unsigned count = 0; count < 4096u && ok; ++count, address += 16u)
    {
        const uint32_t *in = sim3d_at(address, &ok);
        if (!ok)
            return false;
        ++sim3d_eu_instructions;
        uint32_t opcode = in[0] & 0x7Fu, size = 1u << eu_bits(in, 23, 21), compression = eu_bits(in, 13, 12);
        if (eu_bits(in, 8, 8) || eu_bits(in, 19, 16) || (eu_bits(in, 31, 31) && (opcode == 0x31 || eu_bits(in, 36, 34) != 7)) ||
            size > 16u || (opcode != 0x31 && eu_bits(in, 27, 24)))
            return false; /* align16, predicates, conditions: not in the programs; saturation of floats only */
        bool saturate = eu_bits(in, 31, 31) != 0;
        bool compressed = compression == 2;
        if (compressed != (size == 16u && (eu_bits(in, 36, 34) == 7 || eu_bits(in, 33, 32) == 0)) && opcode != 0x31)
            return false; /* 16 floats take two registers: compressed, as the hardware wants */
        if (opcode == 0x31)
        {
            if (eu_send(eu, in, wm, &ok))
                return ok && eu->wrote;
            continue;
        }
        double results[16];
        for (unsigned i = 0; i < size; ++i)
        {
            double a = eu_source(eu, in, 0, i, 0, &ok), b = 0;
            if (opcode != 0x01)
                b = eu_source(eu, in, 1, i, 0, &ok);
            switch (opcode)
            {
            case 0x01: results[i] = a; break;
            case 0x40: results[i] = (eu_bits(in, 36, 34) == 7) ? (double)((float)a + (float)b) : a + b; break;
            case 0x41: results[i] = (double)((float)a * (float)b); break;
            case 0x59: /* line: src0.0 * src1 + src0.3 */
                results[i] = (double)((float)a * (float)b + (float)eu_source(eu, in, 0, i, 3, &ok));
                eu->acc[i] = results[i];
                break;
            case 0x48: /* mac: the accumulator plus src0 * src1 */
                results[i] = (double)((float)eu->acc[i] + (float)a * (float)b);
                eu->acc[i] = results[i];
                break;
            default: return false;
            }
        }
        for (unsigned i = 0; i < size; ++i)
            eu_dest(eu, in, i, compressed, saturate ? (results[i] < 0 ? 0 : results[i] > 1 ? 1 : results[i]) : results[i], &ok);
    }
    return false;
}

static bool sim3d_primitive(const uint32_t *cmd)
{
    if (!p3.selected || !p3.based || !p3.depth || !p3.elements || !p3.urb_after_pointers || !p3.drawing ||
        !p3.vertices || cmd[1] != 3u || cmd[3] != 1u)
        return false;
    bool ok = true;
    /* the SF program is where its state points; the WM's runs below */
    uint32_t *sf = sim3d_at(p3.general + p3.sf, &ok), *wm = sim3d_at(p3.general + p3.wm, &ok);
    uint32_t *cc = sim3d_at(p3.general + p3.cc, &ok);
    if (!ok || !sim3d_program_is(p3.instruction + (sf[0] & ~0x3Fu), gpu_sf_program, sizeof(gpu_sf_program) / 4u) ||
        (wm[4] >> 2 & 7u) != 1u || !(wm[5] & 1u << 19) || !(wm[5] & 1u << 1))
        return false;
    uint32_t *table = sim3d_at(p3.surface + p3.table, &ok);
    sim_surface_t target;
    if (!ok || !sim3d_surface(table[0], &target))
        return false;
    /* the three vertices: bottom right, bottom left, top left */
    uint32_t first = p3.vb_start + cmd[2] * p3.vb_pitch;
    if (first + 3u * p3.vb_pitch - 1u > p3.vb_end)
        return false;
    uint32_t *v = sim3d_at(first, &ok);
    if (!ok || v[3] >> 16 != v[0] >> 16 || (v[6] & 0xFFFFu) != (v[3] & 0xFFFFu) || v[4] != v[7] || v[2] != v[5])
        return false;
    int32_t x0 = (int16_t)(v[6] & 0xFFFFu), y0 = (int16_t)(v[6] >> 16), x1 = (int16_t)(v[0] & 0xFFFFu),
            y1 = (int16_t)(v[0] >> 16);
    float u0 = sim_float(v[7]), v0 = sim_float(v[8]), u1 = sim_float(v[1]), v1 = sim_float(v[2]);
    bool blend = cc[3] & 1u << 12;
    uint32_t src_factor = cc[6] >> 24 & 0x1Fu, dst_factor = cc[6] >> 19 & 0x1Fu;
    float constant[4];
    for (unsigned k = 0; k < 4; ++k)
        constant[k] = sim_float(p3.constant[k]);
    /* the planes of u and v as the SF program gives them: the change along x and y, the value
       at the first pixel's centre; the payload's origin is the rectangle's corner */
    float cx_u = (u1 - u0) / (float)(x1 - x0), cy_v = (v1 - v0) / (float)(y1 - y0);
    float plane[8] = {cx_u, 0, 0, u0 + cx_u * 0.5f, 0, cy_v, 0, v0 + cy_v * 0.5f};
    int32_t left = x0 < 0 ? 0 : x0, top = y0 < 0 ? 0 : y0;
    int32_t right = x1 < (int32_t)p3.clip_w ? x1 : (int32_t)p3.clip_w, bottom = y1 < (int32_t)p3.clip_h ? y1 : (int32_t)p3.clip_h;
    right = right < (int32_t)target.width ? right : (int32_t)target.width;
    bottom = bottom < (int32_t)target.height ? bottom : (int32_t)target.height;
    uint32_t program = p3.instruction + (wm[0] & ~0x3Fu), registers = ((wm[0] >> 1 & 7u) + 1u) * 16u;
    static sim_eu_t eu;
    /* threads of four 2x2 subspans, along each pair of rows */
    for (int32_t sy = top & ~1; sy < bottom; sy += 2)
        for (int32_t sx = left & ~1; sx < right; sx += 8)
        {
            memset(&eu, 0, sizeof(eu));
            float origin[2] = {(float)x0, (float)y0};
            memcpy(eu.grf + 32, origin, 8);
            memcpy(eu.grf + 96, plane, 32);
            bool any = false;
            for (unsigned s = 0; s < 4; ++s)
            {
                uint16_t corner[2] = {(uint16_t)(sx + 2 * (int32_t)s), (uint16_t)sy};
                memcpy(eu.grf + 32 + 8 + 4 * s, corner, 4);
                for (unsigned j = 0; j < 4; ++j)
                {
                    unsigned i = s * 4u + j;
                    eu.px[i] = sx + 2 * (int32_t)s + (int32_t)(j & 1u);
                    eu.py[i] = sy + (int32_t)(j >> 1);
                    eu.live[i] = eu.px[i] >= left && eu.px[i] < right && eu.py[i] >= top && eu.py[i] < bottom;
                    any |= eu.live[i];
                }
            }
            if (!any)
                continue;
            if (!sim3d_run(&eu, program, wm) || eu.most_grf >= registers)
                return false;
            for (unsigned i = 0; i < 16; ++i)
            {
                if (!eu.live[i])
                    continue;
                uint32_t *pixel = sim3d_at(target.base + (uint32_t)eu.py[i] * target.pitch + (uint32_t)eu.px[i] * 4u, &ok);
                if (!ok)
                    return false;
                const float *c = eu.out[i];
                uint32_t out = 0;
                for (unsigned k = 0; k < 4; ++k)
                {
                    float value = c[k];
                    if (blend)
                    {
                        float d = (float)(*pixel >> (8 * k) & 0xFFu) / 255.0f;
                        value = c[k] * sim3d_factor(src_factor, k, c, constant, &ok) +
                                d * sim3d_factor(dst_factor, k, c, constant, &ok);
                        if (sim3d_wrong || (sim3d_wrong_tint && src_factor == 0x07))
                            value = d;
                    }
                    value = value < 0 ? 0 : value > 1 ? 1 : value;
                    if (target.keep >> k & 1u)
                        value = (float)(*pixel >> (8 * k) & 0xFFu) / 255.0f; /* not written */
                    out |= (uint32_t)lroundf(value * 255.0f) << (8 * k);
                }
                *pixel = out;
            }
        }
    ++sim3d_primitives;
    return ok;
}

/* Lengths of the 3D commands the kernel may use */
static uint32_t sim3d_length(uint32_t header)
{
    switch (header & 0xFFFF0000u)
    {
    case 0x69040000u: return 1; /* PIPELINE_SELECT */
    case 0x61010000u: return 8; /* STATE_BASE_ADDRESS (Gen5) */
    case 0x61020000u: return 2; /* STATE_SIP */
    case 0x79050000u: return 6; /* DEPTH_BUFFER */
    case 0x79100000u: return 2; /* CLEAR_PARAMS */
    case 0x79000000u: return 4; /* DRAWING_RECTANGLE */
    case 0x78090000u: return 7; /* VERTEX_ELEMENTS: three */
    case 0x78080000u: return 5; /* VERTEX_BUFFERS: one */
    case 0x78000000u: return 7; /* PIPELINED_POINTERS */
    case 0x60000000u: return 3; /* URB_FENCE */
    case 0x60010000u: return 2; /* CS_URB_STATE */
    case 0x79010000u: return 5; /* BLEND_CONSTANT_COLOR */
    case 0x78010000u: return 6; /* BINDING_TABLE_POINTERS (Gen5) */
    case 0x7B000000u: return 6; /* 3DPRIMITIVE */
    default: return 0;
    }
}

static bool sim3d_batch(uint32_t at)
{
    ++sim3d_batches;
    memset(&p3, 0, sizeof(p3));
    if (at % 8u)
        return false;
    for (unsigned guard = 0; guard < 100000u; ++guard)
    {
        bool ok = true;
        uint32_t *cmd = sim3d_at(at, &ok);
        if (!ok)
            return false;
        uint32_t dw = cmd[0];
        if (dw == (0x0Au << 23))
            return at % 8u == 4u; /* the end on a whole qword */
        if (dw == MI_NOOP)
        {
            at += 4u;
            continue;
        }
        if (dw >> 29 == 0 && (dw >> 23 & 0x3Fu) == 0x04u)
        {
            ++sim3d_flushes;
            at += 4u;
            continue;
        }
        uint32_t length = sim3d_length(dw);
        if (dw >> 29 != 3u || !length || (length > 1u && (dw & 0xFFu) + 2u != length))
            return false;
        switch (dw & 0xFFFF0000u)
        {
        case 0x69040000u:
            p3.selected = (dw & 3u) == 0;
            break;
        case 0x61010000u:
            if (!(cmd[1] & cmd[2] & cmd[4] & 1u) || cmd[5] != 1u || cmd[7] != 1u)
                return false;
            p3.general = cmd[1] & ~0xFFFu;
            p3.surface = cmd[2] & ~0xFFFu;
            p3.instruction = cmd[4] & ~0xFFFu;
            p3.based = true;
            break;
        case 0x79050000u:
            p3.depth = cmd[1] >> 29 == 7u;
            break;
        case 0x79000000u:
            if (cmd[1] || cmd[3])
                return false;
            p3.clip_w = (cmd[2] & 0xFFFFu) + 1u;
            p3.clip_h = (cmd[2] >> 16) + 1u;
            p3.drawing = true;
            break;
        case 0x78090000u:
            p3.elements = cmd[3] == (1u << 26 | 0xF6u << 16) && cmd[5] == (1u << 26 | 0x85u << 16 | 4u);
            break;
        case 0x78080000u:
            p3.vb_pitch = cmd[1] & 0x7FFu;
            p3.vb_start = cmd[2];
            p3.vb_end = cmd[3];
            p3.vertices = p3.vb_pitch == 12u && p3.vb_end > p3.vb_start;
            break;
        case 0x78000000u:
            if (cmd[2] || cmd[3])
                return false; /* GS and clipper off */
            p3.vs = cmd[1];
            p3.sf = cmd[4];
            p3.wm = cmd[5];
            p3.cc = cmd[6];
            p3.urb_after_pointers = false;
            break;
        case 0x60000000u:
            if (at % 64u > 52u)
                return false; /* crosses a cache line */
            p3.urb_after_pointers = true;
            break;
        case 0x79010000u:
            for (unsigned k = 0; k < 4; ++k)
                p3.constant[k] = cmd[1 + k];
            break;
        case 0x78010000u:
            p3.table = cmd[5];
            break;
        case 0x7B000000u:
            if ((dw >> 10 & 0x1Fu) != 0x0Fu || !sim3d_primitive(cmd))
                return false;
            break;
        default:
            break;
        }
        at += length * 4u;
    }
    return false;
}

static uint64_t rcs_cycles(void *context)
{
    (void)context;
    return sim_clock += 1000u; /* a microsecond a look */
}

static accel_ops_t rcs_ops = {.read = rcs_read, .write = rcs_write, .cycles = rcs_cycles, .cycles_per_ms = 1000000u,
                              .area = sim_area, .area_gtt = SIM_GTT, .low = SIM_GTT,
                              .high = SIM_GTT + ACCEL_AREA_BYTES};

static void rcs_reset(void)
{
    memset(sim_regs, 0, sizeof(sim_regs));
    memset(sim_area, 0xEE, sizeof(sim_area));
    sim_rstdbyctl = RCX_SW_EXIT; /* as the firmware leaves it: out of standby */
    sim_context = 0;
    sim_hang = sim_ignore_start = sim_shift_copy = sim_busy = sim_reset_stuck = false;
    sim_gdsr = sim_render_resets = sim_media_resets = 0;
    sim_bad = sim_commands = sim_noops = 0;
    sim3d_primitives = sim3d_flushes = sim3d_batches = 0;
    sim3d_wrong = sim3d_coarse = sim3d_wrong_tint = false;
}


static void test_accel(void)
{
    static accel_t accel;
    uint32_t out[8];
    /* the encodings of i915 and the PRM */
    check(XY_COLOR_BLT == 0x54300004u && XY_SRC_COPY_BLT == 0x54F00006u && MI_STORE_DWORD_INDEX == 0x10800001u &&
              MI_FLUSH == 0x02000000u && MI_USER_INTERRUPT == 0x01000000u,
          "accel: command headers as i915 encodes them");
    uint32_t n = accel_copy(&rcs_ops, out, SIM_GTT + 0x10000u, 2048, 3, 4, 10, 20, SIM_GTT + 0x110000u, 2048, 5, 6);
    check(n == 8 && out[1] == (0x03CC0000u | 2048u) && out[2] == (4u << 16 | 3u) && out[3] == (24u << 16 | 13u) &&
              out[4] == SIM_GTT + 0x10000u && out[5] == (6u << 16 | 5u) && out[6] == 2048u && out[7] == SIM_GTT + 0x110000u,
          "accel: a copy's dwords");
    n = accel_fill(&rcs_ops, out, SIM_GTT + 0x10000u, 2048, 0, 0, 512, 512, 0xFF00FF00u);
    check(n == 6 && out[1] == (0x03F00000u | 2048u) && out[3] == (512u << 16 | 512u) && out[5] == 0xFF00FF00u,
          "accel: a fill's dwords");
    /* the range: nothing outside [low, high), nothing wider than the pitch, no wrapping */
    check(!accel_fill(&rcs_ops, out, SIM_GTT - 4096u, 2048, 0, 0, 1, 1, 0), "accel: no fill below the range");
    check(!accel_fill(&rcs_ops, out, SIM_GTT + ACCEL_AREA_BYTES - 2048u, 2048, 0, 0, 512, 2, 0),
          "accel: no fill past the range");
    check(accel_fill(&rcs_ops, out, SIM_GTT + ACCEL_AREA_BYTES - 2048u, 2048, 0, 0, 512, 1, 0) == 6,
          "accel: a fill that ends at the range's end");
    check(!accel_fill(&rcs_ops, out, SIM_GTT, 2048, 500, 0, 13, 1, 0), "accel: no row wider than the pitch");
    check(!accel_copy(&rcs_ops, out, SIM_GTT, 2048, 0, 0, 0xFFFFFFFFu, 0xFFFFFFFFu, SIM_GTT, 2048, 0, 0) &&
              !accel_fill(&rcs_ops, out, SIM_GTT, 2048, 0xFFFFFFF0u, 0, 32, 1, 0) &&
              !accel_fill(&rcs_ops, out, SIM_GTT, 0, 0, 0, 1, 1, 0) && !accel_fill(&rcs_ops, out, SIM_GTT, 2050, 0, 0, 1, 1, 0),
          "accel: huge sizes, coordinates and bad pitches are refused");
    check(!accel_copy(&rcs_ops, out, SIM_GTT, 2048, 0, 0, 4, 4, 0x1000u, 2048, 0, 0),
          "accel: no copy from outside the range");

    /* start, self-test */
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && accel.ready && accel_done(&accel) == 1u,
          "accel: the ring starts and seqno 1 comes back");
    check(rcs_reg(RCS_HWS_PGA) == SIM_GTT + ACCEL_HWS_OFFSET && rcs_reg(RCS_START) == SIM_GTT &&
              rcs_reg(RCS_CTL) == (0x3000u | RING_VALID) && !(rcs_reg(RCS_MI_MODE) & MI_MODE_STOP_RING),
          "accel: status page, ring start, 16 KiB ring, STOP_RING cleared");
    check(accel_self_test(&accel) == ACCEL_OK && accel.copy_mbps > 0 && !sim_bad, "accel: the self-test passes");
    /* many submissions: the ring wraps (MI_NOOP to its end) and every seqno comes */
    bool all = true;
    uint32_t list[40 * 8];
    for (int round = 0; round < 300 && all; ++round)
    {
        uint32_t count = 0;
        for (int k = 0; k < 1 + round % 40; ++k)
            count += accel_fill(&rcs_ops, list + count, SIM_GTT + ACCEL_SCRATCH_OFFSET, ACCEL_SQUARE_PITCH, (uint32_t)k, 0, 1, 1,
                                (uint32_t)round);
        uint32_t seqno = accel_submit(&accel, list, count);
        all = seqno && accel_wait(&accel, seqno, 10) == ACCEL_OK;
    }
    check(all && sim_noops > 0 && !sim_bad && accel.seqno == 303u, "accel: 300 submissions wrap the ring and all finish");
    /* a ring that runs full stays full until the head moves */
    accel_t full = {.ops = &rcs_ops, .tail = 0, .ready = true};
    static uint32_t big[1200];
    check(!accel_ring_put(&full, 0, big, ACCEL_RING_BYTES / 4u), "accel: nothing larger than the ring");
    full.tail = 8192u;
    check(accel_ring_put(&full, 0, big, 1000) && full.tail == 12192u, "accel: room up to the reserve before the head");
    check(!accel_ring_put(&full, 0, big, 1100), "accel: no more room before the head");
    full.tail = 4096u;
    check(!accel_ring_put(&full, 4096u + 32u, big, 2), "accel: a head just ahead of the tail leaves no room");
    full.tail = ACCEL_RING_BYTES - 8u;
    check(accel_ring_put(&full, 8192u, big, 4) && full.tail == 16u, "accel: a put that crosses the end starts again at 0");

    /* a copy that reads the wrong pixels fails the self-test */
    rcs_reset();
    sim_shift_copy = true;
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && accel_self_test(&accel) == ACCEL_WRONG && !accel.ready &&
              accel.hang[2] != accel.hang[3],
          "accel: wrong pixels read back fail the self-test and stop the ring");
    /* a hanging engine: the wait times out, the registers are kept, the ring stops */
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK, "accel: starts again");
    sim_hang = true;
    uint32_t seqno = accel_submit(&accel, 0, 0);
    uint64_t before = sim_clock;
    check(seqno && accel_wait(&accel, seqno, 20) == ACCEL_TIMEOUT && !accel.ready && accel.error == ACCEL_TIMEOUT &&
              accel.hang[2] == (0x3000u | RING_VALID) && rcs_reg(RCS_CTL) == 0 && sim_clock - before >= 20000000u && sim_clock - before < 30000000u,
          "accel: a hang times out after 20 ms and stops the ring");
    check(accel_submit(&accel, 0, 0) == 0 && accel_wait(&accel, 1, 1) == ACCEL_TIMEOUT, "accel: nothing more after a hang");
    /* an unknown command hangs the engine as well */
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK, "accel: starts for an unknown command");
    uint32_t odd[2] = {0x7FFFFFFFu, 0};
    seqno = accel_submit(&accel, odd, 2);
    check(accel_wait(&accel, seqno, 5) == ACCEL_TIMEOUT && sim_bad == 1, "accel: an unknown command never finishes");
    /* RC6: the switch to the render context, the power context, sleeping, waking */
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && accel_rc6_start(&accel) == ACCEL_OK && accel.rc6 && !sim_bad,
          "rc6: the engine switches to the render context and RC6 goes on");
    check(sim_context == ((SIM_GTT + ACCEL_RC6_RENDER_OFFSET) | MI_MM_SPACE_GTT | MI_SAVE_EXT_STATE_EN |
                          MI_RESTORE_EXT_STATE_EN | MI_RESTORE_INHIBIT) &&
              rcs_reg(RCS_PWRCTXA) == ((SIM_GTT + ACCEL_RC6_POWER_OFFSET) | PWRCTX_EN) && !(sim_rstdbyctl & RCX_SW_EXIT),
          "rc6: render context in the area, power context set, software exit cleared");
    check(sim_area[ACCEL_RC6_POWER_OFFSET] == 0 && sim_area[ACCEL_RC6_RENDER_OFFSET + ACCEL_RC6_BYTES - 1u] == 0 &&
              ACCEL_RC6_POWER_OFFSET + ACCEL_RC6_BYTES <= ACCEL_SCRATCH_OFFSET &&
              ACCEL_RC6_RENDER_OFFSET >= ACCEL_HWS_OFFSET + 4096u,
          "rc6: both contexts zeroed, between the status page and the scratch squares");
    check(accel_rc6_asleep(&accel), "rc6: the idle engine sleeps");
    uint32_t fill[ACCEL_FILL_DWORDS];
    uint32_t fn = accel_fill(&rcs_ops, fill, SIM_GTT + ACCEL_SCRATCH_OFFSET, ACCEL_SQUARE_PITCH, 0, 0, 4, 4, 0xFF123456u);
    seqno = accel_submit(&accel, fill, fn);
    check(seqno && accel_wait(&accel, seqno, 10) == ACCEL_OK, "rc6: work still runs with RC6 on");
    accel_rc6_stop(&accel);
    check(!accel.rc6 && rcs_reg(RCS_PWRCTXA) == 0 && !accel_rc6_asleep(&accel) && !(sim_rstdbyctl & RCX_SW_EXIT) &&
              (rcs_reg(RSTDBYCTL) & RSX_STATUS_MASK) == RSX_STATUS_ON,
          "rc6: off again, no power context, awake");
    check(accel_rc6_start(&accel) == ACCEL_OK && accel.rc6, "rc6: on again");
    accel_stop(&accel);
    check(!accel.rc6 && rcs_reg(RCS_PWRCTXA) == 0 && rcs_reg(RCS_CTL) == 0, "rc6: stopping the ring takes RC6 away first");
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK, "rc6: starts for a hang");
    sim_hang = true;
    check(accel_rc6_start(&accel) == ACCEL_TIMEOUT && !accel.rc6 && !accel.ready && rcs_reg(RCS_PWRCTXA) == 0,
          "rc6: a switch that hangs leaves RC6 off and the ring stopped");
    check(accel_rc6_start(&accel) == ACCEL_NO_RING, "rc6: no RC6 without a ring");

    /* a ring the registers do not take, an engine that does not stop */
    rcs_reset();
    sim_ignore_start = true;
    check(accel_start(&accel, &rcs_ops) == ACCEL_NO_RING && !accel.ready && rcs_reg(RCS_CTL) == 0,
          "accel: a ring the registers do not take is refused");
    rcs_reset();
    sim_busy = true;
    check(accel_start(&accel, &rcs_ops) == ACCEL_NOT_IDLE && !accel.ready && !(rcs_reg(RCS_MI_MODE) & MI_MODE_STOP_RING),
          "accel: an engine that does not stop is left alone");

    /* G8: recovery. A batch that jumps to itself never ends; the engine stays busy, so the
       ring cannot simply start again: the render domain's reset (GDSR) stops it first */
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && accel_self_test(&accel) == ACCEL_OK, "recover: the GPU works");
    uint32_t spin_at = SIM_GTT + ACCEL_SCRATCH_OFFSET;
    memcpy(sim_area + ACCEL_SCRATCH_OFFSET, (uint32_t[2]){MI_BATCH_BUFFER_START, spin_at}, 8);
    seqno = accel_submit(&accel, (uint32_t[2]){MI_BATCH_BUFFER_START, spin_at}, 2);
    check(seqno && accel_wait(&accel, seqno, 50) == ACCEL_TIMEOUT && !accel.ready, "recover: the spinning batch hangs");
    sim_busy = true; /* as a real engine in a loop */
    check(accel_start(&accel, &rcs_ops) == ACCEL_NOT_IDLE, "recover: a busy engine does not start again by itself");
    check(accel_recover(&accel, &rcs_ops) == ACCEL_OK && accel.ready && sim_render_resets == 1 && sim_media_resets == 1 &&
              sim_gdsr == 0,
          "recover: render and media reset, GDSR cleared, the ring starts");
    check(accel_self_test(&accel) == ACCEL_OK, "recover: the self-test passes after the reset");
    uint32_t fill2[ACCEL_FILL_DWORDS];
    uint32_t fn2 = accel_fill(&rcs_ops, fill2, SIM_GTT + ACCEL_SCRATCH_OFFSET, ACCEL_SQUARE_PITCH, 0, 0, 8, 8, 0xFF00FF00u);
    seqno = accel_submit(&accel, fill2, fn2);
    check(seqno && accel_wait(&accel, seqno, 10) == ACCEL_OK, "recover: work runs again");
    rcs_reset();
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && accel_rc6_start(&accel) == ACCEL_OK, "recover: with RC6 on");
    sim_reset_stuck = true;
    sim_busy = true;
    check(accel_recover(&accel, &rcs_ops) == ACCEL_NO_RESET && !accel.ready && !accel.rc6 && accel.error == ACCEL_NO_RESET &&
              sim_gdsr == 0 && rcs_reg(RCS_PWRCTXA) == 0,
          "recover: a reset that does not end is given up, RC6 off, GDSR cleared");
}

static void test_recover_policy(void)
{
    gpu_recover_t r = {0};
    check(gpu_recover_hang(&r, 1000) && r.waiting && r.due == 3000 && !gpu_recover_due(&r, 2999) && gpu_recover_due(&r, 3000),
          "recover policy: a hang schedules an attempt 2 s later");
    check(gpu_recover_hang(&r, 1500) && r.due == 3000 && r.hangs == 2, "recover policy: a second hang while waiting changes nothing");
    check(gpu_recover_result(&r, false, 3000) && r.waiting && r.due == 13000 && r.attempts == 1,
          "recover policy: a failed attempt waits 10 s");
    check(gpu_recover_result(&r, true, 13000) && !r.waiting && r.back == 1 && !gpu_recover_due(&r, 99999),
          "recover policy: an attempt that works ends the waiting");
    check(gpu_recover_hang(&r, 20000) && r.due == 80000, "recover policy: the next hang waits 60 s (the third attempt)");
    check(!gpu_recover_result(&r, false, 80000) && r.given_up && !r.waiting && !gpu_recover_due(&r, 0xFFFFFFFFu),
          "recover policy: after three attempts it gives up");
    check(!gpu_recover_hang(&r, 90000) && r.hangs == 4, "recover policy: no attempt after giving up");
    gpu_recover_t wrap = {0};
    check(gpu_recover_hang(&wrap, 0xFFFFFC00u) && !gpu_recover_due(&wrap, 0xFFFFFFFFu) && gpu_recover_due(&wrap, 0x00000400u),
          "recover policy: the clock may wrap");
}

/* NAKs the next transfers, like a DDC that misses now and then; pauses counts the waits */
static unsigned misses, pauses;
/* Pipe B's chip: pipe and transcoder states follow their enables, FDI's receiver locks to the
   patterns (unless fdi_deaf), pipe B counts frames while it runs, the panel's power follows
   PP_CONTROL. strict: every write must be one the kernel allows (igd_writable). */
static bool fdi_deaf, fdi_no_symbols, strict, denied_write, panel_dead;
static uint32_t frame_b, pipe_b_writes;
/* Pipe B starts only on a running DPLL B; reading its registers while it is on without a clock
   costs slow_read_ms of the simulated clock (sim_ms), as a stalled read does */
static bool no_dpll_clock;
static uint32_t sim_ms, slow_read_ms;
/* pipe A as well: its transcoder, FDI training and frame counter (test_panel_back) */
static bool sim_pipe_a;

static bool pipe_b_clocked(void);

static uint32_t sim_read(uint32_t reg)
{
    if (reg == GMBUS2)
    {
        if (nak)
            return GMBUS_SATOER;
        if (!active)
            return 0;
        return GMBUS_ACTIVE | (stream_at < stream_end ? GMBUS_HW_RDY : GMBUS_HW_WAIT_PHASE);
    }
    if (reg == GMBUS3)
    {
        uint32_t value = 0;
        for (uint32_t b = 0; b < 4 && stream_at < stream_end; ++b, ++stream_at)
            value |= (uint32_t)edid_of_pin[stream_pin][stream_at] << (8 * b);
        return value;
    }
    if (reg == PIPEAFRMCOUNT && (counting || (sim_pipe_a && (regs[PIPEACONF / 4] & PIPE_STATE))))
        return ++frame;
    if (reg >= 0x70000u + 0x1000u && reg < 0x72000u && (regs[PIPEBCONF / 4] & PIPE_ENABLE) && !pipe_b_clocked())
        sim_ms += slow_read_ms;
    if (reg == PIPEBFRMCOUNT && (regs[PIPEBCONF / 4] & PIPE_STATE))
        return ++frame_b;
    return regs[reg / 4];
}

/* Pipe B has a clock: it is on and DPLL B runs (when the test asks the DPLL to matter) */
static bool pipe_b_clocked(void)
{
    return (regs[PIPEBCONF / 4] & PIPE_ENABLE) && (!no_dpll_clock || (regs[PCH_DPLL_B / 4] & DPLL_VCO_ENABLE));
}

static void sim_output_write(uint32_t reg, uint32_t value)
{
    if (reg == TRANSBCONF)
        regs[reg / 4] = (value & TRANS_ENABLE) ? value | TRANS_STATE : value & ~TRANS_STATE;
    if (reg == PCH_PP_CONTROL)
        regs[PCH_PP_STATUS / 4] = (value & PP_POWER_ON) && !panel_dead ? PP_ON : 0;
    if (reg >= 0x61000u && reg < 0x62000u)
        ++pipe_b_writes;
    /* FDI B: both ends on at pattern 1 latch bit lock, at pattern 2 symbol lock; the IIR's
       bits clear when written back */
    if (reg == FDI_RXB_IIR)
        regs[reg / 4] = 0;
    uint32_t tx = regs[FDI_TXB_CTL / 4], rx = regs[FDI_RXB_CTL / 4];
    /* as on the laptop: the pipe's state bit comes up only once FDI TX carries its pixels */
    if (pipe_b_clocked() && (tx & FDI_TX_ENABLE))
        regs[PIPEBCONF / 4] |= PIPE_STATE;
    else
        regs[PIPEBCONF / 4] &= ~PIPE_STATE;
    if (!fdi_deaf && (tx & FDI_TX_ENABLE) && (rx & FDI_RX_ENABLE) && pipe_b_clocked())
    {
        if ((tx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_1 && (rx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_1 &&
            reg != FDI_RXB_IIR)
            regs[FDI_RXB_IIR / 4] |= FDI_RX_BIT_LOCK;
        if (!fdi_no_symbols && (tx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_2 &&
            (rx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_2 && reg != FDI_RXB_IIR)
            regs[FDI_RXB_IIR / 4] |= FDI_RX_SYMBOL_LOCK;
    }
}

/* Pipe A's side of the PCH as sim_output_write does pipe B's */
static void sim_pipe_a_write(uint32_t reg, uint32_t value)
{
    if (reg == 0xF0008u)
        regs[reg / 4] = (value & TRANS_ENABLE) ? value | TRANS_STATE : value & ~TRANS_STATE;
    if (reg == 0xF0014u)
        regs[reg / 4] = 0;
    uint32_t tx = regs[0x60100u / 4], rx = regs[0xF000Cu / 4];
    bool clocked = (regs[PIPEACONF / 4] & PIPE_ENABLE) && (regs[0xC6014u / 4] & DPLL_VCO_ENABLE);
    if (clocked && (tx & FDI_TX_ENABLE))
        regs[PIPEACONF / 4] |= PIPE_STATE;
    else
        regs[PIPEACONF / 4] &= ~PIPE_STATE;
    if ((tx & FDI_TX_ENABLE) && (rx & FDI_RX_ENABLE) && clocked && reg != 0xF0014u)
    {
        if ((tx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_1 && (rx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_1)
            regs[0xF0014u / 4] |= FDI_RX_BIT_LOCK;
        if ((tx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_2 && (rx & FDI_TRAIN_MASK) == FDI_TRAIN_PATTERN_2)
            regs[0xF0014u / 4] |= FDI_RX_SYMBOL_LOCK;
    }
}

static void sim_write(uint32_t reg, uint32_t value)
{
    if (strict && !igd_writable(reg))
    {
        denied_write = true;
        printf("  write to 0x%05X is not allowed\n", reg);
    }
    regs[reg / 4] = value;
    sim_output_write(reg, value);
    if (sim_pipe_a)
        sim_pipe_a_write(reg, value);
    if (reg == GMBUS1)
    {
        if (value & GMBUS_SW_CLR_INT)
        {
            nak = active = false;
            return;
        }
        if ((value & GMBUS_SW_RDY) && (value & GMBUS_READ))
        {
            stream_pin = regs[GMBUS0 / 4] & 7u;
            uint32_t address = (value >> 1) & 0x7Fu;
            if (address != EDID_ADDRESS || !edid_of_pin[stream_pin] || misses)
            {
                if (misses)
                    --misses;
                nak = true;
                return;
            }
            stream_at = (value >> GMBUS_SLAVE_INDEX_SHIFT) & 0xFFu;
            stream_end = stream_at + ((value >> GMBUS_BYTE_COUNT_SHIFT) & 0x1FFu);
            active = true;
        }
        else if ((value & GMBUS_SW_RDY) && (value & GMBUS_CYCLE_STOP))
            active = false;
    }
}

static void sim_write(uint32_t reg, uint32_t value);

/* A DPLL B that never runs */
static void sim_write_no_pll(uint32_t reg, uint32_t value)
{
    sim_write(reg, reg == PCH_DPLL_B ? value & ~DPLL_VCO_ENABLE : value);
}

static void sim_pause(void)
{
    ++pauses;
    ++sim_ms;
}

static uint32_t sim_clock_ms(void)
{
    return sim_ms;
}

static const gpu_ops_t ops = {sim_read, sim_write, sim_pause, 0};
static const gpu_ops_t timed_ops = {sim_read, sim_write, sim_pause, sim_clock_ms};

/* The EDID of a 15.6" 1366x768 panel (LG Display, "LP156WH4"), 69.3 MHz */
static void make_edid(uint8_t edid[256])
{
    memset(edid, 0, 256);
    static const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    memcpy(edid, header, 8);
    uint16_t maker = (uint16_t)(('L' - 'A' + 1) << 10 | ('G' - 'A' + 1) << 5 | ('D' - 'A' + 1));
    edid[8] = (uint8_t)(maker >> 8);
    edid[9] = (uint8_t)maker;
    edid[10] = 0xD8;
    edid[11] = 0x02;
    edid[17] = 19; /* 2009 */
    edid[18] = 1;
    edid[19] = 3;
    edid[20] = 0x80;
    edid[21] = 34;
    edid[22] = 19;
    uint8_t *d = edid + 54;
    uint32_t clock = 6930; /* 10 kHz */
    uint32_t hactive = 1366, hblank = 160, vactive = 768, vblank = 22;
    d[0] = (uint8_t)clock;
    d[1] = (uint8_t)(clock >> 8);
    d[2] = (uint8_t)hactive;
    d[3] = (uint8_t)hblank;
    d[4] = (uint8_t)((hactive >> 8) << 4 | hblank >> 8);
    d[5] = (uint8_t)vactive;
    d[6] = (uint8_t)vblank;
    d[7] = (uint8_t)((vactive >> 8) << 4 | vblank >> 8);
    d[8] = 48;
    d[9] = 32;
    d[10] = 3 << 4 | 5;
    d[11] = 0;
    d[17] = 0x18;
    uint8_t *name = edid + 54 + 18;
    name[3] = 0xFC;
    memcpy(name + 5, "LP156WH4\n     ", 13);
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i)
        sum = (uint8_t)(sum + edid[i]);
    edid[127] = (uint8_t)(0x100 - sum);
}

static uint32_t *host_at(void *context, uint32_t offset)
{
    return (uint32_t *)context + offset / 4u;
}

static bool rcs_writable(void *context, uint32_t first, uint32_t end)
{
    (void)context;
    return first >= 0x08000000u && end <= 0x08000000u + 2048u * 512u;
}

static bool rcs_readable(void *context, uint32_t first, uint32_t end)
{
    (void)context;
    return first >= 0x08000000u && end <= 0x08100000u;
}

/* The extended desktop's wide buffer (src/include/gpu_extend.h) */
static void test_extend(void)
{
    extend_plan_t plan;
    check(extend_plan(1366, 768, 1920, 1080, EXTEND_RIGHT, &plan), "extend: the laptop's panel and a 1080p monitor fit");
    check(plan.width == 3286 && plan.height == 1080 && plan.pitch == 13184 && plan.pitch % 64 == 0,
          "extend: the buffer is as wide as both, as tall as the taller, its stride a multiple of 64");
    check(plan.bytes == 13184u * 1080u && plan.pages == 3477 && plan.pages * 4096u >= plan.bytes,
          "extend: whole pages cover the buffer");
    check(plan.offset_a == 0 && plan.offset_b == 1366u * 4u, "extend: plane B starts right of the panel's pixels");
    check(plan.screens.count == 2 && plan.screens.width == 3286 && plan.screens.height == 1080 &&
              plan.screens.screens[0].x == 0 && plan.screens.screens[0].width == 1366 &&
              plan.screens.screens[0].height == 768 && plan.screens.screens[1].x == 1366 &&
              plan.screens.screens[1].y == 0 && plan.screens.screens[1].width == 1920 &&
              plan.screens.screens[1].height == 1080,
          "extend: the screens' places, the panel first at 0,0");
    check(extend_plan(1024, 768, 810, 600, EXTEND_RIGHT, &plan) && plan.height == 768 && plan.pitch == 7360,
          "extend: a smaller monitor; the stride rounds up to 64 bytes");
    check(!extend_plan(4096, 2160, 4096, 2160, EXTEND_RIGHT, &plan), "extend: a buffer past 32 MiB is refused");
    check(!extend_plan(1366, 768, 200, 1080, EXTEND_RIGHT, &plan) && !extend_plan(0, 768, 1920, 1080, EXTEND_RIGHT, &plan) &&
              !extend_plan(1366, 768, 1920, 5000, EXTEND_RIGHT, &plan) &&
              !extend_plan(1366, 768, 1920, 1080, EXTEND_LAYOUTS, &plan),
          "extend: sizes out of the planes' range and unknown layouts are refused");
    check(extend_plan(1366, 768, 1920, 1080, EXTEND_LEFT, &plan) && plan.width == 3286 && plan.pitch == 13184 &&
              plan.offset_a == 1920u * 4u && plan.offset_b == 0,
          "extend: the monitor at the left: plane A starts right of the monitor's pixels, plane B at 0");
    check(plan.screens.count == 2 && plan.screens.screens[0].x == 1920 && plan.screens.screens[0].width == 1366 &&
              plan.screens.screens[1].x == 0 && plan.screens.screens[1].width == 1920 &&
              plan.screens.screens[1].height == 1080,
          "extend: the monitor at the left: the panel stays the first screen, right of the monitor");
    check(extend_plan(1366, 768, 1920, 1080, EXTEND_MONITOR, &plan) && plan.width == 1920 && plan.height == 1080 &&
              plan.pitch == 7680 && plan.pages == 2025 && plan.offset_b == 0 && plan.screens.count == 1 &&
              plan.screens.screens[0].x == 0 && plan.screens.screens[0].width == 1920 &&
              plan.screens.screens[0].height == 1080,
          "extend: only the monitor: a buffer of its own size, one screen");
    check(extend_plan(1366, 768, 1024, 600, EXTEND_MONITOR, &plan) && plan.width == 1024 && plan.height == 600,
          "extend: only a monitor smaller than the panel: its own size, not the panel's height");
}

/* The GTT after the firmware's graphics memory (src/drivers/gtt_space.c) */
static void test_gtt(void)
{
    check(gtt_entry(0x12345000u, GTT_TYPE_UNCACHED) == 0x12345001u &&
              gtt_entry(0x312345000ull, GTT_TYPE_SNOOPED) == (0x12345000u | 0x30u | 6u | 1u),
          "gtt: entries as i965_write_entry: address, bits 35:32 in 7:4, type, valid");
    static gtt_space_t space;
    gtt_space_init(&space, 8192, 8192 + 100);
    uint32_t a = gtt_space_take(&space, 10), b = gtt_space_take(&space, 20), c = gtt_space_take(&space, 70);
    check(a == 8192 && b == 8202 && c == 8222 && gtt_space_take(&space, 1) == 0, "gtt: pieces one after another, then full");
    check(gtt_space_pages(&space, b) == 20 && gtt_space_give(&space, b) && !gtt_space_give(&space, b) &&
              gtt_space_pages(&space, b) == 0,
          "gtt: a piece is given back once");
    check(gtt_space_take(&space, 21) == 0 && gtt_space_take(&space, 20) == 8202, "gtt: a freed gap is found when it fits");
    gtt_space_init(&space, 100, 200);
    a = gtt_space_take(&space, 30);
    b = gtt_space_take(&space, 30);
    check(gtt_space_give(&space, a) && gtt_space_take(&space, 30) == 160,
          "gtt: freed pages are reused last (the search goes on from the last piece)");
    check(gtt_space_take(&space, 30) == 100, "gtt: and wraps to the start when the end is full");
    check(gtt_space_take(&space, 0) == 0 && gtt_space_take(&space, 101) == 0, "gtt: no empty or oversized pieces");
    gtt_space_init(&space, 0, 50);
    check(gtt_space_take(&space, 49) == 1 && gtt_space_take(&space, 1) == 0, "gtt: page 0 is never handed out");
    gtt_space_init(&space, 1, 1u << 20);
    bool all = true;
    for (uint32_t i = 0; i < GTT_PIECES && all; ++i)
        all = gtt_space_take(&space, 1) != 0;
    check(all && gtt_space_take(&space, 1) == 0, "gtt: at most GTT_PIECES pieces");

    /* a copy may read RAM the kernel mapped, never write it */
    accel_ops_t ops = rcs_ops;
    ops.readable = rcs_readable;
    uint32_t out[8];
    check(accel_copy(&ops, out, SIM_GTT, 2048, 0, 0, 512, 512, 0x08000000u, 2048, 0, 0) == 8,
          "gtt: a copy from mapped RAM is allowed");
    check(!accel_copy(&ops, out, 0x08000000u, 2048, 0, 0, 16, 16, SIM_GTT, 2048, 0, 0),
          "gtt: a copy into mapped RAM is refused");
    check(!accel_copy(&ops, out, SIM_GTT, 2048, 0, 0, 512, 513, 0x08000000u, 2048, 0, 0),
          "gtt: a copy reading past the mapped RAM is refused");
    check(!accel_copy(&rcs_ops, out, SIM_GTT, 2048, 0, 0, 16, 16, 0x08000000u, 2048, 0, 0),
          "gtt: without readable only the checked graphics memory");
}

/* The 3D pipeline (src/drivers/gpu_3d.c) on the simulated pipeline above */
static void test_render(void)
{
    /* floats without a floating point unit */
    bool exact = true;
    static const int64_t ratios[][2] = {{1, 2}, {3, 512}, {511, 512}, {100, 255}, {1, 3}, {-7, 9}, {12345, 7}, {1, 1}, {255, 255}, {2, 3}, {1, 1366}};
    for (unsigned i = 0; i < sizeof(ratios) / sizeof(ratios[0]); ++i)
    {
        float want = (float)((double)ratios[i][0] / (double)ratios[i][1]);
        uint32_t bits;
        memcpy(&bits, &want, 4);
        exact &= render_float_ratio(ratios[i][0], ratios[i][1]) == bits;
    }
    check(exact && render_float_ratio(0, 5) == 0 && render_float_ratio(5, 0) == 0,
          "render: floats of ratios are rounded as the processor's (no FPU in the kernel)");
    check(render_expect(RENDER_COPY, 0, 0, 0x12345678u, 0xFFFFFFFFu) == 0x12345678u &&
              render_expect(RENDER_OVER, 0, 0, 0x80FF0000u, 0xFF0000FFu) == 0xBF80007Fu &&
              render_expect(RENDER_FADE, 255, 0, 0x00102030u, 0xFFFFFFFFu) == 0x00102030u &&
              render_expect(RENDER_PREMUL, 0, 0, 0x00FFFFFFu, 0xFF101010u) == 0xFFFFFFFFu &&
              render_expect(RENDER_TINT, 0, 0xFFFFE8A0u, 0xFF808080u, 0) == 0xFF807450u &&
              render_expect(RENDER_INVERT, 0, 0, 0x00FF4000u, 0xFFFFFFFFu) == 0xFF00BFFFu &&
              render_expect(RENDER_CLEAR, 0, 0, 0x00FF0000u, 0xFF0000FFu) == 0x00FF0000u &&
              render_expect(RENDER_CLEAR, 0, 0, 0xFFFF0000u, 0x000000FFu) == 0x000000FFu &&
              render_expect(RENDER_CLEAR, 0, 0, 0x80FF0000u, 0xFF0000FFu) == 0xC07F0080u,
          "render: what the processor expects of each mode");

    static accel_t accel;
    static render_t render;
    rcs_reset();
    check(render_start(&render, &accel) == RENDER_NOT_READY && !render.ready, "render: needs a started ring");
    check(accel_start(&accel, &rcs_ops) == ACCEL_OK && render_start(&render, &accel) == RENDER_OK && render.ready,
          "render: starts on the ring");
    check(sim3d_program_is(SIM_GTT + ACCEL_STATE_OFFSET + RENDER_PS_PROGRAM, gpu_ps_program, sizeof(gpu_ps_program) / 4u) &&
              sim3d_program_is(SIM_GTT + ACCEL_STATE_OFFSET + RENDER_SF_PROGRAM, gpu_sf_program, sizeof(gpu_sf_program) / 4u),
          "render: the programs are in the state region");
    int result = render_self_test(&render);
    if (result == RENDER_OK && render.modes_off)
        printf("     render self-test: modes off 0x%X, at %u,%u: 0x%08X instead of 0x%08X (batches %u, primitives %u)\n", render.modes_off,
               render.extra_x, render.extra_y, render.extra_got, render.extra_want, sim3d_batches, sim3d_primitives);
    check(result == RENDER_OK && render.ready && render.fill_mbps > 0 && sim3d_batches == 10u && sim3d_primitives == 23u && !render.modes_off,
          "render: the self-test passes on the simulated pipeline (fills, copy, alpha, fade, premultiplied, solid, scaled, bilinear, tint, invert, clear-over, alpha-keeping, both blurs, both lenses)");
    if (result != RENDER_OK)
        printf("     render self-test: error %u, check %u at %u,%u: 0x%08X instead of 0x%08X\n", render.error,
               render.failed_check, render.failed_x, render.failed_y, render.failed_got, render.failed_want);

    /* the batch: whole qwords, the URB fence after the pointers, a flush before reading what was drawn */
    render_surface_t square = {SIM_GTT + ACCEL_SCRATCH_OFFSET, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, ACCEL_SQUARE};
    render_surface_t other = {SIM_GTT + ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, ACCEL_SQUARE};
    render_op_t op = {.mode = RENDER_COPY, .x = 0, .y = 0, .w = 16, .h = 16, .source = other, .sw = 16, .sh = 16};
    int error;
    uint32_t n = render_build(&render, &square, &op, 1, &error);
    check(n && n % 2u == 0 && error == RENDER_OK, "render: a batch of whole qwords");
    uint32_t flushes = sim3d_flushes;
    op.source = square;
    op.sx = 100;
    check(render_draw(&render, &square, &op, 1, 50) == RENDER_OK && sim3d_flushes == flushes + 3u,
          "render: reading the target itself flushes what was drawn first");
    check(*(uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET + 5u * ACCEL_SQUARE_PITCH + 5u * 4u) ==
              *(uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET + 5u * ACCEL_SQUARE_PITCH + 105u * 4u),
          "render: and the copy within the surface is right");

    /* refusals */
    render_surface_t outside = {SIM_GTT + ACCEL_AREA_BYTES - 4096u, 4096u, 16u, 16u};
    check(!render_build(&render, &outside, &op, 1, &error) && error == RENDER_BAD_TARGET,
          "render: no target past the checked range");
    render_surface_t below = {SIM_GTT - 8192u, 64u, 16u, 16u};
    check(!render_build(&render, &below, &op, 1, &error) && error == RENDER_BAD_TARGET, "render: none below it");
    render_op_t bad = op;
    bad.source = (render_surface_t){0x08000000u, 2048u, 512u, 512u};
    check(!render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_SOURCE,
          "render: no texture where the GPU may not read");
    bad.source.height = 513u;
    accel_ops_t ram_ops = rcs_ops;
    ram_ops.readable = rcs_readable;
    accel.ops = &ram_ops;
    check(!render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_SOURCE,
          "render: nor reaching past mapped RAM");
    bad.source.height = 512u;
    check(render_build(&render, &square, &bad, 1, &error) && error == RENDER_OK, "render: but mapped RAM itself");
    accel.ops = &rcs_ops;
    bad = op;
    bad.w = 0;
    bool refused = !render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_OP;
    bad = op;
    bad.mode = RENDER_MODES;
    refused &= !render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_OP;
    bad = op;
    bad.sx = 500;
    refused &= !render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_OP;
    bad = op;
    bad.x = 20000;
    refused &= !render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_OP;
    bad = op;
    bad.source.pitch = 100u; /* less than its width */
    refused &= !render_build(&render, &square, &bad, 1, &error) && error == RENDER_BAD_SOURCE;
    refused &= !render_build(&render, &square, &op, 0, &error) && !render_build(&render, &square, &op, RENDER_OPS + 1u, &error);
    check(refused, "render: no empty, unknown, misplaced or too many rectangles, no wrong pitches");
    static render_op_t many[RENDER_OPS];
    for (uint32_t i = 0; i < RENDER_OPS; ++i)
    {
        uint8_t mode = (uint8_t)(i % (RENDER_MODES - 1u)); /* not the lens: one per batch */
        if (mode == RENDER_LENS)
            mode = RENDER_KEEP;
        bool blur = mode == RENDER_BLUR_ROWS || mode == RENDER_BLUR_COLUMNS; /* unscaled, from a texture, one radius */
        many[i] = (render_op_t){.mode = mode, .alpha = blur ? 3 : 50, .solid = !blur && i % 2u == 0,
                                .color = 0x80402010u, .linear = i % 3u == 0, .x = (int32_t)(i % 32u) * 16,
                                .y = (int32_t)(i / 32u) * 16, .w = 16, .h = 16, .source = other, .sx = 3, .sy = 4,
                                .sw = blur ? 16 : 30, .sh = blur ? 16 : 20};
    }
    uint32_t primitives = sim3d_primitives;
    check(render_draw(&render, &square, many, RENDER_OPS, 50) == RENDER_OK && sim3d_primitives == primitives + RENDER_OPS,
          "render: RENDER_OPS rectangles of all modes fit one batch");

    /* the sampler's precision on the L655: a pixel at x=320 y=300 read 0x049B7512 for 0x009B7512 */
    sim3d_coarse = true;
    check(render_self_test(&render) == RENDER_OK && render.ready,
          "render: the self-test allows bilinear sampling 1/64 pixel off (Ironlake's precision)");
    sim3d_coarse = false;

    /* stage G5: RENDER_KEEP draws over a window's pixels and keeps their alpha byte (how clear
       each is): a translucent fill and a picture with its own alpha, the same as render_expect
       and the processor's GPU (gpu_sim_op) */
    {
        uint32_t *a = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET), *b = a + ACCEL_SQUARE_BYTES / 4u;
        uint32_t stride = ACCEL_SQUARE_PITCH / 4u;
        static uint32_t before[128 * 128];
        for (uint32_t y = 0; y < 128u; ++y)
            for (uint32_t x = 0; x < 128u; ++x)
            {
                a[y * stride + x] = before[y * 128u + x] = ((x * 3u + y) % 7u * 30u) << 24 | (0x405060u + x);
                b[y * stride + x] = (x * 2u) << 24 | y << 16 | x << 8 | 0x33u;
            }
        render_op_t keep[2] = {
            {.mode = RENDER_KEEP, .solid = true, .color = 0x80336699u, .x = 4, .y = 4, .w = 50, .h = 40},
            {.mode = RENDER_KEEP, .x = 60, .y = 60, .w = 64, .h = 64, .source = other, .sw = 64, .sh = 64},
        };
        bool drawn = render_draw(&render, &square, keep, 2, 50) == RENDER_OK, kept = true, near_all = true;
        for (unsigned k = 0; k < 2 && drawn; ++k)
            for (int32_t y = keep[k].y; y < keep[k].y + keep[k].h; ++y)
                for (int32_t x = keep[k].x; x < keep[k].x + keep[k].w; ++x)
                {
                    uint32_t old = before[y * 128 + x], got = a[y * stride + (uint32_t)x];
                    uint32_t from = keep[k].solid ? keep[k].color : b[(uint32_t)(y - keep[k].y) * stride + (uint32_t)(x - keep[k].x)];
                    uint32_t want = render_expect(RENDER_KEEP, 0, 0, from, old);
                    kept &= got >> 24 == old >> 24;
                    for (unsigned shift = 0; shift < 24; shift += 8)
                    {
                        uint32_t g = got >> shift & 255u, w = want >> shift & 255u;
                        near_all &= (g > w ? g - w : w - g) <= 1u;
                    }
                }
        check(drawn && kept && near_all && render_expect(RENDER_KEEP, 0, 0, 0x80FFFFFFu, 0x33000000u) == 0x33808080u,
              "render: alpha-keeping fills and pictures blend the colours and keep the target's alpha byte (G5)");
        for (uint32_t y = 0; y < 128u; ++y)
            for (uint32_t x = 0; x < 128u; ++x)
                a[y * stride + x] = before[y * 128u + x];
        render_op_t off = keep[0];
        render.modes_off |= 1u << RENDER_KEEP;
        check(render_draw(&render, &square, &off, 1, 50) == RENDER_BAD_OP, "render: an alpha-keeping fill is refused when its check failed");
        render.modes_off &= ~(1u << RENDER_KEEP);
    }

    /* stage G3: clipped rectangles (programs' requests always are) */
    {
        uint32_t *a = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET), *b = a + ACCEL_SQUARE_BYTES / 4u;
        uint32_t stride = ACCEL_SQUARE_PITCH / 4u;
        for (uint32_t y = 0; y < 128u; ++y)
            for (uint32_t x = 0; x < 128u; ++x)
            {
                a[y * stride + x] = 0xFF111111u;
                b[y * stride + x] = 0xFF000000u | y << 8 | x;
            }
        render_op_t clipped = {.mode = RENDER_COPY, .solid = true, .color = 0xFF00AA00u, .x = 0, .y = 0, .w = 64, .h = 64,
                               .clipped = true, .cx = 10, .cy = 10, .cw = 20, .ch = 20};
        bool ok = render_draw(&render, &square, &clipped, 1, 50) == RENDER_OK && a[15 * stride + 15] == 0xFF00AA00u &&
                  a[10 * stride + 10] == 0xFF00AA00u && a[29 * stride + 29] == 0xFF00AA00u &&
                  a[9 * stride + 15] == 0xFF111111u && a[15 * stride + 30] == 0xFF111111u && a[40 * stride + 40] == 0xFF111111u;
        check(ok, "render: a clipped fill draws inside the clip only");
        render_op_t copy = {.mode = RENDER_COPY, .x = 0, .y = 0, .w = 64, .h = 64, .source = other, .sx = 0, .sy = 0,
                            .sw = 64, .sh = 64, .clipped = true, .cx = 20, .cy = 20, .cw = 10, .ch = 10};
        ok = render_draw(&render, &square, &copy, 1, 50) == RENDER_OK && a[25 * stride + 25] == b[25 * stride + 25] &&
             a[20 * stride + 29] == b[20 * stride + 29] && a[25 * stride + 31] == 0xFF111111u;
        copy = (render_op_t){.mode = RENDER_COPY, .x = 0, .y = 64, .w = 64, .h = 64, .source = other, .sx = 0, .sy = 0,
                             .sw = 32, .sh = 32, .clipped = true, .cx = 40, .cy = 100, .cw = 8, .ch = 8};
        ok &= render_draw(&render, &square, &copy, 1, 50) == RENDER_OK && a[101 * stride + 41] == b[18 * stride + 20] &&
              a[107 * stride + 47] == b[21 * stride + 23] && a[99 * stride + 41] == 0xFF111111u;
        check(ok, "render: a clipped copy and stretch take the source pixels under the clip");
        clipped.cx = 100;
        clipped.cw = 5;
        uint32_t before = sim3d_primitives;
        check(render_draw(&render, &square, &clipped, 1, 50) == RENDER_OK && sim3d_primitives == before,
              "render: a rectangle clipped away draws nothing");
    }

    /* targets in programs' memory: only where ops->writable allows */
    {
        render_surface_t ram = {0x08000000u, 2048u, 512u, 512u};
        render_op_t fill = {.mode = RENDER_COPY, .solid = true, .color = 1, .w = 16, .h = 16};
        accel_ops_t ram_ops = rcs_ops;
        ram_ops.writable = rcs_writable;
        bool refused = !render_build(&render, &ram, &fill, 1, &error) && error == RENDER_BAD_TARGET;
        accel.ops = &ram_ops;
        bool taken = render_build(&render, &ram, &fill, 1, &error) && error == RENDER_OK;
        ram.height = 513u;
        bool past = !render_build(&render, &ram, &fill, 1, &error) && error == RENDER_BAD_TARGET;
        accel.ops = &rcs_ops;
        check(refused && taken && past, "render: a target in RAM only where the kernel mapped it writable");
    }

    /* programs' requests (gpu_draw.h) */
    {
        gpu_surface_t s = {.shm = 1, .offset = 4, .pitch = 5464, .width = 1366, .height = 768};
        uint32_t pages = (4u + 5464u * 768u + 4095u) / 4096u;
        bool ok = render_surface_fits(&s, pages) && !render_surface_fits(&s, pages - 1u);
        gpu_surface_t t = s;
        t.offset = 2;
        ok &= !render_surface_fits(&t, pages);
        t = s;
        t.pitch = 5462;
        ok &= !render_surface_fits(&t, pages);
        t = s;
        t.pitch = 4 * 1365;
        ok &= !render_surface_fits(&t, pages);
        t = s;
        t.width = 0;
        ok &= !render_surface_fits(&t, pages);
        t = s;
        t.height = 0xFFFFFFFFu;
        ok &= !render_surface_fits(&t, 0xFFFFFFFFu);
        t = s;
        t.offset = 0xFFFFFFFCu;
        ok &= !render_surface_fits(&t, pages);
        check(ok, "request: a surface must lie in its shared memory, aligned, with room for its rows");
        gpu_op_t in = {.mode = GPU_FADE, .alpha = 77, .linear = 1, .x = -5, .y = 7, .w = 30, .h = 40, .sx = 1, .sy = 2,
                       .sw = 3, .sh = 4, .cx = 0, .cy = 0, .cw = 100, .ch = 200};
        render_op_t out;
        ok = render_op_from(&in, &out) && out.mode == RENDER_FADE && out.alpha == 77 && out.linear && out.clipped &&
             out.x == -5 && out.cw == 100 && out.ch == 200 && !out.solid;
        in.mode = GPU_BLUR_COLUMNS + 1;
        ok &= !render_op_from(&in, &out);
        in.mode = GPU_COPY;
        in.cw = -1;
        ok &= !render_op_from(&in, &out);
        check(ok,
              "request: a program's rectangle becomes the pipeline's, clipped; no unknown modes or negative clips");
    }

    /* the processor's GPU (gpu_sim.c, BOOT.CFG GPUSIM=) draws what the pipeline draws */
    {
        static uint32_t host[2][ACCEL_SQUARE_BYTES / 4u];
        uint32_t *a = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET), *b = a + ACCEL_SQUARE_BYTES / 4u;
        uint32_t stride = ACCEL_SQUARE_PITCH / 4u;
        static const gpu_op_t cases[] = {
            {.mode = GPU_COPY, .x = 3, .y = 4, .w = 100, .h = 70, .sx = 5, .sy = 6, .sw = 100, .sh = 70},
            {.mode = GPU_COPY, .x = 0, .y = 0, .w = 150, .h = 90, .sx = 10, .sy = 20, .sw = 61, .sh = 37},
            {.mode = GPU_COPY, .linear = 1, .x = 7, .y = 9, .w = 133, .h = 97, .sx = 3, .sy = 2, .sw = 61, .sh = 40},
            {.mode = GPU_COPY, .linear = 1, .x = 0, .y = 0, .w = 60, .h = 50, .sx = 0, .sy = 0, .sw = 120, .sh = 100},
            {.mode = GPU_OVER, .x = 20, .y = 10, .w = 90, .h = 80, .sx = 1, .sy = 1, .sw = 90, .sh = 80},
            {.mode = GPU_FADE, .alpha = 77, .linear = 1, .x = 0, .y = 0, .w = 200, .h = 160, .sx = 0, .sy = 0, .sw = 100, .sh = 80},
            {.mode = GPU_PREMUL, .x = 5, .y = 5, .w = 64, .h = 64, .sx = 2, .sy = 9, .sw = 64, .sh = 64},
            {.mode = GPU_TINT, .color = 0xFFFFE79Fu, .x = 0, .y = 0, .w = 128, .h = 128, .sx = 0, .sy = 0, .sw = 128, .sh = 128},
            {.mode = GPU_INVERT, .x = 0, .y = 0, .w = 128, .h = 128, .sx = 4, .sy = 4, .sw = 128, .sh = 128},
            {.mode = GPU_OVER, .solid = 1, .color = 0x80FF8000u, .x = 30, .y = 30, .w = 50, .h = 40},
            {.mode = GPU_OVER_CLEAR, .x = 6, .y = 8, .w = 120, .h = 90, .sx = 3, .sy = 1, .sw = 120, .sh = 90},
            {.mode = GPU_BLUR_ROWS, .alpha = 4, .x = 0, .y = 0, .w = 140, .h = 100, .sx = 10, .sy = 5, .sw = 140, .sh = 100},
            {.mode = GPU_BLUR_COLUMNS, .alpha = 12, .x = 9, .y = 0, .w = 100, .h = 120, .sx = 0, .sy = 0, .sw = 100, .sh = 120},
        };
        bool same = true;
        unsigned worst = 0;
        for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k)
        {
            for (uint32_t y = 0; y < 256u; ++y)
                for (uint32_t x = 0; x < 256u; ++x)
                {
                    a[y * stride + x] = host[0][y * stride + x] = 0x80000000u | (x * 3u) << 16 | (y * 5u & 255u) << 8 | ((x ^ y) & 255u);
                    b[y * stride + x] = host[1][y * stride + x] = (x * 7u + y) << 24 | (y * 9u & 255u) << 16 | (x * 11u & 255u) << 8 | (x + y) % 251u;
                }
            gpu_op_t op = cases[k];
            op.cx = 2, op.cy = 3, op.cw = 180, op.ch = 120; /* a clip as programs send */
            render_op_t r;
            render_op_from(&op, &r);
            r.source = other;
            if (render_draw(&render, &square, &r, 1, 50) != RENDER_OK)
            {
                same = false;
                continue;
            }
            gpu_surface_t surface = {.offset = 0, .pitch = ACCEL_SQUARE_PITCH, .width = ACCEL_SQUARE, .height = ACCEL_SQUARE};
            gpu_sim_surface_t t = {.at = host_at, .context = host[0], .surface = surface};
            gpu_sim_surface_t s = {.at = host_at, .context = host[1], .surface = surface};
            s.surface.shm = 1; /* another shared memory: a blur may read it */
            same &= gpu_sim_op(&t, &s, &op) == 0;
            for (uint32_t y = 0; y < 256u; ++y)
                for (uint32_t x = 0; x < 256u; ++x)
                    for (unsigned shift = 0; shift < 32; shift += 8)
                    {
                        uint32_t g = a[y * stride + x] >> shift & 255u, h = host[0][y * stride + x] >> shift & 255u;
                        unsigned d = g > h ? g - h : h - g;
                        if (d > worst)
                            worst = d;
                    }
        }
        /* within 2: it rounds the filtered sample, then the blend */
        if (worst > 2u)
            printf("     the processor's GPU differs by up to %u\n", worst);
        check(same && worst <= 2u, "gpu_sim: the processor's GPU draws every mode, stretch, filter and clip as the pipeline (within 2)");
        gpu_op_t bad = {.mode = GPU_BLUR_COLUMNS + 1, .w = 1, .h = 1, .solid = 1};
        gpu_sim_surface_t t = {.at = host_at, .context = host[0],
                               .surface = {.pitch = ACCEL_SQUARE_PITCH, .width = ACCEL_SQUARE, .height = ACCEL_SQUARE}};
        bool refused = gpu_sim_op(&t, &t, &bad) == GPU_SIM_BAD;
        bad = (gpu_op_t){.mode = GPU_COPY, .w = 10, .h = 10, .sx = 505, .sw = 10, .sh = 10};
        refused &= gpu_sim_op(&t, &t, &bad) == GPU_SIM_BAD;
        check(refused, "gpu_sim: no unknown modes or sources outside their surface");
    }
    {
        static uint32_t host[2][ACCEL_SQUARE_BYTES / 4u];
        gpu_op_t blur = {.mode = GPU_BLUR_ROWS, .alpha = 3, .w = 10, .h = 10, .sw = 10, .sh = 10, .cw = 10, .ch = 10};
        gpu_surface_t one = {.offset = 0, .pitch = ACCEL_SQUARE_PITCH, .width = ACCEL_SQUARE, .height = ACCEL_SQUARE};
        gpu_sim_surface_t t = {.at = host_at, .context = host[0], .surface = one}, s = t;
        s.surface.offset = 9u * ACCEL_SQUARE_PITCH; /* rows 9 .. of the same memory */
        bool refused = gpu_sim_op(&t, &s, &blur) == GPU_SIM_BAD;
        s.surface.offset = 0;
        s.surface.shm = 1;
        blur.sw = 11;
        refused &= gpu_sim_op(&t, &s, &blur) == GPU_SIM_BAD;
        blur.sw = 10;
        blur.alpha = GPU_BLUR_MAX + 1;
        refused &= gpu_sim_op(&t, &s, &blur) == GPU_SIM_BAD;
        blur.alpha = 3;
        check(refused && gpu_sim_op(&t, &s, &blur) == 0,
              "gpu_sim: a blur must not read what it writes, nor be scaled or wider than GPU_BLUR_MAX");
    }
    /* the lens (G4c): the program on the simulated EU and the processor's GPU (gpu_sim_lens)
       draw the same, with moves of quarter pixels, scaled sources, dispersion and a clip */
    {
        static uint32_t host[2][ACCEL_SQUARE_BYTES / 4u];
        uint32_t *a = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET), *b = a + ACCEL_SQUARE_BYTES / 4u;
        uint32_t stride = ACCEL_SQUARE_PITCH / 4u;
        const uint32_t map_row = 320u, w = 120u, h = 80u;
        static const struct
        {
            int32_t sx, sy, sw, sh;
            uint16_t dispersion, saturation, tint_amount;
        } cases[] = {{320, 480, 1920, 1280, 0, 256, 0}, {320, 480, 1920, 1280, 80, 300, 70}, {648, 808, 960, 640, 0, 200, 128},
                     {85, 119, 952, 632, 256, 1024, 256}}; /* in 1/16 texels: 1:1, halved, a fraction off */
        bool same = true, kept = true;
        unsigned worst = 0;
        for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k)
        {
            for (uint32_t y = 0; y < 300u; ++y)
                for (uint32_t x = 0; x < ACCEL_SQUARE; ++x)
                {
                    a[y * stride + x] = host[0][y * stride + x] = (x * 5u & 255u) << 24 | (y * 3u & 255u) << 16 | (x ^ y) << 8 | 0x40u;
                    b[y * stride + x] = host[1][y * stride + x] = 0xFF000000u | (x * 9u & 255u) << 16 | (y * 7u & 255u) << 8 | ((x + 2u * y) & 255u);
                }
            for (uint32_t j = 0; j < h; ++j)
                for (uint32_t i = 0; i < w; ++i)
                {
                    int32_t dx = (int32_t)((i * 13u + j * 7u) % 61u) - 30, dy = (int32_t)((i * 5u + j * 11u) % 49u) - 24;
                    uint32_t cover = i < 4u ? i * 80u : j > 76u ? (80u - j) * 60u : 255u;
                    b[(map_row + j) * stride + i] = host[1][(map_row + j) * stride + i] = GPU_LENS_PIXEL(dx, dy, cover);
                }
            gpu_lens_t lens = {.x = 10, .y = 12, .w = (int32_t)w, .h = (int32_t)h, .sx = cases[k].sx, .sy = cases[k].sy,
                               .sw = cases[k].sw, .sh = cases[k].sh, .cx = 0, .cy = 0, .cw = 125, .ch = 85,
                               .tint = 0x3080C0u, .tint_amount = cases[k].tint_amount, .saturation = cases[k].saturation,
                               .dispersion = cases[k].dispersion};
            lens.source = (gpu_surface_t){.shm = 1, .offset = 0, .pitch = ACCEL_SQUARE_PITCH, .width = ACCEL_SQUARE, .height = 300u};
            lens.map = (gpu_surface_t){.shm = 1, .offset = map_row * ACCEL_SQUARE_PITCH, .pitch = ACCEL_SQUARE_PITCH, .width = w, .height = h};
            lens.target = (gpu_surface_t){.offset = 0, .pitch = ACCEL_SQUARE_PITCH, .width = ACCEL_SQUARE, .height = ACCEL_SQUARE};
            render_op_t r;
            same &= render_lens_from(&lens, &r);
            r.source = (render_surface_t){other.gtt, ACCEL_SQUARE_PITCH, ACCEL_SQUARE, 300u};
            r.map = (render_surface_t){other.gtt + map_row * ACCEL_SQUARE_PITCH, ACCEL_SQUARE_PITCH, w, h};
            if (render_draw(&render, &square, &r, 1, 50) != RENDER_OK)
            {
                same = false;
                continue;
            }
            gpu_sim_surface_t t = {.at = host_at, .context = host[0], .surface = lens.target};
            gpu_sim_surface_t s = {.at = host_at, .context = host[1], .surface = lens.source};
            gpu_sim_surface_t m = {.at = host_at, .context = host[1], .surface = lens.map};
            same &= gpu_sim_lens(&t, &s, &m, &lens) == 0;
            for (uint32_t y = 0; y < 120u; ++y)
                for (uint32_t x = 0; x < 160u; ++x)
                {
                    kept &= a[y * stride + x] >> 24 == (x * 5u & 255u); /* the alpha byte is never written */
                    for (unsigned shift = 0; shift < 32; shift += 8)
                    {
                        uint32_t g = a[y * stride + x] >> shift & 255u, e = host[0][y * stride + x] >> shift & 255u;
                        unsigned d = g > e ? g - e : e - g;
                        if (d > worst)
                            worst = d;
                    }
                }
        }
        if (worst > 3u)
            printf("     the lens of the processor's GPU differs by up to %u\n", worst);
        check(same && worst <= 3u, "render: the lens program and gpu_sim_lens draw the same lenses (moves, scaling, dispersion, clip; within 3)");
        check(kept, "render: a lens keeps the target's alpha byte (windows' clearness)");

        /* refusals */
        gpu_lens_t good = {.x = 0, .y = 0, .w = 16, .h = 16, .sw = 256, .sh = 256, .cw = 16, .ch = 16, .saturation = 256,
                           .map = {.width = 16, .height = 16, .pitch = 64}};
        render_op_t r;
        bool refused = render_lens_from(&good, &r);
        gpu_lens_t bad = good;
        bad.saturation = GPU_LENS_SATURATION_MAX + 1u;
        refused &= !render_lens_from(&bad, &r);
        bad = good;
        bad.tint_amount = 257;
        refused &= !render_lens_from(&bad, &r);
        bad = good;
        bad.dispersion = 300;
        refused &= !render_lens_from(&bad, &r);
        bad = good;
        bad.reserved = 1;
        refused &= !render_lens_from(&bad, &r);
        bad = good;
        bad.map.width = 17; /* the map is the lens's size */
        refused &= !render_lens_from(&bad, &r);
        check(refused, "render: a program's lens has its map's size, saturation, tint and dispersion in range");
        int error;
        render_lens_from(&good, &r);
        r.source = other;
        r.map = (render_surface_t){other.gtt + 400u * ACCEL_SQUARE_PITCH, ACCEL_SQUARE_PITCH, 16u, 16u};
        render_op_t pair[2] = {r, r};
        pair[1].x = 100;
        refused = render_build(&render, &square, pair, 2, &error) == 0 && error == RENDER_BAD_OP;
        render_op_t self = r;
        self.source = square; /* it would read what it writes */
        refused &= render_build(&render, &square, &self, 1, &error) == 0 && error == RENDER_BAD_OP;
        self = r;
        self.map = (render_surface_t){square.gtt, ACCEL_SQUARE_PITCH, 16u, 16u};
        refused &= render_build(&render, &square, &self, 1, &error) == 0 && error == RENDER_BAD_OP;
        self = r;
        self.map.width = 15;
        refused &= render_build(&render, &square, &self, 1, &error) == 0 && error == RENDER_BAD_OP;
        self = r;
        self.solid = true;
        refused &= render_build(&render, &square, &self, 1, &error) == 0 && error == RENDER_BAD_OP;
        self = r;
        self.map.gtt = 0x08000000u; /* where the GPU may not read */
        refused &= render_build(&render, &square, &self, 1, &error) == 0 && error == RENDER_BAD_SOURCE;
        render_op_t with_copy[2] = {r, {.mode = RENDER_COPY, .x = 50, .y = 50, .w = 8, .h = 8, .source = other, .sw = 8, .sh = 8}};
        check(refused && render_build(&render, &square, with_copy, 2, &error) && error == RENDER_OK,
              "render: one lens a batch, reading neither its target nor where the GPU may not; other rectangles may join it");
        gpu_sim_surface_t t = {.at = host_at, .context = host[0], .surface = good.map};
        good.sx = 1; /* past its source by 1/16 texel */
        good.source = good.map;
        check(gpu_sim_lens(&t, &t, &t, &good) == GPU_SIM_BAD, "gpu_sim: a lens's source rectangle lies in its surface");
    }

    /* blurs (G4b): the program the kernel builds for each radius, run by the simulated EU */
    {
        uint32_t *src = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES);
        uint32_t *dst = (uint32_t *)(sim_area + ACCEL_SCRATCH_OFFSET), stride = ACCEL_SQUARE_PITCH / 4u;
        for (uint32_t y = 0; y < ACCEL_SQUARE; ++y)
            for (uint32_t x = 0; x < ACCEL_SQUARE; ++x)
                src[y * stride + x] = ((x * 37u + y * 11u) % 7u < 3u ? 0xF0u : 0x08u) << 24 | ((x >> 2 ^ y >> 3) & 1u ? 0xE0u : 0x10u) << 16 |
                                      ((x * x + y) % 13u * 19u) << 8 | (y % 9u < 4u ? 0xFFu : 0x00u);
        unsigned worst = 0, worst_coarse = 0;
        bool drew = true;
        for (unsigned coarse = 0; coarse < 2; ++coarse)
        {
            sim3d_coarse = coarse != 0;
            for (uint32_t radius = 1; radius <= RENDER_BLUR_MAX; ++radius)
                for (unsigned columns = 0; columns < 2; ++columns)
                {
                    render_op_t op = {.mode = columns ? RENDER_BLUR_COLUMNS : RENDER_BLUR_ROWS, .alpha = (uint8_t)radius,
                                      .x = 0, .y = 0, .w = 64, .h = 48, .source = other, .sx = columns ? 100 : 0,
                                      .sy = columns ? 0 : 200, .sw = 64, .sh = 48};
                    drew &= render_draw(&render, &square, &op, 1, 50) == RENDER_OK;
                    for (int32_t y = 0; y < op.h; ++y)
                        for (int32_t x = 0; x < op.w; ++x)
                        {
                            int32_t px = op.sx + x, py = op.sy + y;
                            uint32_t sum[4] = {0, 0, 0, 0}, n = 2u * radius + 1u;
                            for (int32_t d = -2 * (int32_t)radius; d <= 2 * (int32_t)radius; ++d)
                            {
                                int32_t qx = columns ? px : px + d, qy = columns ? py + d : py;
                                qx = qx < 0 ? 0 : qx > 511 ? 511 : qx;
                                qy = qy < 0 ? 0 : qy > 511 ? 511 : qy;
                                uint32_t pixel = src[(uint32_t)qy * stride + (uint32_t)qx], weight = n - (uint32_t)(d < 0 ? -d : d);
                                for (unsigned k = 0; k < 4; ++k)
                                    sum[k] += weight * (pixel >> (8 * k) & 255u);
                            }
                            for (unsigned k = 0; k < 4; ++k)
                            {
                                uint32_t want = (sum[k] + n * n / 2u) / (n * n), got = dst[(uint32_t)y * stride + (uint32_t)x] >> (8 * k) & 255u;
                                unsigned diff = got > want ? got - want : want - got;
                                if (coarse)
                                    worst_coarse = diff > worst_coarse ? diff : worst_coarse;
                                else
                                    worst = diff > worst ? diff : worst;
                            }
                        }
                }
        }
        sim3d_coarse = false;
        if (worst > 1u || worst_coarse > 4u)
            printf("     the blurs differ from two box blurs by up to %u (%u with the sampler 1/64 pixel off)\n", worst, worst_coarse);
        check(drew && worst <= 1u && worst_coarse <= 4u,
              "render: blurs of each radius 1..12, rows and columns, are two box blurs (within 1; 4 with Ironlake's sampler)");

        /* two box blurs of radius r one after the other are what render_blur_expect gives */
        uint32_t line[64], once[64], twice[64];
        for (unsigned i = 0; i < 64; ++i)
            line[i] = (i * 53u % 17u < 6u ? 0xFF000000u : 0x10000000u) | (i * 7u & 255u);
        bool exact = true;
        for (uint32_t radius = 1; radius <= 12; ++radius)
        {
            uint32_t *from = line, *to = once;
            for (unsigned pass = 0; pass < 2; ++pass, from = once, to = twice)
                for (int32_t i = 0; i < 64; ++i)
                {
                    uint32_t sum[4] = {0, 0, 0, 0}, n = 2u * radius + 1u, out = 0;
                    for (int32_t d = -(int32_t)radius; d <= (int32_t)radius; ++d)
                    {
                        int32_t j = i + d < 0 ? 0 : i + d > 63 ? 63 : i + d;
                        for (unsigned k = 0; k < 4; ++k)
                            sum[k] += from[j] >> (8 * k) & 255u;
                    }
                    for (unsigned k = 0; k < 4; ++k)
                        out |= (sum[k] * 1000u / n + 500u) / 1000u << (8 * k);
                    to[i] = out;
                }
            for (int32_t i = 2 * (int32_t)radius; i < 64 - 2 * (int32_t)radius; ++i)
            {
                line_ctx_t c = {line, i};
                uint32_t want = render_blur_expect(radius, line_texel, &c);
                for (unsigned k = 0; k < 32; k += 8)
                {
                    uint32_t a = want >> k & 255u, b = twice[i] >> k & 255u;
                    exact &= (a > b ? a - b : b - a) <= 1u;
                }
            }
        }
        check(exact, "render: a blur is two box blurs of its radius (away from the edges, within 1 for rounding)");

        render_op_t blur = {.mode = RENDER_BLUR_ROWS, .alpha = 2, .w = 16, .h = 16, .source = other, .sw = 16, .sh = 16};
        bool refused = true;
        render_op_t b2 = blur;
        b2.source = square; /* reads what it writes */
        refused &= !render_build(&render, &square, &b2, 1, &error) && error == RENDER_BAD_OP;
        b2 = blur;
        b2.sw = 8;
        refused &= !render_build(&render, &square, &b2, 1, &error) && error == RENDER_BAD_OP;
        b2 = blur;
        b2.alpha = 0;
        refused &= !render_build(&render, &square, &b2, 1, &error) && error == RENDER_BAD_OP;
        b2.alpha = RENDER_BLUR_MAX + 1u;
        refused &= !render_build(&render, &square, &b2, 1, &error) && error == RENDER_BAD_OP;
        b2 = blur;
        b2.solid = true;
        refused &= !render_build(&render, &square, &b2, 1, &error) && error == RENDER_BAD_OP;
        render_op_t pair[2] = {blur, blur};
        pair[1].alpha = 3;
        refused &= !render_build(&render, &square, pair, 2, &error) && error == RENDER_BAD_OP;
        pair[1].mode = RENDER_BLUR_COLUMNS; /* the other way may have its own radius */
        refused &= render_build(&render, &square, pair, 2, &error) != 0;
        check(refused, "render: a blur reads no target, is unscaled, of radius 1..12, one radius each way per batch");

        /* the WM state must give the program the registers it uses */
        uint32_t *wm = (uint32_t *)(sim_area + ACCEL_STATE_OFFSET + RENDER_WM_BLUR);
        uint32_t kept = *wm;
        *wm = (kept & ~0xEu) | 1u << 1; /* 32 registers */
        bool hung = render_draw(&render, &square, &blur, 1, 20) == RENDER_HANG;
        *wm = kept;
        check(hung, "render: the simulated EU stops a program using registers its state does not give it");
        rcs_reset();
        accel_start(&accel, &rcs_ops);
        render_start(&render, &accel);
    }

    /* a pipeline that tints wrongly only loses tinting, also when it starts again */
    sim3d_wrong_tint = true;
    {
        bool passed = render_self_test(&render) == RENDER_OK && render.ready && render.modes_off == 1u << RENDER_TINT &&
                      render.extra_got != render.extra_want;
        sim3d_wrong_tint = false;
        render_op_t tint = {.mode = RENDER_TINT, .solid = true, .color = 0xFF808080u, .w = 8, .h = 8};
        render_op_t invert = {.mode = RENDER_INVERT, .solid = true, .color = 0xFF808080u, .w = 8, .h = 8};
        passed &= !render_build(&render, &square, &tint, 1, &error) && error == RENDER_BAD_OP &&
                  render_build(&render, &square, &invert, 1, &error) != 0;
        passed &= render_start(&render, &accel) == RENDER_OK && render.modes_off == 1u << RENDER_TINT;
        check(passed, "render: a mode whose own check fails is turned off alone, and stays off");
        render.modes_off = 0;
    }

    /* a pipeline that blends wrongly fails the self-test; a hang stops it */
    sim3d_wrong = true;
    check(render_self_test(&render) == RENDER_WRONG && !render.ready && render.failed_check == 3u,
          "render: the self-test notices wrong blending (check 3, alpha)");
    sim3d_wrong = false;
    rcs_reset();
    accel_start(&accel, &rcs_ops);
    render_start(&render, &accel);
    bad = op;
    bad.mode = RENDER_OVER;
    *(uint32_t *)(sim_area + ACCEL_STATE_OFFSET + RENDER_CC_STATE + RENDER_OVER * 64u + 24u) |= 0x1Fu << 24; /* a factor it does not know */
    check(render_draw(&render, &square, &bad, 1, 20) == RENDER_HANG && !render.ready && !accel.ready && sim_hang,
          "render: a batch that hangs turns the pipeline and the ring off");
    check(render_draw(&render, &square, &op, 1, 20) == RENDER_NOT_READY, "render: and nothing more is drawn");
}

/* A monitor's EDID: 1920x1080 at 60 Hz (148.5 MHz, CEA-861 timings, both syncs positive) */
static void make_monitor_edid(uint8_t edid[128], bool digital)
{
    memset(edid, 0, 128);
    static const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
    memcpy(edid, header, 8);
    uint16_t maker = (uint16_t)(('D' - 'A' + 1) << 10 | ('E' - 'A' + 1) << 5 | ('L' - 'A' + 1));
    edid[8] = (uint8_t)(maker >> 8);
    edid[9] = (uint8_t)maker;
    edid[10] = 0x34;
    edid[11] = 0x12;
    edid[17] = 25;
    edid[18] = 1;
    edid[19] = 3;
    edid[20] = digital ? 0x80 : 0x0E;
    edid[21] = 53;
    edid[22] = 30;
    uint8_t *d = edid + 54;
    uint32_t clock = 14850, hactive = 1920, hblank = 280, vactive = 1080, vblank = 45;
    d[0] = (uint8_t)clock;
    d[1] = (uint8_t)(clock >> 8);
    d[2] = (uint8_t)hactive;
    d[3] = (uint8_t)hblank;
    d[4] = (uint8_t)((hactive >> 8) << 4 | hblank >> 8);
    d[5] = (uint8_t)vactive;
    d[6] = (uint8_t)vblank;
    d[7] = (uint8_t)((vactive >> 8) << 4 | vblank >> 8);
    d[8] = 88;
    d[9] = 44;
    d[10] = 4 << 4 | 5;
    d[11] = 0;
    d[17] = 0x1E; /* digital separate sync, vsync and hsync positive */
    uint8_t *name = edid + 54 + 18;
    name[3] = 0xFC;
    memcpy(name + 5, "DELL U2312\n  ", 13);
    uint8_t sum = 0;
    for (int i = 0; i < 127; ++i)
        sum = (uint8_t)(sum + edid[i]);
    edid[127] = (uint8_t)(0x100 - sum);
}

/* The panel on pipe A at 1366x768, as GPU.DRV leaves it after the native mode */
static void panel_running(void)
{
    memset(regs, 0, sizeof(regs));
    regs[0x60000u / 4] = 1365u | 1525u << 16;
    regs[0x6000Cu / 4] = 767u | 789u << 16;
    regs[PIPEASRC / 4] = 1365u << 16 | 767u;
    regs[PIPEACONF / 4] = PIPE_ENABLE | PIPE_STATE;
    regs[DSPACNTR / 4] = DISPLAY_PLANE_ENABLE | 6u << 26;
    regs[DSPASTRIDE / 4] = 5504;
    regs[FDI_PLL_BIOS_0 / 4] = 25; /* 270 MHz */
    regs[PCH_DREF_CONTROL / 4] = 2u << 9 | 2u << 11 | 2u; /* non-spread, SSC on (the panel) */
    regs[WM1_LP / 4] = WM_LP_ENABLE | 0x123u;
    regs[WM2_LP / 4] = WM_LP_ENABLE | 0x234u;
    regs[WM3_LP / 4] = WM_LP_ENABLE | 0x345u;
    regs[PCH_PP_CONTROL / 4] = PP_UNLOCK | PP_POWER_ON | PP_BACKLIGHT;
    regs[PCH_PP_STATUS / 4] = PP_ON;
    regs[PCH_ADPA / 4] = 0x00F40000u; /* the CRT hotplug bits the firmware set, the DAC off */
    fdi_deaf = fdi_no_symbols = no_dpll_clock = panel_dead = false;
    slow_read_ms = 0;
    denied_write = false;
}

static void test_output(void)
{
    /* the DPLL: every common clock, within 0.585%, inside Linux's limits for Ironlake */
    static const uint32_t clocks[] = {25175, 40000, 65000, 74250, 83500, 106500, 108000, 119000, 138500,
                                      146250, 148500, 154000, 162000, 193250, 241500, 268500, 297000, 348500};
    bool all = true;
    for (unsigned i = 0; i < sizeof(clocks) / sizeof(clocks[0]); ++i)
    {
        gpu_dpll_t d;
        bool ok = gpu_dpll_find(clocks[i], &d);
        uint32_t m = 5u * (d.m1 + 2u) + d.m2 + 2u;
        uint32_t vco = GPU_DPLL_REFCLK_KHZ * m / (d.n + 2u);
        uint32_t dot = vco / (d.p1 * d.p2);
        uint32_t error = dot > clocks[i] ? dot - clocks[i] : clocks[i] - dot;
        ok = ok && d.n >= 1 && d.n <= 5 && d.m1 >= 12 && d.m1 <= 22 && d.m2 >= 5 && d.m2 <= 9 && d.m1 > d.m2 &&
             m >= 79 && m <= 127 && d.p1 >= 1 && d.p1 <= 8 && vco >= 1760000u && vco <= 3510000u &&
             d.p2 == (clocks[i] < 225000u ? 10u : 5u) && error * 1000u <= clocks[i] * 6u;
        if (!ok)
            printf("  DPLL for %u kHz: n %u m1 %u m2 %u p1 %u p2 %u gives %u\n", clocks[i], d.n, d.m1, d.m2, d.p1, d.p2, dot);
        all = all && ok;
    }
    check(all, "output: DPLL dividers for every common clock, within 0.6%");
    gpu_dpll_t dpll;
    check(!gpu_dpll_find(24000, &dpll) && !gpu_dpll_find(351000, &dpll), "output: no DPLL outside 25 to 350 MHz");
    gpu_dpll_find(148500, &dpll);
    uint32_t control = gpu_dpll_control(&dpll, false);
    check((control & DPLL_VCO_ENABLE) && (control & DPLL_MODE_DAC_SERIAL) && !(control & DPLL_SDVO_HIGH_SPEED) &&
              (control >> DPLL_P1_SHIFT & 0xFFu) == 1u << (dpll.p1 - 1u) && (control & 0xFFu) == 1u << (dpll.p1 - 1u) &&
              !(control & (3u << 13)),
          "output: DPLL_B for VGA: DAC mode, p1 as a bit twice, the non-spread reference");
    check(gpu_dpll_control(&dpll, true) & DPLL_SDVO_HIGH_SPEED, "output: HDMI's DPLL has the high-speed clock");
    check((gpu_dpll_fp(&dpll) & 0x3F3F3Fu) == (dpll.n << 16 | dpll.m1 << 8 | dpll.m2), "output: FPB0 holds n, m1, m2");

    /* FDI */
    gpu_fdi_t fdi;
    check(gpu_fdi_plan(148500, 24, 270000, &fdi) && fdi.lanes == 2, "output: 1080p takes 2 FDI lanes");
    double data = (double)fdi.data_m / fdi.data_n, link = (double)fdi.link_m / fdi.link_n;
    check(data > 0.8249 && data < 0.8251 && link > 0.5499 && link < 0.5501 && fdi.data_n <= 0xFFFFFFu &&
              fdi.link_n <= 0xFFFFFFu && fdi.data_m <= 0xFFFFFFu,
          "output: FDI's data and link M/N in 24 bits");
    check(gpu_fdi_plan(65000, 24, 270000, &fdi) && fdi.lanes == 1, "output: 1024x768 takes 1 lane");
    check(gpu_fdi_plan(300000, 24, 270000, &fdi) && fdi.lanes == 4, "output: 300 MHz takes 4 lanes");
    check(!gpu_fdi_plan(350000, 24, 270000, &fdi), "output: 350 MHz is more than FDI carries");
    regs[FDI_PLL_BIOS_0 / 4] = 25;
    check(gpu_fdi_link_khz(&ops) == 270000, "output: FDI's link clock from FDI_PLL_BIOS_0");
    regs[FDI_PLL_BIOS_0 / 4] = 0;
    check(gpu_fdi_link_khz(&ops) == 270000, "output: 270 MHz when the register says nothing");

    /* the panel fitter's window */
    gpu_window_t w;
    gpu_fit(1366, 768, 1920, 1080, &w);
    check(w.x == 0 && w.y == 0 && w.width == 1920 && w.height == 1080, "output: 1366x768 fills 1920x1080");
    gpu_fit(1366, 768, 1600, 1200, &w);
    check(w.x == 0 && w.y == 150 && w.width == 1600 && w.height == 900, "output: 1366x768 on 4:3 has bars above and below");
    gpu_fit(1024, 768, 1920, 1080, &w);
    check(w.x == 240 && w.y == 0 && w.width == 1440 && w.height == 1080, "output: 4:3 on 16:9 has bars at the sides");
    check(gpu_wm0(148500) == 13 && gpu_wm0(1000000) == 50 && gpu_wm0(4000000) == 127, "output: WM0 for 1080p, at most 127");

    /* the modes a port takes */
    uint8_t monitor[128];
    make_monitor_edid(monitor, true);
    gpu_edid_t parsed;
    check(gpu_edid_parse(monitor, &parsed) && parsed.mode.width == 1920 && parsed.clock_khz == 148500 &&
              strcmp(parsed.name, "DELL U2312") == 0,
          "output: the monitor's EDID");
    gpu_output_t out = {GPU_PORT_VGA, parsed.mode, parsed.clock_khz, 1366, 768, 0, false};
    check(gpu_output_check(&out, 270000, &dpll, &fdi) == GPU_OUTPUT_OK, "output: 1080p on VGA");
    gpu_output_t bad = out;
    bad.mode.flags |= 0x80u;
    check(gpu_output_check(&bad, 270000, &dpll, &fdi) == GPU_OUTPUT_MODE, "output: interlaced is refused");
    bad = out;
    bad.mode.width = 1280;
    bad.mode.height = 1024;
    check(gpu_output_check(&bad, 270000, &dpll, &fdi) == GPU_OUTPUT_MODE, "output: smaller than the desktop is refused");
    bad = out;
    bad.port = GPU_PORT_HDMIB;
    bad.clock_khz = 200000;
    check(gpu_output_check(&bad, 270000, &dpll, &fdi) == GPU_OUTPUT_MODE, "output: HDMI above 165 MHz is refused");
    bad.port = GPU_PORT_VGA;
    check(gpu_output_check(&bad, 270000, &dpll, &fdi) == GPU_OUTPUT_OK, "output: VGA takes 200 MHz");
    bad.port = GPU_PORTS;
    check(gpu_output_check(&bad, 270000, &dpll, &fdi) == GPU_OUTPUT_PORT, "output: no such port");

    /* VGA: the whole sequence on the simulated chip */
    panel_running();
    strict = true;
    gpu_output_state_t state;
    uint32_t error = gpu_output_enable(&ops, &out, &state);
    check(error == GPU_OUTPUT_OK && state.on, "output: VGA starts");
    check(!denied_write, "output: every write is one the kernel allows");
    check((regs[PIPEBCONF / 4] & PIPE_STATE) && (regs[TRANSBCONF / 4] & TRANS_STATE), "output: pipe B and transcoder B run");
    check(regs[HTOTAL_B / 4] == (1919u | 2199u << 16) && regs[(HTOTAL_B + 8) / 4] == (2007u | 2051u << 16) &&
              regs[(HTOTAL_B + 12) / 4] == (1079u | 1124u << 16) && regs[(HTOTAL_B + 20) / 4] == (1083u | 1088u << 16),
          "output: pipe B's timings from the EDID");
    bool same = true;
    for (unsigned i = 0; i < 6; ++i)
        same = same && regs[(TRANS_HTOTAL_B + 4u * i) / 4] == regs[(HTOTAL_B + 4u * i) / 4];
    check(same, "output: transcoder B has the pipe's timings");
    check(regs[PIPEBSRC / 4] == (1365u << 16 | 767u), "output: pipe B's source is the desktop");
    check(regs[PFB_CTL_1 / 4] == (PF_ENABLE | PF_FILTER_MED_3X3) && regs[PFB_WIN_SZ / 4] == (1920u << 16 | 1080u) &&
              regs[PFB_WIN_POS / 4] == 0,
          "output: panel fitter B scales it to the monitor");
    check((regs[PIPEB_DATA_M1 / 4] & TU_SIZE_MASK) == TU_SIZE_64 && regs[FDI_RXB_TUSIZE1 / 4] == TU_SIZE_64 &&
              (regs[PIPEB_DATA_M1 / 4] & 0xFFFFFFu) == state.fdi.data_m && regs[PIPEB_LINK_N1 / 4] == state.fdi.link_n,
          "output: FDI's M/N and TU size");
    uint32_t tx = regs[FDI_TXB_CTL / 4], rx = regs[FDI_RXB_CTL / 4];
    check((tx & FDI_TX_ENABLE) && (tx & FDI_TRAIN_MASK) == FDI_TRAIN_NONE && (tx & FDI_TX_ENHANCE_FRAME) &&
              (tx & FDI_TX_PLL_ENABLE) && (tx & FDI_WIDTH_MASK) == FDI_WIDTH(2),
          "output: FDI TX trained, 2 lanes, normal pattern");
    check((rx & FDI_RX_ENABLE) && (rx & FDI_TRAIN_MASK) == FDI_TRAIN_NONE && (rx & FDI_RX_ENHANCE_FRAME) &&
              (rx & FDI_RX_PLL_ENABLE) && (rx & FDI_RX_PCDCLK) && (rx & FDI_WIDTH_MASK) == FDI_WIDTH(2) &&
              !(rx & FDI_RX_BPC_MASK),
          "output: FDI RX trained, PCDclk, 8 bits a color");
    check(regs[FDI_RXB_CHICKEN / 4] == (FDI_CHICKEN_OVR | FDI_CHICKEN_EN), "output: FDI's clock pointer is on");
    check(regs[PCH_DPLL_B / 4] == gpu_dpll_control(&state.dpll, false) && regs[PCH_FPB0 / 4] == gpu_dpll_fp(&state.dpll),
          "output: DPLL B runs the monitor's clock");
    check(regs[PCH_ADPA / 4] == (0x00F40000u | ADPA_DAC_ENABLE | ADPA_PIPE_B | SYNC_HSYNC_HIGH | SYNC_VSYNC_HIGH),
          "output: the DAC on pipe B with positive syncs, hotplug bits kept");
    check(!(regs[WM1_LP / 4] & WM_LP_ENABLE) && !(regs[WM2_LP / 4] & WM_LP_ENABLE) && !(regs[WM3_LP / 4] & WM_LP_ENABLE) &&
              regs[WM0_PIPEB / 4] == (13u << 16 | 8u),
          "output: low-power watermarks off, WM0 of pipe B set");
    check((regs[PIPEACONF / 4] & PIPE_ENABLE) && regs[PIPEASRC / 4] == (1365u << 16 | 767u) &&
              (regs[PCH_PP_STATUS / 4] & PP_ON) && !(regs[DSPBCNTR / 4] & DISPLAY_PLANE_ENABLE),
          "output: the panel's pipe untouched, plane B left to the kernel");
    gpu_output_disable(&ops, &state);
    check(!(regs[PIPEBCONF / 4] & PIPE_ENABLE) && !(regs[TRANSBCONF / 4] & TRANS_ENABLE) &&
              !(regs[PCH_ADPA / 4] & ADPA_DAC_ENABLE) && regs[PCH_DPLL_B / 4] == 0 && regs[PFB_CTL_1 / 4] == 0 &&
              !(regs[FDI_TXB_CTL / 4] & (FDI_TX_ENABLE | FDI_TX_PLL_ENABLE)) &&
              !(regs[FDI_RXB_CTL / 4] & (FDI_RX_ENABLE | FDI_RX_PLL_ENABLE | FDI_RX_PCDCLK)) && !state.on,
          "output: off again, all of pipe B's path");
    check(regs[WM1_LP / 4] == (WM_LP_ENABLE | 0x123u) && regs[WM3_LP / 4] == (WM_LP_ENABLE | 0x345u),
          "output: the low-power watermarks come back");
    check(!denied_write, "output: disabling writes only allowed registers");

    /* HDMI */
    panel_running();
    out.port = GPU_PORT_HDMIB;
    check(gpu_output_enable(&ops, &out, &state) == GPU_OUTPUT_OK, "output: HDMI B starts");
    check(regs[PCH_HDMIB / 4] == (HDMI_ENABLE | HDMI_PIPE_B | HDMI_ENCODING_TMDS | SYNC_HSYNC_HIGH | SYNC_VSYNC_HIGH) &&
              (regs[PCH_DPLL_B / 4] & DPLL_SDVO_HIGH_SPEED) && !(regs[PCH_ADPA / 4] & ADPA_DAC_ENABLE),
          "output: HDMI B on pipe B, TMDS (DVI) signalling, high-speed clock");
    gpu_output_disable(&ops, &state);
    check(!(regs[PCH_HDMIB / 4] & (HDMI_ENABLE | HDMI_PIPE_B)), "output: HDMI B off and back on transcoder A");

    /* failures leave nothing running */
    panel_running();
    fdi_deaf = true;
    check(gpu_output_enable(&ops, &out, &state) == GPU_OUTPUT_TRAIN1 && !state.on && state.failed_at == GPU_OUTPUT_TRAIN1,
          "output: no bit lock is a failed training");
    check(!(regs[PIPEBCONF / 4] & PIPE_ENABLE) && !(regs[FDI_TXB_CTL / 4] & FDI_TX_ENABLE) && regs[PCH_DPLL_B / 4] == 0 &&
              !(regs[PCH_HDMIB / 4] & HDMI_ENABLE) && regs[WM1_LP / 4] == (WM_LP_ENABLE | 0x123u),
          "output: after it, pipe B is off and the watermarks are back");
    panel_running();
    fdi_no_symbols = true;
    check(gpu_output_enable(&ops, &out, &state) == GPU_OUTPUT_TRAIN2 && !(regs[PIPEBCONF / 4] & PIPE_ENABLE),
          "output: no symbol lock fails too");
    panel_running();
    regs[PCH_ADPA / 4] = ADPA_DAC_ENABLE; /* the firmware shows the panel's pipe on VGA too */
    out.port = GPU_PORT_VGA;
    uint32_t before = pipe_b_writes;
    check(gpu_output_enable(&ops, &out, &state) == GPU_OUTPUT_BUSY && pipe_b_writes == before &&
              regs[PCH_ADPA / 4] == ADPA_DAC_ENABLE,
          "output: a port on pipe A is not taken");
    panel_running();
    regs[PIPEBCONF / 4] = PIPE_ENABLE | PIPE_STATE; /* the firmware's clone on pipe B */
    regs[TRANSBCONF / 4] = TRANS_ENABLE | TRANS_STATE;
    regs[PCH_ADPA / 4] = ADPA_DAC_ENABLE | ADPA_PIPE_B;
    regs[PCH_DPLL_B / 4] = DPLL_VCO_ENABLE;
    check(gpu_output_enable(&ops, &out, &state) == GPU_OUTPUT_OK && (regs[PIPEBCONF / 4] & PIPE_STATE),
          "output: the firmware's pipe B is stopped and started again for the monitor");
    gpu_output_disable(&ops, &state);
    regs[DSPBCNTR / 4] = 0;

    /* the pipe runs on DPLL B's clock: it starts first */
    panel_running();
    no_dpll_clock = true;
    slow_read_ms = 400;
    sim_ms = 0;
    check(gpu_output_enable(&timed_ops, &out, &state) == GPU_OUTPUT_OK && sim_ms < 1000,
          "output: DPLL B runs before pipe B starts");
    gpu_output_disable(&timed_ops, &state);
    /* a pipe that never gets a clock: its slow reads end the wait by the clock, not by 100 of them */
    panel_running();
    no_dpll_clock = true;
    slow_read_ms = 400;
    regs[PCH_DREF_CONTROL / 4] = 0; /* (and the reference clock is turned on) */
    sim_ms = 0;
    out.port = GPU_PORT_VGA;
    { /* DPLL B never runs: the simulated register drops its enable */
        gpu_output_state_t failed;
        uint32_t polls_before = pauses;
        gpu_ops_t broken = timed_ops;
        broken.write = sim_write_no_pll;
        uint32_t e = gpu_output_enable(&broken, &out, &failed);
        check(e != GPU_OUTPUT_OK && failed.took_ms < 5000 && pauses - polls_before < 400,
              "output: a pipe without a clock fails within seconds, not minutes");
        check(failed.seen[0] == PIPE_ENABLE && !(failed.seen[5] & DPLL_VCO_ENABLE) && failed.seen[5] && !(regs[PIPEBCONF / 4] & PIPE_ENABLE),
              "output: the failure keeps PIPEBCONF and DPLL_B as they were, then stops the pipe");
        check((regs[PCH_DREF_CONTROL / 4] & DREF_NONSPREAD_MASK) == DREF_NONSPREAD_ENABLE,
              "output: the non-spread reference clock is turned on");
    }
    slow_read_ms = 0;
    no_dpll_clock = false;

    /* power saving: dimming on battery and the rest before the screens go dark */
    {
        bool round_trip = true;
        for (uint32_t shown = 5; shown <= 70; ++shown)
            round_trip = round_trip && gpu_dimmed_level(gpu_undimmed_level(shown, 70), 70) == shown;
        check(gpu_dimmed_level(80, 70) == 56 && gpu_dimmed_level(5, 70) == 5 && gpu_dimmed_level(100, 100) == 100 &&
                  gpu_undimmed_level(90, 70) == 100 && round_trip,
              "power: dimmed to 70%, never below 5%; the slider's value shows what the panel shows");
        check(!gpu_rested(0, 0xFFFFFFFFu) && !gpu_rested(10, 599999u) && gpu_rested(10, 600000u) && gpu_rested(1, 60000u) &&
                  !gpu_rested(1000, 0xFFFFFFFFu),
              "power: dark after the minutes of rest, never with 0");
    }

    /* the panel as the second screen: the firmware showed the desktop on HDMI C (pipe A,
       1024x768) and left the panel dark */
    {
        gpu_dpll_t lv;
        bool ok = gpu_dpll_find_lvds(72300, 0, &lv) && lv.p2 == 14 && lv.n >= 1 && lv.n <= 2 && lv.p1 >= 2;
        uint32_t m = 5u * (lv.m1 + 2u) + lv.m2 + 2u;
        ok = ok && m >= 79 && m <= 118 && lv.p1 * lv.p2 >= 28 && lv.p1 * lv.p2 <= 112;
        check(ok && gpu_dpll_find_lvds(162000, 0, &lv) && lv.p2 == 7, "panel: LVDS dividers, one channel at 72 MHz, two at 162");
        check(gpu_dpll_find_lvds(72300, 2, &lv) && lv.p2 == 7, "panel: the firmware's two channels are kept");
        uint32_t c = gpu_dpll_control_lvds(&lv);
        check((c & (3u << 26)) == DPLL_MODE_LVDS && (c & DPLL_LVDS_P2_7) && !(c & DPLL_SDVO_HIGH_SPEED) && (c & DPLL_VCO_ENABLE),
              "panel: DPLL B in LVDS mode, p2 7");
        check(gpu_lvds_channels(0) == 0 && gpu_lvds_channels(LVDS_A0A2_POWER) == 1 &&
                  gpu_lvds_channels(LVDS_A0A2_POWER | LVDS_B0B3_POWER | LVDS_CLKB_POWER) == 2,
              "panel: channels from the LVDS register");
        static uint8_t panel_edid[256];
        make_edid(panel_edid);
        gpu_edid_t pe;
        check(gpu_edid_parse(panel_edid, &pe), "panel: its EDID");
        panel_running();
        regs[PIPEASRC / 4] = 1023u << 16 | 767u;
        regs[PCH_HDMIC / 4] = HDMI_ENABLE | HDMI_ENCODING_TMDS | HDMI_DETECTED; /* the firmware's monitor */
        regs[PCH_PP_CONTROL / 4] = 0;
        regs[PCH_PP_STATUS / 4] = 0;
        regs[PCH_LVDS / 4] = LVDS_A3_POWER; /* off, 8 bits a color */
        regs[BLC_PWM_PCH_CTL2 / 4] = 4648u << 16;
        check(gpu_port_on_pipe_a(&ops) == GPU_PORT_HDMIC, "panel: pipe A drives HDMI C");
        gpu_output_t po = {GPU_PORT_LVDS, pe.mode, pe.clock_khz, 1024, 768, gpu_lvds_channels(regs[PCH_LVDS / 4]), false};
        gpu_output_state_t ps;
        check(gpu_output_enable(&ops, &po, &ps) == GPU_OUTPUT_OK && ps.on, "panel: it starts on pipe B");
        check(!denied_write, "panel: every write is one the kernel allows");
        uint32_t lvds = regs[PCH_LVDS / 4];
        check((lvds & (LVDS_PORT_EN | LVDS_PIPE_B | LVDS_A0A2_POWER | LVDS_A3_POWER)) ==
                      (LVDS_PORT_EN | LVDS_PIPE_B | LVDS_A0A2_POWER | LVDS_A3_POWER) &&
                  !(lvds & LVDS_B0B3_POWER),
              "panel: LVDS on pipe B, one channel, the firmware's 8 bits a color kept");
        check((regs[PCH_DPLL_B / 4] & (3u << 26)) == DPLL_MODE_LVDS && (regs[PCH_PP_STATUS / 4] & PP_ON) &&
                  (regs[PCH_PP_CONTROL / 4] & PP_BACKLIGHT),
              "panel: DPLL B in LVDS mode, the panel powered with its backlight");
        check((regs[BLC_PWM_CPU_CTL2 / 4] & (BLM_PWM_ENABLE | BLM_PIPE_B)) == (BLM_PWM_ENABLE | BLM_PIPE_B) &&
                  (regs[BLC_PWM_PCH_CTL1 / 4] & BLM_PWM_ENABLE),
              "panel: the backlight's PWM on pipe B");
        check(regs[PFB_WIN_POS / 4] == (171u << 16) && regs[PFB_WIN_SZ / 4] == (1024u << 16 | 768u) &&
                  (regs[PCH_HDMIC / 4] & HDMI_ENABLE) && !(regs[PCH_HDMIC / 4] & HDMI_PIPE_B),
              "panel: 4:3 desktop with bars at the sides, the monitor stays on pipe A");
        gpu_output_disable(&ops, &ps);
        check(!(regs[PCH_LVDS / 4] & LVDS_PORT_EN) && !(regs[PCH_PP_STATUS / 4] & PP_ON) &&
                  !(regs[PIPEBCONF / 4] & PIPE_ENABLE) && (regs[PCH_HDMIC / 4] & HDMI_ENABLE),
              "panel: off again, the panel unpowered, the monitor untouched");
        panel_dead = true;
        check(gpu_output_enable(&ops, &po, &ps) == GPU_OUTPUT_PANEL && !(regs[PCH_LVDS / 4] & LVDS_PORT_EN) &&
                  !(regs[PIPEBCONF / 4] & PIPE_ENABLE),
              "panel: a panel that never powers up is a failure with pipe B stopped");
        panel_dead = false;
        regs[PCH_LVDS / 4] = LVDS_PORT_EN | LVDS_A0A2_POWER; /* the panel on pipe A: not taken */
        check(gpu_output_enable(&ops, &po, &ps) == GPU_OUTPUT_BUSY, "panel: an LVDS port on pipe A is not taken");
        regs[PCH_HDMIC / 4] = 0;
        check(gpu_port_on_pipe_a(&ops) == GPU_PORT_NONE, "panel: no monitor on pipe A");
    }

    /* which ports to look at, and the cheap hotplug look */
    panel_running();
    regs[PCH_HDMIB / 4] = 0;
    regs[PCH_HDMIC / 4] = HDMI_DETECTED;
    regs[PCH_HDMID / 4] = 0;
    check(gpu_ports_present(&ops) == (1u << GPU_PORT_VGA | 1u << GPU_PORT_HDMIC),
          "ports: VGA and only the HDMI ports whose strap says they are there");
    {
        bool hotplug = false;
        regs[PCH_PORT_HOTPLUG / 4] = 1u << 12; /* C's detection on */
        regs[SDEISR / 4] = 1u << 9;
        uint32_t reads_before = pauses;
        check(gpu_port_connected(&ops, GPU_PORT_HDMIC, &hotplug) && hotplug && pauses == reads_before,
              "ports: HDMI C with hotplug detection is one register read, no GMBUS");
        regs[SDEISR / 4] = 0;
        check(!gpu_port_connected(&ops, GPU_PORT_HDMIC, &hotplug) && hotplug, "ports: HDMI C unplugged by its live bit");
        regs[PCH_PORT_HOTPLUG / 4] = 0;
        regs[SDEISR / 4] = 0;
    }

    /* the panel's power */
    panel_running();
    check(gpu_panel_power(&ops, false) && !gpu_panel_powered(&ops) &&
              regs[PCH_PP_CONTROL / 4] == PP_UNLOCK,
          "output: the panel goes off, backlight first");
    check(gpu_panel_power(&ops, true) && gpu_panel_powered(&ops) &&
              regs[PCH_PP_CONTROL / 4] == (PP_UNLOCK | PP_POWER_ON | PP_BACKLIGHT),
          "output: and on again");
    check(!denied_write, "output: the panel's power is allowed");
    strict = false;

    /* a quick look for a monitor */
    memset(regs, 0, sizeof(regs));
    edid_of_pin[2] = monitor;
    edid_of_pin[5] = 0;
    pauses = 0;
    check(gpu_gmbus_probe(&ops, 2) && !gpu_gmbus_probe(&ops, 5) && pauses < GMBUS_POLLS + 5,
          "output: a quick look finds the monitor on VGA, none on HDMI");
    edid_of_pin[2] = 0;
    check(gpu_port_pin(GPU_PORT_VGA) == 2 && gpu_port_pin(GPU_PORT_HDMIB) == 5 && gpu_port_pin(GPU_PORT_HDMID) == 6 &&
              gpu_port_register(GPU_PORT_HDMIC) == PCH_HDMIC,
          "output: the ports' pins and registers");
    check(igd_writable(WM0_PIPEB) && igd_writable(FDI_RXB_CHICKEN) && !igd_writable(0x45124u) && !igd_writable(0xC2014u),
          "output: watermarks and FDI's chicken bits writable, no more");
}

/* A monitor at start-up: the firmware drives it on pipe A (1024x768 over HDMI C) and leaves the
   panel dark; GPU.DRV reads that output back, puts the panel on pipe A at its own size, and can
   give the monitor pipe A again as it was */
static void test_panel_back(void)
{
    static uint8_t panel_edid[256];
    make_edid(panel_edid);
    gpu_edid_t pe;
    check(gpu_edid_parse(panel_edid, &pe), "panel back: its EDID");
    panel_running();
    gpu_dpll_t d;
    check(gpu_dpll_find(65000, &d), "panel back: the firmware's 65 MHz");
    regs[0x60000u / 4] = 1023u | 1343u << 16; /* VESA 1024x768 at 60 Hz */
    regs[0x60004u / 4] = 1023u | 1343u << 16;
    regs[0x60008u / 4] = 1047u | 1183u << 16;
    regs[0x6000Cu / 4] = 767u | 805u << 16;
    regs[0x60010u / 4] = 767u | 805u << 16;
    regs[0x60014u / 4] = 770u | 776u << 16;
    regs[PIPEASRC / 4] = 1023u << 16 | 767u;
    regs[DSPASTRIDE / 4] = 4096;
    regs[0xC6040u / 4] = gpu_dpll_fp(&d);
    regs[0xC6014u / 4] = gpu_dpll_control(&d, true);
    regs[0xF0008u / 4] = TRANS_ENABLE | TRANS_STATE;
    regs[0x60100u / 4] = FDI_TX_ENABLE | FDI_TX_PLL_ENABLE | FDI_TRAIN_NONE;
    regs[0xF000Cu / 4] = FDI_RX_ENABLE | FDI_RX_PLL_ENABLE | FDI_TRAIN_NONE;
    regs[PCH_HDMIC / 4] = HDMI_ENABLE | HDMI_ENCODING_TMDS | HDMI_DETECTED;
    regs[PCH_PP_CONTROL / 4] = 0;
    regs[PCH_PP_STATUS / 4] = 0;
    regs[PCH_LVDS / 4] = LVDS_A3_POWER;
    regs[BLC_PWM_CPU_CTL2 / 4] = BLM_PWM_ENABLE | BLM_PIPE_B; /* left on B */
    regs[BLC_PWM_PCH_CTL2 / 4] = 4648u << 16;
    sim_pipe_a = strict = true;
    gpu_output_t fw;
    check(gpu_output_of_pipe_a(&ops, GPU_PORT_HDMIC, &fw) && fw.pipe_a && fw.port == GPU_PORT_HDMIC &&
              fw.mode.width == 1024 && fw.mode.height == 768 && fw.mode.hblank == 320 && fw.mode.vblank == 38 &&
              fw.mode.hsync_offset == 24 && fw.mode.hsync_width == 136 && fw.mode.vsync_offset == 3 &&
              fw.mode.vsync_width == 6 && fw.source_width == 1024 && fw.source_height == 768 &&
              fw.clock_khz > 64600 && fw.clock_khz < 65400,
          "panel back: the firmware's output read back from pipe A");
    uint32_t b_writes = pipe_b_writes;
    gpu_output_t po = {GPU_PORT_LVDS, pe.mode, pe.clock_khz, 1366, 768, gpu_lvds_channels(regs[PCH_LVDS / 4]), true};
    gpu_output_state_t ps;
    check(gpu_output_enable(&ops, &po, &ps) == GPU_OUTPUT_OK && ps.on && ps.pipe_a, "panel back: the panel starts on pipe A");
    check(!denied_write, "panel back: every write is one the kernel allows");
    uint32_t lvds = regs[PCH_LVDS / 4];
    check((lvds & LVDS_PORT_EN) && !(lvds & LVDS_PIPE_B) && !(regs[PCH_HDMIC / 4] & HDMI_ENABLE),
          "panel back: LVDS on pipe A, the monitor's port off");
    check((regs[0xC6014u / 4] & (3u << 26)) == DPLL_MODE_LVDS && regs[PIPEASRC / 4] == (1365u << 16 | 767u) &&
              !(regs[PFA_CTL_1 / 4] & PF_ENABLE) && (regs[0xF0008u / 4] & TRANS_STATE) &&
              regs[0x60000u / 4] == (1365u | (1366u + pe.mode.hblank - 1u) << 16),
          "panel back: DPLL A in LVDS mode, the panel's timings, no fitter, transcoder A runs");
    check(pipe_b_writes == b_writes && !(regs[PIPEBCONF / 4] & PIPE_ENABLE) && regs[PCH_DPLL_B / 4] == 0,
          "panel back: pipe B untouched");
    check((regs[PCH_PP_STATUS / 4] & PP_ON) && (regs[BLC_PWM_CPU_CTL2 / 4] & (BLM_PWM_ENABLE | BLM_PIPE_B)) == BLM_PWM_ENABLE,
          "panel back: powered, the backlight's PWM moved to pipe A");
    /* the way back: the monitor on pipe A as the firmware had it */
    gpu_output_disable(&ops, &ps);
    check(!(regs[PCH_LVDS / 4] & LVDS_PORT_EN) && !(regs[PIPEACONF / 4] & PIPE_ENABLE) && regs[0xC6014u / 4] == 0,
          "panel back: off again, pipe A stopped");
    gpu_output_state_t back;
    check(gpu_output_enable(&ops, &fw, &back) == GPU_OUTPUT_OK && (regs[PCH_HDMIC / 4] & HDMI_ENABLE) &&
              !(regs[PCH_HDMIC / 4] & HDMI_PIPE_B) && regs[0x60000u / 4] == (1023u | 1343u << 16) &&
              regs[0x60008u / 4] == (1047u | 1183u << 16) && !(regs[0xC6014u / 4] & DPLL_MODE_LVDS) &&
              (regs[0xC6014u / 4] & DPLL_SDVO_HIGH_SPEED),
          "panel back: the monitor gets pipe A back with the firmware's timings");
    /* a panel on pipe B is not taken for pipe A */
    gpu_output_disable(&ops, &back);
    regs[PCH_LVDS / 4] = LVDS_PORT_EN | LVDS_PIPE_B | LVDS_A0A2_POWER;
    check(gpu_output_enable(&ops, &po, &ps) == GPU_OUTPUT_BUSY, "panel back: an LVDS port on pipe B is not taken");
    sim_pipe_a = strict = false;
}

int main(void)
{
    static uint8_t panel[256], got[256];
    make_edid(panel);
    edid_of_pin[3] = panel;
    edid_of_pin[2] = 0;

    /* GMBUS: the panel's pins give the EDID, VGA's a NAK */
    check(gpu_gmbus_read(&ops, 3, 0, got, 128), "the EDID reads over GMBUS pin 3");
    check(memcmp(got, panel, 128) == 0, "the EDID read is the panel's");
    check(!active && regs[GMBUS0 / 4] == 0, "GMBUS stops and lets the pins go");
    check(!gpu_gmbus_read(&ops, 2, 0, got, 128), "VGA without a display is a NAK");
    check(!nak, "a NAK is cleared");
    check(gpu_gmbus_read(&ops, 3, 64, got, 8) && memcmp(got, panel + 64, 8) == 0, "a read from an offset");
    misses = GMBUS_TRIES - 1;
    memset(got, 0, sizeof(got));
    check(gpu_gmbus_read(&ops, 3, 0, got, 128) && memcmp(got, panel, 128) == 0,
          "the panel's EDID comes on the last try after DDC misses");
    misses = GMBUS_TRIES;
    check(!gpu_gmbus_read(&ops, 3, 0, got, 128), "more misses than tries give up");
    misses = 0;
    pauses = 0;
    edid_of_pin[6] = 0;
    regs[GMBUS1 / 4] = 0;
    check(!gpu_gmbus_read(&ops, 6, 0, got, 128) && pauses <= GMBUS_TRIES * (GMBUS_POLLS + 10),
          "a port without a display gives up within a few hundred waits");

    gpu_edid_t edid;
    check(gpu_edid_parse(panel, &edid), "the EDID parses");
    check(strcmp(edid.maker, "LGD") == 0, "maker LGD");
    check(edid.product == 0x02D8 && edid.year == 2009, "product and year");
    check(edid.mode.width == 1366 && edid.mode.height == 768, "preferred mode 1366x768");
    check(edid.clock_khz == 69300, "pixel clock 69.3 MHz");
    check(edid.mode.hsync_offset == 48 && edid.mode.hsync_width == 32 && edid.mode.vsync_offset == 3 &&
              edid.mode.vsync_width == 5,
          "sync offsets and widths");
    check(strcmp(edid.name, "LP156WH4") == 0, "monitor name");
    char line[200];
    gpu_edid_line(line, "LVDS panel", &edid);
    check(strcmp(line, "LVDS panel: LGD 0x02D8 \"LP156WH4\" 2009, 34x19 cm, 1366x768 at 69.3 MHz") == 0, line);
    uint8_t damaged[128];
    memcpy(damaged, panel, 128);
    damaged[60] ^= 1;
    check(!gpu_edid_valid(damaged) && !gpu_edid_parse(damaged, &edid), "a damaged checksum is refused");
    damaged[60] ^= 1;
    damaged[0] = 1;
    check(!gpu_edid_valid(damaged), "a wrong header is refused");

    /* Backlight: period 7500 in BLC_PWM_PCH_CTL2, duty in BLC_PWM_CPU_CTL */
    regs[BLC_PWM_PCH_CTL2 / 4] = 7500u << 16 | 0x1234u;
    regs[BLC_PWM_CPU_CTL / 4] = 0xABCD0000u | 7500u;
    check(gpu_backlight_percent(&ops) == 100, "the backlight starts full");
    check(gpu_backlight_set(&ops, 50) == 3750 && (regs[BLC_PWM_CPU_CTL / 4] & 0xFFFFu) == 3750, "50% is half the period");
    check(regs[BLC_PWM_CPU_CTL / 4] >> 16 == 0xABCDu, "the high half of BLC_PWM_CPU_CTL stays");
    check(gpu_backlight_percent(&ops) == 50, "the level reads back as 50%");
    check(gpu_backlight_set(&ops, 0) == 375, "the panel never goes dark: 5% at least");
    check(gpu_backlight_set(&ops, 300) == 7500, "more than 100% is 100%");
    regs[BLC_PWM_PCH_CTL2 / 4] = 0;
    check(gpu_backlight_set(&ops, 50) == 0 && gpu_backlight_percent(&ops) == 0, "no period: no backlight control");

    /* The pipe: 1366x768 to the panel, 1024x768 scaled by the panel fitter */
    regs[0x60000u / 4] = 1365u | 1525u << 16;
    regs[0x6000Cu / 4] = 767u | 789u << 16;
    regs[PIPEASRC / 4] = 1023u << 16 | 767u;
    regs[PIPEACONF / 4] = PIPE_ENABLE;
    regs[PFA_CTL_1 / 4] = PF_ENABLE;
    regs[PFA_WIN_SZ / 4] = 1366u << 16 | 768u;
    regs[DSPACNTR / 4] = DISPLAY_PLANE_ENABLE | 6u << 26;
    regs[DSPASTRIDE / 4] = 4096;
    regs[DSPASURF / 4] = 0x00000000u;
    gpu_pipe_t pipe;
    gpu_pipe_mode(&ops, 0, &pipe);
    check(pipe.active && pipe.plane && pipe.fitted, "pipe A runs a plane through the fitter");
    check(pipe.width == 1366 && pipe.height == 768 && pipe.htotal == 1526 && pipe.vtotal == 790, "the panel's timings");
    check(pipe.source_width == 1024 && pipe.source_height == 768, "the firmware's 1024x768 source");
    gpu_plan_t plan;
    check(gpu_native_plan(&pipe, 256, 0, &plan), "a native plan");
    check(plan.width == 1366 && plan.height == 768 && plan.stride == 5504, "1366x768 with a stride of 5504");
    check(plan.source == (1365u << 16 | 767u), "PIPEASRC for the panel's size");
    check(!gpu_native_plan(&pipe, 4, 0, &plan), "no plan when the aperture is too small");
    uint32_t saved[GPU_SAVED];
    gpu_native_save(&ops, 0, saved);
    gpu_native_plan(&pipe, 256, 0, &plan);
    gpu_native_apply(&ops, 0, &plan);
    check(regs[PFA_CTL_1 / 4] == 0 && regs[PIPEASRC / 4] == plan.source && regs[DSPASTRIDE / 4] == 5504,
          "the fitter goes off, the source and stride change");
    gpu_pipe_mode(&ops, 0, &pipe);
    check(!gpu_native_plan(&pipe, 256, 0, &plan), "nothing more to do at the native size");
    gpu_native_restore(&ops, 0, saved);
    check(regs[PFA_CTL_1 / 4] == PF_ENABLE && regs[PIPEASRC / 4] == (1023u << 16 | 767u) && regs[DSPASTRIDE / 4] == 4096,
          "the old registers come back");
    counting = false;
    check(!gpu_pipe_runs(&ops, 0, 50), "a stopped frame counter: the pipe does not run");
    counting = true;
    check(gpu_pipe_runs(&ops, 0, 50), "a moving frame counter: the pipe runs");

    /* The kernel's rules: display registers yes, rings, GTT and fences no */
    check(igd_writable(0xC5104u) && igd_writable(0x48254u) && igd_writable(0xC8254u), "GMBUS and backlight writable");
    check(igd_writable(0x7019Cu) && igd_writable(0x68080u) && igd_writable(0xE1180u), "planes, fitter and LVDS writable");
    check(!igd_writable(0x2030u) && !igd_writable(0x2034u), "the render ring is not writable");
    check(!igd_writable(0x100000u - 4u) && !igd_writable(0x3000u) && !igd_writable(0x100000u), "fences and beyond not writable");
    check(!igd_writable(0xC5102u), "only whole dwords");
    check(igd_supported(0x8086u, 0x0046u) && igd_supported(0x8086u, 0x0042u) && !igd_supported(0x8086u, 0x0126u),
          "Ironlake only");

    unsigned named_count;
    const gpu_named_t *named = gpu_named(&named_count);
    bool allowed = true;
    for (unsigned i = 0; i < named_count; ++i)
        allowed = allowed && named[i].reg % 4 == 0 && named[i].reg < IGD_REGISTERS_SIZE;
    check(named_count > 40 && allowed, "the report's registers are readable");

    test_output();
    test_panel_back();
    test_flip();
    test_accel();
    test_recover_policy();
    test_gtt();
    test_extend();
    test_render();
    printf("test_gpu: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
