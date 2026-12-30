#include "lib/h264_internal.h"

/* Macroblocks: CABAC (9.3), the macroblock syntax (7.3.5), motion vector prediction (8.4.1)
   with P_Skip and direct prediction. */

/* Decoding order of the 4x4 luma blocks: their places in 4x4 units */
static const uint8_t block_x[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
static const uint8_t block_y[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
/* The zig-zag scan of a 4x4 block: raster place of each coefficient */
static const uint8_t zigzag[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};

/* CABAC engine (9.3.1.2, 9.3.3.2) */

static uint32_t read_bit(h264_cabac_t *c)
{
    uint32_t byte = c->at >> 3;
    uint32_t bit = byte < c->size ? (uint32_t)(c->data[byte] >> (7 - (c->at & 7))) & 1 : 0;
    ++c->at;
    return bit;
}

static void cabac_start(h264_cabac_t *c)
{
    c->range = 510;
    c->offset = 0;
    for (int i = 0; i < 9; ++i)
        c->offset = c->offset << 1 | read_bit(c);
}

static void init_contexts(h264_t *h)
{
    int column = h->slice_type == SLICE_I ? 0 : h->cabac_init_idc + 1;
    int32_t qp = h->qp < 0 ? 0 : h->qp > 51 ? 51 : h->qp;
    for (int i = 0; i < H264_CONTEXTS; ++i)
    {
        int32_t m = h264_cabac_init[i][column][0], n = h264_cabac_init[i][column][1];
        int32_t state = ((m * qp) >> 4) + n;
        state = state < 1 ? 1 : state > 126 ? 126 : state;
        h->cabac.states[i] = state <= 63 ? (uint8_t)((63 - state) << 1) : (uint8_t)(((state - 64) << 1) | 1);
    }
}

static int decision(h264_cabac_t *c, int context)
{
    uint8_t s = c->states[context];
    unsigned state = s >> 1, mps = s & 1;
    uint32_t lps = h264_range_lps[state][(c->range >> 6) & 3];
    c->range -= lps;
    int bin;
    if (c->offset >= c->range)
    {
        bin = (int)!mps;
        c->offset -= c->range;
        c->range = lps;
        if (state == 0)
            mps = 1 - mps;
        state = h264_next_state[state][0];
    }
    else
    {
        bin = (int)mps;
        state = h264_next_state[state][1];
    }
    c->states[context] = (uint8_t)(state << 1 | mps);
    while (c->range < 256)
    {
        c->range <<= 1;
        c->offset = c->offset << 1 | read_bit(c);
    }
    return bin;
}

static int bypass(h264_cabac_t *c)
{
    c->offset = c->offset << 1 | read_bit(c);
    if (c->offset >= c->range)
    {
        c->offset -= c->range;
        return 1;
    }
    return 0;
}

static int terminate(h264_cabac_t *c)
{
    c->range -= 2;
    if (c->offset >= c->range)
        return 1;
    while (c->range < 256)
    {
        c->range <<= 1;
        c->offset = c->offset << 1 | read_bit(c);
    }
    return 0;
}

/* Neighbours */

typedef struct
{
    int x, y;     /* the macroblock in macroblocks */
    int index;
    h264_mb_t *m;
    h264_mb_t *left, *top; /* 0 when not available */
    uint16_t done;         /* 4x4 blocks with their motion already set */
    bool intra;
} context_t;

static h264_mb_t *available(h264_t *h, const context_t *x, int mb_x, int mb_y)
{
    if (mb_x < 0 || mb_y < 0 || mb_x >= h->mb_width)
        return 0;
    int index = mb_y * h->mb_width + mb_x;
    if (index >= x->index || h->mbs[index].slice != h->slice_count)
        return 0;
    return &h->mbs[index];
}

/* Place of a 4x4 block in the picture's motion arrays */
static uint32_t block_at(const h264_t *h, int x4, int y4)
{
    return (uint32_t)y4 * h->mb_width * 4u + (uint32_t)x4;
}

typedef struct
{
    bool available;
    int ref;
    int16_t mv[2];
} motion_t;

static motion_t neighbour(h264_t *h, const context_t *x, int list, int x4, int y4)
{
    motion_t n = {false, -1, {0, 0}};
    if (x4 < 0 || y4 < 0 || x4 >= h->mb_width * 4)
        return n;
    int mb_x = x4 >> 2, mb_y = y4 >> 2;
    if (mb_x == x->x && mb_y == x->y)
    {
        if (!(x->done >> ((y4 & 3) * 4 + (x4 & 3)) & 1))
            return n;
    }
    else if (!available(h, x, mb_x, mb_y))
        return n;
    n.available = true;
    uint32_t at = block_at(h, x4, y4);
    h264_picture_t *c = h->current;
    n.ref = c->ref[list][at];
    if (n.ref >= 0)
    {
        n.mv[0] = c->mv[list][at][0];
        n.mv[1] = c->mv[list][at][1];
    }
    return n;
}

static int16_t median(int a, int b, int c)
{
    int low = a < b ? a : b, high = a < b ? b : a;
    return (int16_t)(c < low ? low : c > high ? high : c);
}

enum
{
    SHAPE_OTHER,
    SHAPE_16x8_TOP,
    SHAPE_16x8_BOTTOM,
    SHAPE_8x16_LEFT,
    SHAPE_8x16_RIGHT
};

/* 8.4.1.3: the predicted vector of a partition at x4, y4 (picture 4x4 units), w4 wide */
static void predict_mv(h264_t *h, const context_t *x, int list, int ref, int x4, int y4, int w4,
                       int shape, int16_t mv[2])
{
    motion_t a = neighbour(h, x, list, x4 - 1, y4);
    motion_t b = neighbour(h, x, list, x4, y4 - 1);
    motion_t c = neighbour(h, x, list, x4 + w4, y4 - 1);
    if (!c.available)
        c = neighbour(h, x, list, x4 - 1, y4 - 1);
    const motion_t *pick = 0;
    if (shape == SHAPE_16x8_TOP && b.ref == ref)
        pick = &b;
    else if (shape == SHAPE_16x8_BOTTOM && a.ref == ref)
        pick = &a;
    else if (shape == SHAPE_8x16_LEFT && a.ref == ref)
        pick = &a;
    else if (shape == SHAPE_8x16_RIGHT && c.ref == ref)
        pick = &c;
    if (!pick)
    {
        if (!b.available && !c.available && a.available)
            pick = &a;
        else
        {
            int matches = (a.ref == ref) + (b.ref == ref) + (c.ref == ref);
            if (matches == 1)
                pick = a.ref == ref ? &a : b.ref == ref ? &b : &c;
        }
    }
    if (pick)
    {
        mv[0] = pick->mv[0];
        mv[1] = pick->mv[1];
        return;
    }
    mv[0] = median(a.mv[0], b.mv[0], c.mv[0]);
    mv[1] = median(a.mv[1], b.mv[1], c.mv[1]);
}

/* Motion of a part of the macroblock goes to the picture's arrays */
static void set_motion(h264_t *h, context_t *x, h264_mb_data_t *d, int list, int bx, int by,
                       int bw, int bh, int ref, const int16_t mv[2])
{
    h264_picture_t *c = h->current;
    h264_picture_t *target = ref >= 0 ? h264_list_entry(h, list, ref) : 0;
    for (int y = by; y < by + bh; ++y)
        for (int i = bx; i < bx + bw; ++i)
        {
            uint32_t at = block_at(h, x->x * 4 + i, x->y * 4 + y);
            c->ref[list][at] = (int8_t)ref;
            c->mv[list][at][0] = ref >= 0 ? mv[0] : 0;
            c->mv[list][at][1] = ref >= 0 ? mv[1] : 0;
            c->ref_uid[list][at] = target ? target->uid : 0;
            c->ref_poc[list][at] = target ? target->poc : 0;
            c->ref_long[list][at] = target ? target->long_term : false;
            d->mv[list][y * 4 + i][0] = c->mv[list][at][0];
            d->mv[list][y * 4 + i][1] = c->mv[list][at][1];
        }
}

static void mark_done(context_t *x, int bx, int by, int bw, int bh)
{
    for (int y = by; y < by + bh; ++y)
        for (int i = bx; i < bx + bw; ++i)
            x->done |= (uint16_t)(1u << (y * 4 + i));
}

/* Direct prediction (8.4.1.2) */

typedef struct
{
    int ref[2];
    int16_t mv[2][2];
    bool zero; /* both references were missing */
} spatial_t;

static void spatial_start(h264_t *h, context_t *x, spatial_t *s)
{
    int x4 = x->x * 4, y4 = x->y * 4;
    for (int list = 0; list < 2; ++list)
    {
        motion_t a = neighbour(h, x, list, x4 - 1, y4);
        motion_t b = neighbour(h, x, list, x4, y4 - 1);
        motion_t c = neighbour(h, x, list, x4 + 4, y4 - 1);
        if (!c.available)
            c = neighbour(h, x, list, x4 - 1, y4 - 1);
        int ref = b.ref;
        if (c.ref >= 0 && (ref < 0 || c.ref < ref))
            ref = c.ref;
        if (a.ref >= 0 && (ref < 0 || a.ref < ref))
            ref = a.ref;
        s->ref[list] = ref;
    }
    s->zero = s->ref[0] < 0 && s->ref[1] < 0;
    if (s->zero)
        s->ref[0] = s->ref[1] = 0;
    for (int list = 0; list < 2; ++list)
    {
        s->mv[list][0] = s->mv[list][1] = 0;
        if (s->ref[list] >= 0 && !s->zero)
            predict_mv(h, x, list, s->ref[list], x4, y4, 4, SHAPE_OTHER, s->mv[list]);
    }
}

/* The co-located block of RefPicList1[0] */
static void colocated(h264_t *h, const context_t *x, int bx, int by, int *ref, int16_t mv[2],
                      uint32_t *uid)
{
    h264_picture_t *col = h264_list_entry(h, 1, 0);
    if (h->active_sps->direct_8x8_inference)
    {
        bx = bx < 2 ? 0 : 3;
        by = by < 2 ? 0 : 3;
    }
    *ref = -1;
    mv[0] = mv[1] = 0;
    *uid = 0;
    if (!col || col->intra[x->index])
        return;
    uint32_t at = block_at(h, x->x * 4 + bx, x->y * 4 + by);
    int list = col->ref[0][at] >= 0 ? 0 : 1;
    if (col->ref[list][at] < 0)
        return;
    *ref = col->ref[list][at];
    mv[0] = col->mv[list][at][0];
    mv[1] = col->mv[list][at][1];
    *uid = col->ref_uid[list][at];
}

static int32_t clip3(int32_t low, int32_t high, int32_t value)
{
    return value < low ? low : value > high ? high : value;
}

/* Direct motion of the 4x4 blocks of an 8x8 part, or of the whole macroblock */
static void direct_part(h264_t *h, context_t *x, h264_mb_data_t *d, const spatial_t *s, int part)
{
    int bx0 = (part & 1) * 2, by0 = (part >> 1) * 2;
    h264_picture_t *col_picture = h264_list_entry(h, 1, 0);
    for (int by = by0; by < by0 + 2; ++by)
        for (int bx = bx0; bx < bx0 + 2; ++bx)
        {
            int col_ref;
            int16_t col_mv[2];
            uint32_t col_uid;
            colocated(h, x, bx, by, &col_ref, col_mv, &col_uid);
            if (h->direct_spatial)
            {
                bool col_zero = col_picture && !col_picture->long_term && col_ref == 0 &&
                                col_mv[0] >= -1 && col_mv[0] <= 1 && col_mv[1] >= -1 && col_mv[1] <= 1;
                for (int list = 0; list < 2; ++list)
                {
                    int16_t mv[2] = {s->mv[list][0], s->mv[list][1]};
                    if (s->zero || (s->ref[list] == 0 && col_zero))
                        mv[0] = mv[1] = 0;
                    set_motion(h, x, d, list, bx, by, 1, 1, s->ref[list], mv);
                }
            }
            else
            {
                int ref0 = 0;
                if (col_ref >= 0)
                {
                    ref0 = -1;
                    for (unsigned i = 0; i < h->ref_count[0]; ++i)
                        if (h->lists[0][i]->uid == col_uid)
                        {
                            ref0 = (int)i;
                            break;
                        }
                    if (ref0 < 0)
                    {
                        h->damaged = true;
                        ref0 = 0;
                    }
                }
                h264_picture_t *p0 = h264_list_entry(h, 0, ref0), *p1 = col_picture;
                int16_t mv0[2], mv1[2];
                int32_t td = p0 && p1 ? clip3(-128, 127, p1->poc - p0->poc) : 0;
                if (!p0 || p0->long_term || td == 0)
                {
                    mv0[0] = col_mv[0];
                    mv0[1] = col_mv[1];
                    mv1[0] = mv1[1] = 0;
                }
                else
                {
                    int32_t tb = clip3(-128, 127, h->current->poc - p0->poc);
                    int32_t tx = (16384 + (td < 0 ? -td : td) / 2) / td;
                    int32_t scale = clip3(-1024, 1023, (tb * tx + 32) >> 6);
                    for (int i = 0; i < 2; ++i)
                    {
                        mv0[i] = (int16_t)((scale * col_mv[i] + 128) >> 8);
                        mv1[i] = (int16_t)(mv0[i] - col_mv[i]);
                    }
                }
                set_motion(h, x, d, 0, bx, by, 1, 1, ref0, mv0);
                set_motion(h, x, d, 1, bx, by, 1, 1, 0, mv1);
            }
        }
    mark_done(x, bx0, by0, 2, 2);
}

/* Syntax elements */

static int mb_skip(h264_t *h, context_t *x)
{
    int inc = (x->left && !x->left->skip) + (x->top && !x->top->skip);
    return decision(&h->cabac, (h->slice_type == SLICE_B ? 24 : 11) + inc);
}

/* An intra mb_type: 0 I_NxN, 1 to 24 I_16x16, 25 I_PCM */
static int intra_type(h264_t *h, context_t *x, bool in_i_slice)
{
    h264_cabac_t *c = &h->cabac;
    int o = in_i_slice ? 3 : h->slice_type == SLICE_P ? 17 : 32;
    int inc = 0;
    if (in_i_slice)
        inc = (x->left && x->left->kind != MB_I4x4) + (x->top && x->top->kind != MB_I4x4);
    if (!decision(c, o + inc))
        return 0;
    if (terminate(c))
        return 25;
    int luma, chroma, pred;
    if (in_i_slice)
    {
        luma = decision(c, o + 3);
        chroma = decision(c, o + 4);
        if (chroma)
            chroma += decision(c, o + 5);
        pred = decision(c, o + 6) << 1;
        pred |= decision(c, o + 7);
    }
    else
    {
        luma = decision(c, o + 1);
        chroma = decision(c, o + 2);
        if (chroma)
            chroma += decision(c, o + 2);
        pred = decision(c, o + 3) << 1;
        pred |= decision(c, o + 3);
    }
    return 1 + pred + 4 * chroma + 12 * luma;
}

/* P: 0 16x16, 1 16x8, 2 8x16, 3 8x8, or 5 + an intra type */
static int p_type(h264_t *h, context_t *x)
{
    h264_cabac_t *c = &h->cabac;
    if (decision(c, 14))
        return 5 + intra_type(h, x, false);
    if (!decision(c, 15))
        return decision(c, 16) ? 3 : 0;
    return decision(c, 17) ? 1 : 2;
}

static int p_sub_type(h264_t *h)
{
    if (!h->pps->cabac)
    {
        uint32_t v = h264_ue(&h->bits);
        return v > 3 ? (h->damaged = true, 0) : (int)v;
    }
    h264_cabac_t *c = &h->cabac;
    if (decision(c, 21))
        return 0;
    if (!decision(c, 22))
        return 1;
    return decision(c, 23) ? 2 : 3;
}

/* B: 0 direct, 1 to 21, 22 B_8x8, or 23 + an intra type */
static int b_type(h264_t *h, context_t *x)
{
    h264_cabac_t *c = &h->cabac;
    int inc = (x->left && !x->left->direct16) + (x->top && !x->top->direct16);
    if (!decision(c, 27 + inc))
        return 0;
    if (!decision(c, 27 + 3))
        return 1 + decision(c, 27 + 5);
    int bits = decision(c, 27 + 4) << 3;
    bits |= decision(c, 27 + 5) << 2;
    bits |= decision(c, 27 + 5) << 1;
    bits |= decision(c, 27 + 5);
    if (bits < 8)
        return bits + 3;
    if (bits == 13)
        return 23 + intra_type(h, x, false);
    if (bits == 14)
        return 11;
    if (bits == 15)
        return 22;
    bits = bits << 1 | decision(c, 27 + 5);
    return bits - 4;
}

static int b_sub_type(h264_t *h)
{
    if (!h->pps->cabac)
    {
        uint32_t v = h264_ue(&h->bits);
        return v > 12 ? (h->damaged = true, 0) : (int)v;
    }
    h264_cabac_t *c = &h->cabac;
    if (!decision(c, 36))
        return 0;
    if (!decision(c, 37))
        return 1 + decision(c, 39);
    int type = 3;
    if (decision(c, 38))
    {
        if (decision(c, 39))
            return 11 + decision(c, 39);
        type += 4;
    }
    type += 2 * decision(c, 39);
    type += decision(c, 39);
    return type;
}

/* Partitions of B types 1 to 21: prediction of each part (1 L0, 2 L1, 3 both) */
static const uint8_t b_parts[22][2] = {
    {0, 0}, {1, 0}, {2, 0}, {3, 0}, {1, 1}, {1, 1}, {2, 2}, {2, 2}, {1, 2}, {1, 2}, {2, 1},
    {2, 1}, {1, 3}, {1, 3}, {2, 3}, {2, 3}, {3, 1}, {3, 1}, {3, 2}, {3, 2}, {3, 3}, {3, 3}};

/* Sub-macroblock types: prediction (0 direct, 1 L0, 2 L1, 3 both) and shape (0 8x8, 1 8x4,
   2 4x8, 3 4x4) */
static const uint8_t b_sub_pred[13] = {0, 1, 2, 3, 1, 1, 2, 2, 3, 3, 1, 2, 3};
static const uint8_t b_sub_shape[13] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 3, 3, 3};

/* The neighbour 4x4 block's macroblock, for blocks left of or above x4, y4 inside the
   macroblock (in 4x4 units, -1 means the macroblock beside) */
static h264_mb_t *side(context_t *x, int bx, int by, int *nx, int *ny)
{
    *nx = bx & 3;
    *ny = by & 3;
    if (bx < 0)
        return x->left;
    if (by < 0)
        return x->top;
    return x->m;
}

static int ref_idx(h264_t *h, context_t *x, int list, int bx, int by)
{
    if (!h->pps->cabac)
    {
        /* te(v) */
        if (h->ref_count[list] == 2)
            return !h264_bit(&h->bits);
        uint32_t v = h264_ue(&h->bits);
        return v > 31 ? 32 : (int)v;
    }
    h264_cabac_t *c = &h->cabac;
    int inc = 0;
    for (int n = 0; n < 2; ++n)
    {
        int nx, ny;
        h264_mb_t *m = side(x, n == 0 ? bx - 1 : bx, n == 0 ? by : by - 1, &nx, &ny);
        if (!m || m->skip || m->kind != MB_INTER || (m->direct16) || m->direct8[(ny >> 1) * 2 + (nx >> 1)])
            continue;
        int mb_x = m == x->m ? x->x : m == x->left ? x->x - 1 : x->x;
        int mb_y = m == x->top ? x->y - 1 : x->y;
        int ref = h->current->ref[list][block_at(h, mb_x * 4 + nx, mb_y * 4 + ny)];
        if (ref > 0)
            inc += n == 0 ? 1 : 2;
    }
    int value = 0;
    if (!decision(c, 54 + inc))
        return 0;
    value = 1;
    int context = 54 + 4;
    while (value < 32 && decision(c, context))
    {
        ++value;
        context = 54 + 5;
    }
    return value;
}

static int mvd(h264_t *h, context_t *x, int list, int bx, int by, int component)
{
    if (!h->pps->cabac)
        return h264_se(&h->bits);
    h264_cabac_t *c = &h->cabac;
    int sum = 0;
    for (int n = 0; n < 2; ++n)
    {
        int nx, ny;
        h264_mb_t *m = side(x, n == 0 ? bx - 1 : bx, n == 0 ? by : by - 1, &nx, &ny);
        if (m)
        {
            int v = m->mvd[list][ny * 4 + nx][component];
            sum += v < 0 ? -v : v;
        }
    }
    int base = component ? 47 : 40;
    int inc = sum < 3 ? 0 : sum <= 32 ? 1 : 2;
    if (!decision(c, base + inc))
        return 0;
    int prefix = 1;
    int context = 3;
    while (prefix < 9 && decision(c, base + context))
    {
        ++prefix;
        if (context < 6)
            ++context;
    }
    int value = prefix;
    if (prefix >= 9)
    {
        int k = 3;
        while (bypass(c))
        {
            value += 1 << k;
            if (++k > 24)
                return 0;
        }
        while (k-- > 0)
            value += bypass(c) << k;
    }
    return bypass(c) ? -value : value;
}

static int coded_block_pattern(h264_t *h, context_t *x)
{
    if (!h->pps->cabac)
    {
        uint32_t v = h264_ue(&h->bits);
        if (v > 47)
        {
            h->damaged = true;
            return 0;
        }
        return x->m->kind == MB_I4x4 ? h264_intra_cbp[v] : h264_inter_cbp[v];
    }
    h264_cabac_t *c = &h->cabac;
    int luma = 0;
    for (int b8 = 0; b8 < 4; ++b8)
    {
        int bx = (b8 & 1) * 2, by = (b8 >> 1) * 2;
        int conds = 0;
        for (int n = 0; n < 2; ++n)
        {
            int nx, ny;
            h264_mb_t *m = side(x, n == 0 ? bx - 1 : bx, n == 0 ? by : by - 1, &nx, &ny);
            int cond;
            int b8n = (ny >> 1) * 2 + (nx >> 1);
            if (!m || m->kind == MB_PCM)
                cond = 0;
            else if (m == x->m)
                cond = !((luma >> b8n) & 1);
            else if (m->skip)
                cond = 1;
            else
                cond = !((m->cbp >> b8n) & 1);
            conds += n == 0 ? cond : 2 * cond;
        }
        luma |= decision(c, 73 + conds) << b8;
    }
    int a = 0, b = 0;
    h264_mb_t *l = x->left, *t = x->top;
    if (l && (l->kind == MB_PCM || (!l->skip && (l->cbp >> 4) != 0)))
        a = 1;
    if (t && (t->kind == MB_PCM || (!t->skip && (t->cbp >> 4) != 0)))
        b = 1;
    int chroma = 0;
    if (decision(c, 77 + a + 2 * b))
    {
        a = l && (l->kind == MB_PCM || (!l->skip && (l->cbp >> 4) == 2));
        b = t && (t->kind == MB_PCM || (!t->skip && (t->cbp >> 4) == 2));
        chroma = 1 + decision(c, 77 + 4 + a + 2 * b);
    }
    return luma | chroma << 4;
}

static int qp_delta(h264_t *h)
{
    if (!h->pps->cabac)
        return h264_se(&h->bits);
    h264_cabac_t *c = &h->cabac;
    int inc = h->prev_qp_delta != 0;
    if (!decision(c, 60 + inc))
        return 0;
    int k = 1;
    int context = 60 + 2;
    while (k < 104 && decision(c, context))
    {
        ++k;
        context = 60 + 3;
    }
    return k & 1 ? (k + 1) / 2 : -(k / 2);
}

static int chroma_pred_mode(h264_t *h, context_t *x)
{
    if (!h->pps->cabac)
    {
        uint32_t v = h264_ue(&h->bits);
        return v > 3 ? (h->damaged = true, 0) : (int)v;
    }
    h264_cabac_t *c = &h->cabac;
    int inc = 0;
    if (x->left && x->left->kind != MB_INTER && x->left->kind != MB_PCM && x->left->chroma_mode)
        ++inc;
    if (x->top && x->top->kind != MB_INTER && x->top->kind != MB_PCM && x->top->chroma_mode)
        ++inc;
    if (!decision(c, 64 + inc))
        return 0;
    if (!decision(c, 64 + 3))
        return 1;
    return decision(c, 64 + 3) ? 3 : 2;
}

/* Residual blocks (7.3.5.3.3) */

static const uint8_t cbf_offset[5] = {0, 4, 8, 12, 16};
static const uint8_t significant_offset[5] = {0, 15, 29, 44, 47};
static const uint8_t level_offset[5] = {0, 10, 20, 30, 39};

/* coded_block_flag of a neighbour, by the rules of 9.3.3.1.1.9 */
static int cbf_of(const context_t *x, const h264_mb_t *m, bool inside, int bit)
{
    if (!m)
        return x->intra;
    if (m->kind == MB_PCM)
        return 1;
    (void)inside;
    return (int)(m->cbf >> bit & 1);
}

/* Reads one block: its levels go to out at the raster places of the scan from start; returns
   whether it had any. */
static int residual(h264_t *h, int cat, int inc, int16_t *out, int start, int count)
{
    h264_cabac_t *c = &h->cabac;
    if (!decision(c, 85 + cbf_offset[cat] + inc))
        return 0;
    int places[16];
    int found = 0;
    int last = count - 1;
    for (int i = 0; i < last; ++i)
    {
        int ctx = cat == 3 ? (i < 2 ? i : 2) : i;
        if (decision(c, 105 + significant_offset[cat] + ctx))
        {
            places[found++] = i;
            if (decision(c, 166 + significant_offset[cat] + ctx))
            {
                last = -1;
                break;
            }
        }
    }
    if (last >= 0)
        places[found++] = last;
    int greater = 0, equal = 0;
    for (int k = found - 1; k >= 0; --k)
    {
        int base = 227 + level_offset[cat];
        int value;
        if (!decision(c, base + (greater ? 0 : (1 + equal < 4 ? 1 + equal : 4))))
            value = 1;
        else
        {
            int limit = cat == 3 ? 3 : 4;
            int ctx = base + 5 + (greater < limit ? greater : limit);
            int prefix = 1;
            while (prefix < 14 && decision(c, ctx))
                ++prefix;
            value = prefix + 1;
            if (prefix >= 14)
            {
                int k2 = 0, suffix = 0;
                while (bypass(c))
                {
                    suffix += 1 << k2;
                    if (++k2 > 24)
                        break;
                }
                while (k2-- > 0)
                    suffix += bypass(c) << k2;
                value += suffix;
            }
        }
        if (value == 1)
            ++equal;
        else
            ++greater;
        int place = places[k] + start;
        int16_t level = (int16_t)(bypass(c) ? -value : value);
        if (cat == 3)
            out[place] = level;
        else
            out[zigzag[place]] = level;
    }
    return 1;
}

static void read_residual(h264_t *h, context_t *x, h264_mb_data_t *d, bool i16)
{
    h264_mb_t *m = x->m;
    if (i16)
    {
        /* Only the DC block of an I_16x16 neighbour counts */
        const h264_mb_t *l = x->left, *t = x->top;
        int a = !l || l->kind == MB_PCM ? 1 : l->kind == MB_I16x16 ? (int)(l->cbf >> 24 & 1) : 0;
        int b = !t || t->kind == MB_PCM ? 1 : t->kind == MB_I16x16 ? (int)(t->cbf >> 24 & 1) : 0;
        if (residual(h, 0, a + 2 * b, d->dc, 0, 16))
            m->cbf |= 1u << 24;
    }
    for (int k = 0; k < 16; ++k)
    {
        int bx = block_x[k], by = block_y[k];
        if (!((m->cbp >> ((by >> 1) * 2 + (bx >> 1))) & 1))
            continue;
        int nx, ny;
        h264_mb_t *l = side(x, bx - 1, by, &nx, &ny);
        int a = cbf_of(x, l, l == m, ny * 4 + nx);
        h264_mb_t *t = side(x, bx, by - 1, &nx, &ny);
        int b = cbf_of(x, t, t == m, ny * 4 + nx);
        int16_t *block = d->coeffs[by * 4 + bx];
        if (i16 ? residual(h, 1, a + 2 * b, block, 1, 15) : residual(h, 2, a + 2 * b, block, 0, 16))
            m->cbf |= 1u << (by * 4 + bx);
    }
    int chroma = m->cbp >> 4;
    if (chroma)
        for (int comp = 0; comp < 2; ++comp)
        {
            int bit = 25 + comp;
            int a = cbf_of(x, x->left, false, bit), b = cbf_of(x, x->top, false, bit);
            if (residual(h, 3, a + 2 * b, d->chroma_dc[comp], 0, 4))
                m->cbf |= 1u << bit;
        }
    if (chroma == 2)
        for (int comp = 0; comp < 2; ++comp)
            for (int k = 0; k < 4; ++k)
            {
                int bx = k & 1, by = k >> 1;
                int a, b;
                if (bx > 0)
                    a = (int)(m->cbf >> (16 + comp * 4 + by * 2) & 1);
                else
                    a = cbf_of(x, x->left, false, 16 + comp * 4 + by * 2 + 1);
                if (by > 0)
                    b = (int)(m->cbf >> (16 + comp * 4 + bx) & 1);
                else
                    b = cbf_of(x, x->top, false, 16 + comp * 4 + 2 + bx);
                if (residual(h, 4, a + 2 * b, d->chroma[comp][k], 1, 15))
                    m->cbf |= 1u << (16 + comp * 4 + k);
            }
}

/* CAVLC residual blocks (9.2) */

/* A code of a table of {code, length} pairs; -1 when none matches */
static int vlc(h264_bits_t *b, const uint8_t (*table)[2], int count)
{
    uint32_t code = 0;
    for (int length = 1; length <= 16; ++length)
    {
        code = code << 1 | h264_bit(b);
        for (int i = 0; i < count; ++i)
            if (table[i][1] == length && table[i][0] == code)
                return i;
    }
    return -1;
}

/* The total_coeff of a neighbour block for nC; -1 when it is not there */
static int count_of(const h264_mb_t *m, int place)
{
    if (!m)
        return -1;
    if (m->kind == MB_PCM)
        return 16;
    return m->coeffs[place];
}

static int n_c(int a, int b)
{
    if (a >= 0 && b >= 0)
        return (a + b + 1) >> 1;
    return a >= 0 ? a : b >= 0 ? b : 0;
}

/* Reads one block of at most count levels into out from start; returns TotalCoeff */
static int residual_cavlc(h264_t *h, int nc, int16_t *out, int start, int count, bool raster)
{
    h264_bits_t *b = &h->bits;
    int cls = nc < 0 ? 4 : nc < 2 ? 0 : nc < 4 ? 1 : nc < 8 ? 2 : 3;
    int found = vlc(b, &h264_coeff_token[cls][0][0], 17 * 4);
    if (found < 0)
    {
        h->damaged = true;
        return 0;
    }
    int total = found / 4, ones = found % 4;
    if (!total)
        return 0;
    if (total > count)
    {
        h->damaged = true;
        return 0;
    }
    int levels[16];
    int suffix_length = total > 10 && ones < 3 ? 1 : 0;
    for (int i = 0; i < total; ++i)
    {
        if (i < ones)
        {
            levels[i] = h264_bit(b) ? -1 : 1;
            continue;
        }
        int prefix = 0;
        while (!h264_bit(b))
            if (++prefix > 32)
            {
                h->damaged = true;
                return 0;
            }
        int size = prefix == 14 && suffix_length == 0 ? 4 : prefix >= 15 ? prefix - 3 : suffix_length;
        int code = (prefix < 15 ? prefix : 15) << suffix_length;
        if (size > 0)
            code += (int)h264_bits(b, (unsigned)size);
        if (prefix >= 15 && suffix_length == 0)
            code += 15;
        if (prefix >= 16)
            code += (1 << (prefix - 3)) - 4096;
        if (i == ones && ones < 3)
            code += 2;
        levels[i] = code & 1 ? (-code - 1) >> 1 : (code + 2) >> 1;
        if (suffix_length == 0)
            suffix_length = 1;
        int magnitude = levels[i] < 0 ? -levels[i] : levels[i];
        if (magnitude > (3 << (suffix_length - 1)) && suffix_length < 6)
            ++suffix_length;
    }
    int zeros = 0;
    if (total < count)
    {
        zeros = count == 4 ? vlc(b, h264_total_zeros_dc[total], 4) : vlc(b, h264_total_zeros[total], 16);
        if (zeros < 0 || zeros + total > count)
        {
            h->damaged = true;
            return 0;
        }
    }
    int runs[16];
    for (int i = 0; i < total - 1; ++i)
    {
        runs[i] = 0;
        if (zeros > 0)
        {
            runs[i] = vlc(b, h264_run_before[zeros < 7 ? zeros : 7], 15);
            if (runs[i] < 0 || runs[i] > zeros)
            {
                h->damaged = true;
                return 0;
            }
            zeros -= runs[i];
        }
    }
    runs[total - 1] = zeros;
    int place = -1;
    for (int i = total - 1; i >= 0; --i)
    {
        place += runs[i] + 1;
        int at = start + place;
        if (at > 15)
            break;
        out[raster ? at : zigzag[at]] = (int16_t)levels[i];
    }
    return total;
}

static void read_residual_cavlc(h264_t *h, context_t *x, h264_mb_data_t *d, bool i16)
{
    h264_mb_t *m = x->m;
    if (i16)
    {
        int nc = n_c(count_of(x->left, 3), count_of(x->top, 12));
        if (residual_cavlc(h, nc, d->dc, 0, 16, false))
            m->cbf |= 1u << 24;
    }
    for (int k = 0; k < 16; ++k)
    {
        int bx = block_x[k], by = block_y[k];
        if (!((m->cbp >> ((by >> 1) * 2 + (bx >> 1))) & 1))
            continue;
        int nx, ny;
        h264_mb_t *l = side(x, bx - 1, by, &nx, &ny);
        int a = count_of(l, ny * 4 + nx);
        h264_mb_t *t = side(x, bx, by - 1, &nx, &ny);
        int b = count_of(t, ny * 4 + nx);
        int16_t *block = d->coeffs[by * 4 + bx];
        int total = i16 ? residual_cavlc(h, n_c(a, b), block, 1, 15, false)
                        : residual_cavlc(h, n_c(a, b), block, 0, 16, false);
        m->coeffs[by * 4 + bx] = (uint8_t)total;
        if (total)
            m->cbf |= 1u << (by * 4 + bx);
    }
    int chroma = m->cbp >> 4;
    if (chroma)
        for (int comp = 0; comp < 2; ++comp)
            if (residual_cavlc(h, -1, d->chroma_dc[comp], 0, 4, true))
                m->cbf |= 1u << (25 + comp);
    if (chroma == 2)
        for (int comp = 0; comp < 2; ++comp)
            for (int k = 0; k < 4; ++k)
            {
                int bx = k & 1, by = k >> 1, base = 16 + comp * 4;
                int a = bx ? m->coeffs[base + by * 2] : count_of(x->left, base + by * 2 + 1);
                int b = by ? m->coeffs[base + bx] : count_of(x->top, base + 2 + bx);
                int total = residual_cavlc(h, n_c(a, b), d->chroma[comp][k], 1, 15, false);
                m->coeffs[base + k] = (uint8_t)total;
                if (total)
                    m->cbf |= 1u << (base + k);
            }
}

/* Intra 4x4 prediction modes (8.3.1.1) */
static int intra_mode_of(const h264_t *h, const h264_mb_t *n, int nx, int ny)
{
    if (!n)
        return -1;
    if (n->kind == MB_I4x4)
        return n->modes[ny * 4 + nx];
    if (n->kind == MB_INTER && h->pps->constrained_intra)
        return -1;
    return 2;
}

static void intra_modes(h264_t *h, context_t *x)
{
    h264_cabac_t *c = &h->cabac;
    h264_mb_t *m = x->m;
    for (int k = 0; k < 16; ++k)
    {
        int bx = block_x[k], by = block_y[k];
        int nx, ny;
        h264_mb_t *l = side(x, bx - 1, by, &nx, &ny);
        int a = intra_mode_of(h, l, nx, ny);
        h264_mb_t *t = side(x, bx, by - 1, &nx, &ny);
        int b = intra_mode_of(h, t, nx, ny);
        int predicted = a < 0 || b < 0 ? 2 : a < b ? a : b;
        int mode;
        if (!h->pps->cabac)
        {
            if (h264_bit(&h->bits))
                mode = predicted;
            else
            {
                int rem = (int)h264_bits(&h->bits, 3);
                mode = rem < predicted ? rem : rem + 1;
            }
        }
        else if (decision(c, 68))
            mode = predicted;
        else
        {
            int rem = decision(c, 69);
            rem |= decision(c, 69) << 1;
            rem |= decision(c, 69) << 2;
            mode = rem < predicted ? rem : rem + 1;
        }
        m->modes[by * 4 + bx] = (int8_t)mode;
    }
}

/* Inter partitions */

static void read_inter(h264_t *h, context_t *x, h264_mb_data_t *d, int parts, int shape16,
                       const uint8_t pred[2])
{
    /* parts 1: 16x16; 2: 16x8 (shape16 1) or 8x16 (shape16 2) */
    int refs[2][2] = {{0, 0}, {0, 0}};
    for (int list = 0; list < 2; ++list)
        for (int p = 0; p < parts; ++p)
        {
            int bx = shape16 == 2 ? p * 2 : 0, by = shape16 == 1 ? p * 2 : 0;
            int bw = shape16 == 2 ? 2 : 4, bh = shape16 == 1 ? 2 : 4;
            if (!(pred[p] & (1 << list)))
            {
                refs[list][p] = -1;
                for (int y = by; y < by + bh; ++y)
                    for (int i = bx; i < bx + bw; ++i)
                        h->current->ref[list][block_at(h, x->x * 4 + i, x->y * 4 + y)] = -1;
                continue;
            }
            refs[list][p] = h->ref_count[list] > 1 ? ref_idx(h, x, list, bx, by) : 0;
            if ((unsigned)refs[list][p] >= h->ref_count[list])
            {
                h->damaged = true;
                refs[list][p] = 0;
            }
            for (int y = by; y < by + bh; ++y)
                for (int i = bx; i < bx + bw; ++i)
                    h->current->ref[list][block_at(h, x->x * 4 + i, x->y * 4 + y)] = (int8_t)refs[list][p];
        }
    int16_t mvds[2][2][2];
    for (int list = 0; list < 2; ++list)
        for (int p = 0; p < parts; ++p)
        {
            int bx = shape16 == 2 ? p * 2 : 0, by = shape16 == 1 ? p * 2 : 0;
            int bw = shape16 == 2 ? 2 : 4, bh = shape16 == 1 ? 2 : 4;
            mvds[list][p][0] = mvds[list][p][1] = 0;
            if (refs[list][p] < 0)
                continue;
            mvds[list][p][0] = (int16_t)mvd(h, x, list, bx, by, 0);
            mvds[list][p][1] = (int16_t)mvd(h, x, list, bx, by, 1);
            for (int y = by; y < by + bh; ++y)
                for (int i = bx; i < bx + bw; ++i)
                {
                    x->m->mvd[list][y * 4 + i][0] = mvds[list][p][0];
                    x->m->mvd[list][y * 4 + i][1] = mvds[list][p][1];
                }
        }
    /* Vectors, part by part */
    for (int p = 0; p < parts; ++p)
    {
        int bx = shape16 == 2 ? p * 2 : 0, by = shape16 == 1 ? p * 2 : 0;
        int bw = shape16 == 2 ? 2 : 4, bh = shape16 == 1 ? 2 : 4;
        int shape = shape16 == 1 ? (p ? SHAPE_16x8_BOTTOM : SHAPE_16x8_TOP)
                  : shape16 == 2 ? (p ? SHAPE_8x16_RIGHT : SHAPE_8x16_LEFT)
                                 : SHAPE_OTHER;
        for (int list = 0; list < 2; ++list)
        {
            int16_t mv[2] = {0, 0};
            if (refs[list][p] >= 0)
            {
                predict_mv(h, x, list, refs[list][p], x->x * 4 + bx, x->y * 4 + by, bw, shape, mv);
                mv[0] = (int16_t)(mv[0] + mvds[list][p][0]);
                mv[1] = (int16_t)(mv[1] + mvds[list][p][1]);
            }
            set_motion(h, x, d, list, bx, by, bw, bh, refs[list][p], mv);
        }
        mark_done(x, bx, by, bw, bh);
    }
}

static void read_sub_inter(h264_t *h, context_t *x, h264_mb_data_t *d, bool b_slice, bool ref0)
{
    int sub[4], pred[4], shape[4];
    for (int i = 0; i < 4; ++i)
    {
        sub[i] = b_slice ? b_sub_type(h) : p_sub_type(h);
        pred[i] = b_slice ? b_sub_pred[sub[i]] : 1;
        shape[i] = b_slice ? b_sub_shape[sub[i]] : sub[i];
        x->m->direct8[i] = b_slice && sub[i] == 0;
    }
    int refs[2][4];
    for (int list = 0; list < 2; ++list)
        for (int i = 0; i < 4; ++i)
        {
            int bx = (i & 1) * 2, by = (i >> 1) * 2;
            refs[list][i] = -1;
            if (pred[i] & (1 << list))
            {
                refs[list][i] = h->ref_count[list] > 1 && !ref0 ? ref_idx(h, x, list, bx, by) : 0;
                if ((unsigned)refs[list][i] >= h->ref_count[list])
                {
                    h->damaged = true;
                    refs[list][i] = 0;
                }
            }
            if (!x->m->direct8[i])
                for (int y = by; y < by + 2; ++y)
                    for (int k = bx; k < bx + 2; ++k)
                        h->current->ref[list][block_at(h, x->x * 4 + k, x->y * 4 + y)] = (int8_t)refs[list][i];
        }
    /* Sub-partition vectors: read all differences first, as the syntax has them */
    int16_t mvds[2][4][4][2];
    for (int list = 0; list < 2; ++list)
        for (int i = 0; i < 4; ++i)
        {
            if (refs[list][i] < 0 || x->m->direct8[i])
                continue;
            int bx0 = (i & 1) * 2, by0 = (i >> 1) * 2;
            int count = shape[i] == 0 ? 1 : shape[i] == 3 ? 4 : 2;
            for (int s = 0; s < count; ++s)
            {
                int bx = bx0 + (shape[i] == 2 || shape[i] == 3 ? (s & 1) : 0);
                int by = by0 + (shape[i] == 1 ? s : shape[i] == 3 ? s >> 1 : 0);
                int bw = shape[i] == 0 || shape[i] == 1 ? 2 : 1;
                int bh = shape[i] == 0 || shape[i] == 2 ? 2 : 1;
                mvds[list][i][s][0] = (int16_t)mvd(h, x, list, bx, by, 0);
                mvds[list][i][s][1] = (int16_t)mvd(h, x, list, bx, by, 1);
                for (int y = by; y < by + bh; ++y)
                    for (int k = bx; k < bx + bw; ++k)
                    {
                        x->m->mvd[list][y * 4 + k][0] = mvds[list][i][s][0];
                        x->m->mvd[list][y * 4 + k][1] = mvds[list][i][s][1];
                    }
            }
        }
    spatial_t spatial;
    bool any_direct = x->m->direct8[0] || x->m->direct8[1] || x->m->direct8[2] || x->m->direct8[3];
    if (any_direct && h->direct_spatial)
        spatial_start(h, x, &spatial);
    for (int i = 0; i < 4; ++i)
    {
        if (x->m->direct8[i])
        {
            direct_part(h, x, d, &spatial, i);
            continue;
        }
        int bx0 = (i & 1) * 2, by0 = (i >> 1) * 2;
        int count = shape[i] == 0 ? 1 : shape[i] == 3 ? 4 : 2;
        for (int s = 0; s < count; ++s)
        {
            int bx = bx0 + (shape[i] == 2 || shape[i] == 3 ? (s & 1) : 0);
            int by = by0 + (shape[i] == 1 ? s : shape[i] == 3 ? s >> 1 : 0);
            int bw = shape[i] == 0 || shape[i] == 1 ? 2 : 1;
            int bh = shape[i] == 0 || shape[i] == 2 ? 2 : 1;
            for (int list = 0; list < 2; ++list)
            {
                int16_t mv[2] = {0, 0};
                if (refs[list][i] >= 0)
                {
                    predict_mv(h, x, list, refs[list][i], x->x * 4 + bx, x->y * 4 + by, bw,
                               SHAPE_OTHER, mv);
                    mv[0] = (int16_t)(mv[0] + mvds[list][i][s][0]);
                    mv[1] = (int16_t)(mv[1] + mvds[list][i][s][1]);
                }
                set_motion(h, x, d, list, bx, by, bw, bh, refs[list][i], mv);
            }
            mark_done(x, bx, by, bw, bh);
        }
    }
}

static void p_skip(h264_t *h, context_t *x, h264_mb_data_t *d)
{
    int x4 = x->x * 4, y4 = x->y * 4;
    motion_t a = neighbour(h, x, 0, x4 - 1, y4), b = neighbour(h, x, 0, x4, y4 - 1);
    int16_t mv[2] = {0, 0};
    if (a.available && b.available && !(a.ref == 0 && !a.mv[0] && !a.mv[1]) &&
        !(b.ref == 0 && !b.mv[0] && !b.mv[1]))
        predict_mv(h, x, 0, 0, x4, y4, 4, SHAPE_OTHER, mv);
    set_motion(h, x, d, 0, 0, 0, 4, 4, 0, mv);
    int16_t none[2] = {0, 0};
    set_motion(h, x, d, 1, 0, 0, 4, 4, -1, none);
    mark_done(x, 0, 0, 4, 4);
}

static void b_direct(h264_t *h, context_t *x, h264_mb_data_t *d)
{
    spatial_t spatial;
    if (h->direct_spatial)
        spatial_start(h, x, &spatial);
    for (int i = 0; i < 4; ++i)
        direct_part(h, x, d, &spatial, i);
}

static void set_intra_motion(h264_t *h, context_t *x)
{
    for (int list = 0; list < 2; ++list)
        for (int y = 0; y < 4; ++y)
            for (int i = 0; i < 4; ++i)
            {
                uint32_t at = block_at(h, x->x * 4 + i, x->y * 4 + y);
                h->current->ref[list][at] = -1;
                h->current->mv[list][at][0] = h->current->mv[list][at][1] = 0;
                h->current->ref_uid[list][at] = 0;
            }
    h->current->intra[x->index] = 1;
}

static void clear_data(h264_mb_data_t *d)
{
    int16_t *p = (int16_t *)d->coeffs;
    for (unsigned i = 0; i < sizeof(d->coeffs) / 2 + sizeof(d->chroma) / 2 + 16 + 8; ++i)
        p[i] = 0;
}

/* One macroblock; false at the end of the slice data */
/* One macroblock; skipped says that CAVLC's mb_skip_run skipped it */
static int32_t macroblock(h264_t *h, int index, h264_mb_data_t *d, bool skipped)
{
    context_t x;
    x.index = index;
    x.x = index % h->mb_width;
    x.y = index / h->mb_width;
    x.m = &h->mbs[index];
    h264_mb_t *m = x.m;
    m->slice = (int16_t)h->slice_count;
    m->skip = m->direct16 = false;
    m->direct8[0] = m->direct8[1] = m->direct8[2] = m->direct8[3] = false;
    m->cbf = 0;
    m->cbp = 0;
    m->chroma_mode = 0;
    m->kind = MB_INTER;
    for (int i = 0; i < 24; ++i)
        m->coeffs[i] = 0;
    for (int i = 0; i < 16; ++i)
    {
        m->modes[i] = 2;
        m->mvd[0][i][0] = m->mvd[0][i][1] = m->mvd[1][i][0] = m->mvd[1][i][1] = 0;
    }
    x.left = available(h, &x, x.x - 1, x.y);
    x.top = available(h, &x, x.x, x.y - 1);
    x.done = 0;
    x.intra = false;
    h->current->intra[index] = 0;
    clear_data(d);
    bool cabac = h->pps->cabac;
    if (h->slice_type != SLICE_I && (cabac ? mb_skip(h, &x) : skipped))
    {
        m->skip = true;
        m->qp = (int8_t)h->qp;
        if (h->slice_type == SLICE_P)
            p_skip(h, &x, d);
        else
        {
            m->direct16 = true;
            b_direct(h, &x, d);
        }
        h->prev_qp_delta = 0;
        h264_reconstruct(h, index, d);
        return H264_OK;
    }
    int type = 0;
    int intra = -1;
    bool ref0 = false; /* P_8x8ref0 */
    if (!cabac)
    {
        uint32_t code = h264_ue(&h->bits);
        uint32_t intra_base = h->slice_type == SLICE_I ? 0 : h->slice_type == SLICE_P ? 5 : 23;
        if (code >= intra_base)
        {
            intra = (int)(code - intra_base);
            if (intra > 25)
                return H264_DAMAGED;
        }
        else
        {
            type = (int)code;
            if (h->slice_type == SLICE_P && type == 4)
            {
                type = 3;
                ref0 = true;
            }
        }
    }
    else if (h->slice_type == SLICE_I)
        intra = intra_type(h, &x, true);
    else if (h->slice_type == SLICE_P)
    {
        type = p_type(h, &x);
        if (type >= 5)
            intra = type - 5;
    }
    else
    {
        type = b_type(h, &x);
        if (type >= 23)
            intra = type - 23;
    }
    if (intra >= 0)
    {
        x.intra = true;
        set_intra_motion(h, &x);
        if (intra == 25)
        {
            /* I_PCM: the samples are bytes after the arithmetic code */
            m->kind = MB_PCM;
            m->qp = 0;
            m->cbp = 0x2F;
            m->cbf = 0x7FFFFFFu;
            h264_cabac_t *c = &h->cabac;
            const uint8_t *data = cabac ? c->data : h->bits.data;
            uint32_t size = cabac ? c->size : h->bits.size;
            uint32_t at = ((cabac ? c->at : h->bits.at) + 7) & ~7u;
            for (int i = 0; i < 384; ++i)
                d->pcm[i] = (uint32_t)(at >> 3) + (uint32_t)i < size ? data[(at >> 3) + (uint32_t)i] : 0;
            if (cabac)
            {
                c->at = at + 384 * 8;
                cabac_start(c);
            }
            else
                h->bits.at = at + 384 * 8;
            h->prev_qp_delta = 0;
            h264_reconstruct(h, index, d);
            return H264_OK;
        }
        if (intra == 0)
        {
            m->kind = MB_I4x4;
            intra_modes(h, &x);
        }
        else
        {
            m->kind = MB_I16x16;
            int mode = (intra - 1) % 4;
            for (int i = 0; i < 16; ++i)
                m->modes[i] = (int8_t)mode; /* the 16x16 mode, for reconstruction */
            m->cbp = (uint8_t)((intra >= 13 ? 15 : 0) | (((intra - 1) / 4) % 3) << 4);
        }
        m->chroma_mode = (uint8_t)chroma_pred_mode(h, &x);
    }
    else if (h->slice_type == SLICE_P)
    {
        static const uint8_t l0[2] = {1, 1};
        if (type == 3)
            read_sub_inter(h, &x, d, false, ref0);
        else
            read_inter(h, &x, d, type == 0 ? 1 : 2, type, l0);
    }
    else if (type == 0)
    {
        m->direct16 = true;
        b_direct(h, &x, d);
    }
    else if (type == 22)
        read_sub_inter(h, &x, d, true, false);
    else
        read_inter(h, &x, d, type <= 3 ? 1 : 2, type <= 3 ? 0 : (type & 1) ? 2 : 1, b_parts[type]);
    if (m->kind != MB_I16x16)
        m->cbp = (uint8_t)coded_block_pattern(h, &x);
    int delta = 0;
    if (m->kind == MB_I16x16 || m->cbp)
    {
        delta = qp_delta(h);
        if (delta < -26 || delta > 25)
        {
            h->damaged = true;
            delta = 0;
        }
        h->qp = (h->qp + delta + 52) % 52;
        if (cabac)
            read_residual(h, &x, d, m->kind == MB_I16x16);
        else
            read_residual_cavlc(h, &x, d, m->kind == MB_I16x16);
    }
    h->prev_qp_delta = delta;
    m->qp = (int8_t)h->qp;
    h264_reconstruct(h, index, d);
    return H264_OK;
}

int32_t h264_decode_slice_data(h264_t *h)
{
    static h264_mb_data_t data;
    h264_bits_t *b = &h->bits;
    int index = h->first_mb;
    h->prev_qp_delta = 0;
    if (!h->pps->cabac)
    {
        /* 7.3.4: runs of skipped macroblocks, then a coded one */
        for (;;)
        {
            if (h->slice_type != SLICE_I)
            {
                uint32_t run = h264_ue(b);
                if (run > h->mb_count)
                    return H264_DAMAGED;
                for (uint32_t i = 0; i < run; ++i, ++index)
                {
                    if (index >= (int)h->mb_count || h->mbs[index].slice >= 0)
                        return H264_DAMAGED;
                    macroblock(h, index, &data, true);
                    ++h->mbs_decoded;
                }
                if (run && !h264_more_data(b))
                    break;
            }
            if (index >= (int)h->mb_count || h->mbs[index].slice >= 0)
                return H264_DAMAGED;
            int32_t error = macroblock(h, index, &data, false);
            if (error)
                return error;
            ++h->mbs_decoded;
            ++index;
            if (!h264_more_data(b))
                break;
            if (b->at > b->size * 8)
                return H264_DAMAGED;
        }
        return h->damaged ? H264_DAMAGED : H264_OK;
    }
    b->at = (b->at + 7) & ~7u;
    h->cabac.data = b->data;
    h->cabac.size = b->size;
    h->cabac.at = b->at;
    init_contexts(h);
    cabac_start(&h->cabac);
    for (;;)
    {
        if (index >= (int)h->mb_count || h->mbs[index].slice >= 0)
            return H264_DAMAGED;
        int32_t error = macroblock(h, index, &data, false);
        if (error)
            return error;
        ++h->mbs_decoded;
        if (terminate(&h->cabac))
            break;
        ++index;
        if (h->cabac.at > h->cabac.size * 8 + 64)
            return H264_DAMAGED;
    }
    return h->damaged ? H264_DAMAGED : H264_OK;
}
