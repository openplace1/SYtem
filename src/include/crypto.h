#ifndef SYTEM_CRYPTO_H
#define SYTEM_CRYPTO_H
#include <stdbool.h>
#include <stdint.h>

/* Cryptography for TLS 1.3 (src/crypto). The kernel's random numbers use SHA-256 and
   ChaCha20 from here too. Nothing here allocates memory. */

/* SHA-2 (FIPS 180-4) */

#define SHA1_SIZE 20u
#define SHA256_SIZE 32u
#define SHA384_SIZE 48u
#define SHA512_SIZE 64u
#define HASH_LIMIT 64u

typedef struct
{
    uint32_t state[8];
    uint64_t length;
    uint8_t block[64];
    uint32_t used;
} sha256_t;

typedef struct
{
    uint64_t state[8];
    uint64_t length;
    uint8_t block[128];
    uint32_t used;
    uint32_t size; /* 48 for SHA-384, 64 for SHA-512 */
} sha512_t;

void sha256_start(sha256_t *context);
void sha256_add(sha256_t *context, const void *data, uint32_t size);
void sha256_finish(sha256_t *context, uint8_t digest[SHA256_SIZE]);
void sha256(const void *data, uint32_t size, uint8_t digest[SHA256_SIZE]);
void sha384_start(sha512_t *context);
void sha512_start(sha512_t *context);
void sha512_add(sha512_t *context, const void *data, uint32_t size);
void sha512_finish(sha512_t *context, uint8_t *digest);

/* SHA-1, only for WPA2 (its keys and MICs are HMAC-SHA1); in a sha256_t */
void sha1_start(sha256_t *context);
void sha1_add(sha256_t *context, const void *data, uint32_t size);
void sha1_finish(sha256_t *context, uint8_t digest[SHA1_SIZE]);

/* A hash chosen while running, as TLS and certificates need. */
enum
{
    HASH_SHA256 = 1,
    HASH_SHA384,
    HASH_SHA512,
    HASH_SHA1
};

typedef struct
{
    uint32_t kind;
    union
    {
        sha256_t sha256;
        sha512_t sha512;
    } context;
} hash_t;

uint32_t hash_size(uint32_t kind);
void hash_start(hash_t *hash, uint32_t kind);
void hash_add(hash_t *hash, const void *data, uint32_t size);
/* Writes hash_size bytes; the context stays as it was, so more data may follow. */
void hash_peek(const hash_t *hash, uint8_t *digest);
void hash_finish(hash_t *hash, uint8_t *digest);
void hash_data(uint32_t kind, const void *data, uint32_t size, uint8_t *digest);

/* HMAC (RFC 2104) and HKDF (RFC 5869) */

typedef struct
{
    hash_t inner;
    hash_t outer;
} hmac_t;

void hmac_start(hmac_t *mac, uint32_t kind, const uint8_t *key, uint32_t key_size);
void hmac_add(hmac_t *mac, const void *data, uint32_t size);
void hmac_finish(hmac_t *mac, uint8_t *digest);
void hmac(uint32_t kind, const uint8_t *key, uint32_t key_size, const void *data, uint32_t size,
          uint8_t *digest);
void hkdf_extract(uint32_t kind, const uint8_t *salt, uint32_t salt_size, const uint8_t *secret,
                  uint32_t secret_size, uint8_t *key);
/* Up to 255 hash sizes of output. */
void hkdf_expand(uint32_t kind, const uint8_t *key, const uint8_t *info, uint32_t info_size,
                 uint8_t *output, uint32_t size);

/* AES (FIPS 197) and GCM (SP 800-38D); decryption only for the key wrap of WPA2 */

typedef struct
{
    uint32_t keys[60];
    uint32_t rounds;
} aes_t;

typedef struct
{
    aes_t aes;
    uint64_t high[16];
    uint64_t low[16];
} gcm_t;

/* key_size is 16 or 32 bytes. */
void aes_start(aes_t *aes, const uint8_t *key, uint32_t key_size);
void aes_encrypt(const aes_t *aes, const uint8_t input[16], uint8_t output[16]);
/* The inverse cipher with the keys aes_start made; slow, a byte at a time */
void aes_decrypt(const aes_t *aes, const uint8_t input[16], uint8_t output[16]);
void gcm_start(gcm_t *gcm, const uint8_t *key, uint32_t key_size);
void gcm_seal(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *aad, uint32_t aad_size,
              const uint8_t *input, uint32_t size, uint8_t *output, uint8_t tag[16]);
/* false, with output untouched, when the tag does not match. */
bool gcm_open(const gcm_t *gcm, const uint8_t nonce[12], const uint8_t *aad, uint32_t aad_size,
              const uint8_t *input, uint32_t size, const uint8_t tag[16], uint8_t *output);

/* ChaCha20 and Poly1305 (RFC 8439) */

void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                    uint8_t output[64]);
void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                  const uint8_t *input, uint8_t *output, uint32_t size);
void poly1305(const uint8_t key[32], const uint8_t *data, uint32_t size, uint8_t tag[16]);
void chachapoly_seal(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     uint32_t aad_size, const uint8_t *input, uint32_t size, uint8_t *output,
                     uint8_t tag[16]);
bool chachapoly_open(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad,
                     uint32_t aad_size, const uint8_t *input, uint32_t size, const uint8_t tag[16],
                     uint8_t *output);

/* X25519 (RFC 7748) */

void x25519(uint8_t output[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_public(uint8_t output[32], const uint8_t scalar[32]);

/* Signatures: ECDSA on P-256 and P-384 (FIPS 186-4), RSA PKCS #1 v1.5 and PSS (RFC 8017).
   Keys and signatures are as X.509 and TLS carry them: an uncompressed point 04 || X || Y,
   a DER SEQUENCE of r and s, and the big-endian modulus and exponent of RSA. */

enum
{
    CURVE_P256 = 1,
    CURVE_P384
};

#define RSA_BYTES_LIMIT 512u /* 4096-bit keys */

bool ecdsa_verify(uint32_t curve, const uint8_t *point, uint32_t point_size, const uint8_t *digest,
                  uint32_t digest_size, const uint8_t *signature, uint32_t signature_size);
bool rsa_verify_pkcs1(const uint8_t *modulus, uint32_t modulus_size, const uint8_t *exponent,
                      uint32_t exponent_size, uint32_t hash_kind, const uint8_t *digest,
                      const uint8_t *signature, uint32_t signature_size);
/* The salt has the length of the hash, as TLS 1.3 requires. */
bool rsa_verify_pss(const uint8_t *modulus, uint32_t modulus_size, const uint8_t *exponent,
                    uint32_t exponent_size, uint32_t hash_kind, const uint8_t *digest,
                    const uint8_t *signature, uint32_t signature_size);

/* Compares in a time that does not depend on where the bytes differ. */
bool crypto_equal(const void *a, const void *b, uint32_t size);
void crypto_wipe(void *data, uint32_t size);

#endif
