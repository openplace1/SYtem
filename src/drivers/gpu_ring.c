#include "gpu_ring.h"

#define RING_RESERVE 64u   /* bytes kept free before the head, as i915 does */
#define SUBMIT_LIMIT 512u  /* dwords of one submission with its tail */
#define START_MS 50u

static uint32_t reg_read(const accel_ops_t *ops, uint32_t reg)
{
    return ops->read(ops->context, reg);
}

static void reg_write(const accel_ops_t *ops, uint32_t reg, uint32_t value)
{
    ops->write(ops->context, reg, value);
}

static volatile uint32_t *area_dword(const accel_ops_t *ops, uint32_t offset)
{
    return (volatile uint32_t *)(ops->area + offset);
}

/* The first and the end byte of a rectangle, false when it breaks the blitter's limits */
static bool rect_span(uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      uint64_t *first, uint64_t *end)
{
    if (!width || !height || pitch % 4u || !pitch || pitch >= ACCEL_COORD_LIMIT || surface % 4u ||
        x >= ACCEL_COORD_LIMIT || y >= ACCEL_COORD_LIMIT || width > ACCEL_COORD_LIMIT - x ||
        height > ACCEL_COORD_LIMIT - y || (uint64_t)(x + width) * 4u > pitch)
        return false;
    *first = (uint64_t)surface + (uint64_t)y * pitch + (uint64_t)x * 4u;
    *end = (uint64_t)surface + (uint64_t)(y + height - 1u) * pitch + (uint64_t)(x + width) * 4u;
    return true;
}

bool accel_rect_inside(const accel_ops_t *ops, uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y,
                       uint32_t width, uint32_t height)
{
    uint64_t first, end;
    return rect_span(surface, pitch, x, y, width, height, &first, &end) && first >= ops->low && end <= ops->high;
}

static bool rect_readable(const accel_ops_t *ops, uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y,
                          uint32_t width, uint32_t height)
{
    uint64_t first, end;
    if (!rect_span(surface, pitch, x, y, width, height, &first, &end))
        return false;
    if (first >= ops->low && end <= ops->high)
        return true;
    return ops->readable && end <= 0xFFFFFFFFull && ops->readable(ops->context, (uint32_t)first, (uint32_t)end);
}

uint32_t accel_fill(const accel_ops_t *ops, uint32_t *out, uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height, uint32_t color)
{
    if (!accel_rect_inside(ops, surface, pitch, x, y, width, height))
        return 0;
    out[0] = XY_COLOR_BLT;
    out[1] = BLT_DEPTH_32 | BLT_ROP_FILL | pitch;
    out[2] = y << 16 | x;
    out[3] = (y + height) << 16 | (x + width); /* exclusive */
    out[4] = surface;
    out[5] = color;
    return ACCEL_FILL_DWORDS;
}

uint32_t accel_copy(const accel_ops_t *ops, uint32_t *out, uint32_t target, uint32_t target_pitch, uint32_t x,
                    uint32_t y, uint32_t width, uint32_t height, uint32_t source, uint32_t source_pitch, uint32_t sx,
                    uint32_t sy)
{
    if (!accel_rect_inside(ops, target, target_pitch, x, y, width, height) ||
        !rect_readable(ops, source, source_pitch, sx, sy, width, height))
        return 0;
    out[0] = XY_SRC_COPY_BLT;
    out[1] = BLT_DEPTH_32 | BLT_ROP_COPY | target_pitch;
    out[2] = y << 16 | x;
    out[3] = (y + height) << 16 | (x + width);
    out[4] = target;
    out[5] = sy << 16 | sx;
    out[6] = source_pitch;
    out[7] = source;
    return ACCEL_COPY_DWORDS;
}

bool accel_ring_put(accel_t *accel, uint32_t head, const uint32_t *dwords, uint32_t count)
{
    const accel_ops_t *ops = accel->ops;
    uint32_t padded = count + (count & 1u); /* the tail moves in qwords */
    uint32_t bytes = padded * 4u;
    head &= RING_HEAD_MASK;
    if (head >= ACCEL_RING_BYTES || bytes + RING_RESERVE > ACCEL_RING_BYTES)
        return false;
    uint32_t free = head == accel->tail ? ACCEL_RING_BYTES : (head + ACCEL_RING_BYTES - accel->tail) % ACCEL_RING_BYTES;
    uint32_t space = free > RING_RESERVE ? free - RING_RESERVE : 0;
    uint32_t wrap = accel->tail + bytes > ACCEL_RING_BYTES ? ACCEL_RING_BYTES - accel->tail : 0;
    if (bytes + wrap > space)
        return false;
    for (uint32_t i = 0; i < wrap; i += 4u)
        *area_dword(ops, accel->tail + i) = MI_NOOP;
    if (wrap)
        accel->tail = 0;
    for (uint32_t i = 0; i < padded; ++i)
        *area_dword(ops, accel->tail + i * 4u) = i < count ? dwords[i] : MI_NOOP;
    accel->tail = (accel->tail + bytes) % ACCEL_RING_BYTES;
    return true;
}

uint32_t accel_done(const accel_t *accel)
{
    return *area_dword(accel->ops, ACCEL_HWS_OFFSET + ACCEL_SEQNO_INDEX * 4u);
}

static bool past(const accel_ops_t *ops, uint64_t since, uint32_t ms)
{
    return ops->cycles(ops->context) - since > (uint64_t)ms * ops->cycles_per_ms;
}

static void pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}

uint32_t accel_submit(accel_t *accel, const uint32_t *dwords, uint32_t count)
{
    if (!accel->ready || count + 5u > SUBMIT_LIMIT)
        return 0;
    const accel_ops_t *ops = accel->ops;
    static uint32_t list[SUBMIT_LIMIT];
    for (uint32_t i = 0; i < count; ++i)
        list[i] = dwords[i];
    uint32_t seqno = accel->seqno + 1u ? accel->seqno + 1u : 1u;
    list[count] = MI_FLUSH;
    list[count + 1] = MI_STORE_DWORD_INDEX;
    list[count + 2] = ACCEL_SEQNO_INDEX << 2;
    list[count + 3] = seqno;
    list[count + 4] = MI_NOOP; /* no MI_USER_INTERRUPT: the kernel looks at the status page */
    uint64_t since = ops->cycles(ops->context);
    while (!accel_ring_put(accel, reg_read(ops, RCS_HEAD), list, count + 5u))
    {
        if (past(ops, since, START_MS))
            return 0;
        pause();
    }
    accel->seqno = seqno;
    __sync_synchronize(); /* the commands are in memory before the engine is told */
    reg_write(ops, RCS_TAIL, accel->tail & RING_TAIL_MASK);
    return seqno;
}

void accel_stop(accel_t *accel)
{
    accel_rc6_stop(accel);
    if (accel->ops)
        reg_write(accel->ops, RCS_CTL, 0);
    accel->ready = false;
}

int accel_wait(accel_t *accel, uint32_t seqno, uint32_t ms)
{
    if (!accel->ready)
        return ACCEL_TIMEOUT;
    const accel_ops_t *ops = accel->ops;
    uint64_t since = ops->cycles(ops->context);
    while ((int32_t)(accel_done(accel) - seqno) < 0)
    {
        if (past(ops, since, ms))
        {
            static const uint32_t regs[8] = {RCS_HEAD, RCS_TAIL, RCS_CTL, RCS_ACTHD, RCS_IPEHR, RCS_INSTDONE, RCS_EIR, RCS_ESR};
            for (unsigned i = 0; i < 8; ++i)
                accel->hang[i] = reg_read(ops, regs[i]);
            accel->error = ACCEL_TIMEOUT;
            accel_stop(accel);
            return ACCEL_TIMEOUT;
        }
        pause();
    }
    return ACCEL_OK;
}

static int fail(accel_t *accel, int error)
{
    accel->error = (uint32_t)error;
    if (accel->ready)
        accel_stop(accel);
    return error;
}

int accel_start(accel_t *accel, const accel_ops_t *ops)
{
    accel_rc6_stop(accel); /* a power context in an area that may move goes first */
    *accel = (accel_t){.ops = ops};
    /* stop the engine as i915 does: STOP_RING (a masked bit), wait for idle, empty the ring */
    reg_write(ops, RCS_MI_MODE, MI_MODE_STOP_RING << 16 | MI_MODE_STOP_RING);
    uint64_t since = ops->cycles(ops->context);
    while (!(reg_read(ops, RCS_MI_MODE) & MI_MODE_IDLE))
    {
        if (past(ops, since, START_MS))
        {
            reg_write(ops, RCS_MI_MODE, MI_MODE_STOP_RING << 16);
            return fail(accel, ACCEL_NOT_IDLE);
        }
        pause();
    }
    reg_write(ops, RCS_CTL, 0);
    reg_write(ops, RCS_HEAD, 0);
    reg_write(ops, RCS_TAIL, 0);
    if (reg_read(ops, RCS_HEAD) & RING_HEAD_MASK)
        reg_write(ops, RCS_HEAD, 0);
    (void)reg_read(ops, RCS_CTL);
    reg_write(ops, RCS_MI_MODE, MI_MODE_STOP_RING << 16);
    /* an empty ring (MI_NOOP) and status page */
    for (uint32_t at = 0; at < ACCEL_RING_BYTES + 4096u; at += 4u)
        *area_dword(ops, at) = 0;
    __sync_synchronize();
    reg_write(ops, RCS_HWS_PGA, ops->area_gtt + ACCEL_HWS_OFFSET);
    (void)reg_read(ops, RCS_HWS_PGA);
    reg_write(ops, RCS_START, ops->area_gtt);
    reg_write(ops, RCS_CTL, ((ACCEL_RING_BYTES - 4096u) & 0x1FF000u) | RING_VALID);
    since = ops->cycles(ops->context);
    while (!(reg_read(ops, RCS_CTL) & RING_VALID) || reg_read(ops, RCS_START) != ops->area_gtt ||
           (reg_read(ops, RCS_HEAD) & RING_HEAD_MASK))
    {
        if (past(ops, since, START_MS))
        {
            reg_write(ops, RCS_CTL, 0);
            return fail(accel, ACCEL_NO_RING);
        }
        pause();
    }
    accel->ready = true;
    uint32_t seqno = accel_submit(accel, 0, 0);
    if (!seqno)
        return fail(accel, ACCEL_FULL);
    return accel_wait(accel, seqno, START_MS);
}

/* The self-test: what a pixel of the target square must be after its fills and copy */
#define TEST_BACK 0xFF112233u
#define TEST_PATCH 0xFF445566u
#define TEST_EMPTY 0x5A5AA5A5u
#define COPY_X 10u
#define COPY_Y 20u
#define COPY_SIZE 160u
#define FROM 90u

static uint32_t expected(uint32_t x, uint32_t y)
{
    if (x < COPY_X || y < COPY_Y || x >= COPY_X + COPY_SIZE || y >= COPY_Y + COPY_SIZE)
        return TEST_EMPTY;
    uint32_t sx = x - COPY_X + FROM, sy = y - COPY_Y + FROM;
    return sx >= 100u && sx < 200u && sy >= 100u && sy < 180u ? TEST_PATCH : TEST_BACK;
}

static bool check_pixel(accel_t *accel, uint32_t square, uint32_t x, uint32_t y, uint32_t want)
{
    uint32_t value = *area_dword(accel->ops, square + y * ACCEL_SQUARE_PITCH + x * 4u);
    if (value == want)
        return true;
    accel->hang[0] = x;
    accel->hang[1] = y;
    accel->hang[2] = value;
    accel->hang[3] = want;
    return false;
}

int accel_self_test(accel_t *accel)
{
    const accel_ops_t *ops = accel->ops;
    if (!accel->ready)
        return fail(accel, ACCEL_NO_RING);
    uint32_t source = ops->area_gtt + ACCEL_SCRATCH_OFFSET, target = source + ACCEL_SQUARE_BYTES;
    uint32_t target_at = ACCEL_SCRATCH_OFFSET + ACCEL_SQUARE_BYTES;
    for (uint32_t at = 0; at < ACCEL_SQUARE_BYTES; at += 4u)
        *area_dword(ops, target_at + at) = TEST_EMPTY;
    __sync_synchronize();
    uint32_t list[3 * ACCEL_COPY_DWORDS], n = 0, made;
    if (!(made = accel_fill(ops, list + n, source, ACCEL_SQUARE_PITCH, 0, 0, ACCEL_SQUARE, ACCEL_SQUARE, TEST_BACK)))
        return fail(accel, ACCEL_BAD_RANGE);
    n += made;
    if (!(made = accel_fill(ops, list + n, source, ACCEL_SQUARE_PITCH, 100, 100, 100, 80, TEST_PATCH)))
        return fail(accel, ACCEL_BAD_RANGE);
    n += made;
    if (!(made = accel_copy(ops, list + n, target, ACCEL_SQUARE_PITCH, COPY_X, COPY_Y, COPY_SIZE, COPY_SIZE, source,
                            ACCEL_SQUARE_PITCH, FROM, FROM)))
        return fail(accel, ACCEL_BAD_RANGE);
    n += made;
    uint32_t seqno = accel_submit(accel, list, n);
    if (!seqno)
        return fail(accel, ACCEL_FULL);
    if (accel_wait(accel, seqno, 100) != ACCEL_OK)
        return ACCEL_TIMEOUT;
    /* a grid over the square and the copy's edges from both sides */
    for (uint32_t y = 0; y < ACCEL_SQUARE; y += 7u)
        for (uint32_t x = 0; x < ACCEL_SQUARE; x += 7u)
            if (!check_pixel(accel, target_at, x, y, expected(x, y)))
                return fail(accel, ACCEL_WRONG);
    static const uint32_t edges[] = {COPY_X - 1u, COPY_X, COPY_X + COPY_SIZE - 1u, COPY_X + COPY_SIZE,
                                     COPY_Y - 1u, COPY_Y, COPY_Y + COPY_SIZE - 1u, COPY_Y + COPY_SIZE};
    for (unsigned i = 0; i < 8; ++i)
        for (uint32_t k = 0; k < ACCEL_SQUARE; k += 3u)
        {
            uint32_t x = i < 4 ? edges[i] : k, y = i < 4 ? k : edges[i];
            if (!check_pixel(accel, target_at, x, y, expected(x, y)))
                return fail(accel, ACCEL_WRONG);
        }
    /* speed: sixteen copies of the whole square in one submission */
    n = 0;
    static uint32_t speed[16 * ACCEL_COPY_DWORDS];
    for (unsigned i = 0; i < 16; ++i)
        n += accel_copy(ops, speed + n, target, ACCEL_SQUARE_PITCH, 0, 0, ACCEL_SQUARE, ACCEL_SQUARE, source,
                        ACCEL_SQUARE_PITCH, 0, 0);
    uint64_t begin = ops->cycles(ops->context);
    seqno = accel_submit(accel, speed, n);
    if (!seqno)
        return fail(accel, ACCEL_FULL);
    if (accel_wait(accel, seqno, 200) != ACCEL_OK)
        return ACCEL_TIMEOUT;
    uint64_t spent = ops->cycles(ops->context) - begin;
    uint64_t micro = spent * 1000u / (ops->cycles_per_ms ? ops->cycles_per_ms : 1u);
    accel->copy_mbps = (uint32_t)(16u * (uint64_t)ACCEL_SQUARE_BYTES / (micro ? micro : 1u));
    if (!check_pixel(accel, target_at, 0, 0, TEST_BACK) || !check_pixel(accel, target_at, 150, 150, TEST_PATCH) ||
        !check_pixel(accel, target_at, ACCEL_SQUARE - 1u, ACCEL_SQUARE - 1u, TEST_BACK))
        return fail(accel, ACCEL_WRONG);
    return ACCEL_OK;
}

/* ------------------------------------------------------------------ RC6 */

int accel_rc6_start(accel_t *accel)
{
    if (!accel->ready)
        return ACCEL_NO_RING;
    if (accel->rc6)
        return ACCEL_OK;
    const accel_ops_t *ops = accel->ops;
    for (uint32_t i = 0; i < ACCEL_RC6_BYTES / 4u; ++i)
    {
        *area_dword(ops, ACCEL_RC6_RENDER_OFFSET + 4u * i) = 0;
        *area_dword(ops, ACCEL_RC6_POWER_OFFSET + 4u * i) = 0;
    }
    __sync_synchronize();
    /* the switch to the render context, between suspend flushes; the seqno after it says the
       engine is past it (the switch flushes, and accel_submit adds MI_FLUSH) */
    const uint32_t list[6] = {MI_SUSPEND_FLUSH | MI_SUSPEND_FLUSH_EN,
                              MI_SET_CONTEXT,
                              (ops->area_gtt + ACCEL_RC6_RENDER_OFFSET) | MI_MM_SPACE_GTT | MI_SAVE_EXT_STATE_EN |
                                  MI_RESTORE_EXT_STATE_EN | MI_RESTORE_INHIBIT,
                              MI_SUSPEND_FLUSH,
                              MI_NOOP,
                              MI_FLUSH};
    uint32_t seqno = accel_submit(accel, list, 6);
    if (!seqno)
        return fail(accel, ACCEL_FULL);
    int waited = accel_wait(accel, seqno, 100);
    if (waited != ACCEL_OK)
        return waited;
    reg_write(ops, RCS_PWRCTXA, (ops->area_gtt + ACCEL_RC6_POWER_OFFSET) | PWRCTX_EN);
    reg_write(ops, RSTDBYCTL, reg_read(ops, RSTDBYCTL) & ~RCX_SW_EXIT);
    accel->rc6 = true;
    return ACCEL_OK;
}

void accel_rc6_stop(accel_t *accel)
{
    const accel_ops_t *ops = accel->ops;
    if (!accel->rc6 || !ops)
        return;
    accel->rc6 = false;
    reg_write(ops, RSTDBYCTL, reg_read(ops, RSTDBYCTL) | RCX_SW_EXIT);
    uint64_t since = ops->cycles(ops->context);
    while ((reg_read(ops, RSTDBYCTL) & RSX_STATUS_MASK) != RSX_STATUS_ON && !past(ops, since, 50))
        pause();
    reg_write(ops, RCS_PWRCTXA, 0);
    (void)reg_read(ops, RCS_PWRCTXA);
    reg_write(ops, RSTDBYCTL, reg_read(ops, RSTDBYCTL) & ~RCX_SW_EXIT);
}

bool accel_rc6_asleep(const accel_t *accel)
{
    return accel->rc6 && accel->ops && (reg_read(accel->ops, RSTDBYCTL) & RSX_STATUS_MASK) == RSX_STATUS_RC6;
}

/* ------------------------------------------------------------------ recovery (G8) */

static bool reset_domain(const accel_ops_t *ops, uint32_t domain)
{
    reg_write(ops, ILK_GDSR, domain | ILK_GRDOM_RESET_ENABLE);
    uint64_t since = ops->cycles(ops->context);
    while (reg_read(ops, ILK_GDSR) & ILK_GRDOM_RESET_ENABLE)
    {
        if (past(ops, since, ACCEL_RESET_MS))
            return false;
        pause();
    }
    return true;
}

int accel_recover(accel_t *accel, const accel_ops_t *ops)
{
    accel_stop(accel); /* RC6 off, ring off */
    bool done = reset_domain(ops, ILK_GRDOM_RENDER) && reset_domain(ops, ILK_GRDOM_MEDIA);
    reg_write(ops, ILK_GDSR, 0);
    (void)reg_read(ops, ILK_GDSR);
    if (!done)
    {
        *accel = (accel_t){.ops = ops, .error = ACCEL_NO_RESET};
        return ACCEL_NO_RESET;
    }
    return accel_start(accel, ops);
}
