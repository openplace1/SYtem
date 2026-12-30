#include "js/num.h"

/* Doubles are taken apart into a mantissa and a biased exponent, worked on as integers with
   guard bits, and put together by pack, which rounds to nearest, ties to even. */

#define FRACTION_MASK 0x000FFFFFFFFFFFFFULL
#define HIDDEN_BIT (1ULL << 52)

int num_leading_zeros(uint64_t x) /* x is not 0 */
{
    uint32_t hi = (uint32_t)(x >> 32);
    return hi ? __builtin_clz(hi) : 32 + __builtin_clz((uint32_t)x);
}

/* x >> s, with a 1 in the lowest bit when bits that were shifted out were not all 0 */
static uint64_t shift_sticky(uint64_t x, int s)
{
    if (s <= 0)
        return x;
    if (s >= 64)
        return x != 0;
    return (x >> s) | ((x << (64 - s)) != 0);
}

/* The double nearest to mantissa * 2^(exponent - 1085); the mantissa is not 0. */
num_t num_pack(bool negative, int32_t exponent, uint64_t mantissa)
{
    uint64_t sign = negative ? NUM_SIGN : 0;
    int zeros = num_leading_zeros(mantissa);
    if (zeros == 0)
    {
        mantissa = shift_sticky(mantissa, 1);
        ++exponent;
    }
    else if (zeros > 1)
    {
        mantissa <<= zeros - 1;
        exponent -= zeros - 1;
    }
    if (exponent >= 2047)
        return sign | NUM_INFINITY;
    if (exponent <= 0)
    {
        mantissa = shift_sticky(mantissa, 1 - exponent);
        exponent = 1;
    }
    uint32_t rest = (uint32_t)mantissa & 0x3FF;
    mantissa >>= 10;
    if (rest > 0x200 || (rest == 0x200 && (mantissa & 1)))
        ++mantissa;
    /* The hidden bit adds 1 to the exponent; a carry from rounding adds one more */
    return sign | (((uint64_t)(exponent - 1) << 52) + mantissa);
}

/* value = *mantissa * 2^(exponent - 1075) */
static int32_t unpack(num_t x, uint64_t *mantissa)
{
    int32_t exponent = (int32_t)(x >> 52) & 0x7FF;
    uint64_t m = x & FRACTION_MASK;
    if (exponent)
        m |= HIDDEN_BIT;
    else
        exponent = 1;
    *mantissa = m;
    return exponent;
}

/* As unpack, with the mantissa moved up to its bit 52 for numbers below the normal range */
int32_t num_unpack_normal(num_t x, uint64_t *mantissa)
{
    int32_t exponent = unpack(x, mantissa);
    if (*mantissa && *mantissa < HIDDEN_BIT)
    {
        int shift = num_leading_zeros(*mantissa) - 11;
        *mantissa <<= shift;
        exponent -= shift;
    }
    return exponent;
}

/* Arithmetic */

num_t num_add(num_t a, num_t b)
{
    if (num_is_nan(a) || num_is_nan(b))
        return NUM_NAN;
    if (!num_is_finite(a))
        return !num_is_finite(b) && (a ^ b) & NUM_SIGN ? NUM_NAN : a;
    if (!num_is_finite(b))
        return b;
    if (num_is_zero(a) && num_is_zero(b))
        return a & b & NUM_SIGN;
    if (num_is_zero(a))
        return b;
    if (num_is_zero(b))
        return a;
    if ((a & ~NUM_SIGN) < (b & ~NUM_SIGN))
    {
        num_t t = a;
        a = b;
        b = t;
    }
    uint64_t ma, mb;
    int32_t ea = unpack(a, &ma), eb = unpack(b, &mb);
    ma <<= 9;
    mb = shift_sticky(mb << 9, ea - eb);
    bool negative = num_is_negative(a);
    if (!((a ^ b) & NUM_SIGN))
        return num_pack(negative, ea + 1, ma + mb);
    if (ma == mb)
        return 0;
    return num_pack(negative, ea + 1, ma - mb);
}

num_t num_sub(num_t a, num_t b)
{
    return num_add(a, num_is_nan(b) ? b : b ^ NUM_SIGN);
}

void num_multiply64(uint64_t a, uint64_t b, uint64_t *high, uint64_t *low)
{
    uint64_t a0 = (uint32_t)a, a1 = a >> 32, b0 = (uint32_t)b, b1 = b >> 32;
    uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
    uint64_t middle = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
    *low = (middle << 32) | (uint32_t)p00;
    *high = p11 + (p01 >> 32) + (p10 >> 32) + (middle >> 32);
}

num_t num_mul(num_t a, num_t b)
{
    if (num_is_nan(a) || num_is_nan(b))
        return NUM_NAN;
    uint64_t sign = (a ^ b) & NUM_SIGN;
    if (!num_is_finite(a) || !num_is_finite(b))
        return num_is_zero(a) || num_is_zero(b) ? NUM_NAN : sign | NUM_INFINITY;
    if (num_is_zero(a) || num_is_zero(b))
        return sign;
    uint64_t ma, mb, high, low;
    int32_t ea = num_unpack_normal(a, &ma), eb = num_unpack_normal(b, &mb);
    num_multiply64(ma, mb, &high, &low);
    /* The product has 105 or 106 bits; 63 of them stay, the rest is sticky */
    uint64_t m = (high << 21) | (low >> 43) | ((low & ((1ULL << 43) - 1)) != 0);
    return num_pack(sign != 0, ea + eb - 1022, m);
}

num_t num_div(num_t a, num_t b)
{
    if (num_is_nan(a) || num_is_nan(b))
        return NUM_NAN;
    uint64_t sign = (a ^ b) & NUM_SIGN;
    if (!num_is_finite(a))
        return num_is_finite(b) ? sign | NUM_INFINITY : NUM_NAN;
    if (!num_is_finite(b))
        return sign;
    if (num_is_zero(b))
        return num_is_zero(a) ? NUM_NAN : sign | NUM_INFINITY;
    if (num_is_zero(a))
        return sign;
    uint64_t ma, mb;
    int32_t ea = num_unpack_normal(a, &ma), eb = num_unpack_normal(b, &mb);
    uint64_t q = 0, r = ma;
    for (int i = 0; i < 64; ++i)
    {
        q <<= 1;
        if (r >= mb)
        {
            r -= mb;
            q |= 1;
        }
        r <<= 1;
    }
    return num_pack(sign != 0, ea - eb + 1022, q | (r != 0));
}

num_t num_rem(num_t a, num_t b)
{
    if (num_is_nan(a) || num_is_nan(b) || !num_is_finite(a) || num_is_zero(b))
        return NUM_NAN;
    if (!num_is_finite(b) || num_is_zero(a) || (a & ~NUM_SIGN) < (b & ~NUM_SIGN))
        return a;
    uint64_t ma, mb;
    int32_t ea = num_unpack_normal(a, &ma), eb = num_unpack_normal(b, &mb);
    uint64_t r = ma;
    for (int32_t i = ea - eb; i > 0; --i)
    {
        if (r >= mb)
            r -= mb;
        r <<= 1;
    }
    if (r >= mb)
        r -= mb;
    if (!r)
        return a & NUM_SIGN;
    return num_pack(num_is_negative(a), eb + 10, r);
}

/* Unsigned 128-bit numbers for the square root */
typedef struct
{
    uint64_t high, low;
} wide_t;

static bool wide_less(wide_t a, wide_t b)
{
    return a.high < b.high || (a.high == b.high && a.low < b.low);
}

static wide_t wide_sub(wide_t a, wide_t b)
{
    wide_t r = {a.high - b.high - (a.low < b.low), a.low - b.low};
    return r;
}

static wide_t wide_add(wide_t a, wide_t b)
{
    wide_t r = {a.high + b.high, a.low + b.low};
    r.high += r.low < a.low;
    return r;
}

static wide_t wide_shift_right(wide_t a, int s)
{
    if (s >= 64)
        return (wide_t){0, a.high >> (s - 64)};
    if (!s)
        return a;
    return (wide_t){a.high >> s, (a.low >> s) | (a.high << (64 - s))};
}

num_t num_sqrt(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (num_is_zero(x))
        return x;
    if (num_is_negative(x))
        return NUM_NAN;
    if (!num_is_finite(x))
        return x;
    uint64_t m;
    int32_t e = num_unpack_normal(x, &m) - 1075; /* x = m * 2^e */
    if (e & 1)
    {
        m <<= 1;
        --e;
    }
    /* The integer root of m * 2^70 has 62 bits */
    wide_t rest = {m << 6, 0}, root = {0, 0}, bit = {1ULL << 58, 0};
    while (bit.high || bit.low)
    {
        wide_t sum = wide_add(root, bit);
        root = wide_shift_right(root, 1);
        if (!wide_less(rest, sum))
        {
            rest = wide_sub(rest, sum);
            root = wide_add(root, bit);
        }
        bit = wide_shift_right(bit, 2);
    }
    return num_pack(false, e / 2 + 1050, root.low | (rest.high || rest.low));
}

/* Comparison */

int num_compare(num_t a, num_t b)
{
    if (num_is_nan(a) || num_is_nan(b))
        return 2;
    if (num_is_zero(a) && num_is_zero(b))
        return 0;
    /* Ordered as integers once negative numbers are turned around */
    uint64_t ka = num_is_negative(a) ? ~a : a | NUM_SIGN;
    uint64_t kb = num_is_negative(b) ? ~b : b | NUM_SIGN;
    return ka < kb ? -1 : ka > kb ? 1 : 0;
}

bool num_equal(num_t a, num_t b)
{
    return num_compare(a, b) == 0;
}

bool num_less(num_t a, num_t b)
{
    return num_compare(a, b) == -1;
}

bool num_same_zero(num_t a, num_t b)
{
    return (num_is_nan(a) && num_is_nan(b)) || num_compare(a, b) == 0;
}

bool num_same(num_t a, num_t b)
{
    return (num_is_nan(a) && num_is_nan(b)) || a == b;
}

/* Integers */

num_t num_from_uint64(uint64_t value)
{
    return value ? num_pack(false, 1085, value) : 0;
}

num_t num_from_int64(int64_t value)
{
    if (value >= 0)
        return num_from_uint64((uint64_t)value);
    return num_pack(true, 1085, (uint64_t)0 - (uint64_t)value);
}

num_t num_from_int(int32_t value)
{
    return num_from_int64(value);
}

num_t num_from_uint(uint32_t value)
{
    return num_from_uint64(value);
}

uint32_t num_to_uint32(num_t x)
{
    if (!num_is_finite(x))
        return 0;
    int32_t e = (int32_t)(x >> 52) & 0x7FF;
    if (e < 1023)
        return 0;
    uint64_t m = (x & FRACTION_MASK) | HIDDEN_BIT;
    int32_t shift = e - 1075;
    uint32_t value = shift >= 32  ? 0
                     : shift >= 0 ? (uint32_t)(m << shift)
                                  : (uint32_t)(m >> -shift);
    return num_is_negative(x) ? 0u - value : value;
}

int32_t num_to_int32(num_t x)
{
    return (int32_t)num_to_uint32(x);
}

int64_t num_to_int64(num_t x)
{
    if (num_is_nan(x))
        return 0;
    int32_t e = (int32_t)(x >> 52) & 0x7FF;
    if (e < 1023)
        return 0;
    if (e >= 1023 + 63)
        return num_is_negative(x) ? INT64_MIN : INT64_MAX;
    uint64_t m = (x & FRACTION_MASK) | HIDDEN_BIT;
    int32_t shift = e - 1075;
    uint64_t value = shift >= 0 ? m << shift : m >> -shift;
    return num_is_negative(x) ? -(int64_t)value : (int64_t)value;
}

bool num_is_integer(num_t x)
{
    if (!num_is_finite(x))
        return false;
    int32_t e = (int32_t)(x >> 52) & 0x7FF;
    if (e >= 1075)
        return true;
    if (e < 1023)
        return num_is_zero(x);
    return !(x & ((1ULL << (1075 - e)) - 1));
}

bool num_as_int(num_t x, int32_t *out)
{
    if (!num_is_integer(x))
        return false;
    if (num_is_zero(x))
    {
        *out = 0;
        return true;
    }
    int32_t e = (int32_t)(x >> 52) & 0x7FF;
    if (e > 1023 + 31)
        return false;
    int64_t v = num_to_int64(x);
    if (v < INT32_MIN || v > INT32_MAX)
        return false;
    *out = (int32_t)v;
    return true;
}

/* Rounding to integers */

num_t num_trunc(num_t x)
{
    if (!num_is_finite(x))
        return x;
    int32_t e = (int32_t)(x >> 52) & 0x7FF;
    if (e >= 1075)
        return x;
    if (e < 1023)
        return x & NUM_SIGN;
    return x & ~((1ULL << (1075 - e)) - 1);
}

num_t num_floor(num_t x)
{
    num_t t = num_trunc(x);
    if (t == x || !num_is_negative(x))
        return t;
    return num_sub(t, NUM_ONE);
}

num_t num_ceil(num_t x)
{
    num_t t = num_trunc(x);
    if (t == x || num_is_negative(x))
        return t == 0 && num_is_negative(x) ? NUM_SIGN : t;
    return num_add(t, NUM_ONE);
}

num_t num_round(num_t x)
{
    if (!num_is_finite(x) || num_is_integer(x))
        return x;
    num_t floor = num_floor(x);
    num_t result = num_compare(num_sub(x, floor), 0x3FE0000000000000ULL) >= 0
                       ? num_add(floor, NUM_ONE)
                       : floor;
    return num_is_zero(result) ? x & NUM_SIGN : result;
}

num_t num_fround(num_t x)
{
    if (!num_is_finite(x) || num_is_zero(x))
        return x;
    uint64_t m;
    int32_t e = num_unpack_normal(x, &m); /* m has its bit 52 set */
    /* Floats keep 24 bits, fewer below 2^-126 */
    int32_t drop = 29;
    if (e - 1023 < -126)
        drop += -126 - (e - 1023);
    if (drop >= 64)
        return x & NUM_SIGN;
    uint64_t kept = m >> drop, rest = m & ((1ULL << drop) - 1), half = 1ULL << (drop - 1);
    if (rest > half || (rest == half && (kept & 1)))
        ++kept;
    if (!kept)
        return x & NUM_SIGN;
    num_t result = num_pack(num_is_negative(x), e + drop + 10, kept);
    if (((result >> 52) & 0x7FF) > 1023 + 127)
        return (x & NUM_SIGN) | NUM_INFINITY;
    return result;
}

/* Big integers for exact decimal conversion */

#define BIG_LIMBS 160

typedef struct
{
    uint32_t count;
    uint32_t limbs[BIG_LIMBS];
} big_t;

static void big_set(big_t *b, uint64_t value)
{
    b->count = 0;
    while (value)
    {
        b->limbs[b->count++] = (uint32_t)value;
        value >>= 32;
    }
}

static void big_mul_small(big_t *b, uint32_t factor)
{
    uint64_t carry = 0;
    for (uint32_t i = 0; i < b->count; ++i)
    {
        uint64_t v = (uint64_t)b->limbs[i] * factor + carry;
        b->limbs[i] = (uint32_t)v;
        carry = v >> 32;
    }
    if (carry && b->count < BIG_LIMBS)
        b->limbs[b->count++] = (uint32_t)carry;
}

static void big_add_small(big_t *b, uint32_t value)
{
    uint64_t carry = value;
    for (uint32_t i = 0; i < b->count && carry; ++i)
    {
        uint64_t v = (uint64_t)b->limbs[i] + carry;
        b->limbs[i] = (uint32_t)v;
        carry = v >> 32;
    }
    if (carry && b->count < BIG_LIMBS)
        b->limbs[b->count++] = (uint32_t)carry;
}

static void big_mul_pow10(big_t *b, int32_t k)
{
    static const uint32_t powers[10] = {1,      10,      100,      1000,      10000,
                                        100000, 1000000, 10000000, 100000000, 1000000000};
    for (; k >= 9; k -= 9)
        big_mul_small(b, powers[9]);
    if (k > 0)
        big_mul_small(b, powers[k]);
}

static void big_shift_left(big_t *b, uint32_t bits)
{
    if (!b->count)
        return;
    uint32_t words = bits / 32, s = bits % 32;
    if (b->count + words + 1 > BIG_LIMBS)
        words = BIG_LIMBS - b->count - 1;
    if (s)
    {
        uint32_t carry = 0;
        for (uint32_t i = 0; i < b->count; ++i)
        {
            uint32_t v = b->limbs[i];
            b->limbs[i] = (v << s) | carry;
            carry = v >> (32 - s);
        }
        if (carry)
            b->limbs[b->count++] = carry;
    }
    if (words)
    {
        for (uint32_t i = b->count; i-- > 0;)
            b->limbs[i + words] = b->limbs[i];
        for (uint32_t i = 0; i < words; ++i)
            b->limbs[i] = 0;
        b->count += words;
    }
}

static void big_shift_right1(big_t *b)
{
    for (uint32_t i = 0; i < b->count; ++i)
        b->limbs[i] = (b->limbs[i] >> 1) | (i + 1 < b->count ? b->limbs[i + 1] << 31 : 0);
    while (b->count && !b->limbs[b->count - 1])
        --b->count;
}

static uint32_t big_bits(const big_t *b)
{
    if (!b->count)
        return 0;
    return b->count * 32 - (uint32_t)__builtin_clz(b->limbs[b->count - 1]);
}

static int big_compare(const big_t *a, const big_t *b)
{
    if (a->count != b->count)
        return a->count < b->count ? -1 : 1;
    for (uint32_t i = a->count; i-- > 0;)
        if (a->limbs[i] != b->limbs[i])
            return a->limbs[i] < b->limbs[i] ? -1 : 1;
    return 0;
}

static void big_sub(big_t *a, const big_t *b) /* a >= b */
{
    uint32_t borrow = 0;
    for (uint32_t i = 0; i < a->count; ++i)
    {
        uint64_t v = (uint64_t)a->limbs[i] - (i < b->count ? b->limbs[i] : 0) - borrow;
        a->limbs[i] = (uint32_t)v;
        borrow = (v >> 32) ? 1 : 0;
    }
    while (a->count && !a->limbs[a->count - 1])
        --a->count;
}

static uint32_t big_div_small(big_t *b, uint32_t d)
{
    uint32_t rest = 0;
    for (uint32_t i = b->count; i-- > 0;)
    {
        uint64_t v = ((uint64_t)rest << 32) | b->limbs[i];
        rest = num_div_small(&v, d);
        b->limbs[i] = (uint32_t)v;
    }
    while (b->count && !b->limbs[b->count - 1])
        --b->count;
    return rest;
}

/* quotient = numerator / denominator; numerator keeps the remainder */
static void big_divide(big_t *numerator, const big_t *denominator, big_t *quotient)
{
    quotient->count = 0;
    uint32_t nb = big_bits(numerator), db = big_bits(denominator);
    if (nb < db)
        return;
    static big_t shifted;
    shifted = *denominator;
    uint32_t s = nb - db;
    big_shift_left(&shifted, s);
    quotient->count = s / 32 + 1;
    for (uint32_t i = 0; i < quotient->count; ++i)
        quotient->limbs[i] = 0;
    for (uint32_t i = s + 1; i-- > 0;)
    {
        if (big_compare(numerator, &shifted) >= 0)
        {
            big_sub(numerator, &shifted);
            quotient->limbs[i / 32] |= 1u << (i % 32);
        }
        big_shift_right1(&shifted);
    }
    while (quotient->count && !quotient->limbs[quotient->count - 1])
        --quotient->count;
}

/* The double nearest to b * 2^exponent; sticky tells that a little more follows. */
static num_t big_to_num(const big_t *b, bool sticky, int32_t exponent)
{
    uint32_t bits = big_bits(b);
    if (!bits)
        return 0;
    uint64_t top = 0;
    /* The top 64 bits, the ones below as sticky */
    for (int32_t k = 0; k < 64; ++k)
    {
        int32_t bit = (int32_t)bits - 1 - k;
        top <<= 1;
        if (bit >= 0)
            top |= (b->limbs[bit / 32] >> (bit % 32)) & 1;
    }
    for (int32_t bit = (int32_t)bits - 65; bit >= 0 && !sticky; --bit)
        if ((b->limbs[bit / 32] >> (bit % 32)) & 1)
            sticky = true;
    return num_pack(false, (int32_t)bits + exponent + 1021, top | sticky);
}

/* Decimal digits to a double: value = digits * 10^exponent, sticky when nonzero digits were
   left out after them. */
#define DIGIT_LIMIT 780

static num_t decimal_to_num(const char *digits, uint32_t count, int32_t exponent, bool sticky)
{
    static const num_t exact_powers[23] = {
        0x3FF0000000000000ULL, 0x4024000000000000ULL, 0x4059000000000000ULL, 0x408F400000000000ULL,
        0x40C3880000000000ULL, 0x40F86A0000000000ULL, 0x412E848000000000ULL, 0x416312D000000000ULL,
        0x4197D78400000000ULL, 0x41CDCD6500000000ULL, 0x4202A05F20000000ULL, 0x42374876E8000000ULL,
        0x426D1A94A2000000ULL, 0x42A2309CE5400000ULL, 0x42D6BCC41E900000ULL, 0x430C6BF526340000ULL,
        0x4341C37937E08000ULL, 0x4376345785D8A000ULL, 0x43ABC16D674EC800ULL, 0x43E158E460913D00ULL,
        0x4415AF1D78B58C40ULL, 0x444B1AE4D6E2EF50ULL, 0x4480F0CF064DD592ULL};
    while (count && digits[0] == '0')
        ++digits, --count;
    while (count && digits[count - 1] == '0')
    {
        --count;
        ++exponent;
    }
    if (!count)
        return 0;
    if ((int32_t)count + exponent > 310)
        return NUM_INFINITY;
    if ((int32_t)count + exponent < -330)
        return 0;
    if (!sticky && count <= 15 && exponent >= -22 && exponent <= 22 + 15 - (int32_t)count)
    {
        uint64_t value = 0;
        for (uint32_t i = 0; i < count; ++i)
            value = value * 10 + (uint32_t)(digits[i] - '0');
        if (exponent > 22)
        {
            for (int32_t k = exponent - 22; k > 0; --k)
                value *= 10;
            exponent = 22;
        }
        num_t v = num_from_uint64(value);
        return exponent >= 0 ? num_mul(v, exact_powers[exponent])
                             : num_div(v, exact_powers[-exponent]);
    }
    static big_t b, d, q;
    big_set(&b, 0);
    for (uint32_t i = 0; i < count; ++i)
    {
        big_mul_small(&b, 10);
        big_add_small(&b, (uint32_t)(digits[i] - '0'));
    }
    if (sticky)
    {
        big_mul_small(&b, 10);
        big_add_small(&b, 1);
        --exponent;
    }
    if (exponent >= 0)
    {
        big_mul_pow10(&b, exponent);
        return big_to_num(&b, false, 0);
    }
    big_set(&d, 1);
    big_mul_pow10(&d, -exponent);
    int32_t s = (int32_t)big_bits(&d) - (int32_t)big_bits(&b) + 66;
    if (s < 0)
        s = 0;
    big_shift_left(&b, (uint32_t)s);
    big_divide(&b, &d, &q);
    return big_to_num(&q, b.count != 0, -s);
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

num_t num_parse(const char *text, uint32_t length, uint32_t *used)
{
    static char digits[DIGIT_LIMIT];
    uint32_t count = 0, i = 0;
    int32_t exponent = 0;
    bool sticky = false, any = false;
    for (; i < length && is_digit(text[i]); ++i)
    {
        any = true;
        if (count == 0 && text[i] == '0')
            continue;
        if (count < DIGIT_LIMIT)
            digits[count++] = text[i];
        else
        {
            ++exponent;
            sticky = sticky || text[i] != '0';
        }
    }
    if (i < length && text[i] == '.')
    {
        uint32_t point = i++;
        bool fraction = false;
        for (; i < length && is_digit(text[i]); ++i)
        {
            fraction = true;
            if (count == 0 && text[i] == '0')
            {
                --exponent;
                continue;
            }
            if (count < DIGIT_LIMIT)
            {
                digits[count++] = text[i];
                --exponent;
            }
            else
                sticky = sticky || text[i] != '0';
        }
        if (!any && !fraction)
            i = point;
        any = any || fraction;
    }
    if (!any)
    {
        *used = 0;
        return NUM_NAN;
    }
    if (i < length && (text[i] == 'e' || text[i] == 'E'))
    {
        uint32_t j = i + 1;
        bool negative = false;
        if (j < length && (text[j] == '+' || text[j] == '-'))
            negative = text[j++] == '-';
        if (j < length && is_digit(text[j]))
        {
            int32_t power = 0;
            for (; j < length && is_digit(text[j]); ++j)
                if (power < 100000)
                    power = power * 10 + (text[j] - '0');
            exponent += negative ? -power : power;
            i = j;
        }
    }
    *used = i;
    return decimal_to_num(digits, count, exponent, sticky);
}

static int digit_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z')
        return c - 'A' + 10;
    return 99;
}

num_t num_parse_radix(const char *text, uint32_t length, uint32_t radix, uint32_t *used)
{
    static big_t b;
    big_set(&b, 0);
    uint32_t i = 0;
    int32_t extra = 0; /* digits after the big number got too large */
    for (; i < length && (uint32_t)digit_value(text[i]) < radix; ++i)
    {
        if (big_bits(&b) > 1200)
        {
            ++extra;
            continue;
        }
        big_mul_small(&b, radix);
        big_add_small(&b, (uint32_t)digit_value(text[i]));
    }
    *used = i;
    if (!i)
        return NUM_NAN;
    if (extra)
        return NUM_INFINITY;
    return big_to_num(&b, false, 0);
}

/* Digits of numbers */

/* The digits of b in decimal into out; their count comes back. */
static uint32_t big_decimal(big_t *b, char *out)
{
    static char reversed[1300];
    uint32_t n = 0;
    while (b->count)
    {
        uint32_t chunk = big_div_small(b, 1000000000u);
        for (int k = 0; k < 9; ++k)
        {
            reversed[n++] = (char)('0' + chunk % 10);
            chunk /= 10;
        }
    }
    while (n > 1 && reversed[n - 1] == '0')
        --n;
    if (!n)
        reversed[n++] = '0';
    for (uint32_t i = 0; i < n; ++i)
        out[i] = reversed[n - 1 - i];
    return n;
}

/* x = m * 2^e, m below 2^53 and not 0 */
static int32_t parts(num_t x, uint64_t *m)
{
    return unpack(x, m) - 1075;
}

/* Exactly count significant digits of |x| (finite, not 0), rounded to nearest with ties even
   or, with half_up, away from 0. The decimal exponent of the first digit comes back: x is
   about d.ddd * 10^k. */
static int32_t exact_digits(num_t x, uint32_t count, bool half_up, char *out)
{
    uint64_t m;
    int32_t e = parts(x, &m);
    int32_t bits = 63 - num_leading_zeros(m) + e; /* floor(log2 x) */
    int32_t k = (bits * 78913) >> 18;             /* about floor(log10 x) */
    static big_t numerator, denominator, quotient, limit;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        int32_t t = (int32_t)count - 1 - k;
        big_set(&numerator, m);
        big_set(&denominator, 1);
        if (e > 0)
            big_shift_left(&numerator, (uint32_t)e);
        else
            big_shift_left(&denominator, (uint32_t)-e);
        if (t > 0)
            big_mul_pow10(&numerator, t);
        else
            big_mul_pow10(&denominator, -t);
        big_divide(&numerator, &denominator, &quotient);
        /* quotient must have count digits */
        big_set(&limit, 1);
        big_mul_pow10(&limit, (int32_t)count);
        if (big_compare(&quotient, &limit) >= 0)
        {
            ++k;
            continue;
        }
        big_set(&limit, 1);
        big_mul_pow10(&limit, (int32_t)count - 1);
        if (big_compare(&quotient, &limit) < 0)
        {
            --k;
            continue;
        }
        break;
    }
    /* numerator holds the remainder: rounding */
    big_shift_left(&numerator, 1);
    int c = big_compare(&numerator, &denominator);
    if (c > 0 || (c == 0 && (half_up || (quotient.count && (quotient.limbs[0] & 1)))))
        big_add_small(&quotient, 1);
    big_set(&limit, 1);
    big_mul_pow10(&limit, (int32_t)count);
    if (big_compare(&quotient, &limit) >= 0)
    {
        big_set(&quotient, 1);
        big_mul_pow10(&quotient, (int32_t)count - 1);
        ++k;
    }
    big_decimal(&quotient, out);
    return k;
}

/* The shortest digits that read back as |x|; their count, and k as above. */
static uint32_t shortest_digits(num_t x, char *out, int32_t *k)
{
    char digits[20];
    x &= ~NUM_SIGN;
    for (uint32_t count = 1; count <= 17; ++count)
    {
        *k = exact_digits(x, count, false, digits);
        if (decimal_to_num(digits, count, *k - (int32_t)count + 1, false) == x || count == 17)
        {
            while (count > 1 && digits[count - 1] == '0')
                --count;
            for (uint32_t i = 0; i < count; ++i)
                out[i] = digits[i];
            return count;
        }
    }
    return 0;
}

static uint32_t put_text(char *out, uint32_t at, const char *text)
{
    while (*text)
        out[at++] = *text++;
    out[at] = '\0';
    return at;
}

static uint32_t put_int(char *out, uint32_t at, uint64_t value)
{
    char reversed[24];
    uint32_t n = 0;
    do
        reversed[n++] = (char)('0' + num_div_small(&value, 10));
    while (value);
    while (n)
        out[at++] = reversed[--n];
    return at;
}

static uint32_t put_exponent(char *out, uint32_t at, int32_t e)
{
    out[at++] = 'e';
    out[at++] = e < 0 ? '-' : '+';
    return put_int(out, at, (uint64_t)(e < 0 ? -e : e));
}

uint32_t num_format(num_t x, char *out)
{
    uint32_t at = 0;
    if (num_is_nan(x))
        return put_text(out, 0, "NaN");
    if (num_is_zero(x))
        return put_text(out, 0, "0");
    if (num_is_negative(x))
        out[at++] = '-';
    if (!num_is_finite(x))
        return put_text(out, at, "Infinity");
    num_t magnitude = x & ~NUM_SIGN;
    if (num_is_integer(magnitude) && magnitude < 0x4340000000000000ULL) /* below 2^53 */
    {
        at = put_int(out, at, (uint64_t)num_to_int64(magnitude));
        out[at] = '\0';
        return at;
    }
    char digits[20];
    int32_t k;
    uint32_t count = shortest_digits(x, digits, &k);
    int32_t n = k + 1; /* the point after n digits */
    if ((int32_t)count <= n && n <= 21)
    {
        for (uint32_t i = 0; i < count; ++i)
            out[at++] = digits[i];
        for (int32_t i = (int32_t)count; i < n; ++i)
            out[at++] = '0';
    }
    else if (0 < n && n <= 21)
    {
        for (uint32_t i = 0; i < count; ++i)
        {
            if ((int32_t)i == n)
                out[at++] = '.';
            out[at++] = digits[i];
        }
    }
    else if (-6 < n && n <= 0)
    {
        out[at++] = '0';
        out[at++] = '.';
        for (int32_t i = 0; i < -n; ++i)
            out[at++] = '0';
        for (uint32_t i = 0; i < count; ++i)
            out[at++] = digits[i];
    }
    else
    {
        out[at++] = digits[0];
        if (count > 1)
        {
            out[at++] = '.';
            for (uint32_t i = 1; i < count; ++i)
                out[at++] = digits[i];
        }
        at = put_exponent(out, at, n - 1);
    }
    out[at] = '\0';
    return at;
}

uint32_t num_format_fixed(num_t x, int32_t digits, char *out)
{
    if (num_is_nan(x))
        return put_text(out, 0, "NaN");
    if (num_compare(num_abs(x), 0x444B1AE4D6E2EF50ULL) >= 0) /* 1e21 */
        return num_format(x, out);
    uint32_t at = 0;
    if (num_less(x, 0))
        out[at++] = '-';
    /* n = |x| * 10^digits, rounded half up */
    static big_t numerator, denominator, quotient;
    static char text[200];
    uint32_t length;
    if (num_is_zero(x))
        length = put_text(text, 0, "0");
    else
    {
        uint64_t m;
        int32_t e = parts(x, &m);
        big_set(&numerator, m);
        big_set(&denominator, 1);
        if (e > 0)
            big_shift_left(&numerator, (uint32_t)e);
        else
            big_shift_left(&denominator, (uint32_t)-e);
        big_mul_pow10(&numerator, digits);
        big_divide(&numerator, &denominator, &quotient);
        big_shift_left(&numerator, 1);
        if (big_compare(&numerator, &denominator) >= 0)
            big_add_small(&quotient, 1);
        length = big_decimal(&quotient, text);
    }
    if (digits == 0)
    {
        for (uint32_t i = 0; i < length; ++i)
            out[at++] = text[i];
        out[at] = '\0';
        return at;
    }
    /* At least one digit before the point */
    int32_t before = (int32_t)length - digits;
    if (before <= 0)
    {
        out[at++] = '0';
        out[at++] = '.';
        for (int32_t i = 0; i < -before; ++i)
            out[at++] = '0';
        for (uint32_t i = 0; i < length; ++i)
            out[at++] = text[i];
    }
    else
        for (uint32_t i = 0; i < length; ++i)
        {
            if ((int32_t)i == before)
                out[at++] = '.';
            out[at++] = text[i];
        }
    out[at] = '\0';
    return at;
}

uint32_t num_format_exponential(num_t x, int32_t digits, char *out)
{
    if (num_is_nan(x) || !num_is_finite(x))
        return num_format(x, out);
    uint32_t at = 0;
    if (num_is_negative(x) && !num_is_zero(x))
        out[at++] = '-';
    static char text[120];
    uint32_t count;
    int32_t k = 0;
    if (num_is_zero(x))
    {
        count = digits < 0 ? 1 : (uint32_t)digits + 1;
        for (uint32_t i = 0; i < count; ++i)
            text[i] = '0';
    }
    else if (digits < 0)
        count = shortest_digits(x, text, &k);
    else
    {
        count = (uint32_t)digits + 1;
        k = exact_digits(x & ~NUM_SIGN, count, true, text);
    }
    out[at++] = text[0];
    if (count > 1)
    {
        out[at++] = '.';
        for (uint32_t i = 1; i < count; ++i)
            out[at++] = text[i];
    }
    at = put_exponent(out, at, k);
    out[at] = '\0';
    return at;
}

uint32_t num_format_precision(num_t x, int32_t precision, char *out)
{
    if (num_is_nan(x) || !num_is_finite(x))
        return num_format(x, out);
    uint32_t at = 0;
    if (num_is_negative(x) && !num_is_zero(x))
        out[at++] = '-';
    static char text[120];
    uint32_t count = (uint32_t)precision;
    int32_t k = 0;
    if (num_is_zero(x))
        for (uint32_t i = 0; i < count; ++i)
            text[i] = '0';
    else
        k = exact_digits(x & ~NUM_SIGN, count, true, text);
    if (k < -6 || k >= precision)
    {
        out[at++] = text[0];
        if (count > 1)
        {
            out[at++] = '.';
            for (uint32_t i = 1; i < count; ++i)
                out[at++] = text[i];
        }
        at = put_exponent(out, at, k);
    }
    else if (k >= 0)
        for (uint32_t i = 0; i < count; ++i)
        {
            if ((int32_t)i == k + 1)
                out[at++] = '.';
            out[at++] = text[i];
        }
    else
    {
        out[at++] = '0';
        out[at++] = '.';
        for (int32_t i = 0; i < -(k + 1); ++i)
            out[at++] = '0';
        for (uint32_t i = 0; i < count; ++i)
            out[at++] = text[i];
    }
    out[at] = '\0';
    return at;
}

/* Other radices, the way V8 writes them: the fraction as long as it tells the number apart
   from its neighbours. */
uint32_t num_format_radix(num_t x, uint32_t radix, char *out)
{
    static const char chars[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    if (radix == 10 || num_is_nan(x) || !num_is_finite(x) || num_is_zero(x))
        return num_format(x, out);
    static char buffer[2200];
    const uint32_t middle = 1100;
    uint32_t integer_at = middle, fraction_at = middle;
    bool negative = num_is_negative(x);
    x &= ~NUM_SIGN;
    num_t integer = num_floor(x), fraction = num_sub(x, integer);
    num_t next = x + 1; /* the next double up */
    num_t delta = num_mul(0x3FE0000000000000ULL, num_sub(next, x));
    if (num_less(delta, 1))
        delta = 1; /* the smallest double */
    num_t r = num_from_uint(radix);
    if (num_compare(fraction, delta) >= 0)
    {
        buffer[fraction_at++] = '.';
        do
        {
            fraction = num_mul(fraction, r);
            delta = num_mul(delta, r);
            int32_t digit = (int32_t)num_to_int64(fraction);
            if (digit < 0 || (uint32_t)digit >= radix)
                digit = 0;
            buffer[fraction_at++] = chars[digit];
            fraction = num_sub(fraction, num_from_int(digit));
            int c = num_compare(fraction, 0x3FE0000000000000ULL);
            if (c > 0 || (c == 0 && (digit & 1)))
            {
                if (num_compare(num_add(fraction, delta), NUM_ONE) > 0)
                {
                    /* Round up, carrying into the integer part when the digits are all
                       the highest */
                    for (;;)
                    {
                        --fraction_at;
                        if (fraction_at == middle)
                        {
                            integer = num_add(integer, NUM_ONE);
                            break;
                        }
                        char ch = buffer[fraction_at];
                        int d = ch > '9' ? ch - 'a' + 10 : ch - '0';
                        if ((uint32_t)d + 1 < radix)
                        {
                            buffer[fraction_at++] = chars[d + 1];
                            break;
                        }
                    }
                    break;
                }
            }
        } while (num_compare(fraction, delta) >= 0 && fraction_at < sizeof(buffer) - 1);
    }
    /* Integer digits beyond the precision are zeros */
    while (((num_div(integer, r) >> 52) & 0x7FF) > 1075 && integer_at > 1)
    {
        integer = num_div(integer, r);
        buffer[--integer_at] = '0';
    }
    do
    {
        num_t remainder = num_rem(integer, r);
        buffer[--integer_at] = chars[num_to_int32(remainder)];
        integer = num_div(num_sub(integer, remainder), r);
    } while (num_less(0, integer) && integer_at > 1);
    if (negative)
        buffer[--integer_at] = '-';
    uint32_t n = 0;
    for (uint32_t i = integer_at; i < fraction_at; ++i)
        out[n++] = buffer[i];
    out[n] = '\0';
    return n;
}
