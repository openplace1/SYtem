#include "crypto.h"

/* ChaCha20, Poly1305 and the AEAD built from them (RFC 8439). Poly1305 keeps its numbers in
   five 26-bit limbs, so every product fits into 64 bits. */

static uint32_t load(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

static void store(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t rotate(uint32_t value, unsigned bits)
{
    return value << bits | value >> (32 - bits);
}

#define QUARTER(a, b, c, d)                                                                        \
    do                                                                                             \
    {                                                                                              \
        a += b;                                                                                    \
        d = rotate(d ^ a, 16);                                                                     \
        c += d;                                                                                    \
        b = rotate(b ^ c, 12);                                                                     \
        a += b;                                                                                    \
        d = rotate(d ^ a, 8);                                                                      \
        c += d;                                                                                    \
        b = rotate(b ^ c, 7);                                                                      \
    } while (0)

void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                    uint8_t output[64])
{
    uint32_t state[16] = {0x61707865, 0x3320646E, 0x79622D32, 0x6B206574};
    for (unsigned i = 0; i < 8; ++i)
        state[4 + i] = load(key + 4 * i);
    state[12] = counter;
    for (unsigned i = 0; i < 3; ++i)
        state[13 + i] = load(nonce + 4 * i);
    uint32_t x[16];
    for (unsigned i = 0; i < 16; ++i)
        x[i] = state[i];
    for (unsigned round = 0; round < 10; ++round)
    {
        QUARTER(x[0], x[4], x[8], x[12]);
        QUARTER(x[1], x[5], x[9], x[13]);
        QUARTER(x[2], x[6], x[10], x[14]);
        QUARTER(x[3], x[7], x[11], x[15]);
        QUARTER(x[0], x[5], x[10], x[15]);
        QUARTER(x[1], x[6], x[11], x[12]);
        QUARTER(x[2], x[7], x[8], x[13]);
        QUARTER(x[3], x[4], x[9], x[14]);
    }
    for (unsigned i = 0; i < 16; ++i)
        store(output + 4 * i, x[i] + state[i]);
    crypto_wipe(x, sizeof(x));
    crypto_wipe(state, sizeof(state));
}

void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                  const uint8_t *input, uint8_t *output, uint32_t size)
{
    uint8_t stream[64];
    while (size)
    {
        chacha20_block(key, counter++, nonce, stream);
        uint32_t part = size < 64 ? size : 64;
        for (uint32_t i = 0; i < part; ++i)
            output[i] = input[i] ^ stream[i];
        input += part;
        output += part;
        size -= part;
    }
    crypto_wipe(stream, sizeof(stream));
}

typedef struct
{
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buffer[16];
    uint32_t used;
} poly_t;

static void poly_start(poly_t *poly, const uint8_t key[32])
{
    /* r is clamped as RFC 8439 says. */
    poly->r[0] = load(key) & 0x3FFFFFF;
    poly->r[1] = load(key + 3) >> 2 & 0x3FFFF03;
    poly->r[2] = load(key + 6) >> 4 & 0x3FFC0FF;
    poly->r[3] = load(key + 9) >> 6 & 0x3F03FFF;
    poly->r[4] = load(key + 12) >> 8 & 0x00FFFFF;
    for (unsigned i = 0; i < 5; ++i)
        poly->h[i] = 0;
    for (unsigned i = 0; i < 4; ++i)
        poly->pad[i] = load(key + 16 + 4 * i);
    poly->used = 0;
}

/* h = (h + block) * r mod 2^130 - 5; final is 0 for the last, padded block. */
static void poly_block(poly_t *poly, const uint8_t block[16], uint32_t high_bit)
{
    uint32_t r0 = poly->r[0], r1 = poly->r[1], r2 = poly->r[2], r3 = poly->r[3], r4 = poly->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = poly->h[0] + (load(block) & 0x3FFFFFF);
    uint32_t h1 = poly->h[1] + (load(block + 3) >> 2 & 0x3FFFFFF);
    uint32_t h2 = poly->h[2] + (load(block + 6) >> 4 & 0x3FFFFFF);
    uint32_t h3 = poly->h[3] + (load(block + 9) >> 6 & 0x3FFFFFF);
    uint32_t h4 = poly->h[4] + (load(block + 12) >> 8 | high_bit);
    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 +
                  (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 +
                  (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 +
                  (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 +
                  (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 +
                  (uint64_t)h4 * r0;
    uint32_t carry = (uint32_t)(d0 >> 26);
    h0 = (uint32_t)d0 & 0x3FFFFFF;
    d1 += carry;
    carry = (uint32_t)(d1 >> 26);
    h1 = (uint32_t)d1 & 0x3FFFFFF;
    d2 += carry;
    carry = (uint32_t)(d2 >> 26);
    h2 = (uint32_t)d2 & 0x3FFFFFF;
    d3 += carry;
    carry = (uint32_t)(d3 >> 26);
    h3 = (uint32_t)d3 & 0x3FFFFFF;
    d4 += carry;
    carry = (uint32_t)(d4 >> 26);
    h4 = (uint32_t)d4 & 0x3FFFFFF;
    h0 += carry * 5;
    carry = h0 >> 26;
    h0 &= 0x3FFFFFF;
    h1 += carry;
    poly->h[0] = h0;
    poly->h[1] = h1;
    poly->h[2] = h2;
    poly->h[3] = h3;
    poly->h[4] = h4;
}

static void poly_add(poly_t *poly, const uint8_t *data, uint32_t size)
{
    while (size)
    {
        if (!poly->used && size >= 16)
        {
            poly_block(poly, data, 1u << 24);
            data += 16;
            size -= 16;
            continue;
        }
        uint32_t part = 16 - poly->used < size ? 16 - poly->used : size;
        for (uint32_t i = 0; i < part; ++i)
            poly->buffer[poly->used + i] = data[i];
        poly->used += part;
        data += part;
        size -= part;
        if (poly->used == 16)
        {
            poly_block(poly, poly->buffer, 1u << 24);
            poly->used = 0;
        }
    }
}

static void poly_finish(poly_t *poly, uint8_t tag[16])
{
    if (poly->used)
    {
        /* The last block gets a 1 after its bytes instead of the bit above 128. */
        poly->buffer[poly->used] = 1;
        for (uint32_t i = poly->used + 1; i < 16; ++i)
            poly->buffer[i] = 0;
        poly_block(poly, poly->buffer, 0);
    }
    uint32_t h0 = poly->h[0], h1 = poly->h[1], h2 = poly->h[2], h3 = poly->h[3], h4 = poly->h[4];
    uint32_t carry = h1 >> 26;
    h1 &= 0x3FFFFFF;
    h2 += carry;
    carry = h2 >> 26;
    h2 &= 0x3FFFFFF;
    h3 += carry;
    carry = h3 >> 26;
    h3 &= 0x3FFFFFF;
    h4 += carry;
    carry = h4 >> 26;
    h4 &= 0x3FFFFFF;
    h0 += carry * 5;
    carry = h0 >> 26;
    h0 &= 0x3FFFFFF;
    h1 += carry;
    /* g = h + 5 - 2^130; h takes g when that does not go below zero. */
    uint32_t g0 = h0 + 5;
    carry = g0 >> 26;
    g0 &= 0x3FFFFFF;
    uint32_t g1 = h1 + carry;
    carry = g1 >> 26;
    g1 &= 0x3FFFFFF;
    uint32_t g2 = h2 + carry;
    carry = g2 >> 26;
    g2 &= 0x3FFFFFF;
    uint32_t g3 = h3 + carry;
    carry = g3 >> 26;
    g3 &= 0x3FFFFFF;
    uint32_t g4 = h4 + carry - (1u << 26);
    uint32_t mask = (g4 >> 31) - 1; /* all ones when g4 did not go below zero */
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);
    /* h mod 2^128, then plus the pad. */
    uint32_t w0 = h0 | h1 << 26;
    uint32_t w1 = h1 >> 6 | h2 << 20;
    uint32_t w2 = h2 >> 12 | h3 << 14;
    uint32_t w3 = h3 >> 18 | h4 << 8;
    uint64_t sum = (uint64_t)w0 + poly->pad[0];
    store(tag, (uint32_t)sum);
    sum = (uint64_t)w1 + poly->pad[1] + (sum >> 32);
    store(tag + 4, (uint32_t)sum);
    sum = (uint64_t)w2 + poly->pad[2] + (sum >> 32);
    store(tag + 8, (uint32_t)sum);
    sum = (uint64_t)w3 + poly->pad[3] + (sum >> 32);
    store(tag + 12, (uint32_t)sum);
    crypto_wipe(poly, sizeof(*poly));
}

void poly1305(const uint8_t key[32], const uint8_t *data, uint32_t size, uint8_t tag[16])
{
    poly_t poly;
    poly_start(&poly, key);
    poly_add(&poly, data, size);
    poly_finish(&poly, tag);
}

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     uint32_t aad_size, const uint8_t *ciphertext, uint32_t size, uint8_t tag[16])
{
    uint8_t block[64];
    chacha20_block(key, 0, nonce, block);
    poly_t poly;
    poly_start(&poly, block);
    static const uint8_t zeros[16];
    poly_add(&poly, aad, aad_size);
    poly_add(&poly, zeros, (16 - aad_size % 16) % 16);
    poly_add(&poly, ciphertext, size);
    poly_add(&poly, zeros, (16 - size % 16) % 16);
    uint8_t lengths[16] = {0};
    store(lengths, aad_size);
    store(lengths + 8, size);
    poly_add(&poly, lengths, 16);
    poly_finish(&poly, tag);
    crypto_wipe(block, sizeof(block));
}

void chachapoly_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     uint32_t aad_size, const uint8_t *input, uint32_t size, uint8_t *output,
                     uint8_t tag[16])
{
    chacha20_xor(key, 1, nonce, input, output, size);
    aead_tag(key, nonce, aad, aad_size, output, size, tag);
}

bool chachapoly_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     uint32_t aad_size, const uint8_t *input, uint32_t size, const uint8_t tag[16],
                     uint8_t *output)
{
    uint8_t expected[16];
    aead_tag(key, nonce, aad, aad_size, input, size, expected);
    if (!crypto_equal(expected, tag, 16))
        return false;
    chacha20_xor(key, 1, nonce, input, output, size);
    return true;
}
