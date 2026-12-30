#ifndef SYTEM_CRYPTO_BIGNUM_H
#define SYTEM_CRYPTO_BIGNUM_H
#include <stdbool.h>
#include <stdint.h>

/* Numbers of up to BIGNUM_LIMBS 32-bit limbs, the lowest limb first, and arithmetic modulo an
   odd number in Montgomery form, as RSA and the elliptic curves need. */

#define BIGNUM_LIMBS 130u

typedef struct
{
    uint32_t size; /* limbs */
    uint32_t modulus[BIGNUM_LIMBS];
    uint32_t inverse;           /* -modulus^-1 modulo 2^32 */
    uint32_t r2[BIGNUM_LIMBS];  /* R^2 modulo the modulus, R = 2^(32 size) */
    uint32_t one[BIGNUM_LIMBS]; /* R modulo the modulus: 1 in Montgomery form */
} montgomery_t;

/* Reads a big-endian number into size limbs; false when it does not fit. */
bool bignum_read(uint32_t *number, uint32_t size, const uint8_t *bytes, uint32_t length);
void bignum_write(const uint32_t *number, uint32_t size, uint8_t *bytes, uint32_t length);
int bignum_compare(const uint32_t *a, const uint32_t *b, uint32_t size);
bool bignum_is_zero(const uint32_t *number, uint32_t size);
/* Return the carry and the borrow. */
uint32_t bignum_add(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t size);
uint32_t bignum_subtract(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t size);

/* modulus must be odd with its top limb not 0. */
void montgomery_start(montgomery_t *m, const uint32_t *modulus, uint32_t size);
void montgomery_multiply(const montgomery_t *m, uint32_t *out, const uint32_t *a,
                         const uint32_t *b);
/* into: a times R; out of: a divided by R. a must be below the modulus. */
void montgomery_into(const montgomery_t *m, uint32_t *out, const uint32_t *a);
void montgomery_out_of(const montgomery_t *m, uint32_t *out, const uint32_t *a);
/* out = base^exponent, all in Montgomery form; the exponent is a plain number. */
void montgomery_power(const montgomery_t *m, uint32_t *out, const uint32_t *base,
                      const uint32_t *exponent, uint32_t exponent_size);
void modular_add(const montgomery_t *m, uint32_t *out, const uint32_t *a, const uint32_t *b);
void modular_subtract(const montgomery_t *m, uint32_t *out, const uint32_t *a, const uint32_t *b);

#endif
