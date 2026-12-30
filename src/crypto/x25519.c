#include "crypto.h"

/* X25519 with the Montgomery ladder of RFC 7748. A number modulo p = 2^255 - 19 is kept in
   sixteen limbs of 16 bits, each in an int64_t so products and carries fit. */

typedef int64_t field_t[16];

static void carry(field_t value)
{
    for (unsigned i = 0; i < 16; ++i)
    {
        int64_t over = value[i] >> 16;
        value[i] -= over * 65536;
        if (i < 15)
            value[i + 1] += over;
        else
            value[0] += 38 * over; /* 2^256 is 38 modulo p */
    }
}

static void add(field_t out, const field_t a, const field_t b)
{
    for (unsigned i = 0; i < 16; ++i)
        out[i] = a[i] + b[i];
}

static void subtract(field_t out, const field_t a, const field_t b)
{
    for (unsigned i = 0; i < 16; ++i)
        out[i] = a[i] - b[i];
}

static void multiply(field_t out, const field_t a, const field_t b)
{
    int64_t product[31] = {0};
    for (unsigned i = 0; i < 16; ++i)
        for (unsigned j = 0; j < 16; ++j)
            product[i + j] += a[i] * b[j];
    for (unsigned i = 0; i < 15; ++i)
        product[i] += 38 * product[i + 16];
    for (unsigned i = 0; i < 16; ++i)
        out[i] = product[i];
    carry(out);
    carry(out);
}

static void square(field_t out, const field_t a)
{
    multiply(out, a, a);
}

static void copy(field_t out, const field_t a)
{
    for (unsigned i = 0; i < 16; ++i)
        out[i] = a[i];
}

/* Swaps a and b when swap is 1, without a branch on it. */
static void conditional_swap(field_t a, field_t b, int64_t swap)
{
    int64_t mask = -swap;
    for (unsigned i = 0; i < 16; ++i)
    {
        int64_t t = mask & (a[i] ^ b[i]);
        a[i] ^= t;
        b[i] ^= t;
    }
}

static void unpack(field_t out, const uint8_t bytes[32])
{
    for (unsigned i = 0; i < 16; ++i)
        out[i] = (int64_t)bytes[2 * i] | (int64_t)bytes[2 * i + 1] << 8;
    out[15] &= 0x7FFF;
}

/* Writes the value reduced fully below p. */
static void pack(uint8_t bytes[32], const field_t value)
{
    field_t t, m;
    copy(t, value);
    carry(t);
    carry(t);
    carry(t);
    for (unsigned round = 0; round < 2; ++round)
    {
        m[0] = t[0] - 0xFFED;
        for (unsigned i = 1; i < 15; ++i)
        {
            m[i] = t[i] - 0xFFFF - (m[i - 1] >> 16 & 1);
            m[i - 1] &= 0xFFFF;
        }
        m[15] = t[15] - 0x7FFF - (m[14] >> 16 & 1);
        int64_t borrow = m[15] >> 16 & 1;
        m[14] &= 0xFFFF;
        conditional_swap(t, m, 1 - borrow);
    }
    for (unsigned i = 0; i < 16; ++i)
    {
        bytes[2 * i] = (uint8_t)t[i];
        bytes[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

/* a^(p - 2) = 1 / a */
static void invert(field_t out, const field_t a)
{
    field_t c;
    copy(c, a);
    for (int bit = 253; bit >= 0; --bit)
    {
        square(c, c);
        if (bit != 2 && bit != 4)
            multiply(c, c, a);
    }
    copy(out, c);
}

void x25519(uint8_t output[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t k[32];
    for (unsigned i = 0; i < 32; ++i)
        k[i] = scalar[i];
    k[0] &= 248;
    k[31] = (uint8_t)((k[31] & 127) | 64);
    field_t x1, x2 = {1}, z2 = {0}, x3, z3 = {1}, a, b, c, d, e, f;
    static const field_t a24 = {0xDB41, 1}; /* 121665 */
    unpack(x1, point);
    copy(x3, x1);
    int64_t swap = 0;
    for (int bit = 254; bit >= 0; --bit)
    {
        int64_t current = k[bit >> 3] >> (bit & 7) & 1;
        swap ^= current;
        conditional_swap(x2, x3, swap);
        conditional_swap(z2, z3, swap);
        swap = current;
        add(a, x2, z2);
        subtract(b, x2, z2);
        add(c, x3, z3);
        subtract(d, x3, z3);
        square(e, a);        /* AA */
        square(f, b);        /* BB */
        multiply(d, d, a);   /* DA */
        multiply(c, c, b);   /* CB */
        add(a, d, c);        /* DA + CB */
        subtract(b, d, c);   /* DA - CB */
        square(x3, a);       /* (DA + CB)^2 */
        square(b, b);        /* (DA - CB)^2 */
        multiply(z3, b, x1); /* x1 * (DA - CB)^2 */
        multiply(x2, e, f);  /* AA * BB */
        subtract(b, e, f);   /* E = AA - BB */
        multiply(a, b, a24); /* a24 * E */
        add(a, a, e);        /* AA + a24 * E */
        multiply(z2, b, a);  /* E * (AA + a24 * E) */
    }
    conditional_swap(x2, x3, swap);
    conditional_swap(z2, z3, swap);
    invert(z2, z2);
    multiply(x2, x2, z2);
    pack(output, x2);
    crypto_wipe(k, sizeof(k));
}

void x25519_public(uint8_t output[32], const uint8_t scalar[32])
{
    static const uint8_t base[32] = {9};
    x25519(output, scalar, base);
}
