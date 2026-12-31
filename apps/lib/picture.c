#include "lib/picture.h"
#include "lib/heap.h"
#include "lib/inflate.h"
#include "lib/webp.h"

/* Every decoder writes 0xAARRGGBB pixels. Only 32-bit arithmetic is used; sizes are checked
   against the pixel limit before anything is allocated, so products stay in 32 bits. */

#define SIDE_LIMIT 0x8000u     /* pixels across a picture */
#define SCALE_LIMIT 0x4000000u /* pixels of a scaled picture and of its first half-step */

static void fill_bytes(void *target, uint8_t value, uint32_t count)
{
    uint8_t *bytes = target;
    for (uint32_t i = 0; i < count; ++i)
        bytes[i] = value;
}

static void copy_bytes(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    for (uint32_t i = 0; i < count; ++i)
        to[i] = from[i];
}

static bool same_bytes(const uint8_t *bytes, const char *text, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        if (bytes[i] != (uint8_t)text[i])
            return false;
    return true;
}

static uint32_t big16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t big32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t little16(const uint8_t *p)
{
    return (uint32_t)p[1] << 8 | p[0];
}

static uint8_t clamp_byte(int32_t value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

static int32_t check_size(uint32_t width, uint32_t height, uint32_t limit)
{
    if (!width || !height)
        return PICTURE_DAMAGED;
    if (width > SIDE_LIMIT || height > SIDE_LIMIT || width > limit / height)
        return PICTURE_TOO_BIG;
    return 0;
}

static int32_t start_picture(picture_t *picture, uint32_t width, uint32_t height)
{
    picture->pixels = heap_alloc(width * height * 4u);
    if (!picture->pixels)
        return PICTURE_NO_MEMORY;
    picture->width = width;
    picture->height = height;
    return 0;
}

/* PNG */

static const uint8_t png_signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};

typedef struct
{
    uint32_t width;
    uint32_t height;
    uint8_t depth;
    uint8_t type;
    uint8_t channels;
    bool keyed; /* tRNS names a transparent gray or color */
    uint16_t key[3];
    uint32_t palette[256];
    uint32_t palette_count;
} png_t;

static bool png_header(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height)
{
    if (size < 33 || !same_bytes(data, (const char *)png_signature, 8) ||
        !same_bytes(data + 12, "IHDR", 4))
        return false;
    *width = big32(data + 16);
    *height = big32(data + 20);
    return true;
}

/* Bytes in a row of width pixels, without its filter byte. */
static uint32_t png_stride(const png_t *png, uint32_t width)
{
    return (width * png->channels * png->depth + 7u) / 8u;
}

static uint8_t paeth(uint8_t a, uint8_t b, uint8_t c)
{
    int32_t p = (int32_t)a + b - c;
    int32_t pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/* Undoes the filters of rows rows of stride bytes, each after its filter byte. */
static bool png_unfilter(uint8_t *data, uint32_t rows, uint32_t stride, uint32_t step)
{
    const uint8_t *previous = 0;
    for (uint32_t y = 0; y < rows; ++y)
    {
        uint8_t filter = data[0];
        uint8_t *line = data + 1;
        for (uint32_t i = 0; i < stride; ++i)
        {
            uint8_t left = i >= step ? line[i - step] : 0;
            uint8_t up = previous ? previous[i] : 0;
            uint8_t corner = previous && i >= step ? previous[i - step] : 0;
            switch (filter)
            {
            case 0:
                break;
            case 1:
                line[i] = (uint8_t)(line[i] + left);
                break;
            case 2:
                line[i] = (uint8_t)(line[i] + up);
                break;
            case 3:
                line[i] = (uint8_t)(line[i] + ((left + up) >> 1));
                break;
            case 4:
                line[i] = (uint8_t)(line[i] + paeth(left, up, corner));
                break;
            default:
                return false;
            }
        }
        previous = line;
        data += stride + 1u;
    }
    return true;
}

static uint32_t png_sample(const uint8_t *line, uint32_t index, uint8_t depth)
{
    if (depth == 8)
        return line[index];
    if (depth == 16)
        return big16(line + index * 2u);
    uint32_t bit = index * depth;
    return (uint32_t)(line[bit >> 3] >> (8u - depth - (bit & 7u))) & ((1u << depth) - 1u);
}

static uint32_t png_level(uint32_t sample, uint8_t depth)
{
    if (depth == 16)
        return sample >> 8;
    if (depth == 8)
        return sample;
    return sample * 255u / ((1u << depth) - 1u);
}

static uint32_t png_pixel(const png_t *png, const uint8_t *line, uint32_t x)
{
    uint32_t index = x * png->channels;
    uint32_t a = png_sample(line, index, png->depth);
    switch (png->type)
    {
    case 3:
        return a < png->palette_count ? png->palette[a] : 0xFF000000u;
    case 0:
    {
        uint32_t gray = png_level(a, png->depth);
        uint32_t alpha = png->keyed && a == png->key[0] ? 0 : 255u;
        return alpha << 24 | gray << 16 | gray << 8 | gray;
    }
    case 4:
    {
        uint32_t gray = png_level(a, png->depth);
        return png_level(png_sample(line, index + 1, png->depth), png->depth) << 24 | gray << 16 |
               gray << 8 | gray;
    }
    default:
    {
        uint32_t g = png_sample(line, index + 1, png->depth),
                 b = png_sample(line, index + 2, png->depth);
        uint32_t alpha = 255;
        if (png->type == 6)
            alpha = png_level(png_sample(line, index + 3, png->depth), png->depth);
        else if (png->keyed && a == png->key[0] && g == png->key[1] && b == png->key[2])
            alpha = 0;
        return alpha << 24 | png_level(a, png->depth) << 16 | png_level(g, png->depth) << 8 |
               png_level(b, png->depth);
    }
    }
}

static bool png_depth_allowed(uint8_t type, uint8_t depth)
{
    switch (type)
    {
    case 0:
        return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
    case 3:
        return depth == 1 || depth == 2 || depth == 4 || depth == 8;
    case 2:
    case 4:
    case 6:
        return depth == 8 || depth == 16;
    default:
        return false;
    }
}

/* The seven passes of Adam7: first column and row, then the steps between them. */
static const uint8_t adam7[7][4] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4},
                                    {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};

static int32_t png_decode(const uint8_t *data, uint32_t size, uint32_t limit, picture_t *picture)
{
    static png_t png;
    png = (png_t){0};
    uint8_t interlace = data[28];
    png.width = big32(data + 16);
    png.height = big32(data + 20);
    png.depth = data[24];
    png.type = data[25];
    static const uint8_t channels[7] = {1, 0, 3, 1, 2, 0, 4};
    if (!png_depth_allowed(png.type, png.depth) || data[26] || data[27] || interlace > 1)
        return PICTURE_DAMAGED;
    png.channels = channels[png.type];
    int32_t result = check_size(png.width, png.height, limit);
    if (result < 0)
        return result;
    /* The chunks: the palette, transparency and the compressed data, joined. */
    uint32_t packed_size = 0;
    for (int pass = 0; pass < 2; ++pass)
    {
        static uint8_t *packed;
        uint32_t at = 8, joined = 0;
        while (at + 12u <= size)
        {
            uint32_t length = big32(data + at);
            const uint8_t *kind = data + at + 4, *body = data + at + 8;
            if (length > size - at - 12u)
                break;
            if (same_bytes(kind, "IDAT", 4))
            {
                if (pass)
                    copy_bytes(packed + joined, body, length);
                joined += length;
            }
            else if (same_bytes(kind, "IEND", 4))
                break;
            else if (!pass && same_bytes(kind, "PLTE", 4))
            {
                png.palette_count = length / 3u > 256u ? 256u : length / 3u;
                for (uint32_t i = 0; i < png.palette_count; ++i)
                    png.palette[i] = 0xFF000000u | (uint32_t)body[i * 3] << 16 |
                                     (uint32_t)body[i * 3 + 1] << 8 | body[i * 3 + 2];
            }
            else if (!pass && same_bytes(kind, "tRNS", 4))
            {
                if (png.type == 3)
                    for (uint32_t i = 0; i < length && i < png.palette_count; ++i)
                        png.palette[i] = (png.palette[i] & 0xFFFFFFu) | (uint32_t)body[i] << 24;
                else if (png.type == 0 && length >= 2)
                {
                    png.keyed = true;
                    png.key[0] = (uint16_t)big16(body);
                }
                else if (png.type == 2 && length >= 6)
                {
                    png.keyed = true;
                    for (int i = 0; i < 3; ++i)
                        png.key[i] = (uint16_t)big16(body + i * 2);
                }
            }
            at += length + 12u;
        }
        if (!pass)
        {
            if (!joined || joined < 6u)
                return PICTURE_DAMAGED;
            packed = heap_alloc(joined);
            if (!packed)
                return PICTURE_NO_MEMORY;
            packed_size = joined;
        }
        else
        {
            /* Rows of every pass, each with its filter byte. */
            uint32_t raw_size = 0;
            for (int p = 0; p < 7; ++p)
            {
                uint32_t w = png.width, h = png.height;
                if (interlace)
                {
                    w = png.width > adam7[p][0]
                            ? (png.width - adam7[p][0] + adam7[p][2] - 1u) / adam7[p][2]
                            : 0;
                    h = png.height > adam7[p][1]
                            ? (png.height - adam7[p][1] + adam7[p][3] - 1u) / adam7[p][3]
                            : 0;
                }
                if (w && h)
                    raw_size += h * (png_stride(&png, w) + 1u);
                if (!interlace)
                    break;
            }
            uint8_t *raw = heap_alloc(raw_size);
            if (!raw)
            {
                heap_free(packed);
                return PICTURE_NO_MEMORY;
            }
            /* The checksum is not checked, as some pictures carry a wrong one; rows that are
               missing or too many are left out, as browsers do. */
            fill_bytes(raw, 0, raw_size);
            uint32_t used = 0;
            int32_t written = (packed[0] & 15u) == 8u && !(packed[1] & 0x20u)
                                  ? inflate_raw(packed + 2, packed_size - 2u, raw, raw_size, &used)
                                  : INFLATE_BAD_DATA;
            heap_free(packed);
            if (written == INFLATE_BAD_DATA)
            {
                heap_free(raw);
                return PICTURE_DAMAGED;
            }
            result = start_picture(picture, png.width, png.height);
            if (result < 0)
            {
                heap_free(raw);
                return result;
            }
            uint32_t step = (uint32_t)png.channels * png.depth / 8u;
            step = step ? step : 1u;
            uint8_t *rows = raw;
            for (int p = 0; p < 7; ++p)
            {
                uint32_t x0 = 0, y0 = 0, dx = 1, dy = 1, w = png.width, h = png.height;
                if (interlace)
                {
                    x0 = adam7[p][0];
                    y0 = adam7[p][1];
                    dx = adam7[p][2];
                    dy = adam7[p][3];
                    w = png.width > x0 ? (png.width - x0 + dx - 1u) / dx : 0;
                    h = png.height > y0 ? (png.height - y0 + dy - 1u) / dy : 0;
                }
                if (w && h)
                {
                    uint32_t stride = png_stride(&png, w);
                    if (!png_unfilter(rows, h, stride, step))
                    {
                        heap_free(raw);
                        picture_free(picture);
                        return PICTURE_DAMAGED;
                    }
                    for (uint32_t y = 0; y < h; ++y)
                    {
                        const uint8_t *line = rows + y * (stride + 1u) + 1;
                        uint32_t *out = picture->pixels + (y0 + y * dy) * png.width;
                        for (uint32_t x = 0; x < w; ++x)
                            out[x0 + x * dx] = png_pixel(&png, line, x);
                    }
                    rows += h * (stride + 1u);
                }
                if (!interlace)
                    break;
            }
            heap_free(raw);
        }
    }
    return 0;
}

/* JPEG */

typedef struct
{
    uint8_t counts[17]; /* codes of each length */
    uint8_t values[256];
    uint16_t fast[512];  /* by the next 9 bits: length << 8 | value, 0 for longer codes */
    int32_t largest[18]; /* the largest code of each length, -1 when none */
    int32_t first_value[17];
    int32_t first_code[17];
    bool present;
} huffman_t;

typedef struct
{
    uint8_t id;
    uint8_t h;
    uint8_t v;
    uint8_t table;
    uint32_t width; /* samples of its own */
    uint32_t height;
    uint32_t blocks_w; /* blocks kept, whole MCUs */
    uint32_t blocks_h;
    int16_t *coefficients;
    uint8_t *plane;
    uint32_t stride; /* of the plane */
    int32_t prediction;
    uint8_t dc;
    uint8_t ac;
} component_t;

typedef struct
{
    const uint8_t *data;
    uint32_t size;
    uint32_t at;
    uint32_t bits; /* the next bits from the top */
    int32_t count;
} bits_t;

typedef struct
{
    uint16_t quant[4][64];
    huffman_t dc[4];
    huffman_t ac[4];
    component_t components[3];
    uint32_t component_count;
    uint32_t width;
    uint32_t height;
    uint32_t hmax;
    uint32_t vmax;
    uint32_t mcus_x;
    uint32_t mcus_y;
    uint32_t restart_interval;
    uint32_t eob_run;
    bool progressive;
    bool eighth; /* output 1/8 of each side: a pixel for each block, from its DC coefficient */
    bool framed;
    bool adobe;
    uint8_t transform;
    bool jfif;
    bits_t bits;
} jpeg_t;

static const uint8_t zigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
                                   12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
                                   35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
                                   58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static bool huffman_build(huffman_t *table)
{
    int32_t code = 0, index = 0;
    for (int length = 1; length <= 16; ++length)
    {
        table->first_value[length] = index;
        table->first_code[length] = code;
        code += table->counts[length];
        index += table->counts[length];
        table->largest[length] = table->counts[length] ? code - 1 : -1;
        if (code > (1 << length))
            return false;
        code <<= 1;
    }
    table->largest[17] = 0x7FFFFFFF;
    for (int i = 0; i < 512; ++i)
        table->fast[i] = 0;
    code = 0;
    index = 0;
    for (int length = 1; length <= 9; ++length)
    {
        for (int i = 0; i < table->counts[length]; ++i, ++code, ++index)
        {
            int32_t first = code << (9 - length);
            for (int j = 0; j < 1 << (9 - length); ++j)
                table->fast[first + j] = (uint16_t)(length << 8 | table->values[index]);
        }
        code <<= 1;
    }
    table->present = true;
    return true;
}

/* At a marker the data gives zeros, as decoders do with a picture cut short. */
static void bits_fill(bits_t *b)
{
    while (b->count <= 24)
    {
        uint32_t byte = 0;
        if (b->at < b->size)
        {
            byte = b->data[b->at];
            if (byte == 0xFFu)
            {
                uint8_t next = b->at + 1u < b->size ? b->data[b->at + 1] : 0xD9u;
                if (next == 0)
                    b->at += 2;
                else
                    byte = 0;
            }
            else
                ++b->at;
        }
        b->bits |= byte << (24 - b->count);
        b->count += 8;
    }
}

static uint32_t bits_take(bits_t *b, int count)
{
    if (!count)
        return 0;
    bits_fill(b);
    uint32_t value = b->bits >> (32 - count);
    b->bits <<= count;
    b->count -= count;
    return value;
}

static int32_t bits_signed(bits_t *b, int count)
{
    if (!count)
        return 0;
    int32_t value = (int32_t)bits_take(b, count);
    return value < 1 << (count - 1) ? value - (1 << count) + 1 : value;
}

static int32_t huffman_decode(bits_t *b, const huffman_t *table)
{
    bits_fill(b);
    uint16_t fast = table->fast[b->bits >> 23];
    if (fast)
    {
        b->bits <<= fast >> 8;
        b->count -= fast >> 8;
        return fast & 0xFF;
    }
    for (int length = 10; length <= 16; ++length)
    {
        int32_t code = (int32_t)(b->bits >> (32 - length));
        if (code <= table->largest[length])
        {
            b->bits <<= length;
            b->count -= length;
            int32_t index = table->first_value[length] + code - table->first_code[length];
            return index < 256 ? table->values[index] : -1;
        }
    }
    return -1;
}

static int16_t *block_at(component_t *c, uint32_t x, uint32_t y)
{
    return c->coefficients + (y * c->blocks_w + x) * 64u;
}

static bool decode_block(jpeg_t *j, component_t *c, int16_t *block, uint32_t start, uint32_t end,
                         uint32_t high, uint32_t low)
{
    bits_t *b = &j->bits;
    const huffman_t *dc = &j->dc[c->dc], *ac = &j->ac[c->ac];
    if (!j->progressive)
    {
        int32_t s = huffman_decode(b, dc);
        if (s < 0 || s > 16)
            return false;
        c->prediction += bits_signed(b, s);
        block[0] = (int16_t)c->prediction;
        for (uint32_t k = 1; k < 64;)
        {
            int32_t rs = huffman_decode(b, ac);
            if (rs < 0)
                return false;
            uint32_t run = (uint32_t)rs >> 4, size = (uint32_t)rs & 15u;
            if (!size)
            {
                if (run != 15)
                    break;
                k += 16;
                continue;
            }
            k += run;
            if (k > 63)
                return false;
            block[zigzag[k++]] = (int16_t)bits_signed(b, (int)size);
        }
        return true;
    }
    if (!start)
    {
        /* DC: the first bits, then one more bit a scan */
        if (!high)
        {
            int32_t s = huffman_decode(b, dc);
            if (s < 0 || s > 16)
                return false;
            c->prediction += bits_signed(b, s);
            block[0] = (int16_t)(c->prediction * (1 << low));
        }
        else if (bits_take(b, 1))
            block[0] = (int16_t)(block[0] | (1 << low));
        return true;
    }
    if (!high)
    {
        if (j->eob_run)
        {
            --j->eob_run;
            return true;
        }
        for (uint32_t k = start; k <= end;)
        {
            int32_t rs = huffman_decode(b, ac);
            if (rs < 0)
                return false;
            uint32_t run = (uint32_t)rs >> 4, size = (uint32_t)rs & 15u;
            if (!size)
            {
                if (run < 15)
                {
                    j->eob_run = (1u << run) - 1u + bits_take(b, (int)run);
                    break;
                }
                k += 16;
                continue;
            }
            k += run;
            if (k > 63)
                return false;
            block[zigzag[k++]] = (int16_t)(bits_signed(b, (int)size) * (1 << low));
        }
        return true;
    }
    /* AC refinement: one more bit of every coefficient that is not zero, and new ones. */
    int32_t plus = 1 << low, minus = -plus;
    uint32_t k = start;
    if (!j->eob_run)
    {
        for (; k <= end; ++k)
        {
            int32_t rs = huffman_decode(b, ac);
            if (rs < 0)
                return false;
            int32_t run = rs >> 4, value = 0;
            if (rs & 15)
                value = bits_take(b, 1) ? plus : minus;
            else if (run != 15)
            {
                j->eob_run = (1u << run) + bits_take(b, run);
                break;
            }
            for (; k <= end; ++k)
            {
                int16_t *coefficient = &block[zigzag[k]];
                if (*coefficient)
                {
                    if (bits_take(b, 1) && !(*coefficient & plus))
                        *coefficient = (int16_t)(*coefficient + (*coefficient >= 0 ? plus : minus));
                }
                else if (--run < 0)
                    break;
            }
            if (value && k <= 63)
                block[zigzag[k]] = (int16_t)value;
        }
    }
    if (j->eob_run)
    {
        for (; k <= end; ++k)
        {
            int16_t *coefficient = &block[zigzag[k]];
            if (*coefficient && bits_take(b, 1) && !(*coefficient & plus))
                *coefficient = (int16_t)(*coefficient + (*coefficient >= 0 ? plus : minus));
        }
        --j->eob_run;
    }
    return true;
}

/* Skips to the next restart marker; false when there is none. */
static bool restart(jpeg_t *j)
{
    bits_t *b = &j->bits;
    while (b->at + 1u < b->size &&
           !(b->data[b->at] == 0xFFu && b->data[b->at + 1] >= 0xD0u && b->data[b->at + 1] <= 0xD7u))
        ++b->at;
    if (b->at + 1u >= b->size)
        return false;
    b->at += 2;
    b->bits = 0;
    b->count = 0;
    j->eob_run = 0;
    for (uint32_t i = 0; i < j->component_count; ++i)
        j->components[i].prediction = 0;
    return true;
}

/* A block of the scan: at 1/8 only its DC coefficient is kept, the rest goes to a scratch block */
static bool decode_unit(jpeg_t *j, component_t *c, uint32_t x, uint32_t y, uint32_t start,
                        uint32_t end, uint32_t high, uint32_t low)
{
    if (!j->eighth)
        return decode_block(j, c, block_at(c, x, y), start, end, high, low);
    static int16_t scratch[64];
    int16_t *dc = c->coefficients + y * c->blocks_w + x;
    fill_bytes(scratch, 0, sizeof(scratch));
    scratch[0] = *dc;
    bool good = decode_block(j, c, scratch, start, end, high, low);
    *dc = scratch[0];
    return good;
}

static bool decode_scan(jpeg_t *j, component_t **scan, uint32_t count, uint32_t start, uint32_t end,
                        uint32_t high, uint32_t low)
{
    j->bits.bits = 0;
    j->bits.count = 0;
    j->eob_run = 0;
    for (uint32_t i = 0; i < j->component_count; ++i)
        j->components[i].prediction = 0;
    uint32_t done = 0;
    if (count == 1)
    {
        /* One component: each block is a unit of its own. */
        component_t *c = scan[0];
        uint32_t across = (c->width + 7u) / 8u, down = (c->height + 7u) / 8u;
        for (uint32_t y = 0; y < down; ++y)
            for (uint32_t x = 0; x < across; ++x)
            {
                if (j->restart_interval && done && done % j->restart_interval == 0 && !restart(j))
                    return false;
                if (!decode_unit(j, c, x, y, start, end, high, low))
                    return false;
                ++done;
            }
        return true;
    }
    for (uint32_t my = 0; my < j->mcus_y; ++my)
        for (uint32_t mx = 0; mx < j->mcus_x; ++mx)
        {
            if (j->restart_interval && done && done % j->restart_interval == 0 && !restart(j))
                return false;
            for (uint32_t i = 0; i < count; ++i)
            {
                component_t *c = scan[i];
                for (uint32_t v = 0; v < c->v; ++v)
                    for (uint32_t h = 0; h < c->h; ++h)
                        if (!decode_unit(j, c, mx * c->h + h, my * c->v + v, start, end, high,
                                         low))
                            return false;
            }
            ++done;
        }
    return true;
}

/* The inverse DCT of libjpeg's jidctint.c: 13 fraction bits, 2 more bits between the passes. */
#define FIX_0_298631336 2446
#define FIX_0_390180644 3196
#define FIX_0_541196100 4433
#define FIX_0_765366865 6270
#define FIX_0_899976223 7373
#define FIX_1_175875602 9633
#define FIX_1_501321110 12299
#define FIX_1_847759065 15137
#define FIX_1_961570560 16069
#define FIX_2_053119869 16819
#define FIX_2_562915447 20995
#define FIX_3_072711026 25172

static void idct_1d(const int32_t *in, int stride, int32_t *out, int out_stride, int shift)
{
    int32_t z2 = in[2 * stride], z3 = in[6 * stride];
    int32_t z1 = (z2 + z3) * FIX_0_541196100;
    int32_t tmp2 = z1 - z3 * FIX_1_847759065, tmp3 = z1 + z2 * FIX_0_765366865;
    int32_t tmp0 = (in[0] + in[4 * stride]) * (1 << 13),
            tmp1 = (in[0] - in[4 * stride]) * (1 << 13);
    int32_t tmp10 = tmp0 + tmp3, tmp13 = tmp0 - tmp3, tmp11 = tmp1 + tmp2, tmp12 = tmp1 - tmp2;
    tmp0 = in[7 * stride];
    tmp1 = in[5 * stride];
    tmp2 = in[3 * stride];
    tmp3 = in[stride];
    z1 = tmp0 + tmp3;
    z2 = tmp1 + tmp2;
    z3 = tmp0 + tmp2;
    int32_t z4 = tmp1 + tmp3, z5 = (z3 + z4) * FIX_1_175875602;
    tmp0 *= FIX_0_298631336;
    tmp1 *= FIX_2_053119869;
    tmp2 *= FIX_3_072711026;
    tmp3 *= FIX_1_501321110;
    z1 *= -FIX_0_899976223;
    z2 *= -FIX_2_562915447;
    z3 = z3 * -FIX_1_961570560 + z5;
    z4 = z4 * -FIX_0_390180644 + z5;
    tmp0 += z1 + z3;
    tmp1 += z2 + z4;
    tmp2 += z2 + z3;
    tmp3 += z1 + z4;
    int32_t round = 1 << (shift - 1);
    out[0] = (tmp10 + tmp3 + round) >> shift;
    out[7 * out_stride] = (tmp10 - tmp3 + round) >> shift;
    out[out_stride] = (tmp11 + tmp2 + round) >> shift;
    out[6 * out_stride] = (tmp11 - tmp2 + round) >> shift;
    out[2 * out_stride] = (tmp12 + tmp1 + round) >> shift;
    out[5 * out_stride] = (tmp12 - tmp1 + round) >> shift;
    out[3 * out_stride] = (tmp13 + tmp0 + round) >> shift;
    out[4 * out_stride] = (tmp13 - tmp0 + round) >> shift;
}

static void idct_block(const int16_t *block, const uint16_t *quant, uint8_t *out, uint32_t stride)
{
    int32_t in[64], work[64], row[8];
    for (int i = 0; i < 64; ++i)
    {
        /* Coefficients of real pictures stay within 2200; damaged ones must not overflow
           the products below. */
        int32_t value = block[i] * (int32_t)quant[i];
        in[i] = value < -4096 ? -4096 : value > 4096 ? 4096 : value;
    }
    for (int x = 0; x < 8; ++x)
        idct_1d(in + x, 8, work + x, 8, 11);
    /* Real pictures stay within 4300 here; above 15500 the second pass would overflow. */
    for (int i = 0; i < 64; ++i)
        work[i] = work[i] < -14000 ? -14000 : work[i] > 14000 ? 14000 : work[i];
    for (int y = 0; y < 8; ++y)
    {
        idct_1d(work + y * 8, 1, row, 1, 18);
        for (int x = 0; x < 8; ++x)
            out[y * stride + (uint32_t)x] = clamp_byte(row[x] + 128);
    }
}

static int32_t jpeg_frame(jpeg_t *j, const uint8_t *s, uint32_t length, uint32_t limit)
{
    if (j->framed || length < 6)
        return PICTURE_DAMAGED;
    if (s[0] != 8)
        return PICTURE_UNSUPPORTED;
    j->height = big16(s + 1);
    j->width = big16(s + 3);
    j->component_count = s[5];
    if (j->component_count != 1 && j->component_count != 3)
        return j->component_count == 4 ? PICTURE_UNSUPPORTED : PICTURE_DAMAGED;
    if (length < 6u + j->component_count * 3u)
        return PICTURE_DAMAGED;
    int32_t result = check_size(j->width, j->height, limit);
    if (result < 0)
        return result;
    j->hmax = j->vmax = 1;
    for (uint32_t i = 0; i < j->component_count; ++i)
    {
        component_t *c = &j->components[i];
        c->id = s[6 + i * 3];
        c->h = s[7 + i * 3] >> 4;
        c->v = s[7 + i * 3] & 15u;
        c->table = s[8 + i * 3];
        if (j->component_count == 1)
            c->h = c->v = 1;
        if (!c->h || c->h > 4 || !c->v || c->v > 4 || c->table > 3)
            return PICTURE_DAMAGED;
        j->hmax = c->h > j->hmax ? c->h : j->hmax;
        j->vmax = c->v > j->vmax ? c->v : j->vmax;
    }
    j->mcus_x = (j->width + 8u * j->hmax - 1u) / (8u * j->hmax);
    j->mcus_y = (j->height + 8u * j->vmax - 1u) / (8u * j->vmax);
    for (uint32_t i = 0; i < j->component_count; ++i)
    {
        component_t *c = &j->components[i];
        if (j->hmax % c->h || j->vmax % c->v)
            return PICTURE_UNSUPPORTED;
        c->width = (j->width * c->h + j->hmax - 1u) / j->hmax;
        c->height = (j->height * c->v + j->vmax - 1u) / j->vmax;
        c->blocks_w = j->mcus_x * c->h;
        c->blocks_h = j->mcus_y * c->v;
        uint32_t blocks = c->blocks_w * c->blocks_h, bytes = blocks * (j->eighth ? 2u : 128u);
        c->coefficients = heap_alloc(bytes);
        if (!c->coefficients)
            return PICTURE_NO_MEMORY;
        fill_bytes(c->coefficients, 0, bytes);
    }
    j->framed = true;
    return 0;
}

static int32_t jpeg_tables(jpeg_t *j, uint8_t marker, const uint8_t *s, uint32_t length)
{
    uint32_t at = 0;
    while (at < length)
    {
        uint32_t kind = s[at] >> 4, slot = s[at] & 15u;
        if (slot > 3)
            return PICTURE_DAMAGED;
        if (marker == 0xDB)
        {
            uint32_t size = kind ? 128u : 64u;
            if (at + 1u + size > length)
                return PICTURE_DAMAGED;
            for (int i = 0; i < 64; ++i)
                j->quant[slot][zigzag[i]] =
                    (uint16_t)(kind ? big16(s + at + 1 + i * 2) : s[at + 1 + i]);
            at += 1u + size;
            continue;
        }
        if (kind > 1 || at + 17u > length)
            return PICTURE_DAMAGED;
        huffman_t *table = kind ? &j->ac[slot] : &j->dc[slot];
        uint32_t total = 0;
        for (int i = 1; i <= 16; ++i)
            total += table->counts[i] = s[at + (uint32_t)i];
        if (total > 256u || at + 17u + total > length)
            return PICTURE_DAMAGED;
        copy_bytes(table->values, s + at + 17, total);
        if (!huffman_build(table))
            return PICTURE_DAMAGED;
        at += 17u + total;
    }
    return 0;
}

static int32_t jpeg_scan(jpeg_t *j, const uint8_t *s, uint32_t length)
{
    if (!j->framed || length < 1 || length < 4u + s[0] * 2u)
        return PICTURE_DAMAGED;
    component_t *scan[3];
    uint32_t count = s[0];
    if (!count || count > j->component_count)
        return PICTURE_DAMAGED;
    for (uint32_t i = 0; i < count; ++i)
    {
        component_t *c = 0;
        for (uint32_t k = 0; k < j->component_count; ++k)
            if (j->components[k].id == s[1 + i * 2])
                c = &j->components[k];
        if (!c)
            return PICTURE_DAMAGED;
        c->dc = s[2 + i * 2] >> 4;
        c->ac = s[2 + i * 2] & 15u;
        if (c->dc > 3 || c->ac > 3)
            return PICTURE_DAMAGED;
        scan[i] = c;
    }
    const uint8_t *tail = s + 1 + count * 2;
    uint32_t start = tail[0], end = tail[1], high = tail[2] >> 4, low = tail[2] & 15u;
    if (!j->progressive)
    {
        start = 0;
        end = 63;
        high = low = 0;
    }
    else if (start > end || end > 63 || (start && count != 1) || low > 13)
        return PICTURE_DAMAGED;
    for (uint32_t i = 0; i < count; ++i)
        if (((!j->progressive || !start) && !high && !j->dc[scan[i]->dc].present) ||
            ((!j->progressive || start) && !j->ac[scan[i]->ac].present))
            return PICTURE_DAMAGED;
    if (j->eighth && start)
    {
        /* AC coefficients are not needed at 1/8: their scan is skipped to the next marker */
        bits_t *b = &j->bits;
        while (b->at + 1u < b->size &&
               !(b->data[b->at] == 0xFFu && b->data[b->at + 1] != 0 &&
                 (b->data[b->at + 1] < 0xD0u || b->data[b->at + 1] > 0xD7u)))
            ++b->at;
        return 0;
    }
    return decode_scan(j, scan, count, start, end, high, low) ? 0 : PICTURE_DAMAGED;
}

/* Samples of component c for each pixel: centered between its own samples, as libjpeg's
   fancy upsampling does for halves. */
static uint32_t sample_place(uint32_t x, uint32_t ratio, uint32_t size, uint32_t *weight)
{
    int32_t place = (int32_t)(((2u * x + 1u) * 256u) / (2u * ratio)) - 128;
    if (place < 0)
    {
        *weight = 0;
        return 0;
    }
    uint32_t at = (uint32_t)place >> 8;
    *weight = at + 1u < size ? (uint32_t)place & 255u : 0;
    return at < size ? at : size - 1u;
}

static int32_t jpeg_output(jpeg_t *j, picture_t *picture)
{
    for (uint32_t i = 0; i < j->component_count; ++i)
    {
        component_t *c = &j->components[i];
        uint32_t side = j->eighth ? 1u : 8u;
        c->stride = c->blocks_w * side;
        c->plane = heap_alloc(c->stride * c->blocks_h * side);
        if (!c->plane)
            return PICTURE_NO_MEMORY;
        for (uint32_t y = 0; y < c->blocks_h; ++y)
            for (uint32_t x = 0; x < c->blocks_w; ++x)
            {
                if (!j->eighth)
                {
                    idct_block(block_at(c, x, y), j->quant[c->table],
                               c->plane + y * 8u * c->stride + x * 8u, c->stride);
                    continue;
                }
                /* The mean of a block is its DC coefficient over 8 */
                int32_t dc = c->coefficients[y * c->blocks_w + x] * (int32_t)j->quant[c->table][0];
                c->plane[y * c->stride + x] = clamp_byte((dc >= 0 ? dc + 4 : dc - 4) / 8 + 128);
            }
        heap_free(c->coefficients);
        c->coefficients = 0;
        if (j->eighth)
        {
            c->width = (c->width + 7u) / 8u;
            c->height = (c->height + 7u) / 8u;
        }
    }
    if (j->eighth)
    {
        j->width = (j->width + 7u) / 8u;
        j->height = (j->height + 7u) / 8u;
    }
    int32_t result = start_picture(picture, j->width, j->height);
    if (result < 0)
        return result;
    bool rgb =
        j->component_count == 3 && ((j->adobe && j->transform == 0) ||
                                    (!j->adobe && !j->jfif && j->components[0].id == 'R' &&
                                     j->components[1].id == 'G' && j->components[2].id == 'B'));
    for (uint32_t y = 0; y < j->height; ++y)
    {
        int32_t values[3] = {0, 0, 0};
        uint32_t rows[3][2], row_weight[3];
        for (uint32_t i = 0; i < j->component_count; ++i)
        {
            component_t *c = &j->components[i];
            rows[i][0] = sample_place(y, j->vmax / c->v, c->height, &row_weight[i]);
            rows[i][1] = row_weight[i] ? rows[i][0] + 1u : rows[i][0];
        }
        for (uint32_t x = 0; x < j->width; ++x)
        {
            for (uint32_t i = 0; i < j->component_count; ++i)
            {
                component_t *c = &j->components[i];
                uint32_t stride = c->stride;
                if (c->h == j->hmax && c->v == j->vmax)
                {
                    values[i] = c->plane[y * stride + x];
                    continue;
                }
                uint32_t weight;
                uint32_t at = sample_place(x, j->hmax / c->h, c->width, &weight),
                         next = weight ? at + 1u : at;
                const uint8_t *top = c->plane + rows[i][0] * stride,
                              *bottom = c->plane + rows[i][1] * stride;
                uint32_t upper = top[at] * (256u - weight) + top[next] * weight;
                uint32_t lower = bottom[at] * (256u - weight) + bottom[next] * weight;
                values[i] =
                    (int32_t)((upper * (256u - row_weight[i]) + lower * row_weight[i] + 32768u) >>
                              16);
            }
            uint32_t pixel;
            if (j->component_count == 1)
                pixel = (uint32_t)values[0] * 0x010101u;
            else if (rgb)
                pixel = (uint32_t)values[0] << 16 | (uint32_t)values[1] << 8 | (uint32_t)values[2];
            else
            {
                int32_t luma = values[0], cb = values[1] - 128, cr = values[2] - 128;
                pixel = (uint32_t)clamp_byte(luma + ((91881 * cr + 32768) >> 16)) << 16 |
                        (uint32_t)clamp_byte(luma + ((-22554 * cb - 46802 * cr + 32768) >> 16))
                            << 8 |
                        clamp_byte(luma + ((116130 * cb + 32768) >> 16));
            }
            picture->pixels[y * j->width + x] = 0xFF000000u | pixel;
        }
    }
    return 0;
}

static bool jpeg_header(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height)
{
    if (size < 4 || data[0] != 0xFF || data[1] != 0xD8)
        return false;
    uint32_t at = 2;
    while (at + 9u < size)
    {
        if (data[at] != 0xFF)
            return false;
        uint8_t marker = data[at + 1];
        if (marker == 0xFF)
        {
            ++at;
            continue;
        }
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
        {
            *height = big16(data + at + 5);
            *width = big16(data + at + 7);
            return true;
        }
        at += 2u + big16(data + at + 2);
    }
    return false;
}

static void jpeg_free(jpeg_t *j)
{
    for (uint32_t i = 0; i < 3; ++i)
    {
        heap_free(j->components[i].coefficients);
        heap_free(j->components[i].plane);
    }
}

static int32_t jpeg_decode(const uint8_t *data, uint32_t size, uint32_t limit, bool eighth,
                           picture_t *picture)
{
    static jpeg_t j;
    j = (jpeg_t){0};
    j.eighth = eighth;
    j.bits.data = data;
    j.bits.size = size;
    uint32_t at = 2;
    int32_t result = 0;
    bool scanned = false;
    while (result == 0 && at + 4u <= size)
    {
        if (data[at] != 0xFF)
        {
            ++at;
            continue;
        }
        uint8_t marker = data[at + 1];
        if (marker == 0xFF || marker == 0 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8))
        {
            at += marker == 0xFF ? 1u : 2u;
            continue;
        }
        if (marker == 0xD9)
            break;
        uint32_t length = big16(data + at + 2);
        if (length < 2 || at + 2u + length > size)
        {
            result = PICTURE_DAMAGED;
            break;
        }
        const uint8_t *segment = data + at + 4;
        uint32_t segment_size = length - 2u;
        at += 2u + length;
        switch (marker)
        {
        case 0xC0:
        case 0xC1:
        case 0xC2:
            j.progressive = marker == 0xC2;
            result = jpeg_frame(&j, segment, segment_size, limit);
            break;
        case 0xC4:
        case 0xDB:
            result = jpeg_tables(&j, marker, segment, segment_size);
            break;
        case 0xDD:
            if (segment_size < 2)
                result = PICTURE_DAMAGED;
            else
                j.restart_interval = big16(segment);
            break;
        case 0xDA:
            j.bits.at = at;
            result = jpeg_scan(&j, segment, segment_size);
            /* A broken scan still leaves what came before it to show. */
            if (result == PICTURE_DAMAGED && scanned)
                result = 0;
            if (result < 0)
                break;
            scanned = true;
            at = j.bits.at;
            break;
        case 0xE0:
            j.jfif = j.jfif || (segment_size >= 5 && same_bytes(segment, "JFIF", 5));
            break;
        case 0xEE:
            if (segment_size >= 12 && same_bytes(segment, "Adobe", 5))
            {
                j.adobe = true;
                j.transform = segment[11];
            }
            break;
        default:
            if ((marker >= 0xC3 && marker <= 0xCF) && marker != 0xC8 && marker != 0xCC)
                result = PICTURE_UNSUPPORTED;
            break;
        }
    }
    if (result == 0 && !scanned)
        result = PICTURE_DAMAGED;
    if (result == 0)
        result = jpeg_output(&j, picture);
    jpeg_free(&j);
    if (result < 0)
        picture_free(picture);
    return result;
}

/* GIF */

static bool gif_header(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height)
{
    if (size < 13 || (!same_bytes(data, "GIF87a", 6) && !same_bytes(data, "GIF89a", 6)))
        return false;
    *width = little16(data + 6);
    *height = little16(data + 8);
    return true;
}

typedef struct
{
    const uint8_t *data;
    uint32_t size;
    uint32_t at;   /* the next byte of the current sub-block */
    uint32_t left; /* bytes left in it */
    uint32_t bits;
    uint32_t count;
} gif_codes_t;

static int32_t gif_code(gif_codes_t *g, uint32_t width)
{
    while (g->count < width)
    {
        if (!g->left)
        {
            if (g->at >= g->size || !g->data[g->at])
                return -1;
            g->left = g->data[g->at++];
        }
        if (g->at >= g->size)
            return -1;
        g->bits |= (uint32_t)g->data[g->at++] << g->count;
        g->count += 8;
        --g->left;
    }
    int32_t code = (int32_t)(g->bits & ((1u << width) - 1u));
    g->bits >>= width;
    g->count -= width;
    return code;
}

/* Unpacks LZW codes into count color indexes; a short stream leaves the rest 0. */
static bool gif_unpack(gif_codes_t *g, uint32_t minimum, uint8_t *out, uint32_t count)
{
    static uint16_t prefix[4096];
    static uint8_t suffix[4096], stack[4097];
    uint32_t clear = 1u << minimum, next = clear + 2u, width = minimum + 1u, written = 0;
    int32_t old = -1;
    uint8_t first = 0;
    for (uint32_t i = 0; i < clear; ++i)
    {
        prefix[i] = 0;
        suffix[i] = (uint8_t)i;
    }
    while (written < count)
    {
        int32_t code = gif_code(g, width);
        if (code < 0 || code == (int32_t)clear + 1)
            break;
        if (code == (int32_t)clear)
        {
            next = clear + 2u;
            width = minimum + 1u;
            old = -1;
            continue;
        }
        uint32_t depth = 0, walk = (uint32_t)code;
        if (old < 0)
        {
            if (walk >= clear)
                return false;
            out[written++] = first = (uint8_t)walk;
            old = code;
            continue;
        }
        if (walk > next || (walk == next && next >= 4096u))
            return false;
        if (walk == next)
        {
            stack[depth++] = first;
            walk = (uint32_t)old;
        }
        while (walk >= clear && depth < 4096u)
        {
            stack[depth++] = suffix[walk];
            walk = prefix[walk];
        }
        stack[depth++] = (uint8_t)walk;
        first = (uint8_t)walk;
        while (depth && written < count)
            out[written++] = stack[--depth];
        if (next < 4096u)
        {
            prefix[next] = (uint16_t)old;
            suffix[next] = first;
            ++next;
            if (next == 1u << width && width < 12u)
                ++width;
        }
        old = code;
    }
    return true;
}

static int32_t gif_decode(const uint8_t *data, uint32_t size, uint32_t limit, picture_t *picture)
{
    uint32_t screen_w = little16(data + 6), screen_h = little16(data + 8);
    uint32_t at = 13, colors[256], color_count = 0;
    static uint32_t global[256];
    uint32_t global_count = 0;
    int32_t transparent = -1;
    if (data[10] & 0x80u)
    {
        global_count = 2u << (data[10] & 7u);
        if (at + global_count * 3u > size)
            return PICTURE_DAMAGED;
        for (uint32_t i = 0; i < global_count; ++i)
            global[i] = 0xFF000000u | (uint32_t)data[at + i * 3] << 16 |
                        (uint32_t)data[at + i * 3 + 1] << 8 | data[at + i * 3 + 2];
        at += global_count * 3u;
    }
    while (at < size)
    {
        uint8_t kind = data[at++];
        if (kind == 0x21)
        {
            if (at >= size)
                break;
            uint8_t label = data[at++];
            if (label == 0xF9 && at + 5u < size && data[at] >= 4 && (data[at + 1] & 1u))
                transparent = data[at + 4];
            while (at < size && data[at])
                at += data[at] + 1u;
            ++at;
            continue;
        }
        if (kind != 0x2C || at + 9u > size)
            break;
        uint32_t left = little16(data + at), top = little16(data + at + 2);
        uint32_t w = little16(data + at + 4), h = little16(data + at + 6);
        uint8_t flags = data[at + 8];
        at += 9;
        if (flags & 0x80u)
        {
            color_count = 2u << (flags & 7u);
            if (at + color_count * 3u > size)
                return PICTURE_DAMAGED;
            for (uint32_t i = 0; i < color_count; ++i)
                colors[i] = 0xFF000000u | (uint32_t)data[at + i * 3] << 16 |
                            (uint32_t)data[at + i * 3 + 1] << 8 | data[at + i * 3 + 2];
            at += color_count * 3u;
        }
        else
        {
            color_count = global_count;
            copy_bytes(colors, global, global_count * 4u);
        }
        if (at >= size || data[at] < 2 || data[at] > 11)
            return PICTURE_DAMAGED;
        uint32_t minimum = data[at++];
        uint32_t width = screen_w > left + w ? screen_w : left + w;
        uint32_t height = screen_h > top + h ? screen_h : top + h;
        int32_t result = check_size(width, height, limit);
        if (result == 0 && (!w || !h))
            result = PICTURE_DAMAGED;
        if (result < 0)
            return result;
        uint8_t *indexes = heap_alloc(w * h);
        if (!indexes)
            return PICTURE_NO_MEMORY;
        fill_bytes(indexes, 0, w * h);
        gif_codes_t codes = {data, size, at, 0, 0, 0};
        if (!gif_unpack(&codes, minimum, indexes, w * h) ||
            (result = start_picture(picture, width, height)) < 0)
        {
            heap_free(indexes);
            return result < 0 ? result : PICTURE_DAMAGED;
        }
        fill_bytes(picture->pixels, 0, width * height * 4u);
        /* Interlaced rows come in four passes. */
        static const uint8_t first_row[4] = {0, 4, 2, 1}, row_step[4] = {8, 8, 4, 2};
        uint32_t pass = 0, row = 0;
        for (uint32_t y = 0; y < h; ++y)
        {
            uint32_t target = y;
            if (flags & 0x40u)
            {
                while (pass < 4 && first_row[pass] + row * row_step[pass] >= h)
                {
                    ++pass;
                    row = 0;
                }
                if (pass == 4)
                    break;
                target = first_row[pass] + row++ * row_step[pass];
            }
            uint32_t *out = picture->pixels + (top + target) * width + left;
            for (uint32_t x = 0; x < w; ++x)
            {
                uint8_t index = indexes[y * w + x];
                if ((int32_t)index != transparent && index < color_count)
                    out[x] = colors[index];
            }
        }
        heap_free(indexes);
        return 0;
    }
    return PICTURE_DAMAGED;
}

/* The decoders */

bool picture_size(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height)
{
    return png_header(data, size, width, height) || jpeg_header(data, size, width, height) ||
           gif_header(data, size, width, height) || webp_header(data, size, width, height);
}

int32_t picture_decode(const uint8_t *data, uint32_t size, uint32_t pixel_limit, picture_t *picture)
{
    *picture = (picture_t){0};
    uint32_t width, height;
    if (png_header(data, size, &width, &height))
        return png_decode(data, size, pixel_limit, picture);
    if (size >= 4 && data[0] == 0xFF && data[1] == 0xD8)
        return jpeg_decode(data, size, pixel_limit, false, picture);
    if (gif_header(data, size, &width, &height))
        return gif_decode(data, size, pixel_limit, picture);
    if (size >= 12 && data[0] == 'R' && data[1] == 'I' && data[8] == 'W' && data[9] == 'E')
        return webp_decode(data, size, pixel_limit, picture);
    return PICTURE_UNKNOWN;
}

int32_t picture_decode_small(const uint8_t *data, uint32_t size, uint32_t pixel_limit,
                             uint32_t width, uint32_t height, picture_t *picture)
{
    uint32_t full_w, full_h;
    if (size >= 4 && data[0] == 0xFF && data[1] == 0xD8 && jpeg_header(data, size, &full_w, &full_h) &&
        full_w / 8u >= width && full_h / 8u >= height)
    {
        *picture = (picture_t){0};
        return jpeg_decode(data, size, pixel_limit, true, picture);
    }
    return picture_decode(data, size, pixel_limit, picture);
}

void picture_free(picture_t *picture)
{
    heap_free(picture->pixels);
    *picture = (picture_t){0};
}

/* Scaling works on one side at a time. Colors are weighted by their alpha while they are mixed,
   so that transparent pixels lend no color to their neighbours. */

static uint32_t premultiply(uint32_t color)
{
    uint32_t a = color >> 24;
    if (a == 255)
        return color;
    uint32_t r = (color >> 16 & 255u) * a, g = (color >> 8 & 255u) * a, b = (color & 255u) * a;
    return a << 24 | (r + 127u) / 255u << 16 | (g + 127u) / 255u << 8 | (b + 127u) / 255u;
}

static uint32_t unpremultiply(uint32_t color)
{
    uint32_t a = color >> 24;
    if (a == 255 || !a)
        return a ? color : 0;
    uint32_t r = ((color >> 16 & 255u) * 255u + a / 2u) / a,
             g = ((color >> 8 & 255u) * 255u + a / 2u) / a,
             b = ((color & 255u) * 255u + a / 2u) / a;
    return a << 24 | (r > 255u ? 255u : r) << 16 | (g > 255u ? 255u : g) << 8 |
           (b > 255u ? 255u : b);
}

/* count pixels, step apart, become size pixels: when there are fewer, each is the average of
   the part of the line it covers; when there are more, a mix of the two nearest. */
static void scale_line(const uint32_t *in, uint32_t in_step, uint32_t count, uint32_t *out,
                       uint32_t out_step, uint32_t size, bool first_pass)
{
    for (uint32_t i = 0; i < size; ++i)
    {
        uint32_t sum[4] = {0, 0, 0, 0}, total;
        if (size == count)
        {
            uint32_t c = in[i * in_step];
            out[i * out_step] = first_pass ? premultiply(c) : c;
            continue;
        }
        if (size < count)
        {
            /* In 1/size of a source pixel, the target pixel covers [start, end). */
            uint32_t start = i * count, end = start + count;
            for (uint32_t j = start / size; j < count && j * size < end; ++j)
            {
                uint32_t from = j * size > start ? j * size : start;
                uint32_t to = (j + 1) * size < end ? (j + 1) * size : end;
                uint32_t c = in[j * in_step];
                if (first_pass)
                    c = premultiply(c);
                for (unsigned k = 0; k < 4; ++k)
                    sum[k] += (to - from) * (c >> (24 - 8 * k) & 255u);
            }
            total = count;
        }
        else
        {
            /* The centre of the target pixel in source pixels, in 1/256. */
            uint32_t twice = (2 * i + 1) * count;
            int32_t place = (int32_t)(twice / size * 128u + twice % size * 128u / size) - 128;
            uint32_t at = place > 0 ? (uint32_t)place : 0;
            uint32_t j = at >> 8, part = at & 255u;
            uint32_t c0 = in[j * in_step], c1 = in[(j + 1 < count ? j + 1 : j) * in_step];
            if (first_pass)
            {
                c0 = premultiply(c0);
                c1 = premultiply(c1);
            }
            for (unsigned k = 0; k < 4; ++k)
                sum[k] = (256u - part) * (c0 >> (24 - 8 * k) & 255u) +
                         part * (c1 >> (24 - 8 * k) & 255u);
            total = 256;
        }
        uint32_t color = 0;
        for (unsigned k = 0; k < 4; ++k)
            color = color << 8 | (sum[k] + total / 2u) / total;
        out[i * out_step] = color;
    }
}

int32_t picture_scale(const picture_t *source, uint32_t width, uint32_t height, picture_t *target)
{
    *target = (picture_t){0};
    int32_t result = check_size(source->width, source->height, SCALE_LIMIT);
    if (result < 0 || !source->pixels)
        return result < 0 ? result : PICTURE_DAMAGED;
    result = check_size(width, height, SCALE_LIMIT);
    if (result < 0 || (result = check_size(width, source->height, SCALE_LIMIT)) < 0)
        return result;
    uint32_t *middle = heap_alloc(width * source->height * 4u);
    if (!middle)
        return PICTURE_NO_MEMORY;
    if ((result = start_picture(target, width, height)) < 0)
    {
        heap_free(middle);
        return result;
    }
    for (uint32_t y = 0; y < source->height; ++y)
        scale_line(source->pixels + y * source->width, 1, source->width, middle + y * width, 1,
                   width, true);
    for (uint32_t x = 0; x < width; ++x)
        scale_line(middle + x, width, source->height, target->pixels + x, width, height, false);
    heap_free(middle);
    for (uint32_t i = 0; i < width * height; ++i)
        target->pixels[i] = unpremultiply(target->pixels[i]);
    return 0;
}
