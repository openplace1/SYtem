#include "inflate.h"

/* Huffman codes are decoded one bit at a time from the counts of codes of each length, the
   way canonical codes are built; that needs no large tables. */

#define MAX_BITS 15
#define LENGTH_CODES 286
#define DISTANCE_CODES 30
#define FIXED_LENGTH_CODES 288

typedef struct
{
    const uint8_t *input;
    uint32_t size;
    uint32_t position;
    uint32_t bits;
    uint32_t bit_count;
    uint8_t *output;
    uint32_t capacity;
    uint32_t written;
    int32_t error;
} state_t;

typedef struct
{
    uint16_t count[MAX_BITS + 1];
    uint16_t symbol[FIXED_LENGTH_CODES];
} huffman_t;

static const uint16_t length_base[29] = {3,  4,  5,  6,   7,   8,   9,   10,  11, 13,
                                         15, 17, 19, 23,  27,  31,  35,  43,  51, 59,
                                         67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t length_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                         2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t distance_base[30] = {
    1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t distance_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                           6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const uint8_t length_order[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                         11, 4,  12, 3, 13, 2, 14, 1, 15};

static uint32_t take_bits(state_t *s, uint32_t count)
{
    uint32_t value = s->bits;
    while (s->bit_count < count)
    {
        if (s->position >= s->size)
        {
            s->error = INFLATE_SHORT;
            return 0;
        }
        value |= (uint32_t)s->input[s->position++] << s->bit_count;
        s->bit_count += 8;
    }
    s->bits = count < 32 ? value >> count : 0;
    s->bit_count -= count;
    return count < 32 ? value & ((1u << count) - 1u) : value;
}

/* Returns the symbol, or -1 for a code the table does not have or data that ended. */
static int32_t decode(state_t *s, const huffman_t *table)
{
    int32_t code = 0, first = 0, index = 0;
    for (unsigned length = 1; length <= MAX_BITS; ++length)
    {
        code |= (int32_t)take_bits(s, 1);
        if (s->error)
            return -1;
        int32_t count = table->count[length];
        if (code - count < first)
            return table->symbol[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    return -1;
}

/* Returns 0 for a complete code, a positive number for an incomplete one and a negative one
   for a code with too many symbols of some length. */
static int32_t build(huffman_t *table, const uint8_t *lengths, unsigned count)
{
    uint16_t offsets[MAX_BITS + 1];
    for (unsigned length = 0; length <= MAX_BITS; ++length)
        table->count[length] = 0;
    for (unsigned symbol = 0; symbol < count; ++symbol)
        ++table->count[lengths[symbol]];
    if (table->count[0] == count)
        return 0;
    int32_t left = 1;
    for (unsigned length = 1; length <= MAX_BITS; ++length)
    {
        left <<= 1;
        left -= table->count[length];
        if (left < 0)
            return left;
    }
    offsets[1] = 0;
    for (unsigned length = 1; length < MAX_BITS; ++length)
        offsets[length + 1] = (uint16_t)(offsets[length] + table->count[length]);
    for (unsigned symbol = 0; symbol < count; ++symbol)
        if (lengths[symbol])
            table->symbol[offsets[lengths[symbol]]++] = (uint16_t)symbol;
    return left;
}

static void put(state_t *s, uint8_t byte)
{
    if (s->written >= s->capacity)
    {
        s->error = INFLATE_TOO_BIG;
        return;
    }
    s->output[s->written++] = byte;
}

static void stored(state_t *s)
{
    s->bits = 0;
    s->bit_count = 0;
    if (s->position + 4 > s->size)
    {
        s->error = INFLATE_SHORT;
        return;
    }
    const uint8_t *header = s->input + s->position;
    uint32_t length = (uint32_t)header[0] | (uint32_t)header[1] << 8;
    uint32_t check = (uint32_t)header[2] | (uint32_t)header[3] << 8;
    s->position += 4;
    if ((length ^ 0xFFFFu) != check)
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    if (length > s->size - s->position)
    {
        s->error = INFLATE_SHORT;
        return;
    }
    if (length > s->capacity - s->written)
    {
        s->error = INFLATE_TOO_BIG;
        return;
    }
    for (uint32_t i = 0; i < length; ++i)
        s->output[s->written++] = s->input[s->position++];
}

static void codes(state_t *s, const huffman_t *lengths, const huffman_t *distances)
{
    for (;;)
    {
        int32_t symbol = decode(s, lengths);
        if (s->error)
            return;
        if (symbol < 0)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        if (symbol < 256)
        {
            put(s, (uint8_t)symbol);
            if (s->error)
                return;
            continue;
        }
        if (symbol == 256)
            return;
        symbol -= 257;
        if (symbol >= 29)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        uint32_t length = length_base[symbol] + take_bits(s, length_extra[symbol]);
        int32_t code = decode(s, distances);
        if (s->error)
            return;
        if (code < 0 || code >= 30)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        uint32_t distance = distance_base[code] + take_bits(s, distance_extra[code]);
        if (s->error)
            return;
        if (distance > s->written)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        if (length > s->capacity - s->written)
        {
            s->error = INFLATE_TOO_BIG;
            return;
        }
        /* The copy may overlap what it writes, so it goes byte by byte. */
        uint8_t *to = s->output + s->written;
        const uint8_t *from = to - distance;
        for (uint32_t i = 0; i < length; ++i)
            to[i] = from[i];
        s->written += length;
    }
}

static void fixed(state_t *s)
{
    static bool ready;
    static huffman_t lengths, distances;
    if (!ready)
    {
        uint8_t sizes[FIXED_LENGTH_CODES];
        unsigned symbol = 0;
        for (; symbol < 144; ++symbol)
            sizes[symbol] = 8;
        for (; symbol < 256; ++symbol)
            sizes[symbol] = 9;
        for (; symbol < 280; ++symbol)
            sizes[symbol] = 7;
        for (; symbol < FIXED_LENGTH_CODES; ++symbol)
            sizes[symbol] = 8;
        (void)build(&lengths, sizes, FIXED_LENGTH_CODES);
        for (symbol = 0; symbol < DISTANCE_CODES; ++symbol)
            sizes[symbol] = 5;
        (void)build(&distances, sizes, DISTANCE_CODES);
        ready = true;
    }
    codes(s, &lengths, &distances);
}

static void dynamic(state_t *s)
{
    static huffman_t lengths, distances;
    uint8_t sizes[LENGTH_CODES + DISTANCE_CODES];
    uint32_t length_count = take_bits(s, 5) + 257u;
    uint32_t distance_count = take_bits(s, 5) + 1u;
    uint32_t code_count = take_bits(s, 4) + 4u;
    if (s->error)
        return;
    if (length_count > LENGTH_CODES || distance_count > DISTANCE_CODES)
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    for (unsigned i = 0; i < 19; ++i)
        sizes[length_order[i]] = i < code_count ? (uint8_t)take_bits(s, 3) : 0;
    if (s->error)
        return;
    if (build(&lengths, sizes, 19) != 0)
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    for (uint32_t index = 0; index < length_count + distance_count;)
    {
        int32_t symbol = decode(s, &lengths);
        if (s->error)
            return;
        if (symbol < 0)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        if (symbol < 16)
        {
            sizes[index++] = (uint8_t)symbol;
            continue;
        }
        uint8_t value = 0;
        uint32_t repeat;
        if (symbol == 16)
        {
            if (!index)
            {
                s->error = INFLATE_BAD_DATA;
                return;
            }
            value = sizes[index - 1];
            repeat = 3u + take_bits(s, 2);
        }
        else if (symbol == 17)
            repeat = 3u + take_bits(s, 3);
        else
            repeat = 11u + take_bits(s, 7);
        if (s->error)
            return;
        if (index + repeat > length_count + distance_count)
        {
            s->error = INFLATE_BAD_DATA;
            return;
        }
        while (repeat--)
            sizes[index++] = value;
    }
    /* Without a code for the end of the block the data could never end. */
    if (!sizes[256])
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    /* An incomplete code is allowed only when it has a single symbol. */
    int32_t left = build(&lengths, sizes, length_count);
    if (left < 0 || (left > 0 && length_count - lengths.count[0] != 1))
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    left = build(&distances, sizes + length_count, distance_count);
    if (left < 0 || (left > 0 && distance_count - distances.count[0] != 1))
    {
        s->error = INFLATE_BAD_DATA;
        return;
    }
    codes(s, &lengths, &distances);
}

int32_t inflate_raw(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity,
                    uint32_t *used)
{
    state_t s = {.input = input, .size = size, .output = output, .capacity = capacity};
    bool last = false;
    while (!last && !s.error)
    {
        last = take_bits(&s, 1) != 0;
        uint32_t type = take_bits(&s, 2);
        if (s.error)
            break;
        if (type == 0)
            stored(&s);
        else if (type == 1)
            fixed(&s);
        else if (type == 2)
            dynamic(&s);
        else
            s.error = INFLATE_BAD_DATA;
    }
    if (s.error)
        return s.error;
    if (used)
        *used = s.position;
    return (int32_t)s.written;
}

uint32_t crc32_update(uint32_t crc, const uint8_t *bytes, uint32_t size)
{
    static uint32_t table[256];
    if (!table[1])
        for (uint32_t n = 0; n < 256; ++n)
        {
            uint32_t value = n;
            for (unsigned bit = 0; bit < 8; ++bit)
                value = value & 1u ? 0xEDB88320u ^ value >> 1 : value >> 1;
            table[n] = value;
        }
    crc = ~crc;
    for (uint32_t i = 0; i < size; ++i)
        crc = table[(crc ^ bytes[i]) & 0xFFu] ^ crc >> 8;
    return ~crc;
}

uint32_t adler32_update(uint32_t adler, const uint8_t *bytes, uint32_t size)
{
    uint32_t a = adler & 0xFFFFu, b = adler >> 16;
    while (size)
    {
        /* 5552 bytes cannot overflow the sums before they are reduced. */
        uint32_t part = size < 5552u ? size : 5552u;
        size -= part;
        while (part--)
        {
            a += *bytes++;
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    return b << 16 | a;
}

static uint32_t little32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

/* Returns where the DEFLATE data starts after the gzip header, or 0. */
static uint32_t gzip_header(const uint8_t *input, uint32_t size)
{
    if (size < 18 || input[0] != 0x1F || input[1] != 0x8B || input[2] != 8 || (input[3] & 0xE0u))
        return 0;
    uint8_t flags = input[3];
    uint32_t at = 10;
    if (flags & 4u)
    {
        if (at + 2 > size)
            return 0;
        at += 2u + ((uint32_t)input[at] | (uint32_t)input[at + 1] << 8);
    }
    for (uint8_t flag = 8; flag <= 16; flag = (uint8_t)(flag << 1))
        if (flags & flag)
        {
            while (at < size && input[at])
                ++at;
            ++at;
        }
    if (flags & 2u)
        at += 2;
    return at + 8 <= size ? at : 0;
}

uint32_t gzip_size(const uint8_t *input, uint32_t size)
{
    return gzip_header(input, size) ? little32(input + size - 4) : 0;
}

int32_t gzip_unpack(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity)
{
    uint32_t at = gzip_header(input, size);
    if (!at)
        return INFLATE_BAD_DATA;
    uint32_t used = 0;
    int32_t written = inflate_raw(input + at, size - at - 8, output, capacity, &used);
    if (written < 0)
        return written;
    const uint8_t *trailer = input + at + used;
    if (little32(trailer) != crc32_update(0, output, (uint32_t)written) ||
        little32(trailer + 4) != (uint32_t)written)
        return INFLATE_BAD_DATA;
    return written;
}

int32_t zlib_unpack(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity)
{
    if (size < 6 || (input[0] & 15u) != 8 || (input[0] >> 4) > 7 ||
        ((uint32_t)input[0] << 8 | input[1]) % 31u || (input[1] & 0x20u))
        return INFLATE_BAD_DATA;
    uint32_t used = 0;
    int32_t written = inflate_raw(input + 2, size - 6, output, capacity, &used);
    if (written < 0)
        return written;
    const uint8_t *trailer = input + 2 + used;
    uint32_t expected = (uint32_t)trailer[0] << 24 | (uint32_t)trailer[1] << 16 |
                        (uint32_t)trailer[2] << 8 | trailer[3];
    return adler32_update(1, output, (uint32_t)written) == expected ? written : INFLATE_BAD_DATA;
}
