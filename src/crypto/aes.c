#include "crypto.h"

/* AES encryption with tables built once from the S-box, and GCM with GHASH done four bits at
   a time (Shoup's method). TLS needs only encryption: GCM runs AES as a counter. */

static uint8_t sbox[256];
static uint32_t table[256]; /* S-box output times the MixColumns column 2, 1, 1, 3 */
static bool ready;

static uint8_t times2(uint8_t value)
{
    return (uint8_t)(value << 1 ^ (value & 0x80 ? 0x1B : 0));
}

static uint32_t rotate(uint32_t value)
{
    return value << 24 | value >> 8;
}

/* The S-box: the inverse in GF(2^8), found with powers of the generator 3, then the affine
   map of FIPS 197. */
static void build_tables(void)
{
    uint8_t power[256], logarithm[256];
    uint8_t value = 1;
    for (unsigned i = 0; i < 255; ++i)
    {
        power[i] = value;
        logarithm[value] = (uint8_t)i;
        value ^= times2(value);
    }
    for (unsigned i = 0; i < 256; ++i)
    {
        uint8_t inverse = i ? power[(255 - logarithm[i]) % 255] : 0;
        uint8_t result = inverse;
        for (unsigned bit = 1; bit < 5; ++bit)
            result ^= (uint8_t)(inverse << bit | inverse >> (8 - bit));
        sbox[i] = result ^ 0x63;
    }
    for (unsigned i = 0; i < 256; ++i)
    {
        uint8_t s = sbox[i];
        uint8_t s2 = times2(s);
        table[i] = (uint32_t)s2 | (uint32_t)s << 8 | (uint32_t)s << 16 | (uint32_t)(s2 ^ s) << 24;
    }
    ready = true;
}

static uint32_t load_le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 |
           (uint32_t)bytes[3] << 24;
}

static void store_le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static uint32_t substitute(uint32_t word)
{
    return (uint32_t)sbox[word & 0xFF] | (uint32_t)sbox[word >> 8 & 0xFF] << 8 |
           (uint32_t)sbox[word >> 16 & 0xFF] << 16 | (uint32_t)sbox[word >> 24] << 24;
}

/* Words hold their bytes little-endian: byte 0 of a column is the lowest. */
void aes_start(aes_t *aes, const uint8_t *key, uint32_t key_size)
{
    if (!ready)
        build_tables();
    uint32_t words = key_size / 4;
    aes->rounds = words + 6;
    uint32_t total = 4 * (aes->rounds + 1);
    for (uint32_t i = 0; i < words; ++i)
        aes->keys[i] = load_le(key + 4 * i);
    uint8_t constant = 1;
    for (uint32_t i = words; i < total; ++i)
    {
        uint32_t temporary = aes->keys[i - 1];
        if (i % words == 0)
        {
            temporary = substitute(temporary >> 8 | temporary << 24) ^ constant;
            constant = times2(constant);
        }
        else if (words > 6 && i % words == 4)
            temporary = substitute(temporary);
        aes->keys[i] = aes->keys[i - words] ^ temporary;
    }
}

void aes_encrypt(const aes_t *aes, const uint8_t input[16], uint8_t output[16])
{
    const uint32_t *key = aes->keys;
    uint32_t s0 = load_le(input) ^ key[0];
    uint32_t s1 = load_le(input + 4) ^ key[1];
    uint32_t s2 = load_le(input + 8) ^ key[2];
    uint32_t s3 = load_le(input + 12) ^ key[3];
    for (uint32_t round = 1; round < aes->rounds; ++round)
    {
        key += 4;
        /* Column c takes row r from column c + r: ShiftRows. */
        uint32_t t0 = table[s0 & 0xFF] ^ rotate(rotate(rotate(table[s1 >> 8 & 0xFF]))) ^
                      rotate(rotate(table[s2 >> 16 & 0xFF])) ^ rotate(table[s3 >> 24]) ^ key[0];
        uint32_t t1 = table[s1 & 0xFF] ^ rotate(rotate(rotate(table[s2 >> 8 & 0xFF]))) ^
                      rotate(rotate(table[s3 >> 16 & 0xFF])) ^ rotate(table[s0 >> 24]) ^ key[1];
        uint32_t t2 = table[s2 & 0xFF] ^ rotate(rotate(rotate(table[s3 >> 8 & 0xFF]))) ^
                      rotate(rotate(table[s0 >> 16 & 0xFF])) ^ rotate(table[s1 >> 24]) ^ key[2];
        uint32_t t3 = table[s3 & 0xFF] ^ rotate(rotate(rotate(table[s0 >> 8 & 0xFF]))) ^
                      rotate(rotate(table[s1 >> 16 & 0xFF])) ^ rotate(table[s2 >> 24]) ^ key[3];
        s0 = t0;
        s1 = t1;
        s2 = t2;
        s3 = t3;
    }
    key += 4;
    uint32_t t0 = (uint32_t)sbox[s0 & 0xFF] | (uint32_t)sbox[s1 >> 8 & 0xFF] << 8 |
                  (uint32_t)sbox[s2 >> 16 & 0xFF] << 16 | (uint32_t)sbox[s3 >> 24] << 24;
    uint32_t t1 = (uint32_t)sbox[s1 & 0xFF] | (uint32_t)sbox[s2 >> 8 & 0xFF] << 8 |
                  (uint32_t)sbox[s3 >> 16 & 0xFF] << 16 | (uint32_t)sbox[s0 >> 24] << 24;
    uint32_t t2 = (uint32_t)sbox[s2 & 0xFF] | (uint32_t)sbox[s3 >> 8 & 0xFF] << 8 |
                  (uint32_t)sbox[s0 >> 16 & 0xFF] << 16 | (uint32_t)sbox[s1 >> 24] << 24;
    uint32_t t3 = (uint32_t)sbox[s3 & 0xFF] | (uint32_t)sbox[s0 >> 8 & 0xFF] << 8 |
                  (uint32_t)sbox[s1 >> 16 & 0xFF] << 16 | (uint32_t)sbox[s2 >> 24] << 24;
    store_le(output, t0 ^ key[0]);
    store_le(output + 4, t1 ^ key[1]);
    store_le(output + 8, t2 ^ key[2]);
    store_le(output + 12, t3 ^ key[3]);
}

/* The inverse cipher, a byte at a time: WPA2 unwraps one group key per handshake with it. */
static uint8_t inverse_sbox[256];

static uint8_t gf_multiply(uint8_t a, uint8_t b)
{
    uint8_t product = 0;
    for (; b; b >>= 1, a = times2(a))
        if (b & 1u)
            product ^= a;
    return product;
}

void aes_decrypt(const aes_t *aes, const uint8_t input[16], uint8_t output[16])
{
    if (!inverse_sbox[0])
        for (unsigned i = 0; i < 256; ++i)
            inverse_sbox[sbox[i]] = (uint8_t)i;
    uint8_t state[16], round_key[16];
    for (unsigned i = 0; i < 16; ++i)
        state[i] = input[i];
    for (uint32_t round = aes->rounds;; --round)
    {
        for (unsigned c = 0; c < 4; ++c)
            store_le(round_key + 4 * c, aes->keys[4 * round + c]);
        for (unsigned i = 0; i < 16; ++i)
            state[i] ^= round_key[i];
        if (round == 0)
            break;
        if (round != aes->rounds)
            for (unsigned c = 0; c < 4; ++c)
            {
                uint8_t *column = state + 4 * c;
                uint8_t a0 = column[0], a1 = column[1], a2 = column[2], a3 = column[3];
                column[0] = gf_multiply(a0, 14) ^ gf_multiply(a1, 11) ^ gf_multiply(a2, 13) ^ gf_multiply(a3, 9);
                column[1] = gf_multiply(a0, 9) ^ gf_multiply(a1, 14) ^ gf_multiply(a2, 11) ^ gf_multiply(a3, 13);
                column[2] = gf_multiply(a0, 13) ^ gf_multiply(a1, 9) ^ gf_multiply(a2, 14) ^ gf_multiply(a3, 11);
                column[3] = gf_multiply(a0, 11) ^ gf_multiply(a1, 13) ^ gf_multiply(a2, 9) ^ gf_multiply(a3, 14);
            }
        /* InvShiftRows: row r moves r columns right; then InvSubBytes */
        uint8_t shifted[16];
        for (unsigned c = 0; c < 4; ++c)
            for (unsigned r = 0; r < 4; ++r)
                shifted[4 * ((c + r) % 4) + r] = inverse_sbox[state[4 * c + r]];
        for (unsigned i = 0; i < 16; ++i)
            state[i] = shifted[i];
    }
    for (unsigned i = 0; i < 16; ++i)
        output[i] = state[i];
}

/* GHASH: multiples of H for every 4-bit value, and the reduction of the bits shifted out. */

static const uint16_t reduction[16] = {0x0000, 0x1C20, 0x3840, 0x2460, 0x7080, 0x6CA0,
                                       0x48C0, 0x54E0, 0xE100, 0xFD20, 0xD940, 0xC560,
                                       0x9180, 0x8DA0, 0xA9C0, 0xB5E0};

static uint64_t load_be64(const uint8_t *bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value = value << 8 | bytes[i];
    return value;
}

static void store_be64(uint8_t *bytes, uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i)
        bytes[i] = (uint8_t)(value >> (56 - 8 * i));
}

void gcm_start(gcm_t *gcm, const uint8_t *key, uint32_t key_size)
{
    aes_start(&gcm->aes, key, key_size);
    uint8_t zero[16] = {0}, h[16];
    aes_encrypt(&gcm->aes, zero, h);
    uint64_t high = load_be64(h), low = load_be64(h + 8);
    gcm->high[0] = gcm->low[0] = 0;
    gcm->high[8] = high;
    gcm->low[8] = low;
    for (unsigned i = 4; i > 0; i >>= 1)
    {
        uint64_t carry = (low & 1) ? 0xE100000000000000u : 0;
        low = high << 63 | low >> 1;
        high = high >> 1 ^ carry;
        gcm->high[i] = high;
        gcm->low[i] = low;
    }
    for (unsigned i = 2; i <= 8; i <<= 1)
        for (unsigned j = 1; j < i; ++j)
        {
            gcm->high[i + j] = gcm->high[i] ^ gcm->high[j];
            gcm->low[i + j] = gcm->low[i] ^ gcm->low[j];
        }
    crypto_wipe(h, sizeof(h));
}

/* x becomes x times H. */
static void multiply(const gcm_t *gcm, uint8_t x[16])
{
    unsigned nibble = x[15] & 0xF;
    uint64_t high = gcm->high[nibble], low = gcm->low[nibble];
    for (int i = 15; i >= 0; --i)
    {
        unsigned lower = x[i] & 0xF, upper = x[i] >> 4;
        if (i != 15)
        {
            unsigned rest = (unsigned)(low & 0xF);
            low = high << 60 | low >> 4;
            high = high >> 4 ^ (uint64_t)reduction[rest] << 48;
            high ^= gcm->high[lower];
            low ^= gcm->low[lower];
        }
        unsigned rest = (unsigned)(low & 0xF);
        low = high << 60 | low >> 4;
        high = high >> 4 ^ (uint64_t)reduction[rest] << 48;
        high ^= gcm->high[upper];
        low ^= gcm->low[upper];
    }
    store_be64(x, high);
    store_be64(x + 8, low);
}

static void ghash(const gcm_t *gcm, uint8_t state[16], const uint8_t *data, uint32_t size)
{
    while (size)
    {
        uint32_t part = size < 16 ? size : 16;
        for (uint32_t i = 0; i < part; ++i)
            state[i] ^= data[i];
        multiply(gcm, state);
        data += part;
        size -= part;
    }
}

static void counter_block(const uint8_t nonce[12], uint32_t counter, uint8_t block[16])
{
    for (unsigned i = 0; i < 12; ++i)
        block[i] = nonce[i];
    block[12] = (uint8_t)(counter >> 24);
    block[13] = (uint8_t)(counter >> 16);
    block[14] = (uint8_t)(counter >> 8);
    block[15] = (uint8_t)counter;
}

static void crypt(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *input, uint32_t size,
                  uint8_t *output)
{
    uint8_t block[16], stream[16];
    for (uint32_t counter = 2; size; ++counter)
    {
        counter_block(nonce, counter, block);
        aes_encrypt(&gcm->aes, block, stream);
        uint32_t part = size < 16 ? size : 16;
        for (uint32_t i = 0; i < part; ++i)
            output[i] = input[i] ^ stream[i];
        input += part;
        output += part;
        size -= part;
    }
}

static void tag_of(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *aad, uint32_t aad_size,
                   const uint8_t *ciphertext, uint32_t size, uint8_t tag[16])
{
    uint8_t state[16] = {0}, lengths[16], block[16], mask[16];
    ghash(gcm, state, aad, aad_size);
    ghash(gcm, state, ciphertext, size);
    store_be64(lengths, (uint64_t)aad_size * 8u);
    store_be64(lengths + 8, (uint64_t)size * 8u);
    ghash(gcm, state, lengths, 16);
    counter_block(nonce, 1, block);
    aes_encrypt(&gcm->aes, block, mask);
    for (unsigned i = 0; i < 16; ++i)
        tag[i] = state[i] ^ mask[i];
}

void gcm_seal(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *aad, uint32_t aad_size,
              const uint8_t *input, uint32_t size, uint8_t *output, uint8_t tag[16])
{
    crypt(gcm, nonce, input, size, output);
    tag_of(gcm, nonce, aad, aad_size, output, size, tag);
}

bool gcm_open(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *aad, uint32_t aad_size,
              const uint8_t *input, uint32_t size, const uint8_t tag[16], uint8_t *output)
{
    uint8_t expected[16];
    tag_of(gcm, nonce, aad, aad_size, input, size, expected);
    if (!crypto_equal(expected, tag, 16))
        return false;
    crypt(gcm, nonce, input, size, output);
    return true;
}
