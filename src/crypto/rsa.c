#include "bignum.h"
#include "crypto.h"

/* RSA signature checks (RFC 8017): the signature to the power of the public exponent gives
   the encoded message, which must be what EMSA-PKCS1-v1_5 or EMSA-PSS make of the digest.
   Keys below 2048 bits are refused. */

#define RSA_BYTES_LEAST 256u

/* Drops the leading zero bytes a DER INTEGER may carry. */
static void strip(const uint8_t **bytes, uint32_t *size)
{
    while (*size && !**bytes)
    {
        ++*bytes;
        --*size;
    }
}

/* message = signature^exponent modulo the modulus, as many bytes as the modulus has. */
static bool rsa_open(const uint8_t *modulus, uint32_t modulus_size, const uint8_t *exponent,
                     uint32_t exponent_size, const uint8_t *signature, uint32_t signature_size,
                     uint8_t *message)
{
    static montgomery_t m;
    static uint32_t n[BIGNUM_LIMBS], e[BIGNUM_LIMBS], s[BIGNUM_LIMBS];
    strip(&modulus, &modulus_size);
    strip(&exponent, &exponent_size);
    strip(&signature, &signature_size);
    if (modulus_size < RSA_BYTES_LEAST || modulus_size > RSA_BYTES_LIMIT ||
        !(modulus[modulus_size - 1] & 1) || !exponent_size || exponent_size > modulus_size ||
        !(exponent[exponent_size - 1] & 1) || (exponent_size == 1 && exponent[0] == 1) ||
        signature_size > modulus_size)
        return false;
    uint32_t limbs = (modulus_size + 3) / 4;
    (void)bignum_read(n, limbs, modulus, modulus_size);
    (void)bignum_read(e, limbs, exponent, exponent_size);
    (void)bignum_read(s, limbs, signature, signature_size);
    if (bignum_compare(s, n, limbs) >= 0)
        return false;
    montgomery_start(&m, n, limbs);
    montgomery_into(&m, s, s);
    montgomery_power(&m, s, s, e, (exponent_size + 3) / 4);
    montgomery_out_of(&m, s, s);
    bignum_write(s, limbs, message, modulus_size);
    return true;
}

/* DigestInfo of the digest; the parameters of the algorithm are NULL or left out. */
static uint32_t digest_info(uint32_t kind, const uint8_t *digest, bool with_null, uint8_t *out)
{
    static const uint8_t sha2[8] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02};
    uint32_t size = hash_size(kind), algorithm = with_null ? 13 : 11, at = 0;
    out[at++] = 0x30;
    out[at++] = (uint8_t)(2 + algorithm + 2 + size);
    out[at++] = 0x30;
    out[at++] = (uint8_t)algorithm;
    out[at++] = 0x06;
    out[at++] = 9;
    for (unsigned i = 0; i < 8; ++i)
        out[at++] = sha2[i];
    out[at++] = kind == HASH_SHA256 ? 1 : kind == HASH_SHA384 ? 2 : 3;
    if (with_null)
    {
        out[at++] = 0x05;
        out[at++] = 0;
    }
    out[at++] = 0x04;
    out[at++] = (uint8_t)size;
    for (uint32_t i = 0; i < size; ++i)
        out[at++] = digest[i];
    return at;
}

bool rsa_verify_pkcs1(const uint8_t *modulus, uint32_t modulus_size, const uint8_t *exponent,
                      uint32_t exponent_size, uint32_t hash_kind, const uint8_t *digest,
                      const uint8_t *signature, uint32_t signature_size)
{
    static uint8_t message[RSA_BYTES_LIMIT], expected[RSA_BYTES_LIMIT];
    if (!rsa_open(modulus, modulus_size, exponent, exponent_size, signature, signature_size,
                  message))
        return false;
    strip(&modulus, &modulus_size);
    for (unsigned variant = 0; variant < 2; ++variant)
    {
        uint8_t info[19 + HASH_LIMIT];
        uint32_t info_size = digest_info(hash_kind, digest, variant == 0, info);
        if (modulus_size < info_size + 11)
            return false;
        /* 00 01 FF ... FF 00 DigestInfo */
        uint32_t padding = modulus_size - info_size - 3;
        expected[0] = 0;
        expected[1] = 1;
        for (uint32_t i = 0; i < padding; ++i)
            expected[2 + i] = 0xFF;
        expected[2 + padding] = 0;
        for (uint32_t i = 0; i < info_size; ++i)
            expected[3 + padding + i] = info[i];
        if (crypto_equal(message, expected, modulus_size))
            return true;
    }
    return false;
}

bool rsa_verify_pss(const uint8_t *modulus, uint32_t modulus_size, const uint8_t *exponent,
                    uint32_t exponent_size, uint32_t hash_kind, const uint8_t *digest,
                    const uint8_t *signature, uint32_t signature_size)
{
    static uint8_t message[RSA_BYTES_LIMIT], block[RSA_BYTES_LIMIT];
    if (!rsa_open(modulus, modulus_size, exponent, exponent_size, signature, signature_size,
                  message))
        return false;
    strip(&modulus, &modulus_size);
    uint32_t bits = 8 * modulus_size;
    for (uint8_t top = modulus[0]; !(top & 0x80); top = (uint8_t)(top << 1))
        --bits;
    /* EM has the bits of the modulus but one; a zero byte comes first when that is 8k. */
    uint32_t em_bits = bits - 1, em_size = (em_bits + 7) / 8, unused = 8 * em_size - em_bits;
    const uint8_t *em = message + (modulus_size - em_size);
    if (em_size != modulus_size && message[0])
        return false;
    uint32_t size = hash_size(hash_kind);
    if (em_size < 2 * size + 2 || em[em_size - 1] != 0xBC || em[0] & (0xFF00u >> unused & 0xFF))
        return false;
    uint32_t db_size = em_size - size - 1;
    const uint8_t *h = em + db_size;
    /* DB = masked DB xor MGF1(H) */
    uint32_t done = 0;
    for (uint32_t counter = 0; done < db_size; ++counter)
    {
        uint8_t number[4] = {(uint8_t)(counter >> 24), (uint8_t)(counter >> 16),
                             (uint8_t)(counter >> 8), (uint8_t)counter};
        uint8_t mask[HASH_LIMIT];
        hash_t hash;
        hash_start(&hash, hash_kind);
        hash_add(&hash, h, size);
        hash_add(&hash, number, 4);
        hash_finish(&hash, mask);
        for (uint32_t i = 0; i < size && done < db_size; ++i, ++done)
            block[done] = em[done] ^ mask[i];
    }
    block[0] &= (uint8_t)(0xFF >> unused);
    /* DB = 00 ... 00 01 salt, the salt as long as the hash */
    uint32_t zeros = db_size - size - 1;
    for (uint32_t i = 0; i < zeros; ++i)
        if (block[i])
            return false;
    if (block[zeros] != 1)
        return false;
    static const uint8_t eight_zeros[8];
    uint8_t expected[HASH_LIMIT];
    hash_t hash;
    hash_start(&hash, hash_kind);
    hash_add(&hash, eight_zeros, 8);
    hash_add(&hash, digest, size);
    hash_add(&hash, block + db_size - size, size);
    hash_finish(&hash, expected);
    return crypto_equal(expected, h, size);
}
