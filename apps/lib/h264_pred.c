#include "lib/h264_internal.h"

/* Samples of a macroblock: intra prediction (8.3), inter prediction (8.4.2), scaling and
   transforms (8.5) and the deblocking filter (8.7). */

static const uint8_t block_x[16] = {0, 1, 0, 1, 2, 3, 2, 3, 0, 1, 0, 1, 2, 3, 2, 3};
static const uint8_t block_y[16] = {0, 0, 1, 1, 0, 0, 1, 1, 2, 2, 3, 3, 2, 2, 3, 3};
/* The decoding order of the 4x4 block at each raster place */
static const uint8_t block_order[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};
/* normAdjust4x4 (8.5.9): for (0,0)-like places, (1,1)-like places and the others */
static const uint8_t scale_v[6][3] = {{10, 16, 13}, {11, 18, 14}, {13, 20, 16},
                                      {14, 23, 18}, {16, 25, 20}, {18, 29, 23}};
static const uint8_t chroma_qp_table[52] = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17,
    18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 29, 30, 31, 32, 32, 33,
    34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39};

static inline uint8_t clip1(int value)
{
    return (uint8_t)(value < 0 ? 0 : value > 255 ? 255 : value);
}

static inline int clip3(int low, int high, int value)
{
    return value < low ? low : value > high ? high : value;
}

static int chroma_qp(int qp, int offset)
{
    return chroma_qp_table[clip3(0, 51, qp + offset)];
}

/* Scaling and the inverse transform */

static int scale_class(int place)
{
    int x = place & 3, y = place >> 2;
    if (!(x & 1) && !(y & 1))
        return 0;
    if ((x & 1) && (y & 1))
        return 1;
    return 2;
}

static void dequantize(int16_t *c, int qp, bool keep_dc)
{
    int shift = qp / 6;
    const uint8_t *v = scale_v[qp % 6];
    for (int i = keep_dc ? 1 : 0; i < 16; ++i)
        if (c[i])
            c[i] = (int16_t)(c[i] * v[scale_class(i)] * (1 << shift)); /* a shift of a negative value
                                                                           is undefined in C */
}

/* Adds the inverse transform of c to the 4x4 samples at p */
static void idct_add(uint8_t *p, int stride, int16_t *c)
{
    int t[16];
    for (int y = 0; y < 4; ++y)
    {
        const int16_t *r = c + y * 4;
        int e0 = r[0] + r[2], e1 = r[0] - r[2];
        int e2 = (r[1] >> 1) - r[3], e3 = r[1] + (r[3] >> 1);
        t[y * 4 + 0] = e0 + e3;
        t[y * 4 + 1] = e1 + e2;
        t[y * 4 + 2] = e1 - e2;
        t[y * 4 + 3] = e0 - e3;
    }
    for (int x = 0; x < 4; ++x)
    {
        int e0 = t[x] + t[8 + x], e1 = t[x] - t[8 + x];
        int e2 = (t[4 + x] >> 1) - t[12 + x], e3 = t[4 + x] + (t[12 + x] >> 1);
        int f[4] = {e0 + e3, e1 + e2, e1 - e2, e0 - e3};
        for (int y = 0; y < 4; ++y)
            p[y * stride + x] = clip1(p[y * stride + x] + ((f[y] + 32) >> 6));
    }
}

static bool any(const int16_t *c, int count)
{
    for (int i = 0; i < count; ++i)
        if (c[i])
            return true;
    return false;
}

/* Neighbour samples for intra prediction */

typedef struct
{
    bool left, top, top_left, top_right;
} edges_t;

static bool intra_neighbour(const h264_t *h, int mb_index, int mb_x, int mb_y)
{
    if (mb_x < 0 || mb_y < 0 || mb_x >= h->mb_width)
        return false;
    int index = mb_y * h->mb_width + mb_x;
    if (index >= mb_index && !(index == mb_index))
        return false;
    const h264_mb_t *n = &h->mbs[index];
    if (n->slice != h->mbs[mb_index].slice)
        return false;
    if (h->pps->constrained_intra && n->kind == MB_INTER)
        return false;
    return true;
}

/* Intra 4x4 (8.3.1.2) */
static void predict4x4(uint8_t *p, int stride, int mode, edges_t e)
{
    int t[9], l[5]; /* t[0] = l[0] = the corner; t[1 + x] above, l[1 + y] left */
    t[0] = l[0] = e.top_left ? p[-stride - 1] : 128;
    for (int x = 0; x < 4; ++x)
        t[1 + x] = e.top ? p[-stride + x] : 128;
    for (int x = 4; x < 8; ++x)
        t[1 + x] = e.top_right ? p[-stride + x] : t[4];
    for (int y = 0; y < 4; ++y)
        l[1 + y] = e.left ? p[y * stride - 1] : 128;
#define T(x) t[1 + (x)]
#define L(y) l[1 + (y)]
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
        {
            int v;
            switch (mode)
            {
            case 0: v = T(x); break;
            case 1: v = L(y); break;
            case 2:
                if (e.top && e.left)
                    v = (T(0) + T(1) + T(2) + T(3) + L(0) + L(1) + L(2) + L(3) + 4) >> 3;
                else if (e.left)
                    v = (L(0) + L(1) + L(2) + L(3) + 2) >> 2;
                else if (e.top)
                    v = (T(0) + T(1) + T(2) + T(3) + 2) >> 2;
                else
                    v = 128;
                break;
            case 3:
                v = x == 3 && y == 3 ? (T(6) + 3 * T(7) + 2) >> 2
                                     : (T(x + y) + 2 * T(x + y + 1) + T(x + y + 2) + 2) >> 2;
                break;
            case 4:
                if (x > y)
                    v = (T(x - y - 2) + 2 * T(x - y - 1) + T(x - y) + 2) >> 2;
                else if (x < y)
                    v = (L(y - x - 2) + 2 * L(y - x - 1) + L(y - x) + 2) >> 2;
                else
                    v = (T(0) + 2 * T(-1) + L(0) + 2) >> 2;
                break;
            case 5:
            {
                int z = 2 * x - y;
                if (z >= 0 && !(z & 1))
                    v = (T(x - (y >> 1) - 1) + T(x - (y >> 1)) + 1) >> 1;
                else if (z >= 0)
                    v = (T(x - (y >> 1) - 2) + 2 * T(x - (y >> 1) - 1) + T(x - (y >> 1)) + 2) >> 2;
                else if (z == -1)
                    v = (L(0) + 2 * L(-1) + T(0) + 2) >> 2;
                else
                    v = (L(y - 1) + 2 * L(y - 2) + L(y - 3) + 2) >> 2;
                break;
            }
            case 6:
            {
                int z = 2 * y - x;
                if (z >= 0 && !(z & 1))
                    v = (L(y - (x >> 1) - 1) + L(y - (x >> 1)) + 1) >> 1;
                else if (z >= 0)
                    v = (L(y - (x >> 1) - 2) + 2 * L(y - (x >> 1) - 1) + L(y - (x >> 1)) + 2) >> 2;
                else if (z == -1)
                    v = (L(0) + 2 * L(-1) + T(0) + 2) >> 2;
                else
                    v = (T(x - 1) + 2 * T(x - 2) + T(x - 3) + 2) >> 2;
                break;
            }
            case 7:
                if (!(y & 1))
                    v = (T(x + (y >> 1)) + T(x + (y >> 1) + 1) + 1) >> 1;
                else
                    v = (T(x + (y >> 1)) + 2 * T(x + (y >> 1) + 1) + T(x + (y >> 1) + 2) + 2) >> 2;
                break;
            default:
            {
                int z = x + 2 * y;
                if (z > 5)
                    v = L(3);
                else if (z == 5)
                    v = (L(2) + 3 * L(3) + 2) >> 2;
                else if (!(z & 1))
                    v = (L(y + (x >> 1)) + L(y + (x >> 1) + 1) + 1) >> 1;
                else
                    v = (L(y + (x >> 1)) + 2 * L(y + (x >> 1) + 1) + L(y + (x >> 1) + 2) + 2) >> 2;
                break;
            }
            }
            p[y * stride + x] = (uint8_t)v;
        }
#undef T
#undef L
}

/* Intra 16x16 (8.3.3) and chroma (8.3.4): size 16 or 8 */
static void predict_block(uint8_t *p, int stride, int size, int mode, bool chroma, edges_t e)
{
    int n = size;
    if (chroma)
        mode = mode == 0 ? 2 : mode == 1 ? 1 : mode == 2 ? 0 : 3; /* to the luma numbering */
    /* A damaged or hostile stream may ask for neighbours that are not there, such as the row
       above in the top row of the picture: reading them would leave the picture's memory
       (tools/fuzz/regress/h264). Such a block is grey, as DC without neighbours. */
    if ((mode == 0 && !e.top) || (mode == 1 && !e.left) || (mode == 3 && !(e.top && e.left && e.top_left)))
    {
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                p[y * stride + x] = 128;
        return;
    }
    if (mode == 0)
    {
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                p[y * stride + x] = p[-stride + x];
    }
    else if (mode == 1)
    {
        for (int y = 0; y < n; ++y)
        {
            uint8_t v = p[y * stride - 1];
            for (int x = 0; x < n; ++x)
                p[y * stride + x] = v;
        }
    }
    else if (mode == 2 && !chroma)
    {
        int sum = 0, v;
        for (int i = 0; i < 16; ++i)
            sum += (e.top ? p[-stride + i] : 0) + (e.left ? p[i * stride - 1] : 0);
        v = e.top && e.left ? (sum + 16) >> 5 : e.top || e.left ? (sum + 8) >> 4 : 128;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                p[y * stride + x] = (uint8_t)v;
    }
    else if (mode == 2)
    {
        /* Chroma DC by 4x4 blocks (8.3.4.1 to 8.3.4.3) */
        for (int by = 0; by < 2; ++by)
            for (int bx = 0; bx < 2; ++bx)
            {
                int top = 0, left = 0;
                for (int i = 0; i < 4; ++i)
                {
                    top += e.top ? p[-stride + bx * 4 + i] : 0;
                    left += e.left ? p[(by * 4 + i) * stride - 1] : 0;
                }
                /* The top right block prefers the samples above, the bottom left one those
                   on the left; the other two take both */
                int v = 128;
                if (bx == by && e.top && e.left)
                    v = (top + left + 4) >> 3;
                else if (bx == 1 && by == 0)
                    v = e.top ? (top + 2) >> 2 : e.left ? (left + 2) >> 2 : 128;
                else if (bx == 0 && by == 1)
                    v = e.left ? (left + 2) >> 2 : e.top ? (top + 2) >> 2 : 128;
                else if (e.left)
                    v = (left + 2) >> 2;
                else if (e.top)
                    v = (top + 2) >> 2;
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x)
                        p[(by * 4 + y) * stride + bx * 4 + x] = (uint8_t)v;
            }
    }
    else
    {
        /* Plane */
        int half = n / 2, hsum = 0, vsum = 0;
        for (int i = 0; i < half; ++i)
        {
            int a = p[-stride + half + i];
            int b = half - 2 - i >= 0 ? p[-stride + half - 2 - i] : p[-stride - 1];
            hsum += (i + 1) * (a - b);
            int c = p[(half + i) * stride - 1];
            int d = half - 2 - i >= 0 ? p[(half - 2 - i) * stride - 1] : p[-stride - 1];
            vsum += (i + 1) * (c - d);
        }
        int a = 16 * (p[(n - 1) * stride - 1] + p[-stride + n - 1]);
        int b = chroma ? (34 * hsum + 32) >> 6 : (5 * hsum + 32) >> 6;
        int c = chroma ? (34 * vsum + 32) >> 6 : (5 * vsum + 32) >> 6;
        int centre = half - 1;
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
                p[y * stride + x] = clip1((a + b * (x - centre) + c * (y - centre) + 16) >> 5);
    }
}

/* Inter prediction (8.4.2.2) */

static int tap6(int a, int b, int c, int d, int e, int f)
{
    return a - 5 * b + 20 * c + 20 * d - 5 * e + f;
}

/* Luma of a w x h block at a quarter-sample vector into out (stride 16) */
static void luma_block(const h264_t *h, const uint8_t *plane, int x, int y, int mvx, int mvy,
                       int w, int hgt, uint8_t *out)
{
    int width = (int)h->width, height = (int)h->height;
    int fx = mvx & 3, fy = mvy & 3;
    int x0 = x + (mvx >> 2) - 2, y0 = y + (mvy >> 2) - 2;
    /* The samples around the block, with edges repeated */
    uint8_t s[22 * 22];
    int sw = w + 6, sh = hgt + 6;
    for (int j = 0; j < sh; ++j)
    {
        int yy = clip3(0, height - 1, y0 + j);
        const uint8_t *row = plane + yy * width;
        if (x0 >= 0 && x0 + sw <= width)
            for (int i = 0; i < sw; ++i)
                s[j * 22 + i] = row[x0 + i];
        else
            for (int i = 0; i < sw; ++i)
                s[j * 22 + i] = row[clip3(0, width - 1, x0 + i)];
    }
#define S(i, j) s[((j) + 2) * 22 + (i) + 2]
    if (!fx && !fy)
    {
        for (int j = 0; j < hgt; ++j)
            for (int i = 0; i < w; ++i)
                out[j * 16 + i] = S(i, j);
        return;
    }
    /* b: half sample across, for rows 0..h; hh: half sample down, for columns 0..w */
    int b1[17 * 21], bb[17 * 17], hh[17 * 17];
    for (int j = -2; j < hgt + 3; ++j)
        for (int i = 0; i <= w; ++i)
        {
            int v = tap6(S(i - 2, j), S(i - 1, j), S(i, j), S(i + 1, j), S(i + 2, j), S(i + 3, j));
            b1[(j + 2) * 17 + i] = v;
            if (j >= 0 && j <= hgt)
                bb[j * 17 + i] = clip1((v + 16) >> 5);
        }
    for (int j = 0; j <= hgt; ++j)
        for (int i = 0; i <= w; ++i)
            hh[j * 17 + i] = clip1((tap6(S(i, j - 2), S(i, j - 1), S(i, j), S(i, j + 1), S(i, j + 2),
                                         S(i, j + 3)) + 16) >> 5);
    for (int j = 0; j < hgt; ++j)
        for (int i = 0; i < w; ++i)
        {
            int jj = 0;
            if (fx == 2 || fy == 2)
            {
                int k = (j + 2) * 17 + i;
                jj = clip1((tap6(b1[k - 34], b1[k - 17], b1[k], b1[k + 17], b1[k + 34], b1[k + 51]) + 512) >> 10);
            }
            int G = S(i, j), v;
            int b = bb[j * 17 + i], hv = hh[j * 17 + i];
            int m = hh[j * 17 + i + 1], sv = bb[(j + 1) * 17 + i];
            switch (fy * 4 + fx)
            {
            case 1: v = (G + b + 1) >> 1; break;
            case 2: v = b; break;
            case 3: v = (S(i + 1, j) + b + 1) >> 1; break;
            case 4: v = (G + hv + 1) >> 1; break;
            case 5: v = (b + hv + 1) >> 1; break;
            case 6: v = (b + jj + 1) >> 1; break;
            case 7: v = (b + m + 1) >> 1; break;
            case 8: v = hv; break;
            case 9: v = (hv + jj + 1) >> 1; break;
            case 10: v = jj; break;
            case 11: v = (jj + m + 1) >> 1; break;
            case 12: v = (S(i, j + 1) + hv + 1) >> 1; break;
            case 13: v = (hv + sv + 1) >> 1; break;
            case 14: v = (jj + sv + 1) >> 1; break;
            default: v = (m + sv + 1) >> 1; break;
            }
            out[j * 16 + i] = (uint8_t)v;
        }
#undef S
}

static void chroma_block(const h264_t *h, const uint8_t *plane, int x, int y, int mvx, int mvy,
                         int w, int hgt, uint8_t *out)
{
    int width = (int)h->width / 2, height = (int)h->height / 2;
    int fx = mvx & 7, fy = mvy & 7;
    int x0 = x + (mvx >> 3), y0 = y + (mvy >> 3);
    for (int j = 0; j < hgt; ++j)
    {
        int ya = clip3(0, height - 1, y0 + j), yb = clip3(0, height - 1, y0 + j + 1);
        for (int i = 0; i < w; ++i)
        {
            int xa = clip3(0, width - 1, x0 + i), xb = clip3(0, width - 1, x0 + i + 1);
            int A = plane[ya * width + xa], B = plane[ya * width + xb];
            int C = plane[yb * width + xa], D = plane[yb * width + xb];
            out[j * 8 + i] = (uint8_t)(((8 - fx) * (8 - fy) * A + fx * (8 - fy) * B +
                                        (8 - fx) * fy * C + fx * fy * D + 32) >> 6);
        }
    }
}

/* Prediction of a w x h luma part at bx, by (4x4 units) with its references */
static void inter_part(h264_t *h, int mb_x, int mb_y, int bx, int by, int w4, int h4)
{
    h264_picture_t *c = h->current;
    uint32_t at = (uint32_t)(mb_y * 4 + by) * h->mb_width * 4u + (uint32_t)(mb_x * 4 + bx);
    int refs[2] = {c->ref[0][at], c->ref[1][at]};
    int w = w4 * 4, hgt = h4 * 4;
    int px = mb_x * 16 + bx * 4, py = mb_y * 16 + by * 4;
    uint8_t luma[2][256], chroma[2][2][64];
    int used = 0;
    for (int list = 0; list < 2; ++list)
    {
        h264_picture_t *ref = refs[list] >= 0 ? h264_list_entry(h, list, refs[list]) : 0;
        if (!ref)
        {
            refs[list] = -1;
            continue;
        }
        int mvx = c->mv[list][at][0], mvy = c->mv[list][at][1];
        luma_block(h, ref->planes[0], px, py, mvx, mvy, w, hgt, luma[list]);
        chroma_block(h, ref->planes[1], px / 2, py / 2, mvx, mvy, w / 2, hgt / 2, chroma[list][0]);
        chroma_block(h, ref->planes[2], px / 2, py / 2, mvx, mvy, w / 2, hgt / 2, chroma[list][1]);
        ++used;
    }
    if (!used)
    {
        h264_conceal(h, px, py, w, hgt);
        return;
    }
    int stride = (int)h->width, cstride = stride / 2;
    uint8_t *planes[3] = {c->planes[0] + py * stride + px,
                          c->planes[1] + (py / 2) * cstride + px / 2,
                          c->planes[2] + (py / 2) * cstride + px / 2};
    for (int comp = 0; comp < 3; ++comp)
    {
        int cw = comp ? w / 2 : w, ch = comp ? hgt / 2 : hgt, ls = comp ? 8 : 16;
        int st = comp ? cstride : stride;
        const uint8_t *p0 = comp ? chroma[0][comp - 1] : luma[0];
        const uint8_t *p1 = comp ? chroma[1][comp - 1] : luma[1];
        uint8_t *target = planes[comp];
        if (h->weight_mode == 1)
        {
            int denom = comp ? h->chroma_log2_denom : h->luma_log2_denom;
            int w0 = 0, w1 = 0, o0 = 0, o1 = 0;
            if (refs[0] >= 0)
            {
                const h264_weight_t *wt = &h->weights[0][refs[0]];
                w0 = comp ? wt->chroma_weight[comp - 1] : wt->luma_weight;
                o0 = comp ? wt->chroma_offset[comp - 1] : wt->luma_offset;
            }
            if (refs[1] >= 0)
            {
                const h264_weight_t *wt = &h->weights[1][refs[1]];
                w1 = comp ? wt->chroma_weight[comp - 1] : wt->luma_weight;
                o1 = comp ? wt->chroma_offset[comp - 1] : wt->luma_offset;
            }
            for (int j = 0; j < ch; ++j)
                for (int i = 0; i < cw; ++i)
                {
                    int v;
                    if (refs[0] >= 0 && refs[1] >= 0)
                        v = ((p0[j * ls + i] * w0 + p1[j * ls + i] * w1 + (1 << denom)) >> (denom + 1)) +
                            ((o0 + o1 + 1) >> 1);
                    else
                    {
                        int s = refs[0] >= 0 ? p0[j * ls + i] : p1[j * ls + i];
                        int wt = refs[0] >= 0 ? w0 : w1, o = refs[0] >= 0 ? o0 : o1;
                        v = denom >= 1 ? ((s * wt + (1 << (denom - 1))) >> denom) + o : s * wt + o;
                    }
                    target[j * st + i] = clip1(v);
                }
        }
        else if (refs[0] >= 0 && refs[1] >= 0 && h->weight_mode == 2)
        {
            int w1 = h->implicit[refs[0]][refs[1]], w0 = 64 - w1;
            for (int j = 0; j < ch; ++j)
                for (int i = 0; i < cw; ++i)
                    target[j * st + i] = clip1((p0[j * ls + i] * w0 + p1[j * ls + i] * w1 + 32) >> 6);
        }
        else if (refs[0] >= 0 && refs[1] >= 0)
        {
            for (int j = 0; j < ch; ++j)
                for (int i = 0; i < cw; ++i)
                    target[j * st + i] = (uint8_t)((p0[j * ls + i] + p1[j * ls + i] + 1) >> 1);
        }
        else
        {
            const uint8_t *p = refs[0] >= 0 ? p0 : p1;
            for (int j = 0; j < ch; ++j)
                for (int i = 0; i < cw; ++i)
                    target[j * st + i] = p[j * ls + i];
        }
    }
}

static bool same_motion(const h264_t *h, uint32_t a, uint32_t b)
{
    const h264_picture_t *c = h->current;
    for (int l = 0; l < 2; ++l)
        if (c->ref[l][a] != c->ref[l][b] ||
            (c->ref[l][a] >= 0 && (c->mv[l][a][0] != c->mv[l][b][0] || c->mv[l][a][1] != c->mv[l][b][1])))
            return false;
    return true;
}

static void inter_prediction(h264_t *h, int mb_x, int mb_y)
{
    uint32_t row = h->mb_width * 4u;
    uint32_t base = (uint32_t)mb_y * 4 * row + (uint32_t)mb_x * 4;
    bool whole = true;
    for (int y = 0; y < 4 && whole; ++y)
        for (int x = 0; x < 4 && whole; ++x)
            whole = same_motion(h, base, base + y * row + x);
    if (whole)
    {
        inter_part(h, mb_x, mb_y, 0, 0, 4, 4);
        return;
    }
    for (int part = 0; part < 4; ++part)
    {
        int bx = (part & 1) * 2, by = (part >> 1) * 2;
        uint32_t first = base + by * row + bx;
        if (same_motion(h, first, first + 1) && same_motion(h, first, first + row) &&
            same_motion(h, first, first + row + 1))
            inter_part(h, mb_x, mb_y, bx, by, 2, 2);
        else
            for (int k = 0; k < 4; ++k)
                inter_part(h, mb_x, mb_y, bx + (k & 1), by + (k >> 1), 1, 1);
    }
}

/* A macroblock */

void h264_reconstruct(h264_t *h, int index, h264_mb_data_t *d)
{
    h264_mb_t *m = &h->mbs[index];
    int mb_x = index % h->mb_width, mb_y = index / h->mb_width;
    int stride = (int)h->width, cstride = stride / 2;
    uint8_t *luma = h->current->planes[0] + mb_y * 16 * stride + mb_x * 16;
    uint8_t *cb = h->current->planes[1] + mb_y * 8 * cstride + mb_x * 8;
    uint8_t *cr = h->current->planes[2] + mb_y * 8 * cstride + mb_x * 8;
    if (m->kind == MB_PCM)
    {
        for (int i = 0; i < 256; ++i)
            luma[(i >> 4) * stride + (i & 15)] = d->pcm[i];
        for (int i = 0; i < 64; ++i)
        {
            cb[(i >> 3) * cstride + (i & 7)] = d->pcm[256 + i];
            cr[(i >> 3) * cstride + (i & 7)] = d->pcm[320 + i];
        }
        return;
    }
    edges_t mb_edges = {intra_neighbour(h, index, mb_x - 1, mb_y),
                        intra_neighbour(h, index, mb_x, mb_y - 1),
                        intra_neighbour(h, index, mb_x - 1, mb_y - 1),
                        intra_neighbour(h, index, mb_x + 1, mb_y - 1)};
    int qp = m->qp;
    if (m->kind == MB_INTER)
        inter_prediction(h, mb_x, mb_y);
    else if (m->kind == MB_I16x16)
        predict_block(luma, stride, 16, m->modes[0], false, mb_edges);
    if (m->kind == MB_I16x16)
    {
        /* The DC levels (8.5.10) */
        int16_t *c = d->dc;
        if (m->cbf >> 24 & 1)
        {
            int t[16];
            for (int y = 0; y < 4; ++y)
            {
                int a = c[y * 4], b = c[y * 4 + 1], e = c[y * 4 + 2], f = c[y * 4 + 3];
                t[y * 4 + 0] = a + b + e + f;
                t[y * 4 + 1] = a + b - e - f;
                t[y * 4 + 2] = a - b - e + f;
                t[y * 4 + 3] = a - b + e - f;
            }
            int scale = 16 * scale_v[qp % 6][0];
            for (int x = 0; x < 4; ++x)
            {
                int a = t[x], b = t[4 + x], e = t[8 + x], f = t[12 + x];
                int g[4] = {a + b + e + f, a + b - e - f, a - b - e + f, a - b + e - f};
                for (int y = 0; y < 4; ++y)
                {
                    int v = g[y] * scale;
                    v = qp >= 36 ? v * (1 << (qp / 6 - 6)) : (v + (1 << (5 - qp / 6))) >> (6 - qp / 6);
                    d->coeffs[y * 4 + x][0] = (int16_t)v;
                }
            }
        }
        for (int k = 0; k < 16; ++k)
        {
            int16_t *block = d->coeffs[k];
            dequantize(block, qp, true);
            if (any(block, 16))
                idct_add(luma + (k >> 2) * 4 * stride + (k & 3) * 4, stride, block);
        }
    }
    else if (m->kind == MB_I4x4)
    {
        for (int k = 0; k < 16; ++k)
        {
            int bx = block_x[k], by = block_y[k];
            edges_t e;
            e.left = bx > 0 || mb_edges.left;
            e.top = by > 0 || mb_edges.top;
            e.top_left = (bx > 0 && by > 0) || (bx == 0 && by > 0 && mb_edges.left) ||
                         (by == 0 && bx > 0 && mb_edges.top) || (bx == 0 && by == 0 && mb_edges.top_left);
            /* Above right: decoded already? */
            if (by == 0)
                e.top_right = bx < 3 ? mb_edges.top : mb_edges.top_right;
            else
                e.top_right = bx < 3 && block_order[(by - 1) * 4 + bx + 1] < k;
            uint8_t *p = luma + by * 4 * stride + bx * 4;
            predict4x4(p, stride, m->modes[by * 4 + bx], e);
            int16_t *block = d->coeffs[by * 4 + bx];
            if (m->cbf >> (by * 4 + bx) & 1)
            {
                dequantize(block, qp, false);
                idct_add(p, stride, block);
            }
        }
    }
    else
    {
        for (int k = 0; k < 16; ++k)
            if (m->cbf >> k & 1)
            {
                int16_t *block = d->coeffs[k];
                dequantize(block, qp, false);
                idct_add(luma + (k >> 2) * 4 * stride + (k & 3) * 4, stride, block);
            }
    }
    /* Chroma */
    if (m->kind != MB_INTER)
    {
        predict_block(cb, cstride, 8, m->chroma_mode, true, mb_edges);
        predict_block(cr, cstride, 8, m->chroma_mode, true, mb_edges);
    }
    if (!(m->cbp >> 4))
        return;
    uint8_t *planes[2] = {cb, cr};
    for (int comp = 0; comp < 2; ++comp)
    {
        int qpc = chroma_qp(qp, h->pps->chroma_qp_offset[comp]);
        int16_t *c = d->chroma_dc[comp];
        int f[4] = {c[0] + c[1] + c[2] + c[3], c[0] - c[1] + c[2] - c[3],
                    c[0] + c[1] - c[2] - c[3], c[0] - c[1] - c[2] + c[3]};
        int scale = 16 * scale_v[qpc % 6][0];
        for (int k = 0; k < 4; ++k)
        {
            int16_t *block = d->chroma[comp][k];
            dequantize(block, qpc, true);
            /* in 64 bits: a damaged stream's sums times 2^8 do not fit an int */
            block[0] = (int16_t)(((int64_t)f[k] * scale * (1 << (qpc / 6))) >> 5);
            if (any(block, 16))
                idct_add(planes[comp] + (k >> 1) * 4 * cstride + (k & 1) * 4, cstride, block);
        }
    }
}

/* The deblocking filter (8.7) */

/* Table 8-16 and 8-17, as in openh264 (BSD 2-clause, Copyright (c) 2013, Cisco Systems) */
static const uint8_t alpha_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 4,
    5, 6, 7, 8, 9, 10, 12, 13, 15, 17, 20, 22, 25, 28, 32, 36, 40, 45,
    50, 56, 63, 71, 80, 90, 101, 113, 127, 144, 162, 182, 203, 226, 255, 255,
};
static const uint8_t beta_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
    11, 11, 12, 12, 13, 13, 14, 14, 15, 15, 16, 16, 17, 17, 18, 18,
};
static const uint8_t tc0_table[52][3] = {
    {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0},
    {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0},
    {0, 0, 0}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 1, 1}, {0, 1, 1}, {1, 1, 1},
    {1, 1, 1}, {1, 1, 1}, {1, 1, 1}, {1, 1, 2}, {1, 1, 2}, {1, 1, 2}, {1, 1, 2}, {1, 2, 3},
    {1, 2, 3}, {2, 2, 3}, {2, 2, 4}, {2, 3, 4}, {2, 3, 4}, {3, 3, 5}, {3, 4, 6}, {3, 4, 6},
    {4, 5, 7}, {4, 5, 8}, {4, 6, 9}, {5, 7, 10}, {6, 8, 11}, {6, 8, 13}, {7, 10, 14}, {8, 11, 16},
    {9, 12, 18}, {10, 13, 20}, {11, 15, 23}, {13, 17, 25},
};

static int strength(const h264_t *h, const h264_picture_t *c, int mp, int mq, uint32_t bp,
                    uint32_t bq, int place_p, int place_q, bool mb_edge)
{
    const h264_mb_t *p = &h->mbs[mp], *q = &h->mbs[mq];
    if (p->kind != MB_INTER || q->kind != MB_INTER)
        return mb_edge ? 4 : 3;
    if ((p->cbf >> place_p & 1) || (q->cbf >> place_q & 1))
        return 2;
    uint32_t pu[2], qu[2];
    int pc = 0, qc = 0;
    const int16_t *pm[2], *qm[2];
    for (int l = 0; l < 2; ++l)
    {
        if (c->ref[l][bp] >= 0)
        {
            pu[pc] = c->ref_uid[l][bp];
            pm[pc++] = c->mv[l][bp];
        }
        if (c->ref[l][bq] >= 0)
        {
            qu[qc] = c->ref_uid[l][bq];
            qm[qc++] = c->mv[l][bq];
        }
    }
    if (pc != qc)
        return 1;
#define FAR(a, b) ((a)[0] - (b)[0] >= 4 || (b)[0] - (a)[0] >= 4 || (a)[1] - (b)[1] >= 4 || (b)[1] - (a)[1] >= 4)
    if (pc == 1)
        return pu[0] != qu[0] || FAR(pm[0], qm[0]);
    if (pc == 0)
        return 0;
    if (!((pu[0] == qu[0] && pu[1] == qu[1]) || (pu[0] == qu[1] && pu[1] == qu[0])))
        return 1;
    if (pu[0] != pu[1])
    {
        if (pu[0] == qu[0])
            return FAR(pm[0], qm[0]) || FAR(pm[1], qm[1]);
        return FAR(pm[0], qm[1]) || FAR(pm[1], qm[0]);
    }
    return (FAR(pm[0], qm[0]) || FAR(pm[1], qm[1])) && (FAR(pm[0], qm[1]) || FAR(pm[1], qm[0]));
#undef FAR
}

/* Filters count samples across one edge; step goes along it, across goes over it */
static void filter_edge(uint8_t *q0, int across, int along, int count, const int bs[4], int index_a,
                        int index_b, bool chroma)
{
    int alpha = alpha_table[index_a], beta = beta_table[index_b];
    if (!alpha || !beta)
        return;
    for (int k = 0; k < count; ++k)
    {
        int s = bs[chroma ? k >> 1 : k >> 2];
        if (!s)
            continue;
        uint8_t *q = q0 + k * along;
        int p0 = q[-across], p1 = q[-2 * across], qv0 = q[0], q1 = q[across];
        if (!(p0 - qv0 < alpha && qv0 - p0 < alpha && p1 - p0 < beta && p0 - p1 < beta &&
              q1 - qv0 < beta && qv0 - q1 < beta))
            continue;
        if (chroma)
        {
            if (s < 4)
            {
                int tc = tc0_table[index_a][s - 1] + 1;
                int delta = clip3(-tc, tc, ((qv0 - p0) * 4 + (p1 - q1) + 4) >> 3);
                q[-across] = clip1(p0 + delta);
                q[0] = clip1(qv0 - delta);
            }
            else
            {
                q[-across] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
                q[0] = (uint8_t)((2 * q1 + qv0 + p1 + 2) >> 2);
            }
            continue;
        }
        int p2 = q[-3 * across], q2 = q[2 * across];
        int ap = p2 - p0 < 0 ? p0 - p2 : p2 - p0, aq = q2 - qv0 < 0 ? qv0 - q2 : q2 - qv0;
        if (s < 4)
        {
            int tc0 = tc0_table[index_a][s - 1];
            int tc = tc0 + (ap < beta) + (aq < beta);
            int delta = clip3(-tc, tc, ((qv0 - p0) * 4 + (p1 - q1) + 4) >> 3);
            q[-across] = clip1(p0 + delta);
            q[0] = clip1(qv0 - delta);
            if (ap < beta)
                q[-2 * across] = (uint8_t)(p1 + clip3(-tc0, tc0, (p2 + ((p0 + qv0 + 1) >> 1) - (p1 << 1)) >> 1));
            if (aq < beta)
                q[across] = (uint8_t)(q1 + clip3(-tc0, tc0, (q2 + ((p0 + qv0 + 1) >> 1) - (q1 << 1)) >> 1));
        }
        else
        {
            int d = p0 - qv0 < 0 ? qv0 - p0 : p0 - qv0;
            bool small = d < ((alpha >> 2) + 2);
            int p3 = q[-4 * across], q3 = q[3 * across];
            if (ap < beta && small)
            {
                q[-across] = (uint8_t)((p2 + 2 * p1 + 2 * p0 + 2 * qv0 + q1 + 4) >> 3);
                q[-2 * across] = (uint8_t)((p2 + p1 + p0 + qv0 + 2) >> 2);
                q[-3 * across] = (uint8_t)((2 * p3 + 3 * p2 + p1 + p0 + qv0 + 4) >> 3);
            }
            else
                q[-across] = (uint8_t)((2 * p1 + p0 + q1 + 2) >> 2);
            if (aq < beta && small)
            {
                q[0] = (uint8_t)((p1 + 2 * p0 + 2 * qv0 + 2 * q1 + q2 + 4) >> 3);
                q[across] = (uint8_t)((p0 + qv0 + q1 + q2 + 2) >> 2);
                q[2 * across] = (uint8_t)((2 * q3 + 3 * q2 + q1 + qv0 + p0 + 4) >> 3);
            }
            else
                q[0] = (uint8_t)((2 * q1 + qv0 + p1 + 2) >> 2);
        }
    }
}

void h264_deblock(h264_t *h)
{
    h264_picture_t *c = h->current;
    int stride = (int)h->width, cstride = stride / 2;
    uint32_t row = h->mb_width * 4u;
    for (uint32_t index = 0; index < h->mb_count; ++index)
    {
        const h264_mb_t *q = &h->mbs[index];
        if (q->slice < 0)
            continue;
        const h264_slice_info_t *info = &h->slice_infos[q->slice];
        if (info->filter == 1)
            continue;
        int mb_x = (int)(index % h->mb_width), mb_y = (int)(index / h->mb_width);
        uint8_t *luma = c->planes[0] + mb_y * 16 * stride + mb_x * 16;
        uint8_t *chroma[2] = {c->planes[1] + mb_y * 8 * cstride + mb_x * 8,
                              c->planes[2] + mb_y * 8 * cstride + mb_x * 8};
        uint32_t base = (uint32_t)mb_y * 4 * row + (uint32_t)mb_x * 4;
        for (int dir = 0; dir < 2; ++dir)
        {
            /* dir 0: vertical edges, 1: horizontal ones */
            for (int edge = 0; edge < 4; ++edge)
            {
                int neighbour = (int)index;
                if (edge == 0)
                {
                    if (dir == 0 ? mb_x == 0 : mb_y == 0)
                        continue;
                    neighbour = dir == 0 ? (int)index - 1 : (int)index - h->mb_width;
                    if (h->mbs[neighbour].slice < 0 ||
                        (info->filter == 2 && h->mbs[neighbour].slice != q->slice))
                        continue;
                }
                const h264_mb_t *p = &h->mbs[neighbour];
                int bs[4];
                bool zero = true;
                for (int k = 0; k < 4; ++k)
                {
                    int qx = dir == 0 ? edge : k, qy = dir == 0 ? k : edge;
                    int px = dir == 0 ? (qx + 3) & 3 : qx, py = dir == 0 ? qy : (qy + 3) & 3;
                    uint32_t bq = base + qy * row + qx;
                    uint32_t bp = dir == 0 ? bq - 1 : bq - row;
                    bs[k] = strength(h, c, neighbour, (int)index, bp, bq, py * 4 + px, qy * 4 + qx, edge == 0);
                    zero = zero && !bs[k];
                }
                if (zero)
                    continue;
                int qp_av = (p->qp + q->qp + 1) >> 1;
                int index_a = clip3(0, 51, qp_av + info->alpha), index_b = clip3(0, 51, qp_av + info->beta);
                uint8_t *at = dir == 0 ? luma + edge * 4 : luma + edge * 4 * stride;
                filter_edge(at, dir == 0 ? 1 : stride, dir == 0 ? stride : 1, 16, bs, index_a, index_b, false);
                if (edge & 1)
                    continue;
                for (int comp = 0; comp < 2; ++comp)
                {
                    int offset = h->pps->chroma_qp_offset[comp];
                    int cqp = (chroma_qp(p->qp, offset) + chroma_qp(q->qp, offset) + 1) >> 1;
                    int ca = clip3(0, 51, cqp + info->alpha), cb = clip3(0, 51, cqp + info->beta);
                    uint8_t *cat = dir == 0 ? chroma[comp] + edge * 2 : chroma[comp] + edge * 2 * cstride;
                    filter_edge(cat, dir == 0 ? 1 : cstride, dir == 0 ? cstride : 1, 8, bs, ca, cb, true);
                }
            }
        }
    }
}
