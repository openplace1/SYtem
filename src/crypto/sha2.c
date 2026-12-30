#include "crypto.h"

/* SHA-256, SHA-384 and SHA-512 (FIPS 180-4), HMAC and HKDF. */

static const uint32_t k256[64] = {
    0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
    0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
    0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
    0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
    0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
    0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
    0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
    0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2};

static const uint64_t k512[80] = {
    0x428A2F98D728AE22, 0x7137449123EF65CD, 0xB5C0FBCFEC4D3B2F, 0xE9B5DBA58189DBBC,
    0x3956C25BF348B538, 0x59F111F1B605D019, 0x923F82A4AF194F9B, 0xAB1C5ED5DA6D8118,
    0xD807AA98A3030242, 0x12835B0145706FBE, 0x243185BE4EE4B28C, 0x550C7DC3D5FFB4E2,
    0x72BE5D74F27B896F, 0x80DEB1FE3B1696B1, 0x9BDC06A725C71235, 0xC19BF174CF692694,
    0xE49B69C19EF14AD2, 0xEFBE4786384F25E3, 0x0FC19DC68B8CD5B5, 0x240CA1CC77AC9C65,
    0x2DE92C6F592B0275, 0x4A7484AA6EA6E483, 0x5CB0A9DCBD41FBD4, 0x76F988DA831153B5,
    0x983E5152EE66DFAB, 0xA831C66D2DB43210, 0xB00327C898FB213F, 0xBF597FC7BEEF0EE4,
    0xC6E00BF33DA88FC2, 0xD5A79147930AA725, 0x06CA6351E003826F, 0x142929670A0E6E70,
    0x27B70A8546D22FFC, 0x2E1B21385C26C926, 0x4D2C6DFC5AC42AED, 0x53380D139D95B3DF,
    0x650A73548BAF63DE, 0x766A0ABB3C77B2A8, 0x81C2C92E47EDAEE6, 0x92722C851482353B,
    0xA2BFE8A14CF10364, 0xA81A664BBC423001, 0xC24B8B70D0F89791, 0xC76C51A30654BE30,
    0xD192E819D6EF5218, 0xD69906245565A910, 0xF40E35855771202A, 0x106AA07032BBD1B8,
    0x19A4C116B8D2D0C8, 0x1E376C085141AB53, 0x2748774CDF8EEB99, 0x34B0BCB5E19B48A8,
    0x391C0CB3C5C95A63, 0x4ED8AA4AE3418ACB, 0x5B9CCA4F7763E373, 0x682E6FF3D6B2B8A3,
    0x748F82EE5DEFB2FC, 0x78A5636F43172F60, 0x84C87814A1F0AB72, 0x8CC702081A6439EC,
    0x90BEFFFA23631E28, 0xA4506CEBDE82BDE9, 0xBEF9A3F7B2C67915, 0xC67178F2E372532B,
    0xCA273ECEEA26619C, 0xD186B8C721C0C207, 0xEADA7DD6CDE0EB1E, 0xF57D4F7FEE6ED178,
    0x06F067AA72176FBA, 0x0A637DC5A2C898A6, 0x113F9804BEF90DAE, 0x1B710B35131C471B,
    0x28DB77F523047D84, 0x32CAAB7B40C72493, 0x3C9EBE0A15C9BEBC, 0x431D67C49C100D4C,
    0x4CC5D4BECB3E42B6, 0x597F299CFC657E2A, 0x5FCB6FAB3AD6FAEC, 0x6C44198C4A475817};

static uint32_t rotate32(uint32_t value, unsigned bits)
{
    return value >> bits | value << (32 - bits);
}

static uint64_t rotate64(uint64_t value, unsigned bits)
{
    return value >> bits | value << (64 - bits);
}

static uint32_t load32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 | bytes[3];
}

static uint64_t load64(const uint8_t *bytes)
{
    return (uint64_t)load32(bytes) << 32 | load32(bytes + 4);
}

static void store32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

static void store64(uint8_t *bytes, uint64_t value)
{
    store32(bytes, (uint32_t)(value >> 32));
    store32(bytes + 4, (uint32_t)value);
}

static void sha256_block(uint32_t state[8], const uint8_t block[64])
{
    uint32_t w[64];
    for (unsigned i = 0; i < 16; ++i)
        w[i] = load32(block + 4 * i);
    for (unsigned i = 16; i < 64; ++i)
    {
        uint32_t s0 = rotate32(w[i - 15], 7) ^ rotate32(w[i - 15], 18) ^ w[i - 15] >> 3;
        uint32_t s1 = rotate32(w[i - 2], 17) ^ rotate32(w[i - 2], 19) ^ w[i - 2] >> 10;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (unsigned i = 0; i < 64; ++i)
    {
        uint32_t t1 = h + (rotate32(e, 6) ^ rotate32(e, 11) ^ rotate32(e, 25)) +
                      ((e & f) ^ (~e & g)) + k256[i] + w[i];
        uint32_t t2 =
            (rotate32(a, 2) ^ rotate32(a, 13) ^ rotate32(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

void sha256_start(sha256_t *context)
{
    static const uint32_t initial[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
                                        0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
    for (unsigned i = 0; i < 8; ++i)
        context->state[i] = initial[i];
    context->length = 0;
    context->used = 0;
}

static void add64(sha256_t *context, const void *data, uint32_t size,
                  void (*block)(uint32_t state[8], const uint8_t block[64]))
{
    const uint8_t *bytes = data;
    context->length += size;
    while (size)
    {
        if (!context->used && size >= 64)
        {
            block(context->state, bytes);
            bytes += 64;
            size -= 64;
            continue;
        }
        uint32_t part = 64 - context->used < size ? 64 - context->used : size;
        for (uint32_t i = 0; i < part; ++i)
            context->block[context->used + i] = bytes[i];
        context->used += part;
        bytes += part;
        size -= part;
        if (context->used == 64)
        {
            block(context->state, context->block);
            context->used = 0;
        }
    }
}

void sha256_add(sha256_t *context, const void *data, uint32_t size)
{
    add64(context, data, size, sha256_block);
}

void sha256_finish(sha256_t *context, uint8_t digest[SHA256_SIZE])
{
    uint64_t bits = context->length * 8u;
    uint8_t padding[72] = {0x80};
    uint32_t count = context->used < 56 ? 56 - context->used : 120 - context->used;
    store64(padding + count, bits);
    sha256_add(context, padding, count + 8);
    for (unsigned i = 0; i < 8; ++i)
        store32(digest + 4 * i, context->state[i]);
}

void sha256(const void *data, uint32_t size, uint8_t digest[SHA256_SIZE])
{
    sha256_t context;
    sha256_start(&context);
    sha256_add(&context, data, size);
    sha256_finish(&context, digest);
}

static void sha512_block(uint64_t state[8], const uint8_t block[128])
{
    uint64_t w[80];
    for (unsigned i = 0; i < 16; ++i)
        w[i] = load64(block + 8 * i);
    for (unsigned i = 16; i < 80; ++i)
    {
        uint64_t s0 = rotate64(w[i - 15], 1) ^ rotate64(w[i - 15], 8) ^ w[i - 15] >> 7;
        uint64_t s1 = rotate64(w[i - 2], 19) ^ rotate64(w[i - 2], 61) ^ w[i - 2] >> 6;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint64_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (unsigned i = 0; i < 80; ++i)
    {
        uint64_t t1 = h + (rotate64(e, 14) ^ rotate64(e, 18) ^ rotate64(e, 41)) +
                      ((e & f) ^ (~e & g)) + k512[i] + w[i];
        uint64_t t2 =
            (rotate64(a, 28) ^ rotate64(a, 34) ^ rotate64(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

static void sha512_begin(sha512_t *context, const uint64_t initial[8], uint32_t size)
{
    for (unsigned i = 0; i < 8; ++i)
        context->state[i] = initial[i];
    context->length = 0;
    context->used = 0;
    context->size = size;
}

void sha384_start(sha512_t *context)
{
    static const uint64_t initial[8] = {0xCBBB9D5DC1059ED8, 0x629A292A367CD507, 0x9159015A3070DD17,
                                        0x152FECD8F70E5939, 0x67332667FFC00B31, 0x8EB44A8768581511,
                                        0xDB0C2E0D64F98FA7, 0x47B5481DBEFA4FA4};
    sha512_begin(context, initial, SHA384_SIZE);
}

void sha512_start(sha512_t *context)
{
    static const uint64_t initial[8] = {0x6A09E667F3BCC908, 0xBB67AE8584CAA73B, 0x3C6EF372FE94F82B,
                                        0xA54FF53A5F1D36F1, 0x510E527FADE682D1, 0x9B05688C2B3E6C1F,
                                        0x1F83D9ABFB41BD6B, 0x5BE0CD19137E2179};
    sha512_begin(context, initial, SHA512_SIZE);
}

void sha512_add(sha512_t *context, const void *data, uint32_t size)
{
    const uint8_t *bytes = data;
    context->length += size;
    while (size)
    {
        if (!context->used && size >= 128)
        {
            sha512_block(context->state, bytes);
            bytes += 128;
            size -= 128;
            continue;
        }
        uint32_t part = 128 - context->used < size ? 128 - context->used : size;
        for (uint32_t i = 0; i < part; ++i)
            context->block[context->used + i] = bytes[i];
        context->used += part;
        bytes += part;
        size -= part;
        if (context->used == 128)
        {
            sha512_block(context->state, context->block);
            context->used = 0;
        }
    }
}

void sha512_finish(sha512_t *context, uint8_t *digest)
{
    uint64_t bits = context->length * 8u;
    uint8_t padding[144] = {0x80};
    uint32_t count = context->used < 112 ? 112 - context->used : 240 - context->used;
    /* The length takes 128 bits; its upper half stays 0. */
    store64(padding + count + 8, bits);
    sha512_add(context, padding, count + 16);
    uint8_t whole[SHA512_SIZE];
    for (unsigned i = 0; i < 8; ++i)
        store64(whole + 8 * i, context->state[i]);
    for (uint32_t i = 0; i < context->size; ++i)
        digest[i] = whole[i];
}

/* SHA-1 (FIPS 180-4), for WPA2 */
static void sha1_block(uint32_t state[8], const uint8_t block[64])
{
    uint32_t w[80];
    for (unsigned i = 0; i < 16; ++i)
        w[i] = load32(block + 4 * i);
    for (unsigned i = 16; i < 80; ++i)
        w[i] = rotate32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 31);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (unsigned i = 0; i < 80; ++i)
    {
        uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 || i >= 60 ? b ^ c ^ d : (b & c) | (b & d) | (c & d);
        uint32_t k = i < 20 ? 0x5A827999u : i < 40 ? 0x6ED9EBA1u : i < 60 ? 0x8F1BBCDCu : 0xCA62C1D6u;
        uint32_t t = rotate32(a, 27) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotate32(b, 2);
        b = a;
        a = t;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void sha1_start(sha256_t *context)
{
    static const uint32_t initial[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    for (unsigned i = 0; i < 8; ++i)
        context->state[i] = i < 5 ? initial[i] : 0;
    context->length = 0;
    context->used = 0;
}

void sha1_add(sha256_t *context, const void *data, uint32_t size)
{
    add64(context, data, size, sha1_block);
}

void sha1_finish(sha256_t *context, uint8_t digest[SHA1_SIZE])
{
    uint64_t bits = context->length * 8u;
    uint8_t padding[72] = {0x80};
    uint32_t count = context->used < 56 ? 56 - context->used : 120 - context->used;
    store64(padding + count, bits);
    sha1_add(context, padding, count + 8);
    for (unsigned i = 0; i < 5; ++i)
        store32(digest + 4 * i, context->state[i]);
}

uint32_t hash_size(uint32_t kind)
{
    return kind == HASH_SHA384   ? SHA384_SIZE
           : kind == HASH_SHA512 ? SHA512_SIZE
           : kind == HASH_SHA1   ? SHA1_SIZE
                                 : SHA256_SIZE;
}

static uint32_t block_size(uint32_t kind)
{
    return kind == HASH_SHA256 || kind == HASH_SHA1 ? 64u : 128u;
}

void hash_start(hash_t *hash, uint32_t kind)
{
    hash->kind = kind;
    if (kind == HASH_SHA384)
        sha384_start(&hash->context.sha512);
    else if (kind == HASH_SHA512)
        sha512_start(&hash->context.sha512);
    else if (kind == HASH_SHA1)
        sha1_start(&hash->context.sha256);
    else
    {
        hash->kind = HASH_SHA256;
        sha256_start(&hash->context.sha256);
    }
}

void hash_add(hash_t *hash, const void *data, uint32_t size)
{
    if (hash->kind == HASH_SHA256)
        sha256_add(&hash->context.sha256, data, size);
    else if (hash->kind == HASH_SHA1)
        sha1_add(&hash->context.sha256, data, size);
    else
        sha512_add(&hash->context.sha512, data, size);
}

void hash_finish(hash_t *hash, uint8_t *digest)
{
    if (hash->kind == HASH_SHA256)
        sha256_finish(&hash->context.sha256, digest);
    else if (hash->kind == HASH_SHA1)
        sha1_finish(&hash->context.sha256, digest);
    else
        sha512_finish(&hash->context.sha512, digest);
}

void hash_peek(const hash_t *hash, uint8_t *digest)
{
    hash_t copy = *hash;
    hash_finish(&copy, digest);
    crypto_wipe(&copy, sizeof(copy));
}

void hash_data(uint32_t kind, const void *data, uint32_t size, uint8_t *digest)
{
    hash_t hash;
    hash_start(&hash, kind);
    hash_add(&hash, data, size);
    hash_finish(&hash, digest);
}

void hmac_start(hmac_t *mac, uint32_t kind, const uint8_t *key, uint32_t key_size)
{
    uint8_t block[128] = {0};
    uint32_t size = block_size(kind);
    if (key_size > size)
        hash_data(kind, key, key_size, block);
    else
        for (uint32_t i = 0; i < key_size; ++i)
            block[i] = key[i];
    for (uint32_t i = 0; i < size; ++i)
        block[i] ^= 0x36;
    hash_start(&mac->inner, kind);
    hash_add(&mac->inner, block, size);
    for (uint32_t i = 0; i < size; ++i)
        block[i] ^= 0x36 ^ 0x5C;
    hash_start(&mac->outer, kind);
    hash_add(&mac->outer, block, size);
    crypto_wipe(block, sizeof(block));
}

void hmac_add(hmac_t *mac, const void *data, uint32_t size)
{
    hash_add(&mac->inner, data, size);
}

void hmac_finish(hmac_t *mac, uint8_t *digest)
{
    uint8_t inner[HASH_LIMIT];
    hash_finish(&mac->inner, inner);
    hash_add(&mac->outer, inner, hash_size(mac->inner.kind));
    hash_finish(&mac->outer, digest);
    crypto_wipe(inner, sizeof(inner));
}

void hmac(uint32_t kind, const uint8_t *key, uint32_t key_size, const void *data, uint32_t size,
          uint8_t *digest)
{
    hmac_t mac;
    hmac_start(&mac, kind, key, key_size);
    hmac_add(&mac, data, size);
    hmac_finish(&mac, digest);
    crypto_wipe(&mac, sizeof(mac));
}

void hkdf_extract(uint32_t kind, const uint8_t *salt, uint32_t salt_size, const uint8_t *secret,
                  uint32_t secret_size, uint8_t *key)
{
    uint8_t zeros[HASH_LIMIT] = {0};
    if (!salt_size)
    {
        salt = zeros;
        salt_size = hash_size(kind);
    }
    hmac(kind, salt, salt_size, secret, secret_size, key);
}

void hkdf_expand(uint32_t kind, const uint8_t *key, const uint8_t *info, uint32_t info_size,
                 uint8_t *output, uint32_t size)
{
    uint32_t length = hash_size(kind);
    uint8_t block[HASH_LIMIT];
    uint32_t done = 0;
    for (uint8_t counter = 1; done < size; ++counter)
    {
        hmac_t mac;
        hmac_start(&mac, kind, key, length);
        if (counter > 1)
            hmac_add(&mac, block, length);
        hmac_add(&mac, info, info_size);
        hmac_add(&mac, &counter, 1);
        hmac_finish(&mac, block);
        for (uint32_t i = 0; i < length && done < size; ++i)
            output[done++] = block[i];
    }
    crypto_wipe(block, sizeof(block));
}

bool crypto_equal(const void *a, const void *b, uint32_t size)
{
    const volatile uint8_t *x = a;
    const volatile uint8_t *y = b;
    uint8_t difference = 0;
    for (uint32_t i = 0; i < size; ++i)
        difference |= x[i] ^ y[i];
    return difference == 0;
}

void crypto_wipe(void *data, uint32_t size)
{
    volatile uint8_t *bytes = data;
    for (uint32_t i = 0; i < size; ++i)
        bytes[i] = 0;
}
