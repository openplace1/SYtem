#include "bignum.h"

bool bignum_read(uint32_t *number, uint32_t size, const uint8_t *bytes, uint32_t length)
{
    for (uint32_t i = 0; i < size; ++i)
        number[i] = 0;
    for (uint32_t i = 0; i < length; ++i)
    {
        uint32_t position = length - 1 - i; /* byte i from the end */
        uint8_t byte = bytes[position];
        if (i / 4 >= size)
        {
            if (byte)
                return false;
            continue;
        }
        number[i / 4] |= (uint32_t)byte << (8 * (i % 4));
    }
    return true;
}

void bignum_write(const uint32_t *number, uint32_t size, uint8_t *bytes, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i)
        bytes[length - 1 - i] = i / 4 < size ? (uint8_t)(number[i / 4] >> (8 * (i % 4))) : 0;
}

int bignum_compare(const uint32_t *a, const uint32_t *b, uint32_t size)
{
    for (uint32_t i = size; i-- > 0;)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

bool bignum_is_zero(const uint32_t *number, uint32_t size)
{
    uint32_t bits = 0;
    for (uint32_t i = 0; i < size; ++i)
        bits |= number[i];
    return bits == 0;
}

uint32_t bignum_add(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t size)
{
    uint64_t carry = 0;
    for (uint32_t i = 0; i < size; ++i)
    {
        carry += (uint64_t)a[i] + b[i];
        out[i] = (uint32_t)carry;
        carry >>= 32;
    }
    return (uint32_t)carry;
}

uint32_t bignum_subtract(uint32_t *out, const uint32_t *a, const uint32_t *b, uint32_t size)
{
    uint32_t borrow = 0;
    for (uint32_t i = 0; i < size; ++i)
    {
        uint64_t difference = (uint64_t)a[i] - b[i] - borrow;
        out[i] = (uint32_t)difference;
        borrow = (uint32_t)(difference >> 63);
    }
    return borrow;
}

/* number = 2 number modulo m, for number below m. */
static void double_modulo(uint32_t *number, const uint32_t *modulus, uint32_t size)
{
    uint32_t top = bignum_add(number, number, number, size);
    if (top || bignum_compare(number, modulus, size) >= 0)
        (void)bignum_subtract(number, number, modulus, size);
}

void montgomery_start(montgomery_t *m, const uint32_t *modulus, uint32_t size)
{
    m->size = size;
    for (uint32_t i = 0; i < size; ++i)
        m->modulus[i] = modulus[i];
    /* Newton's iteration doubles the correct bits of the inverse each round. */
    uint32_t inverse = 1;
    for (unsigned round = 0; round < 5; ++round)
        inverse *= 2u - modulus[0] * inverse;
    m->inverse = 0u - inverse;
    /* R = 2^(32 size) and R^2 by doubling 1 that many times modulo the modulus. */
    uint32_t value[BIGNUM_LIMBS] = {1};
    for (uint32_t i = 0; i < 32 * size; ++i)
        double_modulo(value, modulus, size);
    for (uint32_t i = 0; i < size; ++i)
        m->one[i] = value[i];
    for (uint32_t i = 0; i < 32 * size; ++i)
        double_modulo(value, modulus, size);
    for (uint32_t i = 0; i < size; ++i)
        m->r2[i] = value[i];
}

/* Coarsely integrated operand scanning: out = a b / R modulo the modulus. */
void montgomery_multiply(const montgomery_t *m, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    uint32_t size = m->size;
    uint32_t t[BIGNUM_LIMBS + 2] = {0};
    for (uint32_t i = 0; i < size; ++i)
    {
        uint64_t carry = 0;
        uint32_t bi = b[i];
        for (uint32_t j = 0; j < size; ++j)
        {
            uint64_t sum = (uint64_t)a[j] * bi + t[j] + carry;
            t[j] = (uint32_t)sum;
            carry = sum >> 32;
        }
        uint64_t sum = (uint64_t)t[size] + carry;
        t[size] = (uint32_t)sum;
        t[size + 1] = (uint32_t)(sum >> 32);
        uint32_t q = t[0] * m->inverse;
        carry = ((uint64_t)q * m->modulus[0] + t[0]) >> 32;
        for (uint32_t j = 1; j < size; ++j)
        {
            sum = (uint64_t)q * m->modulus[j] + t[j] + carry;
            t[j - 1] = (uint32_t)sum;
            carry = sum >> 32;
        }
        sum = (uint64_t)t[size] + carry;
        t[size - 1] = (uint32_t)sum;
        t[size] = t[size + 1] + (uint32_t)(sum >> 32);
    }
    if (t[size] || bignum_compare(t, m->modulus, size) >= 0)
        (void)bignum_subtract(t, t, m->modulus, size);
    for (uint32_t i = 0; i < size; ++i)
        out[i] = t[i];
}

void montgomery_into(const montgomery_t *m, uint32_t *out, const uint32_t *a)
{
    montgomery_multiply(m, out, a, m->r2);
}

void montgomery_out_of(const montgomery_t *m, uint32_t *out, const uint32_t *a)
{
    uint32_t one[BIGNUM_LIMBS] = {1};
    montgomery_multiply(m, out, a, one);
}

void montgomery_power(const montgomery_t *m, uint32_t *out, const uint32_t *base,
                      const uint32_t *exponent, uint32_t exponent_size)
{
    uint32_t result[BIGNUM_LIMBS];
    for (uint32_t i = 0; i < m->size; ++i)
        result[i] = m->one[i];
    /* The exponents are public, so the zero bits above the highest 1 are skipped. */
    uint32_t bit = 32 * exponent_size;
    while (bit && !(exponent[(bit - 1) / 32] >> ((bit - 1) % 32) & 1))
        --bit;
    while (bit-- > 0)
    {
        montgomery_multiply(m, result, result, result);
        if (exponent[bit / 32] >> (bit % 32) & 1)
            montgomery_multiply(m, result, result, base);
    }
    for (uint32_t i = 0; i < m->size; ++i)
        out[i] = result[i];
}

void modular_add(const montgomery_t *m, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    uint32_t carry = bignum_add(out, a, b, m->size);
    if (carry || bignum_compare(out, m->modulus, m->size) >= 0)
        (void)bignum_subtract(out, out, m->modulus, m->size);
}

void modular_subtract(const montgomery_t *m, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    if (bignum_subtract(out, a, b, m->size))
        (void)bignum_add(out, out, m->modulus, m->size);
}
