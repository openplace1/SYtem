/* AAC-LC decoder in fixed point (aac.h). Spectral values are kept in Q4: one unit of the
   16-bit PCM that comes out of the filter bank is 16 of them. */

#include "lib/aac_internal.h"
#include "lib/heap.h"

enum
{
    ONLY_LONG,
    LONG_START,
    EIGHT_SHORT,
    LONG_STOP
};

enum
{
    ZERO_HCB = 0,
    ESC_HCB = 11,
    NOISE_HCB = 13,
    INTENSITY_HCB2 = 14,
    INTENSITY_HCB = 15
};

#define BAND_LIMIT 52
/* Any int32 goes through the IMDCT: its rotations keep the size of the complex values and
   its FFT halves them at each step; sums of windowed values saturate. */
#define Q4_LIMIT 0x7FFFFFFF

typedef struct
{
    const uint8_t *data;
    uint32_t size, at; /* at counts bits */
    bool over;
} bits_t;

typedef struct
{
    uint8_t length, order;
    bool down;
    int32_t lpc[13]; /* Q20, lpc[0] unused */
} tns_filter_t;

typedef struct
{
    uint8_t sequence, shape, max_sfb, groups, windows;
    uint8_t group_len[8];
    uint8_t band_count; /* bands of the window size */
    const uint16_t *offsets;
    uint8_t global_gain;
    uint8_t cb[8][BAND_LIMIT];
    int16_t sf[8][BAND_LIMIT];
    bool tns;
    uint8_t filters[8];
    tns_filter_t filter[8][4];
    int32_t spec[1024];
} ics_t;

typedef struct
{
    int32_t overlap[1024];
    uint8_t last_shape;
} channel_t;

struct aac
{
    uint32_t rate;
    uint8_t rate_index, channels;
    bool configured;
    uint32_t seed;
    uint8_t ms_present;
    uint8_t ms_used[8][BAND_LIMIT];
    ics_t ics[2];
    channel_t channel[2];
    int32_t window[2048];
    int32_t time[2048];
    int32_t z[1024]; /* complex values of the FFT */
};

static const uint32_t rates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                   22050, 16000, 12000, 11025, 8000, 7350};
static const uint8_t tns_bands_long[13] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39, 39};
static const uint8_t tns_bands_short[13] = {9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14, 14};
/* 2^(r/4) in Q30 */
static const uint32_t quarter[4] = {1073741824u, 1276901417u, 1518500250u, 1805811301u};

/* Decoding trees of the Huffman books, built once: a child is another node, or a symbol as
   -1 - symbol; 0 is no child. */
#define NODE_LIMIT 1400
static int16_t tree[NODE_LIMIT][2];
static uint16_t root[12];
/* |x|^(4/3) in Q13 */
static uint32_t power43[8192];
static bool tables_ready;

static bool build_tables(void)
{
    uint32_t nodes = 0;
    for (unsigned book = 0; book < 12; ++book)
    {
        root[book] = (uint16_t)nodes++;
        tree[root[book]][0] = tree[root[book]][1] = 0;
        for (unsigned s = aac_huffman_start[book]; s < aac_huffman_start[book + 1]; ++s)
        {
            uint32_t code = aac_huffman_codes[s];
            unsigned length = aac_huffman_lengths[s], node = root[book];
            for (unsigned i = 0; i < length; ++i)
            {
                unsigned bit = code >> (length - 1 - i) & 1;
                if (i + 1 == length)
                {
                    if (tree[node][bit])
                        return false;
                    tree[node][bit] = (int16_t)(-1 - (int32_t)(s - aac_huffman_start[book]));
                    break;
                }
                if (tree[node][bit] < 0)
                    return false;
                if (!tree[node][bit])
                {
                    if (nodes >= NODE_LIMIT)
                        return false;
                    tree[nodes][0] = tree[nodes][1] = 0;
                    tree[node][bit] = (int16_t)nodes++;
                }
                node = (unsigned)tree[node][bit];
            }
        }
    }
    /* The cube root of x * 2^39 bit by bit, times x */
    for (uint32_t x = 0; x < 8192; ++x)
    {
        uint64_t v = (uint64_t)x << 39;
        uint32_t r = 0;
        for (int bit = 17; bit >= 0; --bit)
        {
            uint64_t t = r | 1u << bit;
            if (t * t * t <= v)
                r = (uint32_t)t;
        }
        power43[x] = x * r;
    }
    return true;
}

static inline unsigned get_bit(bits_t *b)
{
    if (b->at >= b->size * 8u)
    {
        b->over = true;
        return 0;
    }
    unsigned v = b->data[b->at >> 3] >> (7 - (b->at & 7)) & 1;
    b->at++;
    return v;
}

static uint32_t get(bits_t *b, unsigned n)
{
    uint32_t v = 0;
    while (n--)
        v = v << 1 | get_bit(b);
    return v;
}

static unsigned huffman(bits_t *b, unsigned book)
{
    int32_t node = root[book];
    for (;;)
    {
        node = tree[node][get_bit(b)];
        if (node < 0)
            return (unsigned)(-1 - node);
        if (!node || b->over)
        {
            b->over = true;
            return 0;
        }
    }
}

static int32_t saturate(int64_t v, int32_t limit)
{
    return v > limit ? limit : v < -limit ? -limit : (int32_t)v;
}

/* value * 2^(e/4), with value in Q(30 + extra) and the result in Q4 */
static int32_t scale(int64_t value, int32_t e, int32_t shift_base)
{
    int32_t q = e >> 2;
    int64_t p = value * (int64_t)quarter[e & 3];
    int32_t shift = shift_base - q;
    if (shift >= 63)
        return 0;
    if (shift <= 0)
        return p > 0 ? Q4_LIMIT : p < 0 ? -Q4_LIMIT : 0;
    return saturate((p + ((int64_t)1 << (shift - 1))) >> shift, Q4_LIMIT);
}

aac_t *aac_open(void)
{
    if (!tables_ready)
    {
        if (!build_tables())
            return 0;
        tables_ready = true;
    }
    aac_t *a = heap_alloc(sizeof(aac_t));
    if (!a)
        return 0;
    uint8_t *p = (uint8_t *)a;
    for (uint32_t i = 0; i < sizeof(aac_t); ++i)
        p[i] = 0;
    a->seed = 0x1F2E3D4Cu;
    return a;
}

void aac_close(aac_t *a)
{
    heap_free(a);
}

uint32_t aac_rate(const aac_t *a)
{
    return a->configured ? a->rate : 0;
}

uint32_t aac_channels(const aac_t *a)
{
    return a->configured ? a->channels : 0;
}

void aac_reset(aac_t *a)
{
    for (unsigned c = 0; c < 2; ++c)
    {
        for (unsigned i = 0; i < 1024; ++i)
            a->channel[c].overlap[i] = 0;
        a->channel[c].last_shape = 0;
    }
}

static unsigned rate_index(uint32_t rate)
{
    /* The table of the nearest rate (ISO/IEC 14496-3 4.5.1.2.1) */
    static const uint32_t below[12] = {92017, 75132, 55426, 46009, 37566, 27713,
                                       23004, 18783, 13856, 11502, 9391, 0};
    unsigned i = 0;
    while (i < 12 && rate < below[i])
        ++i;
    return i;
}

int32_t aac_config(aac_t *a, const uint8_t *config, uint32_t size)
{
    bits_t b = {config, size, 0, false};
    a->configured = false;
    uint32_t type = get(&b, 5);
    if (type == 31)
        type = 32 + get(&b, 6);
    uint32_t index = get(&b, 4), rate;
    if (index == 15)
    {
        rate = get(&b, 24);
        index = rate_index(rate);
    }
    else if (index < 13)
        rate = rates[index];
    else
        return AAC_DAMAGED;
    uint32_t channels = get(&b, 4);
    if (type == 5 || type == 29)
    {
        /* HE-AAC: the core is AAC-LC at the rate above */
        if (get(&b, 4) == 15)
            get(&b, 24);
        type = get(&b, 5);
    }
    if (type != 2)
        return AAC_UNSUPPORTED;
    if (get(&b, 1)) /* 960 samples a frame */
        return AAC_UNSUPPORTED;
    if (get(&b, 1)) /* dependsOnCoreCoder */
        get(&b, 14);
    get(&b, 1);
    if (b.over)
        return AAC_DAMAGED;
    if (channels != 1 && channels != 2)
        return AAC_UNSUPPORTED;
    a->rate = rate;
    a->rate_index = (uint8_t)index;
    a->channels = (uint8_t)channels;
    a->configured = true;
    aac_reset(a);
    return AAC_OK;
}

static int32_t read_ics_info(aac_t *a, bits_t *b, ics_t *s)
{
    get(b, 1);
    s->sequence = (uint8_t)get(b, 2);
    s->shape = (uint8_t)get(b, 1);
    const aac_bands_t *bands = &aac_bands[a->rate_index][s->sequence == EIGHT_SHORT];
    s->band_count = (uint8_t)bands->count;
    s->offsets = &aac_band_offsets[bands->first];
    if (s->sequence == EIGHT_SHORT)
    {
        s->max_sfb = (uint8_t)get(b, 4);
        uint32_t grouping = get(b, 7);
        s->windows = 8;
        s->groups = 1;
        s->group_len[0] = 1;
        for (int i = 6; i >= 0; --i)
            if (grouping >> i & 1)
                s->group_len[s->groups - 1]++;
            else
                s->group_len[s->groups++] = 1;
    }
    else
    {
        s->max_sfb = (uint8_t)get(b, 6);
        s->windows = s->groups = 1;
        s->group_len[0] = 1;
        if (get(b, 1)) /* prediction belongs to AAC Main */
            return AAC_UNSUPPORTED;
    }
    return s->max_sfb > s->band_count ? AAC_DAMAGED : AAC_OK;
}

static int32_t read_sections(bits_t *b, ics_t *s)
{
    unsigned bits = s->sequence == EIGHT_SHORT ? 3 : 5, escape = (1u << bits) - 1;
    for (unsigned g = 0; g < s->groups; ++g)
    {
        unsigned k = 0;
        while (k < s->max_sfb)
        {
            unsigned cb = get(b, 4), length = 0, add;
            if (cb == 12)
                return AAC_DAMAGED;
            do
            {
                add = get(b, bits);
                length += add;
            } while (add == escape && !b->over);
            if (b->over || k + length > s->max_sfb)
                return AAC_DAMAGED;
            for (unsigned i = 0; i < length; ++i)
                s->cb[g][k++] = (uint8_t)cb;
        }
        for (; k < BAND_LIMIT; ++k)
            s->cb[g][k] = ZERO_HCB;
    }
    return AAC_OK;
}

static int32_t read_scalefactors(bits_t *b, ics_t *s)
{
    int32_t sf = s->global_gain, position = 0, noise = (int32_t)s->global_gain - 90;
    bool first_noise = true;
    for (unsigned g = 0; g < s->groups; ++g)
        for (unsigned k = 0; k < s->max_sfb; ++k)
        {
            unsigned cb = s->cb[g][k];
            if (cb == ZERO_HCB)
                s->sf[g][k] = 0;
            else if (cb == INTENSITY_HCB || cb == INTENSITY_HCB2)
            {
                position += (int32_t)huffman(b, 0) - 60;
                s->sf[g][k] = (int16_t)position;
            }
            else if (cb == NOISE_HCB)
            {
                if (first_noise)
                    noise += (int32_t)get(b, 9) - 256;
                else
                    noise += (int32_t)huffman(b, 0) - 60;
                first_noise = false;
                if (noise < -100 || noise > 155)
                    return AAC_DAMAGED;
                s->sf[g][k] = (int16_t)noise;
            }
            else
            {
                sf += (int32_t)huffman(b, 0) - 60;
                if (sf < 0 || sf > 255)
                    return AAC_DAMAGED;
                s->sf[g][k] = (int16_t)sf;
            }
        }
    return b->over ? AAC_DAMAGED : AAC_OK;
}

static int32_t read_tns(bits_t *b, ics_t *s)
{
    bool is_short = s->sequence == EIGHT_SHORT;
    for (unsigned w = 0; w < s->windows; ++w)
    {
        s->filters[w] = (uint8_t)get(b, is_short ? 1 : 2);
        if (!s->filters[w])
            continue;
        unsigned resolution = get(b, 1);
        for (unsigned f = 0; f < s->filters[w]; ++f)
        {
            tns_filter_t *t = &s->filter[w][f];
            t->length = (uint8_t)get(b, is_short ? 4 : 6);
            t->order = (uint8_t)get(b, is_short ? 3 : 5);
            if (t->order > (is_short ? 7 : 12))
                return AAC_DAMAGED;
            if (!t->order)
                continue;
            t->down = get(b, 1);
            unsigned bits = 3 + resolution - get(b, 1);
            int32_t k[12];
            for (unsigned i = 0; i < t->order; ++i)
            {
                int32_t v = (int32_t)get(b, bits);
                if (v >> (bits - 1))
                    v -= 1 << bits;
                k[i] = aac_tns_sin[resolution ? 16 + v : 4 + v];
            }
            /* Reflection coefficients to the direct form (ISO/IEC 14496-3 4.6.9.3) */
            int32_t *lpc = t->lpc, tmp[13];
            for (unsigned m = 1; m <= t->order; ++m)
            {
                for (unsigned i = 1; i < m; ++i)
                    tmp[i] = lpc[i] + (int32_t)(((int64_t)k[m - 1] * lpc[m - i] + (1 << 30)) >> 31);
                for (unsigned i = 1; i < m; ++i)
                    lpc[i] = tmp[i];
                lpc[m] = (k[m - 1] + (1 << 10)) >> 11;
            }
        }
    }
    return AAC_OK;
}

static int32_t read_spectrum(bits_t *b, ics_t *s)
{
    int32_t *spec = s->spec;
    for (unsigned i = 0; i < 1024; ++i)
        spec[i] = 0;
    unsigned window = 0;
    for (unsigned g = 0; g < s->groups; ++g)
    {
        for (unsigned k = 0; k < s->max_sfb; ++k)
        {
            unsigned cb = s->cb[g][k];
            if (cb == ZERO_HCB || cb >= NOISE_HCB)
                continue;
            bool four = cb < 5, sign = cb != 1 && cb != 2 && cb != 5 && cb != 6;
            for (unsigned w = 0; w < s->group_len[g]; ++w)
            {
                int32_t *out = spec + (window + w) * 128;
                for (unsigned i = s->offsets[k]; i < s->offsets[k + 1]; i += four ? 4 : 2)
                {
                    unsigned symbol = huffman(b, cb);
                    int32_t v[4];
                    unsigned n = four ? 4 : 2;
                    if (cb <= 2)
                    {
                        v[0] = (int32_t)(symbol / 27) - 1;
                        v[1] = (int32_t)(symbol / 9 % 3) - 1;
                        v[2] = (int32_t)(symbol / 3 % 3) - 1;
                        v[3] = (int32_t)(symbol % 3) - 1;
                    }
                    else if (cb <= 4)
                    {
                        v[0] = (int32_t)(symbol / 27);
                        v[1] = (int32_t)(symbol / 9 % 3);
                        v[2] = (int32_t)(symbol / 3 % 3);
                        v[3] = (int32_t)(symbol % 3);
                    }
                    else
                    {
                        static const uint8_t modulo[12] = {0, 0, 0, 0, 0, 9, 9, 8, 8, 13, 13, 17};
                        unsigned m = modulo[cb];
                        v[0] = (int32_t)(symbol / m);
                        v[1] = (int32_t)(symbol % m);
                        if (cb <= 6)
                            v[0] -= 4, v[1] -= 4;
                    }
                    if (sign)
                        for (unsigned j = 0; j < n; ++j)
                            if (v[j] && get_bit(b))
                                v[j] = -v[j];
                    if (cb == ESC_HCB)
                        for (unsigned j = 0; j < 2; ++j)
                        {
                            int32_t m = v[j] < 0 ? -v[j] : v[j];
                            if (m != 16)
                                continue;
                            unsigned ones = 0;
                            while (get_bit(b) && !b->over)
                                if (++ones > 8)
                                    return AAC_DAMAGED;
                            m = (int32_t)((1u << (ones + 4)) + get(b, ones + 4));
                            v[j] = v[j] < 0 ? -m : m;
                        }
                    for (unsigned j = 0; j < n; ++j)
                        out[i + j] = v[j];
                }
                if (b->over)
                    return AAC_DAMAGED;
            }
        }
        window += s->group_len[g];
    }
    return AAC_OK;
}

static uint32_t isqrt(uint64_t v)
{
    uint32_t r = 0;
    for (int bit = 31; bit >= 0; --bit)
    {
        uint64_t t = r | 1u << bit;
        if (t * t <= v)
            r = (uint32_t)t;
    }
    return r;
}

/* Quantized values to Q4 with the scalefactors, and noise in noise bands */
static void dequantize(aac_t *a, ics_t *s)
{
    unsigned window = 0;
    for (unsigned g = 0; g < s->groups; ++g)
    {
        for (unsigned k = 0; k < s->max_sfb; ++k)
        {
            unsigned cb = s->cb[g][k];
            if (cb == ZERO_HCB || cb >= INTENSITY_HCB2)
                continue;
            unsigned start = s->offsets[k], end = s->offsets[k + 1];
            for (unsigned w = 0; w < s->group_len[g]; ++w)
            {
                int32_t *x = s->spec + (window + w) * 128;
                if (cb == NOISE_HCB)
                {
                    uint64_t energy = 0;
                    for (unsigned i = start; i < end; ++i)
                    {
                        a->seed = a->seed * 1664525u + 1013904223u;
                        x[i] = (int32_t)a->seed >> 18;
                        energy += (uint64_t)((int64_t)x[i] * x[i]);
                    }
                    uint32_t root_energy = isqrt(energy);
                    uint32_t inverse = root_energy ? (1u << 30) / root_energy : 0;
                    for (unsigned i = start; i < end; ++i)
                        x[i] = scale((int64_t)x[i] * inverse, s->sf[g][k], 56);
                    continue;
                }
                int32_t e = s->sf[g][k] - 100;
                for (unsigned i = start; i < end; ++i)
                {
                    int32_t q = x[i];
                    if (!q)
                        continue;
                    uint32_t m = (uint32_t)(q < 0 ? -q : q);
                    int32_t v = scale(power43[m > 8191 ? 8191 : m], e, 39);
                    x[i] = q < 0 ? -v : v;
                }
            }
        }
        window += s->group_len[g];
    }
}

static int32_t read_ics(aac_t *a, bits_t *b, ics_t *s, bool common)
{
    s->global_gain = (uint8_t)get(b, 8);
    int32_t error;
    if (!common && (error = read_ics_info(a, b, s)) != AAC_OK)
        return error;
    if ((error = read_sections(b, s)) != AAC_OK || (error = read_scalefactors(b, s)) != AAC_OK)
        return error;
    uint32_t pulse_count = 0, pulse_at[4], pulse_amp[4];
    if (get(b, 1))
    {
        if (s->sequence == EIGHT_SHORT)
            return AAC_DAMAGED;
        pulse_count = get(b, 2) + 1;
        uint32_t start = get(b, 6);
        if (start >= s->band_count)
            return AAC_DAMAGED;
        uint32_t at = s->offsets[start];
        for (unsigned i = 0; i < pulse_count; ++i)
        {
            at += get(b, 5);
            pulse_at[i] = at;
            pulse_amp[i] = get(b, 4);
            if (at >= 1024)
                return AAC_DAMAGED;
        }
    }
    s->tns = get(b, 1);
    if (s->tns && (error = read_tns(b, s)) != AAC_OK)
        return error;
    if (get(b, 1)) /* gain control belongs to AAC SSR */
        return AAC_UNSUPPORTED;
    if ((error = read_spectrum(b, s)) != AAC_OK)
        return error;
    for (unsigned i = 0; i < pulse_count; ++i)
    {
        int32_t *x = &s->spec[pulse_at[i]];
        *x += *x > 0 ? (int32_t)pulse_amp[i] : -(int32_t)pulse_amp[i];
    }
    dequantize(a, s);
    return b->over ? AAC_DAMAGED : AAC_OK;
}

static void apply_tns(aac_t *a, ics_t *s)
{
    if (!s->tns)
        return;
    bool is_short = s->sequence == EIGHT_SHORT;
    unsigned most = is_short ? tns_bands_short[a->rate_index] : tns_bands_long[a->rate_index];
    if (most > s->max_sfb)
        most = s->max_sfb;
    for (unsigned w = 0; w < s->windows; ++w)
    {
        int32_t *x = s->spec + w * 128, bottom = s->band_count;
        for (unsigned f = 0; f < s->filters[w]; ++f)
        {
            const tns_filter_t *t = &s->filter[w][f];
            int32_t top = bottom;
            bottom = top - t->length < 0 ? 0 : top - t->length;
            if (!t->order)
                continue;
            int32_t start = s->offsets[(unsigned)bottom < most ? (unsigned)bottom : most];
            int32_t end = s->offsets[(unsigned)top < most ? (unsigned)top : most];
            int32_t size = end - start, inc = 1;
            if (size <= 0)
                continue;
            if (t->down)
            {
                inc = -1;
                start = end - 1;
            }
            for (int32_t m = 0, at = start; m < size; ++m, at += inc)
            {
                int64_t sum = (int64_t)x[at] * (1 << 20);
                for (int32_t i = 1; i <= m && i <= t->order; ++i)
                    sum -= (int64_t)t->lpc[i] * x[at - i * inc];
                x[at] = saturate((sum + (1 << 19)) >> 20, Q4_LIMIT);
            }
        }
    }
}

/* The IMDCT of n / 2 values (ISO/IEC 14496-3 4.6.11.3.1, with its 2 / N) through a complex
   FFT of n / 4 points that halves the values at each step. */
static void imdct(aac_t *a, const int32_t *in, int32_t *out, unsigned n)
{
    unsigned n2 = n / 2, n4 = n / 4, n8 = n / 8, bits = n == 2048 ? 9 : 6;
    const int32_t *rot = n == 2048 ? aac_rotate_long : aac_rotate_short;
    int32_t *z = a->z;
    for (unsigned k = 0; k < n4; ++k)
    {
        int64_t re = in[n2 - 1 - 2 * k], im = in[2 * k], c = rot[2 * k], s = rot[2 * k + 1];
        unsigned j = 0;
        for (unsigned i = 0; i < bits; ++i)
            j |= (k >> i & 1) << (bits - 1 - i);
        z[2 * j] = (int32_t)((re * c - im * s + ((int64_t)1 << 31)) >> 32);
        z[2 * j + 1] = (int32_t)((re * s + im * c + ((int64_t)1 << 31)) >> 32);
    }
    for (unsigned length = 2; length <= n4; length <<= 1)
    {
        unsigned half = length / 2, stride = 512 / length;
        for (unsigned i = 0; i < n4; i += length)
            for (unsigned k = 0; k < half; ++k)
            {
                int32_t *p = z + 2 * (i + k), *q = z + 2 * (i + k + half);
                int64_t wr = aac_turn[2 * k * stride], wi = aac_turn[2 * k * stride + 1];
                int64_t tr = ((int64_t)q[0] * wr - (int64_t)q[1] * wi) >> 31;
                int64_t ti = ((int64_t)q[0] * wi + (int64_t)q[1] * wr) >> 31;
                int64_t pr = p[0], pi = p[1];
                p[0] = (int32_t)((pr + tr + 1) >> 1);
                p[1] = (int32_t)((pi + ti + 1) >> 1);
                q[0] = (int32_t)((pr - tr + 1) >> 1);
                q[1] = (int32_t)((pi - ti + 1) >> 1);
            }
    }
    for (unsigned k = 0; k < n8; ++k)
    {
        unsigned u = n8 - k - 1, v = n8 + k;
        int64_t ar = z[2 * u], ai = z[2 * u + 1], br = z[2 * v], bi = z[2 * v + 1];
        int64_t cu = rot[2 * u], su = rot[2 * u + 1], cv = rot[2 * v], sv = rot[2 * v + 1];
        int32_t r0 = (int32_t)((ai * su - ar * cu) >> 31), i1 = (int32_t)((ai * cu + ar * su) >> 31);
        int32_t r1 = (int32_t)((bi * sv - br * cv) >> 31), i0 = (int32_t)((bi * cv + br * sv) >> 31);
        z[2 * u] = r0;
        z[2 * u + 1] = i0;
        z[2 * v] = r1;
        z[2 * v + 1] = i1;
    }
    for (unsigned j = 0; j < n2; ++j)
        out[n4 + j] = -z[j];
    for (unsigned k = 0; k < n4; ++k)
    {
        out[k] = -out[n2 - k - 1];
        out[n - k - 1] = out[n2 + k];
    }
}

static inline int32_t windowed(int32_t v, int32_t w)
{
    return (int32_t)(((int64_t)v * w + (1 << 30)) >> 31);
}

/* The filter bank of a channel: 1024 samples of Q4 into time */
static void filter_bank(aac_t *a, ics_t *s, channel_t *c)
{
    const int32_t *long_left = c->last_shape ? aac_kbd_long : aac_sine_long;
    const int32_t *long_right = s->shape ? aac_kbd_long : aac_sine_long;
    const int32_t *short_left = c->last_shape ? aac_kbd_short : aac_sine_short;
    const int32_t *short_right = s->shape ? aac_kbd_short : aac_sine_short;
    int32_t *w = a->window;
    if (s->sequence == EIGHT_SHORT)
    {
        for (unsigned i = 0; i < 2048; ++i)
            w[i] = 0;
        for (unsigned k = 0; k < 8; ++k)
        {
            int32_t t[256];
            imdct(a, s->spec + k * 128, t, 256);
            const int32_t *left = k ? short_right : short_left;
            int32_t *o = w + 448 + k * 128;
            for (unsigned i = 0; i < 128; ++i)
            {
                o[i] = saturate((int64_t)o[i] + windowed(t[i], left[i]), Q4_LIMIT);
                o[128 + i] = saturate((int64_t)o[128 + i] + windowed(t[128 + i], short_right[127 - i]), Q4_LIMIT);
            }
        }
    }
    else
    {
        imdct(a, s->spec, w, 2048);
        if (s->sequence == LONG_STOP)
        {
            for (unsigned i = 0; i < 448; ++i)
                w[i] = 0;
            for (unsigned i = 0; i < 128; ++i)
                w[448 + i] = windowed(w[448 + i], short_left[i]);
        }
        else
            for (unsigned i = 0; i < 1024; ++i)
                w[i] = windowed(w[i], long_left[i]);
        if (s->sequence == LONG_START)
        {
            for (unsigned i = 0; i < 128; ++i)
                w[1472 + i] = windowed(w[1472 + i], short_right[127 - i]);
            for (unsigned i = 1600; i < 2048; ++i)
                w[i] = 0;
        }
        else
            for (unsigned i = 0; i < 1024; ++i)
                w[1024 + i] = windowed(w[1024 + i], long_right[1023 - i]);
    }
    for (unsigned i = 0; i < 1024; ++i)
    {
        a->time[i] = saturate((int64_t)w[i] + c->overlap[i], Q4_LIMIT);
        c->overlap[i] = w[1024 + i];
    }
    c->last_shape = s->shape;
}

static void stereo(aac_t *a)
{
    ics_t *l = &a->ics[0], *r = &a->ics[1];
    unsigned window = 0;
    for (unsigned g = 0; g < l->groups; ++g)
    {
        for (unsigned k = 0; k < l->max_sfb; ++k)
        {
            unsigned lcb = l->cb[g][k], rcb = r->cb[g][k];
            bool ms = a->ms_used[g][k];
            for (unsigned w = 0; w < l->group_len[g]; ++w)
            {
                int32_t *x = l->spec + (window + w) * 128, *y = r->spec + (window + w) * 128;
                if (rcb == INTENSITY_HCB || rcb == INTENSITY_HCB2)
                {
                    bool negative = (rcb == INTENSITY_HCB2) != (a->ms_present && ms);
                    for (unsigned i = l->offsets[k]; i < l->offsets[k + 1]; ++i)
                    {
                        int32_t v = scale(x[i], -r->sf[g][k], 30);
                        y[i] = negative ? -v : v;
                    }
                }
                else if (ms && lcb < NOISE_HCB && rcb < NOISE_HCB)
                    for (unsigned i = l->offsets[k]; i < l->offsets[k + 1]; ++i)
                    {
                        int32_t m = x[i], d = y[i];
                        x[i] = saturate((int64_t)m + d, Q4_LIMIT);
                        y[i] = saturate((int64_t)m - d, Q4_LIMIT);
                    }
            }
        }
        window += l->group_len[g];
    }
}

static void output(aac_t *a, int16_t *pcm, unsigned channel)
{
    for (unsigned i = 0; i < 1024; ++i)
    {
        int32_t v = (int32_t)(((int64_t)a->time[i] + 8) >> 4);
        pcm[i * a->channels + channel] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

int32_t aac_decode(aac_t *a, const uint8_t *data, uint32_t size, int16_t *pcm)
{
    if (!a->configured)
        return AAC_DAMAGED;
    bits_t b = {data, size, 0, false};
    bool done = false;
    int32_t error;
    for (;;)
    {
        unsigned id = get(&b, 3);
        if (b.over)
            return AAC_DAMAGED;
        if (id == 7)
            break;
        if (id == 0 || id == 1)
        {
            /* One SCE for mono, one CPE for stereo */
            if (done || (id == 0) != (a->channels == 1))
                return AAC_UNSUPPORTED;
            get(&b, 4);
            if (id == 0)
            {
                if ((error = read_ics(a, &b, &a->ics[0], false)) != AAC_OK)
                    return error;
                apply_tns(a, &a->ics[0]);
                filter_bank(a, &a->ics[0], &a->channel[0]);
                output(a, pcm, 0);
            }
            else
            {
                bool common = get(&b, 1);
                a->ms_present = 0;
                if (common)
                {
                    if ((error = read_ics_info(a, &b, &a->ics[0])) != AAC_OK)
                        return error;
                    ics_t *l = &a->ics[0], *r = &a->ics[1];
                    r->sequence = l->sequence;
                    r->shape = l->shape;
                    r->max_sfb = l->max_sfb;
                    r->groups = l->groups;
                    r->windows = l->windows;
                    r->band_count = l->band_count;
                    r->offsets = l->offsets;
                    for (unsigned g = 0; g < 8; ++g)
                        r->group_len[g] = l->group_len[g];
                    a->ms_present = (uint8_t)get(&b, 2);
                    if (a->ms_present == 3)
                        return AAC_DAMAGED;
                    for (unsigned g = 0; g < l->groups; ++g)
                        for (unsigned k = 0; k < l->max_sfb; ++k)
                            a->ms_used[g][k] = a->ms_present == 1 ? (uint8_t)get(&b, 1) : a->ms_present == 2;
                }
                if ((error = read_ics(a, &b, &a->ics[0], common)) != AAC_OK ||
                    (error = read_ics(a, &b, &a->ics[1], common)) != AAC_OK)
                    return error;
                if (common)
                    stereo(a);
                for (unsigned c = 0; c < 2; ++c)
                {
                    apply_tns(a, &a->ics[c]);
                    filter_bank(a, &a->ics[c], &a->channel[c]);
                    output(a, pcm, c);
                }
            }
            done = true;
        }
        else if (id == 4)
        {
            get(&b, 4);
            bool align = get(&b, 1);
            uint32_t count = get(&b, 8);
            if (count == 255)
                count += get(&b, 8);
            if (align)
                b.at = (b.at + 7) & ~7u;
            b.at += count * 8;
        }
        else if (id == 6)
        {
            uint32_t count = get(&b, 4);
            if (count == 15)
                count += get(&b, 8) - 1;
            b.at += count * 8;
        }
        else
            return AAC_UNSUPPORTED; /* coupling channels, program configurations, LFE */
        if (b.at > size * 8u)
            return AAC_DAMAGED;
    }
    return done ? AAC_OK : AAC_DAMAGED;
}
