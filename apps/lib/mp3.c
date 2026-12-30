/* MP3 decoder (mp3.h): ISO/IEC 11172-3 Layer III and its lower sample rates of 13818-3 and
   MPEG-2.5, in floating point. The steps of each granule: scalefactors, Huffman decoding,
   requantization, stereo, reordering of short blocks, alias reduction, IMDCT with overlap,
   frequency inversion and the polyphase synthesis filter bank. */

#include "lib/mp3.h"
#include "lib/mp3_internal.h"
#include <stddef.h>

void *memcpy(void *target, const void *source, size_t count);
void *memmove(void *target, const void *source, size_t count);
void *memset(void *target, int value, size_t count);

#define PI 3.14159265358979323846
#define RESERVOIR_KEPT 511u
#define TREE_LIMIT 3200u
#define LEAF 0x8000u

/* ------------------------------------------------------------------ the tables made at start */

static uint16_t tree[2 * TREE_LIMIT]; /* two children per node: another node or LEAF | yx */
static uint16_t tree_root[32];
static uint16_t count1_root;
static unsigned tree_used = 1;
static float pow43[8207];
static float cos36[36][18];
static float cos12[12][6];
static float windows[4][36]; /* block types 0, 1 and 3 long, 2 the short window in its first 12 */
static float matrix[64][32];
static float synth_window[512];
static bool ready;

static double sine(double x)
{
    while (x > PI)
        x -= 2 * PI;
    while (x < -PI)
        x += 2 * PI;
    if (x > PI / 2)
        x = PI - x;
    else if (x < -PI / 2)
        x = -PI - x;
    double square = x * x, term = x, sum = x;
    for (int n = 1; n < 12; ++n)
    {
        term *= -square / ((2.0 * n) * (2.0 * n + 1));
        sum += term;
    }
    return sum;
}

static double cosine(double x)
{
    return sine(x + PI / 2);
}

static void tree_add(uint16_t root, uint32_t code, unsigned length, unsigned value)
{
    unsigned node = root;
    for (unsigned i = length; i-- > 0;)
    {
        unsigned bit = (code >> i) & 1u;
        uint16_t *child = &tree[2 * node + bit];
        if (!i)
        {
            *child = (uint16_t)(LEAF | value);
            return;
        }
        if (!*child || (*child & LEAF))
        {
            if (tree_used >= TREE_LIMIT)
                return;
            *child = (uint16_t)tree_used++;
        }
        node = *child;
    }
}

static void prepare(void)
{
    for (unsigned table = 0; table < 32; ++table)
    {
        unsigned first = mp3_table_codes[table][0], count = mp3_table_codes[table][1];
        if (!count)
            continue;
        if (table > 16 && first == mp3_table_codes[table - 1][0])
        {
            tree_root[table] = tree_root[table - 1]; /* 16-23 and 24-31 differ only in linbits */
            continue;
        }
        tree_root[table] = (uint16_t)tree_used++;
        for (unsigned i = 0; i < count; ++i)
        {
            uint32_t c = mp3_codes[first + i];
            tree_add(tree_root[table], c & 0x7FFFFu, c >> 27, (c >> 19) & 0xFFu);
        }
    }
    count1_root = (uint16_t)tree_used++;
    for (unsigned i = 0; i < 16; ++i)
        tree_add(count1_root, mp3_count1[i][0], mp3_count1[i][1], mp3_count1[i][2]);
    /* n^(4/3) = n * cbrt(n), the cube root by Newton's steps */
    for (unsigned n = 0; n < sizeof(pow43) / sizeof(pow43[0]); ++n)
    {
        double root = n ? 1.0 + n / 30.0 : 0.0;
        for (int step = 0; n && step < 60; ++step)
            root = (2.0 * root + n / (root * root)) / 3.0;
        pow43[n] = (float)(n * root);
    }
    for (int i = 0; i < 36; ++i)
        for (int k = 0; k < 18; ++k)
            cos36[i][k] = (float)cosine(PI / 72.0 * (2 * i + 1 + 18) * (2 * k + 1));
    for (int i = 0; i < 12; ++i)
        for (int k = 0; k < 6; ++k)
            cos12[i][k] = (float)cosine(PI / 24.0 * (2 * i + 1 + 6) * (2 * k + 1));
    for (int i = 0; i < 36; ++i)
    {
        float normal = (float)sine(PI / 36.0 * (i + 0.5));
        windows[0][i] = normal;
        windows[1][i] = i < 18 ? normal : i < 24 ? 1.0f : i < 30 ? (float)sine(PI / 12.0 * (i - 18 + 0.5)) : 0.0f;
        windows[3][i] = i < 6 ? 0.0f : i < 12 ? (float)sine(PI / 12.0 * (i - 6 + 0.5)) : i < 18 ? 1.0f : normal;
        windows[2][i] = i < 12 ? (float)sine(PI / 12.0 * (i + 0.5)) : 0.0f;
    }
    for (int i = 0; i < 64; ++i)
        for (int k = 0; k < 32; ++k)
            matrix[i][k] = (float)cosine((16 + i) * (2 * k + 1) * PI / 64.0);
    for (int i = 0; i < 512; ++i)
        synth_window[i] = (float)mp3_window[i] / 65536.0f;
    ready = true;
}

/* ------------------------------------------------------------------ frame headers */

typedef struct
{
    bool lsf;          /* MPEG-2 or 2.5: one granule, other scalefactors */
    unsigned row;      /* of the scalefactor band tables */
    unsigned rate, kbps, channels, mode, mode_ext, bytes;
    bool crc;
} header_t;

static bool header(const uint8_t *h, header_t *out)
{
    static const uint16_t kbps1[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static const uint16_t kbps2[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    static const uint32_t rates[3] = {44100, 48000, 32000};
    unsigned version = (h[1] >> 3) & 3u, layer = (h[1] >> 1) & 3u, bitrate = h[2] >> 4, rate = (h[2] >> 2) & 3u;
    if (h[0] != 0xFF || (h[1] & 0xE0u) != 0xE0u || version == 1 || layer != 1 || !bitrate || bitrate == 15 || rate == 3)
        return false;
    out->lsf = version != 3;
    out->rate = rates[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    unsigned mine = rate + (version == 3 ? 6u : version == 2 ? 3u : 0u);
    out->row = mine ? mine - 1 : 0;
    out->kbps = out->lsf ? kbps2[bitrate] : kbps1[bitrate];
    out->bytes = (out->lsf ? 72000u : 144000u) * out->kbps / out->rate + ((h[2] >> 1) & 1u);
    out->crc = !(h[1] & 1u);
    out->mode = h[3] >> 6;
    out->mode_ext = (h[3] >> 4) & 3u;
    out->channels = out->mode == 3 ? 1 : 2;
    return true;
}

static bool same_stream(const uint8_t *a, const uint8_t *b)
{
    return ((a[1] ^ b[1]) & 0xFEu) == 0 && ((a[2] ^ b[2]) & 0x0Cu) == 0;
}

uint32_t mp3_find(const uint8_t *data, uint32_t size, uint32_t from)
{
    header_t h, next;
    for (uint32_t at = from; at + 4 <= size; ++at)
    {
        if (data[at] != 0xFF || !header(data + at, &h))
            continue;
        uint32_t after = at + h.bytes;
        if (after + 4 <= size && !(header(data + after, &next) && same_stream(data + at, data + after)))
            continue;
        return at;
    }
    return size;
}

uint32_t mp3_id3_size(const uint8_t *data, uint32_t size)
{
    if (size < 10 || data[0] != 'I' || data[1] != 'D' || data[2] != '3' || ((data[6] | data[7] | data[8] | data[9]) & 0x80u))
        return 0;
    uint32_t tag = 10u + ((uint32_t)data[6] << 21 | (uint32_t)data[7] << 14 | (uint32_t)data[8] << 7 | data[9]);
    if (data[5] & 0x10u)
        tag += 10;
    return tag <= size ? tag : size;
}

uint32_t mp3_length_ms(const uint8_t *data, uint32_t size)
{
    header_t h;
    if (size < 4 || !header(data, &h))
        return 0;
    unsigned side = h.lsf ? (h.channels == 1 ? 9u : 17u) : (h.channels == 1 ? 17u : 32u);
    uint32_t at = 4u + side + (h.crc ? 2u : 0u);
    if (size >= at + 12 && ((data[at] == 'X' && data[at + 1] == 'i' && data[at + 2] == 'n' && data[at + 3] == 'g') ||
                            (data[at] == 'I' && data[at + 1] == 'n' && data[at + 2] == 'f' && data[at + 3] == 'o')) &&
        (data[at + 7] & 1u))
    {
        uint32_t frames = (uint32_t)data[at + 8] << 24 | (uint32_t)data[at + 9] << 16 | (uint32_t)data[at + 10] << 8 |
                          data[at + 11];
        return (uint32_t)((uint64_t)frames * (h.lsf ? 576u : 1152u) * 1000u / h.rate);
    }
    return (uint32_t)((uint64_t)size * 8u / h.kbps);
}

/* ------------------------------------------------------------------ bits */

typedef struct
{
    const uint8_t *data;
    uint32_t pos, end; /* in bits */
} bits_t;

static unsigned bit(bits_t *b)
{
    unsigned value = b->pos < b->end ? (b->data[b->pos >> 3] >> (7u - (b->pos & 7u))) & 1u : 0u;
    ++b->pos;
    return value;
}

static uint32_t bits(bits_t *b, unsigned count)
{
    uint32_t value = 0;
    while (count--)
        value = value << 1 | bit(b);
    return value;
}

static unsigned huffman_value(bits_t *b, unsigned node)
{
    for (unsigned depth = 0; depth < 20; ++depth)
    {
        uint16_t next = tree[2 * node + bit(b)];
        if (next & LEAF)
            return next & 0xFFu;
        if (!next)
            return 0;
        node = next;
    }
    return 0;
}

/* ------------------------------------------------------------------ side information */

typedef struct
{
    unsigned part23, big_values, global_gain, compress, block_type, table[3], sub_gain[3], region0, region1;
    bool mixed, preflag, scale, count1_b;
} granule_t;

typedef struct
{
    int16_t longs[22];
    int16_t shorts[13][3];
    uint8_t illegal_long[22];      /* intensity positions that are not ones (MPEG-2) */
    uint8_t illegal_short[13][3];
} scales_t;

static bool side_info(bits_t *b, const header_t *h, unsigned *main_begin, unsigned scfsi[2], granule_t gr[2][2])
{
    unsigned granules = h->lsf ? 1 : 2;
    if (h->lsf)
    {
        *main_begin = bits(b, 8);
        (void)bits(b, h->channels == 1 ? 1 : 2);
    }
    else
    {
        *main_begin = bits(b, 9);
        (void)bits(b, h->channels == 1 ? 5 : 3);
        for (unsigned ch = 0; ch < h->channels; ++ch)
            scfsi[ch] = bits(b, 4);
    }
    for (unsigned g = 0; g < granules; ++g)
        for (unsigned ch = 0; ch < h->channels; ++ch)
        {
            granule_t *x = &gr[g][ch];
            *x = (granule_t){0};
            x->part23 = bits(b, 12);
            x->big_values = bits(b, 9);
            if (x->big_values > 288)
                return false;
            x->global_gain = bits(b, 8);
            x->compress = bits(b, h->lsf ? 9 : 4);
            if (bit(b))
            {
                x->block_type = bits(b, 2);
                if (!x->block_type)
                    return false;
                x->mixed = bit(b);
                x->table[0] = bits(b, 5);
                x->table[1] = bits(b, 5);
                for (int i = 0; i < 3; ++i)
                    x->sub_gain[i] = bits(b, 3);
                x->region0 = x->block_type == 2 && !x->mixed ? 8 : 7;
                x->region1 = 36;
            }
            else
            {
                for (int i = 0; i < 3; ++i)
                    x->table[i] = bits(b, 5);
                x->region0 = bits(b, 4);
                x->region1 = bits(b, 3);
            }
            if (!h->lsf)
                x->preflag = bit(b);
            x->scale = bit(b);
            x->count1_b = bit(b);
        }
    return true;
}

/* The band table that walks the lines of a granule: widths of long bands, or of each window of
   short bands (three in a row), ending with 0 */
static const uint8_t *band_table(const header_t *h, const granule_t *g)
{
    if (g->block_type != 2)
        return mp3_bands_long[h->row];
    return g->mixed ? mp3_bands_mixed[h->row] : mp3_bands_short[h->row];
}

static unsigned long_bands_of(const header_t *h, const granule_t *g)
{
    if (g->block_type != 2)
        return 22;
    return g->mixed ? (h->lsf ? 6u : 8u) : 0u;
}

/* ------------------------------------------------------------------ scalefactors */

static void scalefactors_mpeg1(bits_t *b, const granule_t *g, unsigned scfsi, unsigned granule, scales_t *s)
{
    static const uint8_t lengths[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {3, 0}, {1, 1}, {1, 2}, {1, 3},
                                           {2, 1}, {2, 2}, {2, 3}, {3, 1}, {3, 2}, {3, 3}, {4, 2}, {4, 3}};
    unsigned first = lengths[g->compress][0], second = lengths[g->compress][1];
    if (g->block_type == 2)
    {
        unsigned from = 0;
        if (g->mixed)
        {
            for (unsigned sfb = 0; sfb < 8; ++sfb)
                s->longs[sfb] = (int16_t)bits(b, first);
            from = 3;
        }
        for (unsigned sfb = from; sfb < 12; ++sfb)
            for (unsigned w = 0; w < 3; ++w)
                s->shorts[sfb][w] = (int16_t)bits(b, sfb < 6 ? first : second);
        for (unsigned w = 0; w < 3; ++w)
            s->shorts[12][w] = 0;
        return;
    }
    static const uint8_t groups[5] = {0, 6, 11, 16, 21};
    for (unsigned group = 0; group < 4; ++group)
    {
        if (granule == 1 && (scfsi & (8u >> group)))
            continue; /* the first granule's ones stay */
        for (unsigned sfb = groups[group]; sfb < groups[group + 1]; ++sfb)
            s->longs[sfb] = (int16_t)bits(b, group < 2 ? first : second);
    }
    s->longs[21] = 0;
}

static bool scalefactors_lsf(bits_t *b, const header_t *h, granule_t *g, unsigned ch, scales_t *s)
{
    static const uint8_t counts[6][3][4] = {
        {{6, 5, 5, 5}, {9, 9, 9, 9}, {6, 9, 9, 9}},     {{6, 5, 7, 3}, {9, 9, 12, 6}, {6, 9, 12, 6}},
        {{11, 10, 0, 0}, {18, 18, 0, 0}, {15, 18, 0, 0}}, {{7, 7, 7, 0}, {12, 12, 12, 0}, {6, 15, 12, 0}},
        {{6, 6, 6, 3}, {12, 9, 9, 6}, {6, 12, 9, 6}},   {{8, 8, 5, 0}, {15, 12, 9, 0}, {6, 18, 9, 0}}};
    unsigned length[4] = {0}, set, c = g->compress;
    bool intensity = ch == 1 && (h->mode == 1) && (h->mode_ext & 1u);
    if (!intensity)
    {
        if (c < 400)
        {
            length[0] = (c >> 4) / 5, length[1] = (c >> 4) % 5, length[2] = (c & 15u) >> 2, length[3] = c & 3u;
            set = 0;
        }
        else if (c < 500)
        {
            c -= 400;
            length[0] = (c >> 2) / 5, length[1] = (c >> 2) % 5, length[2] = c & 3u;
            set = 1;
        }
        else
        {
            c -= 500;
            length[0] = c / 3, length[1] = c % 3;
            set = 2;
            g->preflag = true;
        }
    }
    else
    {
        c >>= 1;
        if (c < 180)
        {
            length[0] = c / 36, length[1] = (c % 36) / 6, length[2] = (c % 36) % 6;
            set = 3;
        }
        else if (c < 244)
        {
            c -= 180;
            length[0] = (c & 63u) >> 4, length[1] = (c & 15u) >> 2, length[2] = c & 3u;
            set = 4;
        }
        else
        {
            c -= 244;
            length[0] = c / 3, length[1] = c % 3;
            set = 5;
        }
    }
    unsigned kind = g->block_type == 2 ? (g->mixed ? 2 : 1) : 0;
    int16_t values[40] = {0};
    uint8_t illegal[40] = {0};
    unsigned n = 0;
    for (unsigned part = 0; part < 4; ++part)
        for (unsigned i = 0; i < counts[set][kind][part] && n < 39; ++i, ++n)
        {
            values[n] = (int16_t)(length[part] ? bits(b, length[part]) : 0);
            illegal[n] = (uint8_t)((1u << length[part]) - 1u);
        }
    unsigned longs = long_bands_of(h, g), k = 0;
    for (unsigned sfb = 0; sfb < longs && sfb < 22; ++sfb, ++k)
    {
        s->longs[sfb] = values[k];
        s->illegal_long[sfb] = illegal[k];
    }
    if (g->block_type != 2)
    {
        s->longs[21] = 0;
        s->illegal_long[21] = s->illegal_long[20];
        return true;
    }
    for (unsigned sfb = g->mixed ? 3 : 0; sfb < 12; ++sfb)
        for (unsigned w = 0; w < 3; ++w, ++k)
        {
            s->shorts[sfb][w] = values[k];
            s->illegal_short[sfb][w] = illegal[k];
        }
    for (unsigned w = 0; w < 3; ++w)
    {
        s->shorts[12][w] = 0;
        s->illegal_short[12][w] = s->illegal_short[11][w];
    }
    return true;
}

/* ------------------------------------------------------------------ Huffman data */

/* The quantized values of a granule; returns how many lines may be other than 0. */
static unsigned huffman(bits_t *b, const header_t *h, const granule_t *g, uint32_t end, int32_t *is)
{
    const uint8_t *bands = band_table(h, g);
    unsigned region1 = 0, region2 = 576;
    for (unsigned i = 0; i <= g->region0 && bands[i]; ++i)
        region1 += bands[i];
    if (g->block_type == 0)
    {
        region2 = 0;
        for (unsigned i = 0; i <= g->region0 + g->region1 + 1 && bands[i]; ++i)
            region2 += bands[i];
    }
    region1 = region1 > 576 ? 576 : region1;
    region2 = region2 > 576 ? 576 : region2;
    unsigned big = g->big_values * 2, i = 0;
    for (; i < big; i += 2)
    {
        unsigned table = g->table[i < region1 ? 0 : i < region2 ? 1 : 2];
        int x = 0, y = 0;
        if (mp3_table_codes[table][1])
        {
            unsigned value = huffman_value(b, tree_root[table]);
            x = (int)(value & 15u);
            y = (int)(value >> 4);
            unsigned linbits = mp3_linbits[table];
            if (linbits && x == 15)
                x += (int)bits(b, linbits);
            if (x && bit(b))
                x = -x;
            if (linbits && y == 15)
                y += (int)bits(b, linbits);
            if (y && bit(b))
                y = -y;
        }
        is[i] = x;
        is[i + 1] = y;
    }
    while (i + 4 <= 576 && b->pos < end)
    {
        unsigned quad = g->count1_b ? 15u - bits(b, 4) : huffman_value(b, count1_root);
        int v[4];
        for (int k = 0; k < 4; ++k)
        {
            v[k] = (quad >> (3 - k)) & 1u;
            if (v[k] && bit(b))
                v[k] = -1;
        }
        if (b->pos > end)
            break;
        for (int k = 0; k < 4; ++k)
            is[i + (unsigned)k] = v[k];
        i += 4;
    }
    for (unsigned k = i; k < 576; ++k)
        is[k] = 0;
    b->pos = end;
    return i;
}

/* 2^(quarter / 4) */
static float power2(int quarter)
{
    static const float fractions[4] = {1.0f, 1.18920712f, 1.41421356f, 1.68179283f};
    int whole = quarter >> 2;
    if (whole < -126)
        return 0.0f;
    if (whole > 127)
        whole = 127;
    union
    {
        uint32_t u;
        float f;
    } exponent = {.u = (uint32_t)(whole + 127) << 23};
    return exponent.f * fractions[quarter & 3];
}

static float requantized(int32_t value, int quarter)
{
    int32_t size = value < 0 ? -value : value;
    if (size > 8206)
        size = 8206;
    float x = pow43[size] * power2(quarter);
    return value < 0 ? -x : x;
}

static void requantize(const header_t *h, const granule_t *g, const scales_t *s, const int32_t *is, unsigned count,
                       float *xr)
{
    static const uint8_t pretab[22] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0};
    int gain = (int)g->global_gain - 210;
    unsigned shift = g->scale ? 2u : 1u, line = 0;
    unsigned longs = long_bands_of(h, g);
    const uint8_t *long_widths = mp3_bands_long[h->row];
    for (unsigned sfb = 0; sfb < longs && line < count; ++sfb)
    {
        int quarter = gain - (int)((s->longs[sfb] + (g->preflag ? pretab[sfb] : 0)) << shift);
        for (unsigned k = 0; k < long_widths[sfb] && line < 576; ++k, ++line)
            xr[line] = is[line] ? requantized(is[line], quarter) : 0.0f;
    }
    if (g->block_type == 2)
    {
        const uint8_t *short_widths = mp3_bands_short[h->row];
        for (unsigned sfb = g->mixed ? 3u : 0u; sfb < 13 && line < count; ++sfb)
        {
            unsigned width = short_widths[sfb * 3];
            for (unsigned w = 0; w < 3; ++w)
            {
                int quarter = gain - 8 * (int)g->sub_gain[w] - (int)(s->shorts[sfb][w] << shift);
                for (unsigned k = 0; k < width && line < 576; ++k, ++line)
                    xr[line] = is[line] ? requantized(is[line], quarter) : 0.0f;
            }
        }
    }
    for (; line < 576; ++line)
        xr[line] = 0.0f;
}

/* ------------------------------------------------------------------ stereo */

static void intensity_band(const header_t *h, const granule_t *g, float *left, float *right, unsigned from,
                           unsigned width, int position, bool illegal, uint8_t *done)
{
    if (illegal)
        return;
    float kl, kr;
    if (!h->lsf)
    {
        static const float ratios[7][2] = {{0.0f, 1.0f},
                                           {0.211324865f, 0.788675135f},
                                           {0.366025404f, 0.633974596f},
                                           {0.5f, 0.5f},
                                           {0.633974596f, 0.366025404f},
                                           {0.788675135f, 0.211324865f},
                                           {1.0f, 0.0f}};
        if (position < 0 || position > 6)
            return;
        kl = ratios[position][0];
        kr = ratios[position][1];
    }
    else
    {
        float io = (g->compress & 1u) ? 0.707106781f : 0.840896415f, factor = 1.0f;
        int steps = position ? (position + 1) / 2 : 0;
        for (int i = 0; i < steps; ++i)
            factor *= io;
        kl = position & 1 ? factor : 1.0f;
        kr = position & 1 ? 1.0f : factor;
    }
    for (unsigned k = from; k < from + width && k < 576; ++k)
    {
        float x = left[k];
        left[k] = x * kl;
        right[k] = x * kr;
        done[k] = 1;
    }
}

static void stereo(const header_t *h, const granule_t *g, const scales_t *right_scales, float *left, float *right)
{
    bool ms = h->mode == 1 && (h->mode_ext & 2u), is = h->mode == 1 && (h->mode_ext & 1u);
    uint8_t done[576] = {0};
    if (is)
    {
        const granule_t *r = g + 1;
        unsigned last = 576;
        while (last && right[last - 1] == 0.0f)
            --last;
        if (r->block_type != 2)
        {
            const uint8_t *widths = mp3_bands_long[h->row];
            unsigned line = 0, sfb = 0;
            for (; sfb < 22 && line + widths[sfb] <= last; ++sfb)
                line += widths[sfb];
            if (line < last)
                line += widths[sfb++]; /* the band of the last value other than 0 */
            for (; sfb < 22 && line < 576; line += widths[sfb++])
            {
                unsigned from_sfb = sfb < 21 ? sfb : 20;
                int position = right_scales->longs[from_sfb];
                bool illegal = h->lsf ? position == right_scales->illegal_long[from_sfb] : position == 7;
                intensity_band(h, r, left, right, line, widths[sfb], position, illegal, done);
            }
        }
        else
        {
            const uint8_t *widths = mp3_bands_short[h->row];
            unsigned start_sfb = r->mixed ? 3 : 0, start = r->mixed ? 36 : 0;
            for (unsigned w = 0; w < 3; ++w)
            {
                int highest = (int)start_sfb - 1;
                unsigned line = start;
                for (unsigned sfb = start_sfb; sfb < 13; ++sfb)
                {
                    unsigned width = widths[sfb * 3];
                    for (unsigned k = line + w * width; k < line + (w + 1) * width && k < 576; ++k)
                        if (right[k] != 0.0f)
                            highest = (int)sfb;
                    line += 3 * width;
                }
                line = start;
                for (unsigned sfb = start_sfb; sfb < 13; ++sfb)
                {
                    unsigned width = widths[sfb * 3];
                    if ((int)sfb > highest)
                    {
                        unsigned from_sfb = sfb < 12 ? sfb : 11;
                        int position = right_scales->shorts[from_sfb][w];
                        bool illegal = h->lsf ? position == right_scales->illegal_short[from_sfb][w] : position == 7;
                        intensity_band(h, r, left, right, line + w * width, width, position, illegal, done);
                    }
                    line += 3 * width;
                }
            }
        }
    }
    if (ms)
        for (unsigned k = 0; k < 576; ++k)
            if (!done[k])
            {
                float m = left[k], s = right[k];
                left[k] = (m + s) * 0.707106781f;
                right[k] = (m - s) * 0.707106781f;
            }
}

/* ------------------------------------------------------------------ to time */

static void reorder(const header_t *h, const granule_t *g, float *xr)
{
    if (g->block_type != 2)
        return;
    const uint8_t *widths = mp3_bands_short[h->row];
    unsigned line = g->mixed ? 36 : 0;
    float copy[576];
    for (unsigned sfb = g->mixed ? 3 : 0; sfb < 13 && line < 576; ++sfb)
    {
        unsigned width = widths[sfb * 3];
        for (unsigned w = 0; w < 3; ++w)
            for (unsigned k = 0; k < width; ++k)
                copy[3 * k + w] = xr[line + w * width + k];
        for (unsigned k = 0; k < 3 * width && line + k < 576; ++k)
            xr[line + k] = copy[k];
        line += 3 * width;
    }
}

static void antialias(const granule_t *g, float *xr)
{
    static const float cs[8] = {0.857492926f, 0.881741997f, 0.949628649f, 0.983314592f,
                                0.995517816f, 0.999160558f, 0.999899195f, 0.999993155f};
    static const float ca[8] = {-0.514495755f, -0.471731969f, -0.313377454f, -0.181913200f,
                                -0.094574193f, -0.040965583f, -0.014198569f, -0.003699975f};
    unsigned bands = g->block_type == 2 ? (g->mixed ? 2u : 0u) : 32u;
    for (unsigned sb = 1; sb < bands; ++sb)
        for (unsigned i = 0; i < 8; ++i)
        {
            float up = xr[18 * sb - 1 - i], down = xr[18 * sb + i];
            xr[18 * sb - 1 - i] = up * cs[i] - down * ca[i];
            xr[18 * sb + i] = down * cs[i] + up * ca[i];
        }
}

/* The IMDCT of each subband with its overlap; times[t][sb] gets the 18 samples */
static void imdct(const granule_t *g, const float *xr, float overlap[32][18], float times[18][32])
{
    for (unsigned sb = 0; sb < 32; ++sb)
    {
        const float *in = xr + 18 * sb;
        float out[36] = {0};
        bool silent = true;
        for (unsigned k = 0; k < 18 && silent; ++k)
            silent = in[k] == 0.0f;
        bool short_block = g->block_type == 2 && !(g->mixed && sb < 2);
        if (silent)
        {
        }
        else if (short_block)
        {
            for (unsigned w = 0; w < 3; ++w)
                for (unsigned i = 0; i < 12; ++i)
                {
                    float sum = 0.0f;
                    for (unsigned k = 0; k < 6; ++k)
                        sum += in[3 * k + w] * cos12[i][k];
                    out[6 + 6 * w + i] += sum * windows[2][i];
                }
        }
        else
        {
            const float *window = windows[g->block_type == 2 ? 0 : g->block_type];
            for (unsigned i = 0; i < 36; ++i)
            {
                float sum = 0.0f;
                for (unsigned k = 0; k < 18; ++k)
                    sum += in[k] * cos36[i][k];
                out[i] = sum * window[i];
            }
        }
        for (unsigned i = 0; i < 18; ++i)
        {
            float value = out[i] + overlap[sb][i];
            overlap[sb][i] = out[18 + i];
            /* frequency inversion */
            times[i][sb] = (sb & 1u) && (i & 1u) ? -value : value;
        }
    }
}

static int16_t sample(float value)
{
    float scaled = value * 32768.0f;
    if (scaled >= 32767.0f)
        return 32767;
    if (scaled <= -32768.0f)
        return -32768;
    return (int16_t)(scaled < 0 ? scaled - 0.5f : scaled + 0.5f);
}

static void synthesize(mp3_t *d, float times[2][18][32], unsigned channels, int16_t *pcm)
{
    for (unsigned t = 0; t < 18; ++t)
    {
        d->synth_at = (d->synth_at - 64u) & 1023u;
        for (unsigned ch = 0; ch < channels; ++ch)
        {
            float *v = d->synth[ch];
            const float *s = times[ch][t];
            for (unsigned i = 0; i < 64; ++i)
            {
                float sum = 0.0f;
                for (unsigned k = 0; k < 32; ++k)
                    sum += matrix[i][k] * s[k];
                v[(d->synth_at + i) & 1023u] = sum;
            }
            for (unsigned j = 0; j < 32; ++j)
            {
                float sum = 0.0f;
                for (unsigned i = 0; i < 8; ++i)
                {
                    sum += synth_window[i * 64 + j] * v[(d->synth_at + i * 128 + j) & 1023u];
                    sum += synth_window[i * 64 + 32 + j] * v[(d->synth_at + i * 128 + 96 + j) & 1023u];
                }
                pcm[(t * 32 + j) * channels + ch] = sample(sum);
            }
        }
    }
}

/* ------------------------------------------------------------------ frames */

void mp3_init(mp3_t *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    if (!ready)
        prepare();
}

mp3_frame_t mp3_decode(mp3_t *d, const uint8_t *data, uint32_t size, int16_t *pcm)
{
    mp3_frame_t frame = {0};
    if (!ready)
        prepare();
    uint32_t at = mp3_find(data, size, 0);
    header_t h;
    if (at >= size || !header(data + at, &h))
        return frame;
    if (at + h.bytes > size)
    {
        frame.used = at;
        return frame;
    }
    frame.used = at + h.bytes;
    frame.rate = h.rate;
    frame.channels = h.channels;
    frame.kbps = h.kbps;
    unsigned granules = h.lsf ? 1 : 2;
    frame.samples = granules * 576;
    memset(pcm, 0, frame.samples * h.channels * sizeof(int16_t));

    const uint8_t *frame_data = data + at;
    unsigned side_bytes = h.lsf ? (h.channels == 1 ? 9u : 17u) : (h.channels == 1 ? 17u : 32u);
    unsigned head = 4u + (h.crc ? 2u : 0u);
    if (head + side_bytes > h.bytes)
        return frame;
    const uint8_t *tag = frame_data + head + side_bytes;
    if (head + side_bytes + 4 <= h.bytes && ((tag[0] == 'X' && tag[1] == 'i' && tag[2] == 'n' && tag[3] == 'g') ||
                                             (tag[0] == 'I' && tag[1] == 'n' && tag[2] == 'f' && tag[3] == 'o')))
    {
        frame.samples = 0; /* the Xing or Info frame of an encoder carries no sound */
        return frame;
    }
    bits_t b = {frame_data + head, 0, side_bytes * 8u};
    unsigned main_begin = 0, scfsi[2] = {0};
    granule_t gr[2][2];
    bool usable = side_info(&b, &h, &main_begin, scfsi, gr);
    /* The main data of this frame goes after the reservoir's */
    unsigned length = h.bytes - head - side_bytes, before = d->reserved;
    if (length > sizeof(d->reservoir) - before)
        length = (unsigned)(sizeof(d->reservoir) - before);
    memcpy(d->reservoir + before, frame_data + head + side_bytes, length);
    unsigned total = before + length;
    if (usable && main_begin <= before)
    {
        bits_t m = {d->reservoir, (before - main_begin) * 8u, total * 8u};
        static scales_t scales[2];
        static int32_t is[576];
        static float xr[2][576];
        static float times[2][18][32];
        for (unsigned g = 0; g < granules; ++g)
        {
            for (unsigned ch = 0; ch < h.channels; ++ch)
            {
                granule_t *x = &gr[g][ch];
                uint32_t end = m.pos + x->part23;
                if (end > m.end)
                {
                    usable = false;
                    break;
                }
                if (h.lsf)
                    (void)scalefactors_lsf(&m, &h, x, ch, &scales[ch]);
                else
                    scalefactors_mpeg1(&m, x, scfsi[ch], g, &scales[ch]);
                unsigned count = huffman(&m, &h, x, end, is);
                requantize(&h, x, &scales[ch], is, count, xr[ch]);
            }
            if (!usable)
                break;
            if (h.channels == 2)
                stereo(&h, gr[g], &scales[1], xr[0], xr[1]);
            for (unsigned ch = 0; ch < h.channels; ++ch)
            {
                reorder(&h, &gr[g][ch], xr[ch]);
                antialias(&gr[g][ch], xr[ch]);
                imdct(&gr[g][ch], xr[ch], d->overlap[ch], times[ch]);
            }
            synthesize(d, times, h.channels, pcm + g * 576 * h.channels);
        }
    }
    /* keep the end of the main data for the frames that follow */
    unsigned kept = total < RESERVOIR_KEPT ? total : RESERVOIR_KEPT;
    memmove(d->reservoir, d->reservoir + total - kept, kept);
    d->reserved = kept;
    return frame;
}
