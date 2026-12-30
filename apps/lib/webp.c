#include "lib/webp.h"
#include "lib/heap.h"

/* WebP: a RIFF file whose VP8 chunk holds a lossy key frame (RFC 6386) and whose VP8L chunk a
   lossless picture (the WebP Lossless Bitstream Specification); VP8X adds a canvas, ALPH the
   alpha of lossy pictures and ANMF the frames of animations, of which the first is shown.
   Only 32-bit arithmetic is used. */

#define SIDE_LIMIT 0x4000u /* VP8 and VP8L sides have 14 bits */

static void fill_bytes(void *target, uint8_t value, uint32_t count)
{
    uint8_t *bytes = target;
    for (uint32_t i = 0; i < count; ++i)
        bytes[i] = value;
}

static uint32_t little16(const uint8_t *p)
{
    return (uint32_t)p[1] << 8 | p[0];
}

static uint32_t little24(const uint8_t *p)
{
    return (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0];
}

static uint32_t little32(const uint8_t *p)
{
    return (uint32_t)p[3] << 24 | little24(p);
}

static bool same_bytes(const uint8_t *bytes, const char *text, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (bytes[i] != (uint8_t)text[i])
            return false;
    return true;
}

static uint8_t clamp_byte(int32_t value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

static uint32_t round_up_shift(uint32_t value, uint32_t bits)
{
    return (value + (1u << bits) - 1u) >> bits;
}

/* Lossless: bits come from the lowest bit of each byte up */

typedef struct
{
    const uint8_t *p, *end;
    uint32_t value;
    uint32_t count;
    bool over; /* read past the end */
} lbits_t;

static uint32_t lbits(lbits_t *b, uint32_t n)
{
    while (b->count < n)
    {
        uint32_t byte = 0;
        if (b->p < b->end)
            byte = *b->p++;
        else
            b->over = true;
        b->value |= byte << b->count;
        b->count += 8;
    }
    uint32_t v = b->value & ((1u << n) - 1u);
    b->value = n < 32 ? b->value >> n : 0;
    b->count -= n;
    return v;
}

/* A canonical prefix code: how many codes each length has and the symbols in code order; a code
   with a single symbol takes no bits. */
typedef struct
{
    uint16_t count[16];
    uint16_t *symbols;
    int32_t single; /* the symbol, or -1 */
} lcode_t;

#define LCODE_LIMIT (256u + 24u + 2048u)

static void lcode_free(lcode_t *code)
{
    heap_free(code->symbols);
    code->symbols = 0;
}

static bool lcode_build(lcode_t *code, const uint8_t *lengths, uint32_t alphabet)
{
    code->symbols = 0;
    code->single = -1;
    for (uint32_t i = 0; i < 16; ++i)
        code->count[i] = 0;
    uint32_t used = 0, last = 0;
    for (uint32_t s = 0; s < alphabet; ++s)
        if (lengths[s])
        {
            ++code->count[lengths[s]];
            ++used;
            last = s;
        }
    if (!used)
        return false;
    if (used == 1)
    {
        code->single = (int32_t)last;
        return true;
    }
    int32_t left = 1;
    for (uint32_t length = 1; length < 16; ++length)
    {
        left = left * 2 - code->count[length];
        if (left < 0)
            return false; /* more codes than lengths allow */
    }
    uint16_t offsets[16];
    offsets[1] = 0;
    for (uint32_t length = 1; length < 15; ++length)
        offsets[length + 1] = (uint16_t)(offsets[length] + code->count[length]);
    code->symbols = heap_alloc(used * 2u);
    if (!code->symbols)
        return false;
    for (uint32_t s = 0; s < alphabet; ++s)
        if (lengths[s])
            code->symbols[offsets[lengths[s]]++] = (uint16_t)s;
    return true;
}

static uint32_t lcode_read(lbits_t *b, const lcode_t *code)
{
    if (code->single >= 0)
        return (uint32_t)code->single;
    int32_t value = 0, first = 0, index = 0;
    for (uint32_t length = 1; length < 16; ++length)
    {
        value |= (int32_t)lbits(b, 1);
        int32_t count = code->count[length];
        if (value - count < first)
            return code->symbols[index + value - first];
        index += count;
        first = (first + count) << 1;
        value <<= 1;
    }
    b->over = true;
    return 0;
}

static const uint8_t length_order[19] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

static bool lcode_read_code(lbits_t *b, lcode_t *code, uint32_t alphabet)
{
    static uint8_t lengths[LCODE_LIMIT];
    fill_bytes(lengths, 0, alphabet);
    if (lbits(b, 1))
    {
        /* One or two symbols */
        uint32_t two = lbits(b, 1);
        uint32_t first = lbits(b, lbits(b, 1) ? 8 : 1);
        if (first >= alphabet)
            return false;
        lengths[first] = 1;
        if (two)
        {
            uint32_t second = lbits(b, 8);
            if (second >= alphabet)
                return false;
            lengths[second] = 1;
        }
        return lcode_build(code, lengths, alphabet);
    }
    uint8_t length_lengths[19];
    fill_bytes(length_lengths, 0, sizeof(length_lengths));
    uint32_t count = lbits(b, 4) + 4u;
    if (count > 19)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        length_lengths[length_order[i]] = (uint8_t)lbits(b, 3);
    lcode_t lengths_code;
    if (!lcode_build(&lengths_code, length_lengths, 19))
        return false;
    uint32_t most = alphabet;
    if (lbits(b, 1))
    {
        uint32_t bits = 2u + 2u * lbits(b, 3);
        most = 2u + lbits(b, bits);
        if (most > alphabet)
        {
            lcode_free(&lengths_code);
            return false;
        }
    }
    uint8_t previous = 8;
    uint32_t s = 0;
    bool ok = true;
    while (s < alphabet && ok)
    {
        if (most-- == 0)
            break;
        uint32_t c = lcode_read(b, &lengths_code);
        if (c < 16)
        {
            lengths[s++] = (uint8_t)c;
            if (c)
                previous = (uint8_t)c;
            continue;
        }
        uint32_t repeat = c == 16 ? 3u + lbits(b, 2) : c == 17 ? 3u + lbits(b, 3) : 11u + lbits(b, 7);
        uint8_t value = c == 16 ? previous : 0;
        if (s + repeat > alphabet)
            ok = false;
        while (ok && repeat--)
            lengths[s++] = value;
    }
    lcode_free(&lengths_code);
    return ok && !b->over && lcode_build(code, lengths, alphabet);
}

/* A length or distance from its prefix symbol and extra bits */
static uint32_t prefix_value(lbits_t *b, uint32_t symbol)
{
    if (symbol < 4)
        return symbol + 1u;
    uint32_t extra = (symbol - 2u) >> 1;
    return ((2u + (symbol & 1u)) << extra) + lbits(b, extra) + 1u;
}

/* Distances 1 to 120 are places near the pixel: across and down */
static const int8_t distance_map[120][2] = {
    {0, 1},  {1, 0},  {1, 1},  {-1, 1}, {0, 2},  {2, 0},  {1, 2},  {-1, 2}, {2, 1},  {-2, 1}, {2, 2},  {-2, 2},
    {0, 3},  {3, 0},  {1, 3},  {-1, 3}, {3, 1},  {-3, 1}, {2, 3},  {-2, 3}, {3, 2},  {-3, 2}, {0, 4},  {4, 0},
    {1, 4},  {-1, 4}, {4, 1},  {-4, 1}, {3, 3},  {-3, 3}, {2, 4},  {-2, 4}, {4, 2},  {-4, 2}, {0, 5},  {3, 4},
    {-3, 4}, {4, 3},  {-4, 3}, {5, 0},  {1, 5},  {-1, 5}, {5, 1},  {-5, 1}, {2, 5},  {-2, 5}, {5, 2},  {-5, 2},
    {4, 4},  {-4, 4}, {3, 5},  {-3, 5}, {5, 3},  {-5, 3}, {0, 6},  {6, 0},  {1, 6},  {-1, 6}, {6, 1},  {-6, 1},
    {2, 6},  {-2, 6}, {6, 2},  {-6, 2}, {4, 5},  {-4, 5}, {5, 4},  {-5, 4}, {3, 6},  {-3, 6}, {6, 3},  {-6, 3},
    {0, 7},  {7, 0},  {1, 7},  {-1, 7}, {5, 5},  {-5, 5}, {7, 1},  {-7, 1}, {4, 6},  {-4, 6}, {6, 4},  {-6, 4},
    {2, 7},  {-2, 7}, {7, 2},  {-7, 2}, {3, 7},  {-3, 7}, {7, 3},  {-7, 3}, {5, 6},  {-5, 6}, {6, 5},  {-6, 5},
    {8, 0},  {4, 7},  {-4, 7}, {7, 4},  {-7, 4}, {8, 1},  {8, 2},  {6, 6},  {-6, 6}, {8, 3},  {5, 7},  {-5, 7},
    {7, 5},  {-7, 5}, {8, 4},  {6, 7},  {-6, 7}, {7, 6},  {-7, 6}, {8, 5},  {7, 7},  {-7, 7}, {8, 6},  {8, 7}};

/* The pixels of an entropy-coded image of width by height into out; the main image (top) may
   choose among groups of codes by its parts. */
static bool lossless_image(lbits_t *b, uint32_t width, uint32_t height, bool top, uint32_t *out)
{
    uint32_t cache_bits = 0;
    if (lbits(b, 1))
    {
        cache_bits = lbits(b, 4);
        if (cache_bits < 1 || cache_bits > 11)
            return false;
    }
    uint32_t prefix_bits = 0, group_width = 0, group_count = 1;
    uint32_t *groups_image = 0;
    if (top && lbits(b, 1))
    {
        prefix_bits = lbits(b, 3) + 2u;
        group_width = round_up_shift(width, prefix_bits);
        uint32_t group_height = round_up_shift(height, prefix_bits);
        groups_image = heap_alloc(group_width * group_height * 4u);
        if (!groups_image || !lossless_image(b, group_width, group_height, false, groups_image))
        {
            heap_free(groups_image);
            return false;
        }
        for (uint32_t i = 0; i < group_width * group_height; ++i)
        {
            uint32_t g = (groups_image[i] >> 8 & 0xFFFFu) + 1u;
            group_count = g > group_count ? g : group_count;
        }
    }
    uint32_t cache_size = cache_bits ? 1u << cache_bits : 0;
    lcode_t *codes = heap_alloc(group_count * 5u * (uint32_t)sizeof(lcode_t));
    uint32_t *cache = cache_size ? heap_alloc(cache_size * 4u) : 0;
    bool ok = codes && (!cache_size || cache);
    uint32_t built = 0;
    for (uint32_t g = 0; ok && g < group_count; ++g)
        for (uint32_t k = 0; ok && k < 5; ++k)
        {
            uint32_t alphabet = k == 0 ? 256u + 24u + cache_size : k == 4 ? 40u : 256u;
            ok = lcode_read_code(b, &codes[g * 5u + k], alphabet);
            built += ok;
        }
    if (cache)
        fill_bytes(cache, 0, cache_size * 4u);
    uint32_t total = width * height, pos = 0, x = 0, y = 0;
    uint32_t mask = prefix_bits ? (1u << prefix_bits) - 1u : 0;
    const lcode_t *group = codes;
    while (ok && pos < total)
    {
        if (groups_image && (x & mask) == 0)
            group = codes + 5u * (groups_image[(y >> prefix_bits) * group_width + (x >> prefix_bits)] >> 8 & 0xFFFFu);
        uint32_t s = lcode_read(b, &group[0]);
        if (s < 256)
        {
            uint32_t red = lcode_read(b, &group[1]);
            uint32_t blue = lcode_read(b, &group[2]);
            uint32_t alpha = lcode_read(b, &group[3]);
            uint32_t argb = alpha << 24 | red << 16 | s << 8 | blue;
            out[pos++] = argb;
            if (cache)
                cache[(0x1E35A7BDu * argb) >> (32u - cache_bits)] = argb;
            if (++x == width)
                x = 0, ++y;
        }
        else if (s < 280)
        {
            uint32_t length = prefix_value(b, s - 256u);
            uint32_t code = prefix_value(b, lcode_read(b, &group[4]));
            uint32_t distance;
            if (code > 120)
                distance = code - 120u;
            else
            {
                int32_t d = distance_map[code - 1][0] + distance_map[code - 1][1] * (int32_t)width;
                distance = d < 1 ? 1u : (uint32_t)d;
            }
            if (distance > pos || length > total - pos)
            {
                ok = false;
                break;
            }
            for (uint32_t i = 0; i < length; ++i, ++pos)
            {
                uint32_t argb = out[pos - distance];
                out[pos] = argb;
                if (cache)
                    cache[(0x1E35A7BDu * argb) >> (32u - cache_bits)] = argb;
            }
            x += length;
            while (x >= width)
                x -= width, ++y;
            if (groups_image && pos < total)
                group = codes + 5u * (groups_image[(y >> prefix_bits) * group_width + (x >> prefix_bits)] >> 8 & 0xFFFFu);
        }
        else if (s - 280u < cache_size)
        {
            uint32_t argb = cache[s - 280u];
            out[pos++] = argb;
            if (++x == width)
                x = 0, ++y;
        }
        else
            ok = false;
        if (b->over)
            ok = false;
    }
    for (uint32_t i = 0; i < built; ++i)
        lcode_free(&codes[i]);
    heap_free(codes);
    heap_free(cache);
    heap_free(groups_image);
    return ok;
}

static uint32_t add_pixels(uint32_t a, uint32_t b)
{
    return (((a & 0xFF00FF00u) + (b & 0xFF00FF00u)) & 0xFF00FF00u) |
           (((a & 0x00FF00FFu) + (b & 0x00FF00FFu)) & 0x00FF00FFu);
}

static uint32_t average2(uint32_t a, uint32_t b)
{
    return (((a ^ b) & 0xFEFEFEFEu) >> 1) + (a & b);
}

static int32_t channel(uint32_t pixel, uint32_t shift)
{
    return (int32_t)(pixel >> shift & 255u);
}

static uint32_t select_pixel(uint32_t left, uint32_t top, uint32_t top_left)
{
    int32_t near_left = 0, near_top = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8)
    {
        int32_t guess = channel(left, shift) + channel(top, shift) - channel(top_left, shift);
        int32_t a = guess - channel(left, shift), b = guess - channel(top, shift);
        near_left += a < 0 ? -a : a;
        near_top += b < 0 ? -b : b;
    }
    return near_left < near_top ? left : top;
}

static uint32_t clamp_add_subtract_full(uint32_t a, uint32_t b, uint32_t c)
{
    uint32_t out = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8)
        out |= (uint32_t)clamp_byte(channel(a, shift) + channel(b, shift) - channel(c, shift)) << shift;
    return out;
}

static uint32_t clamp_add_subtract_half(uint32_t a, uint32_t b)
{
    uint32_t out = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8)
    {
        int32_t x = channel(a, shift), y = channel(b, shift);
        out |= (uint32_t)clamp_byte(x + (x - y) / 2) << shift;
    }
    return out;
}

static uint32_t predict(uint32_t mode, const uint32_t *p, uint32_t width)
{
    uint32_t left = p[-1], top = p[-(int32_t)width], top_left = p[-(int32_t)width - 1],
             top_right = p[-(int32_t)width + 1];
    switch (mode)
    {
    case 1:
        return left;
    case 2:
        return top;
    case 3:
        return top_right;
    case 4:
        return top_left;
    case 5:
        return average2(average2(left, top_right), top);
    case 6:
        return average2(left, top_left);
    case 7:
        return average2(left, top);
    case 8:
        return average2(top_left, top);
    case 9:
        return average2(top, top_right);
    case 10:
        return average2(average2(left, top_left), average2(top, top_right));
    case 11:
        return select_pixel(left, top, top_left);
    case 12:
        return clamp_add_subtract_full(left, top, top_left);
    case 13:
        return clamp_add_subtract_half(average2(left, top), top_left);
    default:
        return 0xFF000000u;
    }
}

static int32_t color_delta(uint32_t multiplier, uint32_t color)
{
    return ((int32_t)(int8_t)(uint8_t)multiplier * (int32_t)(int8_t)(uint8_t)color) >> 5;
}

typedef struct
{
    uint32_t kind;
    uint32_t bits;  /* block size, or for the color table the pixels in each byte */
    uint32_t width; /* of the image the transform is undone on: for the color table its full width */
    uint32_t *data;
} transform_t;

enum
{
    PREDICTOR,
    CROSS_COLOR,
    SUBTRACT_GREEN,
    COLOR_INDEXING
};

static void undo_transform(const transform_t *t, uint32_t height, const uint32_t *in, uint32_t *out)
{
    uint32_t width = t->width;
    uint32_t blocks = t->kind <= CROSS_COLOR ? round_up_shift(width, t->bits) : 0;
    if (t->kind == PREDICTOR)
    {
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                /* The first row takes the pixel left, the first column the one above */
                uint32_t *p = out + y * width + x;
                uint32_t guess = y == 0 ? (x ? p[-1] : 0xFF000000u)
                                 : x == 0 ? p[-(int32_t)width]
                                          : predict(t->data[(y >> t->bits) * blocks + (x >> t->bits)] >> 8 & 15u, p,
                                                    width);
                *p = add_pixels(*p, guess);
            }
    }
    else if (t->kind == CROSS_COLOR)
    {
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                uint32_t m = t->data[(y >> t->bits) * blocks + (x >> t->bits)];
                uint32_t argb = out[y * width + x];
                uint32_t green = argb >> 8 & 255u;
                int32_t red = (int32_t)(argb >> 16 & 255u) + color_delta(m, green);
                int32_t blue = (int32_t)(argb & 255u) + color_delta(m >> 8, green);
                blue += color_delta(m >> 16, (uint32_t)red & 255u);
                out[y * width + x] = (argb & 0xFF00FF00u) | ((uint32_t)red & 255u) << 16 | ((uint32_t)blue & 255u);
            }
    }
    else if (t->kind == SUBTRACT_GREEN)
    {
        for (uint32_t i = 0; i < width * height; ++i)
        {
            uint32_t argb = out[i], green = argb >> 8 & 255u;
            out[i] = (argb & 0xFF00FF00u) | (((argb >> 16) + green) & 255u) << 16 | ((argb + green) & 255u);
        }
    }
    else
    {
        /* Several small indexes may share the green of one pixel; in may be out */
        uint32_t per = 1u << t->bits, bits = 8u >> t->bits, packed = round_up_shift(width, t->bits);
        for (uint32_t y = height; y-- > 0;)
            for (uint32_t x = width; x-- > 0;)
            {
                uint32_t green = in[y * packed + (x >> t->bits)] >> 8 & 255u;
                uint32_t index = green >> ((x & (per - 1u)) * bits) & ((1u << bits) - 1u);
                out[y * width + x] = t->data[index];
            }
    }
}

/* A VP8L picture, with its header or, for alpha, without: then width and height are given. The
   pixels go into new memory. */
static int32_t lossless_decode(const uint8_t *data, uint32_t size, bool header, uint32_t *width, uint32_t *height,
                               uint32_t limit, uint32_t **pixels)
{
    lbits_t b = {data, data + size, 0, 0, false};
    if (header)
    {
        if (size < 5 || data[0] != 0x2F)
            return PICTURE_DAMAGED;
        lbits(&b, 8);
        *width = lbits(&b, 14) + 1u;
        *height = lbits(&b, 14) + 1u;
        lbits(&b, 1);
        if (lbits(&b, 3) != 0)
            return PICTURE_UNSUPPORTED;
    }
    if (*width > limit / *height)
        return PICTURE_TOO_BIG;
    transform_t transforms[4];
    uint32_t count = 0, seen = 0, width_now = *width;
    int32_t result = 0;
    while (!result && lbits(&b, 1))
    {
        transform_t *t = &transforms[count];
        t->kind = lbits(&b, 2);
        t->width = width_now;
        t->bits = 0;
        t->data = 0;
        if (seen & 1u << t->kind)
        {
            result = PICTURE_DAMAGED;
            break;
        }
        seen |= 1u << t->kind;
        ++count;
        if (t->kind == PREDICTOR || t->kind == CROSS_COLOR)
        {
            t->bits = lbits(&b, 3) + 2u;
            uint32_t w = round_up_shift(width_now, t->bits), h = round_up_shift(*height, t->bits);
            t->data = heap_alloc(w * h * 4u);
            if (!t->data)
                result = PICTURE_NO_MEMORY;
            else if (!lossless_image(&b, w, h, false, t->data))
                result = PICTURE_DAMAGED;
        }
        else if (t->kind == COLOR_INDEXING)
        {
            uint32_t colors = lbits(&b, 8) + 1u;
            t->bits = colors > 16 ? 0 : colors > 4 ? 1 : colors > 2 ? 2 : 3;
            t->data = heap_alloc(256u * 4u);
            if (!t->data)
                result = PICTURE_NO_MEMORY;
            else
            {
                fill_bytes(t->data, 0, 256u * 4u);
                if (!lossless_image(&b, colors, 1, false, t->data))
                    result = PICTURE_DAMAGED;
                for (uint32_t i = 1; i < colors; ++i)
                    t->data[i] = add_pixels(t->data[i], t->data[i - 1]);
            }
            width_now = round_up_shift(width_now, t->bits);
        }
    }
    uint32_t *image = 0;
    if (!result)
    {
        /* Room for the full width, which the color table may give back */
        image = heap_alloc(*width * *height * 4u);
        if (!image)
            result = PICTURE_NO_MEMORY;
        else if (!lossless_image(&b, width_now, *height, true, image))
            result = PICTURE_DAMAGED;
    }
    for (uint32_t i = count; !result && i-- > 0;)
        undo_transform(&transforms[i], *height, image, image);
    for (uint32_t i = 0; i < count; ++i)
        heap_free(transforms[i].data);
    if (result)
    {
        heap_free(image);
        return result;
    }
    *pixels = image;
    return 0;
}

/* Lossy: the boolean entropy decoder of RFC 6386, section 7 */

typedef struct
{
    const uint8_t *p, *end;
    uint32_t value;
    uint32_t range;
    uint32_t bit_count;
} bools_t;

static uint32_t next_byte(bools_t *d)
{
    return d->p < d->end ? *d->p++ : 0;
}

static void bools_start(bools_t *d, const uint8_t *data, uint32_t size)
{
    d->p = data;
    d->end = data + size;
    d->value = next_byte(d) << 8;
    d->value |= next_byte(d);
    d->range = 255;
    d->bit_count = 0;
}

static uint32_t bool_read(bools_t *d, uint32_t probability)
{
    uint32_t split = 1u + (((d->range - 1u) * probability) >> 8);
    uint32_t big_split = split << 8;
    uint32_t bit;
    if (d->value >= big_split)
    {
        bit = 1;
        d->range -= split;
        d->value -= big_split;
    }
    else
    {
        bit = 0;
        d->range = split;
    }
    while (d->range < 128)
    {
        d->value <<= 1;
        d->range <<= 1;
        if (++d->bit_count == 8)
        {
            d->bit_count = 0;
            d->value |= next_byte(d);
        }
    }
    return bit;
}

static uint32_t literal(bools_t *d, uint32_t bits)
{
    uint32_t v = 0;
    while (bits--)
        v = v << 1 | bool_read(d, 128);
    return v;
}

/* An optional signed value: a flag, the magnitude, then the sign */
static int32_t optional_signed(bools_t *d, uint32_t bits)
{
    if (!bool_read(d, 128))
        return 0;
    int32_t v = (int32_t)literal(d, bits);
    return bool_read(d, 128) ? -v : v;
}

static int32_t tree_read(bools_t *d, const int8_t *tree, const uint8_t *probabilities)
{
    int32_t i = 0;
    while ((i = tree[i + (int32_t)bool_read(d, probabilities[i >> 1])]) > 0)
        ;
    return -i;
}

enum
{
    DC_PRED,
    V_PRED,
    H_PRED,
    TM_PRED,
    B_PRED
};

enum
{
    B_DC_PRED,
    B_TM_PRED,
    B_VE_PRED,
    B_HE_PRED,
    B_LD_PRED,
    B_RD_PRED,
    B_VR_PRED,
    B_VL_PRED,
    B_HD_PRED,
    B_HU_PRED
};

static const int8_t segment_tree[6] = {2, 4, -0, -1, -2, -3};
static const int8_t ymode_tree[8] = {-B_PRED, 2, 4, 6, -DC_PRED, -V_PRED, -H_PRED, -TM_PRED};
static const uint8_t ymode_probs[4] = {145, 156, 163, 128};
static const int8_t uv_mode_tree[6] = {-DC_PRED, 2, -V_PRED, 4, -H_PRED, -TM_PRED};
static const uint8_t uv_mode_probs[3] = {142, 114, 183};
static const int8_t bmode_tree[18] = {-B_DC_PRED, 2, -B_TM_PRED, 4, -B_VE_PRED, 6, 8, 12, -B_HE_PRED,
                                      10, -B_RD_PRED, -B_VR_PRED, -B_LD_PRED, 14, -B_VL_PRED, 16, -B_HD_PRED, -B_HU_PRED};
/* The 4x4 mode a 16x16 mode stands for, for the modes of the blocks next to it */
static const uint8_t implied_bmode[4] = {B_DC_PRED, B_VE_PRED, B_HE_PRED, B_TM_PRED};

static const uint8_t zigzag[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static const uint8_t bands[17] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0};
static const uint8_t cat3_probs[] = {173, 148, 140, 0};
static const uint8_t cat4_probs[] = {176, 155, 140, 135, 0};
static const uint8_t cat5_probs[] = {180, 157, 141, 134, 130, 0};
static const uint8_t cat6_probs[] = {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0};
static const uint8_t *const cat_probs[4] = {cat3_probs, cat4_probs, cat5_probs, cat6_probs};
static const uint8_t cat_base[4] = {11, 19, 35, 67};

/* The tokens of one block from first; the index past the last one read (16 when they run out).
   dc and ac multiply them into place. */
static uint32_t block_tokens(bools_t *d, const uint8_t *probabilities, uint32_t context, uint32_t first,
                             int32_t dc, int32_t ac, int16_t *out)
{
    uint32_t i = first;
    const uint8_t *p = probabilities + (bands[i] * 3u + context) * 11u;
    while (i < 16)
    {
        if (!bool_read(d, p[0]))
            return i; /* the end of the block */
        while (!bool_read(d, p[1]))
        {
            /* A zero, after which the block cannot end at once */
            if (++i == 16)
                return 16;
            p = probabilities + (bands[i] * 3u) * 11u;
        }
        int32_t v;
        uint32_t next_context;
        if (!bool_read(d, p[2]))
        {
            v = 1;
            next_context = 1;
        }
        else
        {
            if (!bool_read(d, p[3]))
                v = !bool_read(d, p[4]) ? 2 : 3 + (int32_t)bool_read(d, p[5]);
            else if (!bool_read(d, p[6]))
            {
                if (!bool_read(d, p[7]))
                    v = 5 + (int32_t)bool_read(d, 159);
                else
                {
                    v = 7 + 2 * (int32_t)bool_read(d, 165);
                    v += (int32_t)bool_read(d, 145);
                }
            }
            else
            {
                uint32_t high = bool_read(d, p[8]);
                uint32_t category = 2u * high + bool_read(d, p[9 + high]);
                int32_t extra = 0;
                for (const uint8_t *c = cat_probs[category]; *c; ++c)
                    extra = extra * 2 + (int32_t)bool_read(d, *c);
                v = cat_base[category] + extra;
            }
            next_context = 2;
        }
        if (bool_read(d, 128))
            v = -v;
        out[zigzag[i]] = (int16_t)(v * (i > 0 ? ac : dc));
        if (++i < 16)
            p = probabilities + (bands[i] * 3u + next_context) * 11u;
    }
    return 16;
}

/* The inverse transforms of RFC 6386, section 14 */

static void inverse_walsh(const int16_t *in, int16_t *out)
{
    int32_t t[16];
    for (int i = 0; i < 4; ++i)
    {
        int32_t a1 = in[i] + in[12 + i], b1 = in[4 + i] + in[8 + i];
        int32_t c1 = in[4 + i] - in[8 + i], d1 = in[i] - in[12 + i];
        t[i] = a1 + b1;
        t[4 + i] = c1 + d1;
        t[8 + i] = a1 - b1;
        t[12 + i] = d1 - c1;
    }
    for (int i = 0; i < 4; ++i)
    {
        int32_t a1 = t[4 * i] + t[4 * i + 3], b1 = t[4 * i + 1] + t[4 * i + 2];
        int32_t c1 = t[4 * i + 1] - t[4 * i + 2], d1 = t[4 * i] - t[4 * i + 3];
        out[4 * i] = (int16_t)((a1 + b1 + 3) >> 3);
        out[4 * i + 1] = (int16_t)((c1 + d1 + 3) >> 3);
        out[4 * i + 2] = (int16_t)((a1 - b1 + 3) >> 3);
        out[4 * i + 3] = (int16_t)((d1 - c1 + 3) >> 3);
    }
}

#define COS_MINUS_1 20091
#define SIN 35468

static void inverse_dct_add(const int16_t *in, uint8_t *pixels, uint32_t stride)
{
    int16_t t[16];
    for (int i = 0; i < 4; ++i)
    {
        int32_t a1 = in[i] + in[8 + i], b1 = in[i] - in[8 + i];
        int32_t c1 = ((in[4 + i] * SIN) >> 16) - (in[12 + i] + ((in[12 + i] * COS_MINUS_1) >> 16));
        int32_t d1 = (in[4 + i] + ((in[4 + i] * COS_MINUS_1) >> 16)) + ((in[12 + i] * SIN) >> 16);
        t[i] = (int16_t)(a1 + d1);
        t[12 + i] = (int16_t)(a1 - d1);
        t[4 + i] = (int16_t)(b1 + c1);
        t[8 + i] = (int16_t)(b1 - c1);
    }
    for (int i = 0; i < 4; ++i)
    {
        const int16_t *c = t + 4 * i;
        int32_t a1 = c[0] + c[2], b1 = c[0] - c[2];
        int32_t c1 = ((c[1] * SIN) >> 16) - (c[3] + ((c[3] * COS_MINUS_1) >> 16));
        int32_t d1 = (c[1] + ((c[1] * COS_MINUS_1) >> 16)) + ((c[3] * SIN) >> 16);
        uint8_t *row = pixels + (uint32_t)i * stride;
        row[0] = clamp_byte(row[0] + ((a1 + d1 + 4) >> 3));
        row[3] = clamp_byte(row[3] + ((a1 - d1 + 4) >> 3));
        row[1] = clamp_byte(row[1] + ((b1 + c1 + 4) >> 3));
        row[2] = clamp_byte(row[2] + ((b1 - c1 + 4) >> 3));
    }
}

/* Prediction, in a work area of WORK bytes a row with the row above and the column left of the
   macroblock: RFC 6386, section 12 */

#define WORK 32

static void predict_fill(uint8_t *p, uint32_t n, uint8_t value)
{
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x)
            p[y * WORK + x] = value;
}

/* DC of n by n with the edges that are in the picture */
static void predict_dc(uint8_t *p, int32_t n, uint32_t shift, bool has_top, bool has_left)
{
    uint32_t sum = 0;
    for (int32_t i = 0; i < n; ++i)
        sum += (has_top ? p[i - WORK] : 0u) + (has_left ? p[i * WORK - 1] : 0u);
    uint32_t dc = 128;
    if (has_top && has_left)
        dc = (sum + (uint32_t)n) >> (shift + 1);
    else if (has_top || has_left)
        dc = (sum + (uint32_t)n / 2u) >> shift;
    predict_fill(p, (uint32_t)n, (uint8_t)dc);
}

static void predict_block(uint8_t *p, int32_t n, uint32_t mode)
{
    const uint8_t *above = p - WORK;
    for (int32_t y = 0; y < n; ++y)
        for (int32_t x = 0; x < n; ++x)
        {
            uint8_t left = p[y * WORK - 1];
            p[y * WORK + x] = mode == V_PRED   ? above[x]
                              : mode == H_PRED ? left
                                               : clamp_byte(left + above[x] - above[-1]);
        }
}

#define AVG3(a, b, c) ((uint8_t)(((a) + 2 * (b) + (c) + 2) >> 2))
#define AVG2(a, b) ((uint8_t)(((a) + (b) + 1) >> 1))

static void predict_subblock(uint8_t *p, uint32_t mode)
{
    const uint8_t *A = p - WORK; /* A[-1] is the corner, A[4..7] above and to the right */
    uint8_t L[4] = {p[-1], p[WORK - 1], p[2 * WORK - 1], p[3 * WORK - 1]};
    uint8_t E = A[-1];
    uint8_t b[16];
    switch (mode)
    {
    case B_DC_PRED:
    {
        uint32_t sum = 4;
        for (int i = 0; i < 4; ++i)
            sum += A[i] + L[i];
        for (int i = 0; i < 16; ++i)
            b[i] = (uint8_t)(sum >> 3);
        break;
    }
    case B_TM_PRED:
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
                b[y * 4 + x] = clamp_byte(L[y] + A[x] - E);
        break;
    case B_VE_PRED:
        for (int x = 0; x < 4; ++x)
        {
            uint8_t v = AVG3(A[x - 1], A[x], A[x + 1]);
            b[x] = b[4 + x] = b[8 + x] = b[12 + x] = v;
        }
        break;
    case B_HE_PRED:
    {
        uint8_t row[4] = {AVG3(E, L[0], L[1]), AVG3(L[0], L[1], L[2]), AVG3(L[1], L[2], L[3]),
                          AVG3(L[2], L[3], L[3])};
        for (int y = 0; y < 4; ++y)
            b[y * 4] = b[y * 4 + 1] = b[y * 4 + 2] = b[y * 4 + 3] = row[y];
        break;
    }
    case B_LD_PRED:
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
                int i = x + y;
                b[y * 4 + x] = i < 6 ? AVG3(A[i], A[i + 1], A[i + 2]) : AVG3(A[6], A[7], A[7]);
            }
        break;
    case B_RD_PRED:
    {
        /* The edge from the bottom left round the corner to the top right */
        uint8_t edge[9] = {L[3], L[2], L[1], L[0], E, A[0], A[1], A[2], A[3]};
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x)
            {
                int i = 4 - y + x;
                b[y * 4 + x] = AVG3(edge[i - 1], edge[i], edge[i + 1]);
            }
        break;
    }
    case B_VR_PRED:
        b[0] = b[9] = AVG2(E, A[0]);
        b[1] = b[10] = AVG2(A[0], A[1]);
        b[2] = b[11] = AVG2(A[1], A[2]);
        b[3] = AVG2(A[2], A[3]);
        b[4] = b[13] = AVG3(L[0], E, A[0]);
        b[5] = b[14] = AVG3(E, A[0], A[1]);
        b[6] = b[15] = AVG3(A[0], A[1], A[2]);
        b[7] = AVG3(A[1], A[2], A[3]);
        b[8] = AVG3(L[1], L[0], E);
        b[12] = AVG3(L[2], L[1], L[0]);
        break;
    case B_VL_PRED:
        b[0] = AVG2(A[0], A[1]);
        b[1] = b[8] = AVG2(A[1], A[2]);
        b[2] = b[9] = AVG2(A[2], A[3]);
        b[3] = b[10] = AVG2(A[3], A[4]);
        b[4] = AVG3(A[0], A[1], A[2]);
        b[5] = b[12] = AVG3(A[1], A[2], A[3]);
        b[6] = b[13] = AVG3(A[2], A[3], A[4]);
        b[7] = b[14] = AVG3(A[3], A[4], A[5]);
        b[11] = AVG3(A[4], A[5], A[6]);
        b[15] = AVG3(A[5], A[6], A[7]);
        break;
    case B_HD_PRED:
        b[0] = b[6] = AVG2(L[0], E);
        b[1] = b[7] = AVG3(L[0], E, A[0]);
        b[2] = AVG3(E, A[0], A[1]);
        b[3] = AVG3(A[0], A[1], A[2]);
        b[4] = b[10] = AVG2(L[1], L[0]);
        b[5] = b[11] = AVG3(L[1], L[0], E);
        b[8] = b[14] = AVG2(L[2], L[1]);
        b[9] = b[15] = AVG3(L[2], L[1], L[0]);
        b[12] = AVG2(L[3], L[2]);
        b[13] = AVG3(L[3], L[2], L[1]);
        break;
    default: /* B_HU_PRED */
        b[0] = AVG2(L[0], L[1]);
        b[1] = AVG3(L[0], L[1], L[2]);
        b[2] = b[4] = AVG2(L[1], L[2]);
        b[3] = b[5] = AVG3(L[1], L[2], L[3]);
        b[6] = b[8] = AVG2(L[2], L[3]);
        b[7] = b[9] = AVG3(L[2], L[3], L[3]);
        b[10] = b[11] = b[12] = b[13] = b[14] = b[15] = L[3];
        break;
    }
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            p[y * WORK + x] = b[y * 4 + x];
}

/* The loop filter of RFC 6386, section 15 */

static int32_t sat8(int32_t x)
{
    return x < -128 ? -128 : x > 127 ? 127 : x;
}

static int32_t abs32(int32_t x)
{
    return x < 0 ? -x : x;
}

#define P(k) p[-(k + 1) * step]
#define Q(k) p[(k)*step]

static bool simple_edge(const uint8_t *p, int32_t step, int32_t limit)
{
    return abs32(P(0) - Q(0)) * 2 + (abs32(P(1) - Q(1)) >> 1) <= limit;
}

static bool normal_edge(const uint8_t *p, int32_t step, int32_t edge, int32_t interior)
{
    return simple_edge(p, step, 2 * edge + interior) && abs32(P(3) - P(2)) <= interior &&
           abs32(P(2) - P(1)) <= interior && abs32(P(1) - P(0)) <= interior && abs32(Q(3) - Q(2)) <= interior &&
           abs32(Q(2) - Q(1)) <= interior && abs32(Q(1) - Q(0)) <= interior;
}

static bool high_variance(const uint8_t *p, int32_t step, int32_t threshold)
{
    return abs32(P(1) - P(0)) > threshold || abs32(Q(1) - Q(0)) > threshold;
}

static void filter_common(uint8_t *p, int32_t step, bool outer)
{
    int32_t a = 3 * (Q(0) - P(0));
    if (outer)
        a += sat8(P(1) - Q(1));
    a = sat8(a);
    int32_t f1 = (a + 4 > 127 ? 127 : a + 4) >> 3;
    int32_t f2 = (a + 3 > 127 ? 127 : a + 3) >> 3;
    P(0) = clamp_byte(P(0) + f2);
    Q(0) = clamp_byte(Q(0) - f1);
    if (!outer)
    {
        a = (f1 + 1) >> 1;
        P(1) = clamp_byte(P(1) + a);
        Q(1) = clamp_byte(Q(1) - a);
    }
}

static void filter_macroblock_edge(uint8_t *p, int32_t step)
{
    int32_t w = sat8(sat8(P(1) - Q(1)) + 3 * (Q(0) - P(0)));
    int32_t a = (27 * w + 63) >> 7;
    P(0) = clamp_byte(P(0) + a);
    Q(0) = clamp_byte(Q(0) - a);
    a = (18 * w + 63) >> 7;
    P(1) = clamp_byte(P(1) + a);
    Q(1) = clamp_byte(Q(1) - a);
    a = (9 * w + 63) >> 7;
    P(2) = clamp_byte(P(2) + a);
    Q(2) = clamp_byte(Q(2) - a);
}

/* One edge of count pixels: step crosses it, along goes on it */
static void filter_edge(uint8_t *p, int32_t step, int32_t along, uint32_t count, bool macroblock, int32_t edge,
                        int32_t interior, int32_t threshold)
{
    for (uint32_t i = 0; i < count; ++i, p += along)
    {
        if (!normal_edge(p, step, edge, interior))
            continue;
        if (macroblock && !high_variance(p, step, threshold))
            filter_macroblock_edge(p, step);
        else
            filter_common(p, step, high_variance(p, step, threshold));
    }
}

static void filter_simple(uint8_t *p, int32_t step, int32_t along, int32_t limit)
{
    for (uint32_t i = 0; i < 16; ++i, p += along)
        if (simple_edge(p, step, limit))
            filter_common(p, step, true);
}

#undef P
#undef Q

typedef struct
{
    uint8_t level;  /* the loop filter's level; 0 for none */
    bool inner;     /* the edges inside are filtered too */
} macroblock_t;

typedef struct
{
    int32_t y_dc, y_ac, y2_dc, y2_ac, uv_dc, uv_ac;
} quant_t;

static uint32_t quant_index(int32_t q)
{
    return q < 0 ? 0u : q > 127 ? 127u : (uint32_t)q;
}

/* YUV 4:2:0 to RGB as libwebp does it, with the chroma of each pixel mixed from the four nearest */
static int32_t mult_high(int32_t v, int32_t c)
{
    return (v * c) >> 8;
}

static uint8_t clip_fix(int32_t v)
{
    return v < 0 ? 0 : v > (255 << 6) ? 255 : (uint8_t)(v >> 6);
}

static uint32_t yuv_pixel(int32_t y, int32_t u, int32_t v)
{
    int32_t luma = mult_high(y, 19077);
    uint32_t r = clip_fix(luma + mult_high(v, 26149) - 14234);
    uint32_t g = clip_fix(luma - mult_high(u, 6419) - mult_high(v, 13320) + 8708);
    uint32_t b = clip_fix(luma + mult_high(u, 33050) - 17685);
    return 0xFF000000u | r << 16 | g << 8 | b;
}

static int32_t chroma_at(const uint8_t *plane, uint32_t stride, uint32_t cw, uint32_t ch, uint32_t x, uint32_t y)
{
    uint32_t i0 = x >> 1, j0 = y >> 1;
    uint32_t i1 = x & 1u ? (i0 + 1u < cw ? i0 + 1u : i0) : (i0 ? i0 - 1u : 0);
    uint32_t j1 = y & 1u ? (j0 + 1u < ch ? j0 + 1u : j0) : (j0 ? j0 - 1u : 0);
    return (9 * plane[j0 * stride + i0] + 3 * plane[j0 * stride + i1] + 3 * plane[j1 * stride + i0] +
            plane[j1 * stride + i1] + 8) >> 4;
}

static int32_t lossy_decode(const uint8_t *data, uint32_t size, uint32_t limit, uint32_t *width_out,
                            uint32_t *height_out, uint32_t **pixels)
{
    if (size < 10)
        return PICTURE_DAMAGED;
    uint32_t tag = little24(data);
    if (tag & 1u)
        return PICTURE_UNSUPPORTED; /* not a key frame */
    uint32_t first_size = tag >> 5;
    if (data[3] != 0x9D || data[4] != 0x01 || data[5] != 0x2A)
        return PICTURE_DAMAGED;
    uint32_t width = little16(data + 6) & 0x3FFFu, height = little16(data + 8) & 0x3FFFu;
    if (!width || !height)
        return PICTURE_DAMAGED;
    if (width > limit / height)
        return PICTURE_TOO_BIG;
    if (first_size > size - 10)
        return PICTURE_DAMAGED;
    bools_t d;
    bools_start(&d, data + 10, first_size);
    literal(&d, 2); /* color space and clamping */

    bool segments = bool_read(&d, 128), update_map = false, absolute = false;
    int32_t segment_quant[4] = {0}, segment_level[4] = {0};
    uint8_t segment_probs[3] = {255, 255, 255};
    if (segments)
    {
        update_map = bool_read(&d, 128);
        if (bool_read(&d, 128))
        {
            absolute = bool_read(&d, 128);
            for (int i = 0; i < 4; ++i)
                segment_quant[i] = optional_signed(&d, 7);
            for (int i = 0; i < 4; ++i)
                segment_level[i] = optional_signed(&d, 6);
        }
        if (update_map)
            for (int i = 0; i < 3; ++i)
                segment_probs[i] = bool_read(&d, 128) ? (uint8_t)literal(&d, 8) : 255;
    }
    bool simple = bool_read(&d, 128);
    int32_t level = (int32_t)literal(&d, 6);
    int32_t sharpness = (int32_t)literal(&d, 3);
    int32_t ref_delta = 0, bpred_delta = 0;
    bool deltas = bool_read(&d, 128);
    if (deltas && bool_read(&d, 128))
    {
        int32_t ref[4], mode[4];
        for (int i = 0; i < 4; ++i)
            ref[i] = optional_signed(&d, 6);
        for (int i = 0; i < 4; ++i)
            mode[i] = optional_signed(&d, 6);
        ref_delta = ref[0]; /* intra */
        bpred_delta = mode[0];
    }
    uint32_t partitions = 1u << literal(&d, 2);
    int32_t base_q = (int32_t)literal(&d, 7);
    int32_t y_dc_delta = optional_signed(&d, 4), y2_dc_delta = optional_signed(&d, 4);
    int32_t y2_ac_delta = optional_signed(&d, 4), uv_dc_delta = optional_signed(&d, 4);
    int32_t uv_ac_delta = optional_signed(&d, 4);
    bool_read(&d, 128); /* refresh the probabilities: there is only this frame */
    static uint8_t probs[4 * 8 * 3 * 11];
    for (uint32_t i = 0; i < sizeof(probs); ++i)
        probs[i] = bool_read(&d, vp8_coeff_update_probs[i]) ? (uint8_t)literal(&d, 8) : vp8_default_coeff_probs[i];
    bool skips = bool_read(&d, 128);
    uint32_t skip_prob = skips ? literal(&d, 8) : 0;

    quant_t quant[4];
    for (int s = 0; s < 4; ++s)
    {
        int32_t q = !segments ? base_q : absolute ? segment_quant[s] : base_q + segment_quant[s];
        quant_t *t = &quant[s];
        t->y_dc = vp8_dc_quant[quant_index(q + y_dc_delta)];
        t->y_ac = vp8_ac_quant[quant_index(q)];
        t->y2_dc = vp8_dc_quant[quant_index(q + y2_dc_delta)] * 2;
        t->y2_ac = vp8_ac_quant[quant_index(q + y2_ac_delta)] * 155 / 100;
        if (t->y2_ac < 8)
            t->y2_ac = 8;
        t->uv_dc = vp8_dc_quant[quant_index(q + uv_dc_delta)];
        if (t->uv_dc > 132)
            t->uv_dc = 132;
        t->uv_ac = vp8_ac_quant[quant_index(q + uv_ac_delta)];
    }

    /* The token partitions follow the first, after their sizes */
    bools_t parts[8];
    const uint8_t *at = data + 10 + first_size, *end = data + size;
    if ((uint32_t)(end - at) < 3u * (partitions - 1u))
        return PICTURE_DAMAGED;
    const uint8_t *part = at + 3u * (partitions - 1u);
    for (uint32_t i = 0; i < partitions; ++i)
    {
        uint32_t part_size = i + 1 < partitions ? little24(at + 3u * i) : (uint32_t)(end - part);
        if (part_size > (uint32_t)(end - part))
            return PICTURE_DAMAGED;
        bools_start(&parts[i], part, part_size);
        part += part_size;
    }

    uint32_t mb_w = (width + 15u) >> 4, mb_h = (height + 15u) >> 4;
    uint32_t y_stride = mb_w * 16u, uv_stride = mb_w * 8u;
    uint8_t *planes = heap_alloc(y_stride * mb_h * 16u + 2u * uv_stride * mb_h * 8u);
    macroblock_t *blocks = heap_alloc(mb_w * mb_h * (uint32_t)sizeof(macroblock_t));
    uint8_t *top_contexts = heap_alloc(mb_w * 4u + mb_w * 9u); /* 4x4 modes, then nonzero flags */
    if (!planes || !blocks || !top_contexts)
    {
        heap_free(planes);
        heap_free(blocks);
        heap_free(top_contexts);
        return PICTURE_NO_MEMORY;
    }
    uint8_t *Y = planes, *U = planes + y_stride * mb_h * 16u, *V = U + uv_stride * mb_h * 8u;
    uint8_t *top_modes = top_contexts, *top_nonzero = top_contexts + mb_w * 4u;
    fill_bytes(top_modes, B_DC_PRED, mb_w * 4u);
    fill_bytes(top_nonzero, 0, mb_w * 9u);
    static int16_t coeffs[25 * 16];
    uint8_t work_y[17 * WORK], work_u[9 * WORK], work_v[9 * WORK];

    for (uint32_t mb_y = 0; mb_y < mb_h; ++mb_y)
    {
        uint8_t left_modes[4] = {B_DC_PRED, B_DC_PRED, B_DC_PRED, B_DC_PRED};
        uint8_t left_nonzero[9] = {0};
        bools_t *tokens = &parts[mb_y & (partitions - 1u)];
        for (uint32_t mb_x = 0; mb_x < mb_w; ++mb_x)
        {
            /* The modes */
            uint32_t segment = update_map ? (uint32_t)tree_read(&d, segment_tree, segment_probs) : 0;
            bool skip = skips && bool_read(&d, skip_prob);
            uint32_t y_mode = (uint32_t)tree_read(&d, ymode_tree, ymode_probs);
            uint8_t bmodes[16];
            uint8_t *above_modes = top_modes + mb_x * 4u;
            if (y_mode == B_PRED)
                for (int i = 0; i < 16; ++i)
                {
                    uint32_t a = above_modes[i & 3], l = left_modes[i >> 2];
                    bmodes[i] = (uint8_t)tree_read(&d, bmode_tree, vp8_bmode_probs + (a * 10u + l) * 9u);
                    above_modes[i & 3] = left_modes[i >> 2] = bmodes[i];
                }
            else
                for (int i = 0; i < 4; ++i)
                    above_modes[i] = left_modes[i] = implied_bmode[y_mode];
            uint32_t uv_mode = (uint32_t)tree_read(&d, uv_mode_tree, uv_mode_probs);

            /* The coefficients: Y2, the 16 Y blocks, 4 U and 4 V; flags 0-3 Y, 4-5 U, 6-7 V, 8 Y2 */
            for (uint32_t i = 0; i < 25 * 16; ++i)
                coeffs[i] = 0;
            uint8_t *above_nonzero = top_nonzero + mb_x * 9u;
            const quant_t *q = &quant[segment];
            bool any = false;
            if (!skip)
            {
                uint32_t first = 0;
                const uint8_t *y_probs = probs + 3u * 8u * 3u * 11u;
                if (y_mode != B_PRED)
                {
                    uint32_t n = block_tokens(tokens, probs + 1u * 8u * 3u * 11u, above_nonzero[8] + left_nonzero[8],
                                              0, q->y2_dc, q->y2_ac, coeffs + 24 * 16);
                    above_nonzero[8] = left_nonzero[8] = n > 0;
                    any |= n > 0;
                    first = 1;
                    y_probs = probs;
                }
                for (uint32_t i = 0; i < 16; ++i)
                {
                    uint32_t bx = i & 3u, by = i >> 2;
                    uint32_t n = block_tokens(tokens, y_probs, above_nonzero[bx] + left_nonzero[by], first, q->y_dc,
                                              q->y_ac, coeffs + i * 16u);
                    above_nonzero[bx] = left_nonzero[by] = n > first;
                    any |= n > first;
                }
                for (uint32_t i = 0; i < 8; ++i)
                {
                    uint32_t plane = i >> 2, bx = i & 1u, by = (i >> 1) & 1u;
                    uint8_t *a = &above_nonzero[4 + plane * 2u + bx], *l = &left_nonzero[4 + plane * 2u + by];
                    uint32_t n = block_tokens(tokens, probs + 2u * 8u * 3u * 11u, *a + *l, 0, q->uv_dc, q->uv_ac,
                                              coeffs + (16u + i) * 16u);
                    *a = *l = n > 0;
                    any |= n > 0;
                }
            }
            else
            {
                for (int i = 0; i < 8; ++i)
                    above_nonzero[i] = left_nonzero[i] = 0;
                if (y_mode != B_PRED)
                    above_nonzero[8] = left_nonzero[8] = 0;
            }

            /* The edges: 127 above the picture, 129 left of it */
            bool has_top = mb_y > 0, has_left = mb_x > 0;
            uint8_t *y_at = Y + mb_y * 16u * y_stride + mb_x * 16u;
            uint8_t *u_at = U + mb_y * 8u * uv_stride + mb_x * 8u, *v_at = V + mb_y * 8u * uv_stride + mb_x * 8u;
            uint8_t *wy = work_y + WORK + 1, *wu = work_u + WORK + 1, *wv = work_v + WORK + 1;
            for (int i = -1; i < 20; ++i)
            {
                uint8_t value = 127;
                if (has_top)
                {
                    if (i < 0)
                        value = has_left ? y_at[-(int32_t)y_stride - 1] : 129;
                    else if (i < 16 || mb_x + 1 < mb_w)
                        value = y_at[-(int32_t)y_stride + i];
                    else
                        value = y_at[-(int32_t)y_stride + 15];
                }
                wy[i - WORK] = value;
            }
            for (int i = 0; i < 16; ++i)
                wy[i * WORK - 1] = has_left ? (y_at + (uint32_t)i * y_stride)[-1] : 129;
            for (int i = -1; i < 8; ++i)
            {
                uint8_t cu = 127, cv = 127;
                if (has_top)
                {
                    cu = i < 0 ? (has_left ? u_at[-(int32_t)uv_stride - 1] : 129) : u_at[-(int32_t)uv_stride + i];
                    cv = i < 0 ? (has_left ? v_at[-(int32_t)uv_stride - 1] : 129) : v_at[-(int32_t)uv_stride + i];
                }
                wu[i - WORK] = cu;
                wv[i - WORK] = cv;
            }
            for (int i = 0; i < 8; ++i)
            {
                wu[i * WORK - 1] = has_left ? (u_at + (uint32_t)i * uv_stride)[-1] : 129;
                wv[i * WORK - 1] = has_left ? (v_at + (uint32_t)i * uv_stride)[-1] : 129;
            }

            /* Prediction and the residue */
            if (y_mode == B_PRED)
            {
                /* The four pixels above and to the right of the macroblock serve its right column */
                for (int r = 1; r < 4; ++r)
                    for (int i = 16; i < 20; ++i)
                        wy[(r * 4 - 1) * WORK + i] = wy[-WORK + i];
                for (uint32_t i = 0; i < 16; ++i)
                {
                    uint8_t *p = wy + (i >> 2) * 4u * WORK + (i & 3u) * 4u;
                    predict_subblock(p, bmodes[i]);
                    inverse_dct_add(coeffs + i * 16u, p, WORK);
                }
            }
            else
            {
                if (y_mode == DC_PRED)
                    predict_dc(wy, 16, 4, has_top, has_left);
                else
                    predict_block(wy, 16, y_mode);
                int16_t dc[16];
                inverse_walsh(coeffs + 24 * 16, dc);
                for (uint32_t i = 0; i < 16; ++i)
                {
                    coeffs[i * 16u] = dc[i];
                    inverse_dct_add(coeffs + i * 16u, wy + (i >> 2) * 4u * WORK + (i & 3u) * 4u, WORK);
                }
            }
            if (uv_mode == DC_PRED)
            {
                predict_dc(wu, 8, 3, has_top, has_left);
                predict_dc(wv, 8, 3, has_top, has_left);
            }
            else
            {
                predict_block(wu, 8, uv_mode);
                predict_block(wv, 8, uv_mode);
            }
            for (uint32_t i = 0; i < 4; ++i)
            {
                uint32_t offset = (i >> 1) * 4u * WORK + (i & 1u) * 4u;
                inverse_dct_add(coeffs + (16u + i) * 16u, wu + offset, WORK);
                inverse_dct_add(coeffs + (20u + i) * 16u, wv + offset, WORK);
            }
            for (uint32_t r = 0; r < 16; ++r)
                for (uint32_t c = 0; c < 16; ++c)
                    y_at[r * y_stride + c] = wy[r * WORK + c];
            for (uint32_t r = 0; r < 8; ++r)
                for (uint32_t c = 0; c < 8; ++c)
                {
                    u_at[r * uv_stride + c] = wu[r * WORK + c];
                    v_at[r * uv_stride + c] = wv[r * WORK + c];
                }

            /* The loop filter's settings for the macroblock */
            int32_t mb_level = !segments ? level : absolute ? segment_level[segment] : level + segment_level[segment];
            mb_level = mb_level < 0 ? 0 : mb_level > 63 ? 63 : mb_level;
            if (deltas)
            {
                mb_level += ref_delta;
                if (y_mode == B_PRED)
                    mb_level += bpred_delta;
                mb_level = mb_level < 0 ? 0 : mb_level > 63 ? 63 : mb_level;
            }
            macroblock_t *mb = &blocks[mb_y * mb_w + mb_x];
            mb->level = (uint8_t)(level ? mb_level : 0);
            mb->inner = any || y_mode == B_PRED;
        }
    }
    heap_free(top_contexts);

    /* The loop filter over the whole picture */
    for (uint32_t mb_y = 0; mb_y < mb_h; ++mb_y)
        for (uint32_t mb_x = 0; mb_x < mb_w; ++mb_x)
        {
            const macroblock_t *mb = &blocks[mb_y * mb_w + mb_x];
            int32_t edge = mb->level;
            if (!edge)
                continue;
            int32_t interior = edge;
            if (sharpness)
            {
                interior >>= sharpness > 4 ? 2 : 1;
                if (interior > 9 - sharpness)
                    interior = 9 - sharpness;
            }
            if (interior < 1)
                interior = 1;
            int32_t threshold = edge >= 40 ? 2 : edge >= 15 ? 1 : 0;
            uint8_t *y = Y + mb_y * 16u * y_stride + mb_x * 16u;
            int32_t ys = (int32_t)y_stride, cs = (int32_t)uv_stride;
            if (simple)
            {
                int32_t mb_limit = (edge + 2) * 2 + interior, b_limit = edge * 2 + interior;
                if (mb_x)
                    filter_simple(y, 1, ys, mb_limit);
                if (mb->inner)
                    for (int i = 4; i < 16; i += 4)
                        filter_simple(y + i, 1, ys, b_limit);
                if (mb_y)
                    filter_simple(y, ys, 1, mb_limit);
                if (mb->inner)
                    for (int i = 4; i < 16; i += 4)
                        filter_simple(y + i * ys, ys, 1, b_limit);
                continue;
            }
            uint8_t *u = U + mb_y * 8u * uv_stride + mb_x * 8u, *v = V + mb_y * 8u * uv_stride + mb_x * 8u;
            if (mb_x)
            {
                filter_edge(y, 1, ys, 16, true, edge + 2, interior, threshold);
                filter_edge(u, 1, cs, 8, true, edge + 2, interior, threshold);
                filter_edge(v, 1, cs, 8, true, edge + 2, interior, threshold);
            }
            if (mb->inner)
            {
                for (int i = 4; i < 16; i += 4)
                    filter_edge(y + i, 1, ys, 16, false, edge, interior, threshold);
                filter_edge(u + 4, 1, cs, 8, false, edge, interior, threshold);
                filter_edge(v + 4, 1, cs, 8, false, edge, interior, threshold);
            }
            if (mb_y)
            {
                filter_edge(y, ys, 1, 16, true, edge + 2, interior, threshold);
                filter_edge(u, cs, 1, 8, true, edge + 2, interior, threshold);
                filter_edge(v, cs, 1, 8, true, edge + 2, interior, threshold);
            }
            if (mb->inner)
            {
                for (int i = 4; i < 16; i += 4)
                    filter_edge(y + i * ys, ys, 1, 16, false, edge, interior, threshold);
                filter_edge(u + 4 * cs, cs, 1, 8, false, edge, interior, threshold);
                filter_edge(v + 4 * cs, cs, 1, 8, false, edge, interior, threshold);
            }
        }
    heap_free(blocks);

    uint32_t *out = heap_alloc(width * height * 4u);
    if (!out)
    {
        heap_free(planes);
        return PICTURE_NO_MEMORY;
    }
    uint32_t cw = (width + 1u) >> 1, ch = (height + 1u) >> 1;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
            out[y * width + x] = yuv_pixel(Y[y * y_stride + x], chroma_at(U, uv_stride, cw, ch, x, y),
                                           chroma_at(V, uv_stride, cw, ch, x, y));
    heap_free(planes);
    *width_out = width;
    *height_out = height;
    *pixels = out;
    return 0;
}

/* The alpha of a lossy picture: raw or lossless, then the filter undone */
static int32_t apply_alpha(const uint8_t *data, uint32_t size, uint32_t width, uint32_t height, uint32_t limit,
                           uint32_t *pixels)
{
    if (size < 1)
        return PICTURE_DAMAGED;
    uint32_t method = data[0] & 3u, filter = data[0] >> 2 & 3u;
    uint32_t count = width * height;
    uint8_t *alpha = heap_alloc(count);
    if (!alpha)
        return PICTURE_NO_MEMORY;
    if (method == 0)
    {
        if (size - 1u < count)
        {
            heap_free(alpha);
            return PICTURE_DAMAGED;
        }
        for (uint32_t i = 0; i < count; ++i)
            alpha[i] = data[1 + i];
    }
    else if (method == 1)
    {
        uint32_t *green = 0, w = width, h = height;
        int32_t result = lossless_decode(data + 1, size - 1u, false, &w, &h, limit, &green);
        if (result)
        {
            heap_free(alpha);
            return result;
        }
        for (uint32_t i = 0; i < count; ++i)
            alpha[i] = (uint8_t)(green[i] >> 8);
        heap_free(green);
    }
    else
    {
        heap_free(alpha);
        return PICTURE_UNSUPPORTED;
    }
    for (uint32_t y = 0; y < height && filter; ++y)
        for (uint32_t x = 0; x < width; ++x)
        {
            uint8_t *a = alpha + y * width + x;
            uint32_t guess;
            if (y == 0)
                guess = x ? a[-1] : 0u;
            else if (x == 0)
                guess = a[-(int32_t)width];
            else if (filter == 1)
                guess = a[-1];
            else if (filter == 2)
                guess = a[-(int32_t)width];
            else
                guess = clamp_byte(a[-1] + a[-(int32_t)width] - a[-(int32_t)width - 1]);
            *a = (uint8_t)(*a + guess);
        }
    for (uint32_t i = 0; i < count; ++i)
        pixels[i] = (pixels[i] & 0x00FFFFFFu) | (uint32_t)alpha[i] << 24;
    heap_free(alpha);
    return 0;
}

/* The container */

typedef struct
{
    const uint8_t *image, *alpha;
    uint32_t image_size, alpha_size;
    bool lossless;
    uint32_t canvas_width, canvas_height; /* 0 without VP8X */
    uint32_t x, y;                        /* the frame on the canvas */
} parts_t;

static void frame_chunks(const uint8_t *p, const uint8_t *end, parts_t *parts)
{
    while (end - p >= 8 && !parts->image)
    {
        uint32_t size = little32(p + 4);
        const uint8_t *body = p + 8;
        if (size > (uint32_t)(end - body))
            size = (uint32_t)(end - body);
        if (same_bytes(p, "ALPH", 4))
        {
            parts->alpha = body;
            parts->alpha_size = size;
        }
        else if (same_bytes(p, "VP8 ", 4) || same_bytes(p, "VP8L", 4))
        {
            parts->image = body;
            parts->image_size = size;
            parts->lossless = p[3] == 'L';
        }
        else if (same_bytes(p, "ANMF", 4) && size >= 16)
        {
            parts->x = little24(body) * 2u;
            parts->y = little24(body + 3) * 2u;
            parts->alpha = 0;
            frame_chunks(body + 16, body + size, parts);
        }
        p = body + size + (size & 1u);
    }
}

static bool find_parts(const uint8_t *data, uint32_t size, parts_t *parts)
{
    fill_bytes(parts, 0, sizeof(*parts));
    if (size < 20 || !same_bytes(data, "RIFF", 4) || !same_bytes(data + 8, "WEBP", 4))
        return false;
    uint32_t riff = little32(data + 4);
    const uint8_t *end = riff - 4u <= size - 12u ? data + 8 + riff : data + size;
    if (same_bytes(data + 12, "VP8X", 4) && little32(data + 16) >= 10 && size >= 30)
    {
        parts->canvas_width = little24(data + 24) + 1u;
        parts->canvas_height = little24(data + 27) + 1u;
    }
    frame_chunks(data + 12, end, parts);
    return parts->image != 0;
}

bool webp_header(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height)
{
    parts_t parts;
    if (!find_parts(data, size, &parts))
        return false;
    if (parts.canvas_width)
    {
        *width = parts.canvas_width;
        *height = parts.canvas_height;
        return true;
    }
    const uint8_t *p = parts.image;
    if (parts.lossless && parts.image_size >= 5 && p[0] == 0x2F)
    {
        uint32_t bits = little32(p + 1);
        *width = (bits & 0x3FFFu) + 1u;
        *height = (bits >> 14 & 0x3FFFu) + 1u;
        return true;
    }
    if (!parts.lossless && parts.image_size >= 10)
    {
        *width = little16(p + 6) & 0x3FFFu;
        *height = little16(p + 8) & 0x3FFFu;
        return *width && *height;
    }
    return false;
}

int32_t webp_decode(const uint8_t *data, uint32_t size, uint32_t limit, picture_t *picture)
{
    *picture = (picture_t){0};
    parts_t parts;
    if (!find_parts(data, size, &parts))
        return PICTURE_UNKNOWN;
    uint32_t width = 0, height = 0, *pixels = 0;
    int32_t result = parts.lossless
                         ? lossless_decode(parts.image, parts.image_size, true, &width, &height, limit, &pixels)
                         : lossy_decode(parts.image, parts.image_size, limit, &width, &height, &pixels);
    if (!result && !parts.lossless && parts.alpha)
        result = apply_alpha(parts.alpha, parts.alpha_size, width, height, limit, pixels);
    if (result)
    {
        heap_free(pixels); /* a picture whose alpha failed (tools/fuzz/regress/picture) */
        return result;
    }
    uint32_t cw = parts.canvas_width ? parts.canvas_width : width;
    uint32_t chh = parts.canvas_height ? parts.canvas_height : height;
    if (cw > SIDE_LIMIT || chh > SIDE_LIMIT || cw > limit / chh)
    {
        heap_free(pixels);
        return PICTURE_TOO_BIG;
    }
    if (cw != width || chh != height || parts.x || parts.y)
    {
        /* A frame on a larger canvas: the rest stays transparent */
        uint32_t *canvas = heap_alloc(cw * chh * 4u);
        if (!canvas)
        {
            heap_free(pixels);
            return PICTURE_NO_MEMORY;
        }
        fill_bytes(canvas, 0, cw * chh * 4u);
        for (uint32_t y = 0; y < height && parts.y + y < chh; ++y)
            for (uint32_t x = 0; x < width && parts.x + x < cw; ++x)
                canvas[(parts.y + y) * cw + parts.x + x] = pixels[y * width + x];
        heap_free(pixels);
        pixels = canvas;
    }
    picture->width = cw;
    picture->height = chh;
    picture->pixels = pixels;
    return 0;
}
