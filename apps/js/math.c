#include "js/num.h"

/* The functions of Math. They work in xf_t, a float with a 64-bit mantissa and a wide
   exponent, take series after reducing their arguments, and round once at the end, which
   keeps them within about one unit in the last place of the double. */

typedef struct
{
    uint64_t m; /* bit 63 set, or 0 for zero */
    int32_t e;  /* value = m * 2^(e - 63) */
    bool negative;
} xf_t;

static const xf_t XF_ZERO = {0, 0, false};
static const xf_t XF_ONE = {1ULL << 63, 0, false};
static const xf_t XF_TWO = {1ULL << 63, 1, false};
static const xf_t XF_PI = {0xC90FDAA22168C235ULL, 1, false};
static const xf_t XF_PI_2 = {0xC90FDAA22168C235ULL, 0, false};
static const xf_t XF_PI_4 = {0xC90FDAA22168C235ULL, -1, false};
static const xf_t XF_LN2 = {0xB17217F7D1CF79ACULL, -1, false};
/* ln 2 in a part with 53 bits, whose products with exponents are exact, and the rest */
static const xf_t XF_LN2_HIGH = {0xB17217F7D1CF7800ULL, -1, false};
static const xf_t XF_LN2_LOW = {0xD5E4F1D9CC01F97BULL, -56, false};
static const xf_t XF_LOG2_E = {0xB8AA3B295C17F0BCULL, 0, false};
static const xf_t XF_LOG10_E = {0xDE5BD8A937287195ULL, -2, false};
static const xf_t XF_LOG10_2 = {0x9A209A84FBCFF799ULL, -2, false};

/* 2/pi after the point, for reducing large arguments of sin, cos and tan */
static const uint32_t TWO_OVER_PI[48] = {
    0xA2F9836E, 0x4E441529, 0xFC2757D1, 0xF534DDC0, 0xDB629599, 0x3C439041, 0xFE5163AB, 0xDEBBC561,
    0xB7246E3A, 0x424DD2E0, 0x06492EEA, 0x09D1921C, 0xFE1DEB1C, 0xB129A73E, 0xE88235F5, 0x2EBB4484,
    0xE99C7026, 0xB45F7E41, 0x3991D639, 0x835339F4, 0x9C845F8B, 0xBDF9283B, 0x1FF897FF, 0xDE05980F,
    0xEF2F118B, 0x5A0A6D1F, 0x6D367ECF, 0x27CB09B7, 0x4F463F66, 0x9E5FEA2D, 0x7527BAC7, 0xEBE5F17B,
    0x3D0739F7, 0x8A5292EA, 0x6BFB5FB1, 0x1F8D5D08, 0x56033046, 0xFC7B6BAB, 0xF0CFBC20, 0x9AF4361D,
    0xA9E39161, 0x5EE61B08, 0x6599855F, 0x14A06840, 0x8DFFD880, 0x4D732731, 0x06061556, 0xCA73A8C9};

/* Arithmetic of xf_t */

static xf_t xf_from(num_t x) /* finite */
{
    uint64_t m;
    int32_t e = num_unpack_normal(x, &m);
    if (!m)
        return (xf_t){0, 0, num_is_negative(x)};
    return (xf_t){m << 11, e - 1075 + 52, num_is_negative(x)};
}

static num_t xf_to(xf_t a)
{
    if (!a.m)
        return a.negative ? NUM_SIGN : 0;
    if (a.e > 2000)
        return (a.negative ? NUM_SIGN : 0) | NUM_INFINITY;
    if (a.e < -2000)
        return a.negative ? NUM_SIGN : 0;
    return num_pack(a.negative, a.e + 1023, (a.m >> 1) | (a.m & 1));
}

static xf_t xf_int(int64_t v)
{
    if (!v)
        return XF_ZERO;
    uint64_t magnitude = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
    int z = num_leading_zeros(magnitude);
    return (xf_t){magnitude << z, 63 - z, v < 0};
}

static xf_t xf_neg(xf_t a)
{
    a.negative = !a.negative;
    return a;
}

static xf_t xf_abs(xf_t a)
{
    a.negative = false;
    return a;
}

static xf_t xf_scale(xf_t a, int32_t k) /* a * 2^k */
{
    if (a.m)
        a.e += k;
    return a;
}

static xf_t xf_round(uint64_t high, uint64_t low, int32_t e, bool negative)
{
    if ((low >> 63) && ((low << 1) || (high & 1)))
    {
        ++high;
        if (!high)
        {
            high = 1ULL << 63;
            ++e;
        }
    }
    return (xf_t){high, e, negative};
}

static xf_t xf_mul(xf_t a, xf_t b)
{
    bool negative = a.negative != b.negative;
    if (!a.m || !b.m)
        return (xf_t){0, 0, negative};
    uint64_t high, low;
    num_multiply64(a.m, b.m, &high, &low);
    int32_t e = a.e + b.e;
    if (high >> 63)
        ++e;
    else
    {
        high = (high << 1) | (low >> 63);
        low <<= 1;
    }
    return xf_round(high, low, e, negative);
}

static xf_t xf_add(xf_t a, xf_t b)
{
    if (!a.m)
        return b;
    if (!b.m)
        return a;
    if (a.e < b.e || (a.e == b.e && a.m < b.m))
    {
        xf_t t = a;
        a = b;
        b = t;
    }
    int32_t d = a.e - b.e;
    uint64_t bh, bl;
    if (d == 0)
        bh = b.m, bl = 0;
    else if (d < 64)
        bh = b.m >> d, bl = b.m << (64 - d);
    else if (d == 64)
        bh = 0, bl = b.m;
    else if (d < 128)
        bh = 0, bl = (b.m >> (d - 64)) | ((b.m << (128 - d)) != 0);
    else
        bh = 0, bl = 1;
    int32_t e = a.e;
    uint64_t h, l;
    if (a.negative == b.negative)
    {
        l = bl;
        uint64_t h1 = a.m + bh;
        bool carry = h1 < a.m;
        h = h1;
        if (carry)
        {
            l = (l >> 1) | (h << 63) | (l & 1);
            h = (h >> 1) | (1ULL << 63);
            ++e;
        }
    }
    else
    {
        l = 0 - bl;
        h = a.m - bh - (bl != 0);
        if (!h && !l)
            return XF_ZERO;
        if (!h)
        {
            h = l;
            l = 0;
            e -= 64;
        }
        int z = num_leading_zeros(h);
        if (z)
        {
            h = (h << z) | (l >> (64 - z));
            l <<= z;
            e -= z;
        }
    }
    return xf_round(h, l, e, a.negative);
}

static xf_t xf_sub(xf_t a, xf_t b)
{
    return xf_add(a, xf_neg(b));
}

static xf_t xf_div(xf_t a, xf_t b)
{
    bool negative = a.negative != b.negative;
    if (!a.m || !b.m)
        return (xf_t){0, 0, negative};
    uint64_t r = a.m, q = 0;
    bool first = r >= b.m;
    if (first)
        r -= b.m;
    for (int i = 0; i < 64; ++i)
    {
        bool carry = r >> 63;
        r <<= 1;
        q <<= 1;
        if (carry || r >= b.m)
        {
            r -= b.m;
            q |= 1;
        }
    }
    uint64_t m, round_bit;
    int32_t e;
    if (first)
    {
        m = (1ULL << 63) | (q >> 1);
        round_bit = q & 1;
        e = a.e - b.e;
    }
    else
    {
        m = q;
        bool carry = r >> 63;
        r <<= 1;
        round_bit = carry || r >= b.m;
        if (round_bit)
            r -= b.m;
        e = a.e - b.e - 1;
    }
    /* Ties cannot happen when bits follow; the low half carries the round bit and the rest */
    return xf_round(m, (round_bit << 63) | (r != 0), e, negative);
}

static xf_t xf_sqrt(xf_t a) /* a >= 0 */
{
    if (!a.m)
        return a;
    /* The first 53 bits from num_sqrt of the mantissa in [1, 4), then one Newton step */
    int32_t e = a.e, odd = e & 1;
    xf_t mantissa = {a.m, odd, false};
    xf_t y = xf_from(num_sqrt(xf_to(mantissa)));
    y = xf_scale(xf_add(y, xf_div(mantissa, y)), -1);
    return xf_scale(y, (e - odd) / 2);
}

static int xf_compare_abs(xf_t a, xf_t b)
{
    if (!a.m || !b.m)
        return a.m ? 1 : b.m ? -1 : 0;
    if (a.e != b.e)
        return a.e < b.e ? -1 : 1;
    return a.m < b.m ? -1 : a.m > b.m ? 1 : 0;
}

/* Coefficients */

#define FACTORIALS 24
#define ODDS 32
static xf_t inverse_factorial[FACTORIALS]; /* 1/n! */
static xf_t inverse_odd[ODDS];             /* 1/(2n+1) */
static bool ready;

static void make_tables(void)
{
    if (ready)
        return;
    inverse_factorial[0] = XF_ONE;
    for (int n = 1; n < FACTORIALS; ++n)
        inverse_factorial[n] = xf_div(inverse_factorial[n - 1], xf_int(n));
    for (int n = 0; n < ODDS; ++n)
        inverse_odd[n] = xf_div(XF_ONE, xf_int(2 * n + 1));
    ready = true;
}

/* Exponentials and logarithms */

/* e^x for |x| below about 2^30 */
static xf_t xf_exp(xf_t x)
{
    make_tables();
    xf_t t = xf_mul(x, XF_LOG2_E);
    /* n = round(t) */
    int64_t n = 0;
    if (t.m && t.e >= -1)
    {
        uint64_t whole = t.e >= 63 ? t.m : t.m >> (62 - t.e);
        whole = (whole + 1) >> 1;
        n = t.negative ? -(int64_t)whole : (int64_t)whole;
    }
    xf_t kn = xf_int(n);
    xf_t r = xf_sub(xf_sub(x, xf_mul(kn, XF_LN2_HIGH)), xf_mul(kn, XF_LN2_LOW));
    xf_t sum = inverse_factorial[16];
    for (int k = 15; k >= 0; --k)
        sum = xf_add(inverse_factorial[k], xf_mul(sum, r));
    return xf_scale(sum, (int32_t)n);
}

/* e^x - 1, keeping its precision for small x */
static xf_t xf_expm1(xf_t x)
{
    make_tables();
    if (x.e < -1) /* |x| < 0.5: x * (1 + x/2! + x^2/3! + ...) */
    {
        xf_t sum = inverse_factorial[19];
        for (int k = 18; k >= 1; --k)
            sum = xf_add(inverse_factorial[k], xf_mul(sum, x));
        return xf_mul(sum, x);
    }
    return xf_sub(xf_exp(x), XF_ONE);
}

/* log(1 + f) for |f| up to about 0.42, from atanh: 2z(1 + z^2/3 + z^4/5 + ...), z = f/(2+f) */
static xf_t xf_log1p_small(xf_t f)
{
    make_tables();
    xf_t z = xf_div(f, xf_add(XF_TWO, f));
    xf_t w = xf_mul(z, z);
    xf_t sum = inverse_odd[15];
    for (int k = 14; k >= 0; --k)
        sum = xf_add(inverse_odd[k], xf_mul(sum, w));
    return xf_scale(xf_mul(z, sum), 1);
}

/* x > 0 as 2^k * M with M in [sqrt(1/2), sqrt(2)); log M comes back */
static xf_t xf_log_parts(xf_t x, int32_t *k)
{
    xf_t m = {x.m, 0, false};
    *k = x.e;
    if (m.m > 0xB504F333F9DE6484ULL) /* sqrt(2) */
    {
        m.e = -1;
        ++*k;
    }
    return xf_log1p_small(xf_sub(m, XF_ONE));
}

static xf_t xf_log(xf_t x)
{
    int32_t k;
    xf_t part = xf_log_parts(x, &k);
    xf_t kn = xf_int(k);
    return xf_add(xf_add(xf_mul(kn, XF_LN2_HIGH), part), xf_mul(kn, XF_LN2_LOW));
}

static xf_t xf_log1p(xf_t x) /* x > -1 */
{
    if (x.e < -2) /* |x| < 0.25 */
        return xf_log1p_small(x);
    return xf_log(xf_add(XF_ONE, x));
}

num_t num_exp(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (!num_is_finite(x))
        return num_is_negative(x) ? 0 : x;
    if (num_compare(num_abs(x), 0x3C90000000000000ULL) < 0) /* 2^-54 */
        return NUM_ONE;
    if (num_compare(x, 0x4086340000000000ULL) > 0) /* 710.5 */
        return NUM_INFINITY;
    if (num_compare(x, 0xC087480000000000ULL) < 0) /* -745 */
        return num_compare(x, 0xC0874910D52D3052ULL) < 0 ? 0 : 1;
    return xf_to(xf_exp(xf_from(x)));
}

num_t num_expm1(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (!num_is_finite(x))
        return num_is_negative(x) ? 0xBFF0000000000000ULL : x;
    if (num_compare(num_abs(x), 0x3C90000000000000ULL) < 0)
        return x;
    if (num_compare(x, 0x4086340000000000ULL) > 0)
        return NUM_INFINITY;
    if (num_compare(x, 0xC044000000000000ULL) < 0) /* -40 */
        return 0xBFF0000000000000ULL;
    return xf_to(xf_expm1(xf_from(x)));
}

num_t num_log(num_t x)
{
    if (num_is_nan(x) || (num_is_negative(x) && !num_is_zero(x)))
        return NUM_NAN;
    if (num_is_zero(x))
        return NUM_SIGN | NUM_INFINITY;
    if (!num_is_finite(x))
        return x;
    return xf_to(xf_log(xf_from(x)));
}

num_t num_log1p(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    int c = num_compare(x, 0xBFF0000000000000ULL);
    if (c < 0)
        return NUM_NAN;
    if (c == 0)
        return NUM_SIGN | NUM_INFINITY;
    if (!num_is_finite(x) || num_compare(num_abs(x), 0x3C90000000000000ULL) < 0)
        return x;
    return xf_to(xf_log1p(xf_from(x)));
}

num_t num_log2(num_t x)
{
    if (num_is_nan(x) || (num_is_negative(x) && !num_is_zero(x)))
        return NUM_NAN;
    if (num_is_zero(x))
        return NUM_SIGN | NUM_INFINITY;
    if (!num_is_finite(x))
        return x;
    int32_t k;
    xf_t part = xf_log_parts(xf_from(x), &k);
    return xf_to(xf_add(xf_int(k), xf_mul(part, XF_LOG2_E)));
}

num_t num_log10(num_t x)
{
    if (num_is_nan(x) || (num_is_negative(x) && !num_is_zero(x)))
        return NUM_NAN;
    if (num_is_zero(x))
        return NUM_SIGN | NUM_INFINITY;
    if (!num_is_finite(x))
        return x;
    int32_t k;
    xf_t part = xf_log_parts(xf_from(x), &k);
    return xf_to(xf_add(xf_mul(xf_int(k), XF_LOG10_2), xf_mul(part, XF_LOG10_E)));
}

/* Powers */

static bool is_odd_integer(num_t y)
{
    if (!num_is_integer(y))
        return false;
    int32_t e = (int32_t)(y >> 52) & 0x7FF;
    if (e > 1075)
        return false; /* even: beyond the units */
    if (e < 1023)
        return false; /* 0 */
    return (((y & 0x000FFFFFFFFFFFFFULL) | (1ULL << 52)) >> (1075 - e)) & 1;
}

num_t num_pow(num_t x, num_t y)
{
    if (num_is_nan(y))
        return NUM_NAN;
    if (num_is_zero(y))
        return NUM_ONE;
    if (num_is_nan(x))
        return NUM_NAN;
    num_t ax = num_abs(x);
    int unit = num_compare(ax, NUM_ONE);
    if (!num_is_finite(y))
    {
        if (unit == 0)
            return NUM_NAN;
        return (unit > 0) != num_is_negative(y) ? NUM_INFINITY : 0;
    }
    bool odd = is_odd_integer(y);
    bool y_negative = num_is_negative(y);
    if (!num_is_finite(x) || num_is_zero(x))
    {
        bool big = !num_is_finite(x);
        num_t magnitude = big != y_negative ? NUM_INFINITY : 0;
        return num_is_negative(x) && odd ? magnitude | NUM_SIGN : magnitude;
    }
    if (num_is_negative(x) && !num_is_integer(y))
        return NUM_NAN;
    bool negative = num_is_negative(x) && odd;
    xf_t base = xf_from(ax), result;
    num_t ay = num_abs(y);
    if (num_is_integer(y) && num_compare(ay, 0x4090000000000000ULL) <= 0) /* |y| <= 1024 */
    {
        /* Squaring: exact when the result fits */
        uint32_t n = (uint32_t)num_to_int64(ay);
        result = XF_ONE;
        xf_t square = base;
        while (n)
        {
            if (n & 1)
                result = xf_mul(result, square);
            n >>= 1;
            if (n)
                square = xf_mul(square, square);
            if (result.e > 1000000 || result.e < -1000000 || square.e > 1000000 ||
                square.e < -1000000)
                break;
        }
        if (y_negative)
            result = xf_div(XF_ONE, result);
    }
    else
    {
        /* 2^(y log2 x), the whole part of the power apart from its fraction */
        int32_t k;
        xf_t part = xf_mul(xf_log_parts(base, &k), XF_LOG2_E);
        xf_t yx = xf_from(y);
        xf_t t = xf_add(xf_mul(yx, xf_int(k)), xf_mul(yx, part));
        if (t.e >= 11) /* |t| >= 2048 */
            return (t.negative ? 0 : NUM_INFINITY) | (negative ? NUM_SIGN : 0);
        int64_t n = 0;
        if (t.m && t.e >= -1)
        {
            uint64_t whole = t.m >> (62 - t.e);
            whole = (whole + 1) >> 1;
            n = t.negative ? -(int64_t)whole : (int64_t)whole;
        }
        xf_t fraction = xf_sub(t, xf_int(n));
        result = xf_scale(xf_exp(xf_mul(fraction, XF_LN2)), (int32_t)n);
    }
    result.negative = negative;
    return xf_to(result);
}

/* Trigonometry */

/* The 32 bits of 2/pi from bit number j on (bit 1 is the first after the point) */
static uint32_t two_over_pi_bits(int32_t j)
{
    int32_t at = j - 1, word = at / 32, shift = at % 32;
    uint32_t high = word < 48 ? TWO_OVER_PI[word] : 0;
    uint32_t low = word + 1 < 48 ? TWO_OVER_PI[word + 1] : 0;
    return shift ? (high << shift) | (low >> (32 - shift)) : high;
}

/* x = n * pi/2 + r with |r| <= pi/4; n modulo 4 comes back */
static int reduce(num_t x, xf_t *r)
{
    num_t ax = num_abs(x);
    if (num_compare(ax, 0x3FE921FB54442D18ULL) <= 0) /* pi/4 */
    {
        *r = xf_from(x);
        return 0;
    }
    uint64_t m;
    int32_t e = num_unpack_normal(ax, &m) - 1075; /* x = m * 2^e */
    /* Bits of 2/pi that make x * 2/pi a multiple of 4 are left out */
    int32_t first = e - 1 > 1 ? e - 1 : 1;
    uint32_t window[6], product[8] = {0};
    for (int i = 0; i < 6; ++i)
        window[i] = two_over_pi_bits(first + 32 * i);
    /* product = m * window; window[0] is the most significant */
    uint32_t mw[2] = {(uint32_t)m, (uint32_t)(m >> 32)};
    for (int i = 0; i < 6; ++i)
    {
        uint64_t carry = 0;
        uint32_t w = window[5 - i];
        for (int k = 0; k < 2; ++k)
        {
            uint64_t v = (uint64_t)w * mw[k] + product[i + k] + carry;
            product[i + k] = (uint32_t)v;
            carry = v >> 32;
        }
        for (int k = i + 2; carry && k < 8; ++k)
        {
            uint64_t v = (uint64_t)product[k] + carry;
            product[k] = (uint32_t)v;
            carry = v >> 32;
        }
    }
    /* The point is s bits from the bottom */
    int32_t s = first + 191 - e;
    int32_t point_word = s / 32, point_bit = s % 32;
    uint32_t whole = (point_word < 8 ? product[point_word] >> point_bit : 0);
    if (point_bit && point_word + 1 < 8)
        whole |= product[point_word + 1] << (32 - point_bit);
    /* The fraction: bits below the point, as a number of 256 bits moved up to the top */
    uint32_t fraction[8] = {0};
    int32_t up = 256 - s;
    for (int32_t bit = 0; bit < s; ++bit)
        if ((product[bit / 32] >> (bit % 32)) & 1)
        {
            int32_t to = bit + up;
            fraction[to / 32] |= 1u << (to % 32);
        }
    bool negative = false;
    if (fraction[7] >> 31) /* fraction >= 1/2: round n up and take 1 - fraction */
    {
        ++whole;
        negative = true;
        uint64_t borrow = 0;
        for (int i = 0; i < 8; ++i)
        {
            uint64_t v = 0 - (uint64_t)fraction[i] - borrow;
            fraction[i] = (uint32_t)v;
            borrow = (v >> 32) ? 1 : 0;
        }
    }
    /* The fraction as xf_t: value = fraction * 2^-256 */
    int top = 7;
    while (top >= 0 && !fraction[top])
        --top;
    if (top < 0)
        *r = XF_ZERO;
    else
    {
        uint64_t bits = 0;
        int32_t taken = 0, position = top * 32 + 31;
        while (!((fraction[position / 32] >> (position % 32)) & 1))
            --position;
        int32_t leading = position;
        for (; taken < 64; ++taken, --position)
        {
            bits <<= 1;
            if (position >= 0)
                bits |= (fraction[position / 32] >> (position % 32)) & 1;
        }
        xf_t f = {bits, leading - 256, negative};
        *r = xf_mul(f, XF_PI_2);
    }
    if (num_is_negative(x))
    {
        r->negative = !r->negative;
        whole = 0u - whole;
    }
    return (int)(whole & 3);
}

static xf_t xf_sin_kernel(xf_t r)
{
    make_tables();
    xf_t w = xf_neg(xf_mul(r, r));
    xf_t sum = inverse_factorial[21];
    for (int k = 19; k >= 1; k -= 2)
        sum = xf_add(inverse_factorial[k], xf_mul(sum, w));
    return xf_mul(sum, r);
}

static xf_t xf_cos_kernel(xf_t r)
{
    make_tables();
    xf_t w = xf_neg(xf_mul(r, r));
    xf_t sum = inverse_factorial[22];
    for (int k = 20; k >= 0; k -= 2)
        sum = xf_add(inverse_factorial[k], xf_mul(sum, w));
    return sum;
}

num_t num_sin(num_t x)
{
    if (!num_is_finite(x))
        return NUM_NAN;
    if (num_is_zero(x))
        return x;
    xf_t r;
    int n = reduce(x, &r);
    xf_t v = n & 1 ? xf_cos_kernel(r) : xf_sin_kernel(r);
    return xf_to(n & 2 ? xf_neg(v) : v);
}

num_t num_cos(num_t x)
{
    if (!num_is_finite(x))
        return NUM_NAN;
    xf_t r;
    int n = reduce(x, &r);
    xf_t v = n & 1 ? xf_sin_kernel(r) : xf_cos_kernel(r);
    return xf_to(n == 1 || n == 2 ? xf_neg(v) : v);
}

num_t num_tan(num_t x)
{
    if (!num_is_finite(x))
        return NUM_NAN;
    if (num_is_zero(x))
        return x;
    xf_t r;
    int n = reduce(x, &r);
    xf_t s = xf_sin_kernel(r), c = xf_cos_kernel(r);
    return xf_to(n & 1 ? xf_neg(xf_div(c, s)) : xf_div(s, c));
}

/* atan of any xf_t */
static xf_t xf_atan(xf_t z)
{
    make_tables();
    bool negative = z.negative;
    z.negative = false;
    bool inverted = xf_compare_abs(z, XF_ONE) > 0;
    if (inverted)
        z = xf_div(XF_ONE, z);
    /* Twice atan(z) = 2 atan(z / (1 + sqrt(1 + z^2))) */
    for (int i = 0; i < 2; ++i)
        z = xf_div(z, xf_add(XF_ONE, xf_sqrt(xf_add(XF_ONE, xf_mul(z, z)))));
    xf_t w = xf_neg(xf_mul(z, z));
    xf_t sum = inverse_odd[17];
    for (int k = 16; k >= 0; --k)
        sum = xf_add(inverse_odd[k], xf_mul(sum, w));
    xf_t result = xf_scale(xf_mul(sum, z), 2);
    if (inverted)
        result = xf_sub(XF_PI_2, result);
    result.negative = negative && result.m;
    return result;
}

static bool tiny(num_t x) /* |x| < 2^-28, where the odd functions are x */
{
    return num_compare(num_abs(x), 0x3E30000000000000ULL) < 0;
}

num_t num_atan(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (!num_is_finite(x))
        return xf_to(num_is_negative(x) ? xf_neg(XF_PI_2) : XF_PI_2);
    if (tiny(x))
        return x;
    return xf_to(xf_atan(xf_from(x)));
}

num_t num_asin(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    int c = num_compare(num_abs(x), NUM_ONE);
    if (c > 0)
        return NUM_NAN;
    if (tiny(x))
        return x;
    xf_t v = xf_from(x);
    if (c == 0)
        return xf_to(v.negative ? xf_neg(XF_PI_2) : XF_PI_2);
    /* atan(x / sqrt((1 - x)(1 + x))) */
    xf_t root = xf_sqrt(xf_mul(xf_sub(XF_ONE, v), xf_add(XF_ONE, v)));
    return xf_to(xf_atan(xf_div(v, root)));
}

num_t num_acos(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    int c = num_compare(num_abs(x), NUM_ONE);
    if (c > 0)
        return NUM_NAN;
    if (x == NUM_ONE)
        return 0;
    if (c == 0)
        return xf_to(XF_PI);
    xf_t v = xf_from(x);
    xf_t ratio = xf_div(xf_sub(XF_ONE, v), xf_add(XF_ONE, v));
    return xf_to(xf_scale(xf_atan(xf_sqrt(ratio)), 1));
}

num_t num_atan2(num_t y, num_t x)
{
    if (num_is_nan(x) || num_is_nan(y))
        return NUM_NAN;
    bool yn = num_is_negative(y), xn = num_is_negative(x);
    xf_t result;
    if (num_is_zero(y))
        result = xn ? XF_PI : XF_ZERO;
    else if (num_is_zero(x))
        result = XF_PI_2;
    else if (!num_is_finite(y))
    {
        if (num_is_finite(x))
            result = XF_PI_2;
        else
            result = xn ? xf_mul(XF_PI_4, xf_int(3)) : XF_PI_4;
    }
    else if (!num_is_finite(x))
        result = xn ? XF_PI : XF_ZERO;
    else
    {
        xf_t base = xf_atan(xf_div(xf_abs(xf_from(y)), xf_abs(xf_from(x))));
        result = xn ? xf_sub(XF_PI, base) : base;
    }
    result.negative = yn;
    return xf_to(result);
}

/* Hyperbolic functions */

num_t num_sinh(num_t x)
{
    if (!num_is_finite(x) || num_is_zero(x) || tiny(x))
        return x;
    xf_t a = xf_abs(xf_from(x)), result;
    if (num_compare(num_abs(x), 0x408F400000000000ULL) > 0) /* 1000 */
        return (x & NUM_SIGN) | NUM_INFINITY;
    if (xf_compare_abs(a, XF_ONE) < 0)
    {
        xf_t e = xf_expm1(a); /* (E + E/(E+1)) / 2 */
        result = xf_scale(xf_add(e, xf_div(e, xf_add(e, XF_ONE))), -1);
    }
    else
    {
        xf_t e = xf_exp(a);
        result = xf_scale(xf_sub(e, xf_div(XF_ONE, e)), -1);
    }
    result.negative = num_is_negative(x);
    return xf_to(result);
}

num_t num_cosh(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (!num_is_finite(x) || num_compare(num_abs(x), 0x408F400000000000ULL) > 0)
        return NUM_INFINITY;
    xf_t e = xf_exp(xf_abs(xf_from(x)));
    return xf_to(xf_scale(xf_add(e, xf_div(XF_ONE, e)), -1));
}

num_t num_tanh(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    if (num_is_zero(x) || tiny(x))
        return x;
    if (num_compare(num_abs(x), 0x4036000000000000ULL) > 0) /* 22 */
        return (x & NUM_SIGN) | NUM_ONE;
    xf_t e = xf_expm1(xf_scale(xf_abs(xf_from(x)), 1));
    xf_t result = xf_div(e, xf_add(e, XF_TWO));
    result.negative = num_is_negative(x);
    return xf_to(result);
}

num_t num_asinh(num_t x)
{
    if (!num_is_finite(x) || num_is_zero(x) || tiny(x))
        return x;
    xf_t a = xf_abs(xf_from(x)), result;
    if (a.e >= 28)
        result = xf_add(xf_log(a), XF_LN2);
    else
    {
        xf_t root = xf_sqrt(xf_add(xf_mul(a, a), XF_ONE));
        if (a.e >= -1)
            result = xf_log(xf_add(a, root));
        else /* log1p(a + a^2 / (1 + sqrt(1 + a^2))) */
            result = xf_log1p(xf_add(a, xf_div(xf_mul(a, a), xf_add(XF_ONE, root))));
    }
    result.negative = num_is_negative(x);
    return xf_to(result);
}

num_t num_acosh(num_t x)
{
    if (num_is_nan(x) || num_less(x, NUM_ONE))
        return NUM_NAN;
    if (x == NUM_ONE)
        return 0;
    if (!num_is_finite(x))
        return x;
    xf_t a = xf_from(x);
    if (a.e >= 28)
        return xf_to(xf_add(xf_log(a), XF_LN2));
    if (a.e >= 1)
        return xf_to(xf_log(xf_add(a, xf_sqrt(xf_sub(xf_mul(a, a), XF_ONE)))));
    xf_t t = xf_sub(a, XF_ONE); /* log1p(t + sqrt(2t + t^2)) */
    return xf_to(xf_log1p(xf_add(t, xf_sqrt(xf_add(xf_scale(t, 1), xf_mul(t, t))))));
}

num_t num_atanh(num_t x)
{
    if (num_is_nan(x))
        return NUM_NAN;
    int c = num_compare(num_abs(x), NUM_ONE);
    if (c > 0)
        return NUM_NAN;
    if (c == 0)
        return (x & NUM_SIGN) | NUM_INFINITY;
    if (num_is_zero(x) || tiny(x))
        return x;
    xf_t a = xf_abs(xf_from(x));
    xf_t result = xf_scale(xf_log1p(xf_div(xf_scale(a, 1), xf_sub(XF_ONE, a))), -1);
    result.negative = num_is_negative(x);
    return xf_to(result);
}

/* Roots */

num_t num_cbrt(num_t x)
{
    if (!num_is_finite(x) || num_is_zero(x))
        return x;
    xf_t a = xf_abs(xf_from(x));
    /* A start within a factor of 1.3, then Newton: y = (2y + a/y^2) / 3 */
    int32_t e3 = a.e >= 0 ? a.e / 3 : -((-a.e + 2) / 3);
    int32_t rest = a.e - 3 * e3;
    static const uint64_t starts[3] = {0x8F5C28F5C28F5C29ULL, 0xB5C28F5C28F5C28FULL,
                                       0xE3D70A3D70A3D70AULL}; /* 1.12, 1.42, 1.78 */
    xf_t y = {starts[rest], e3, false};
    xf_t three = xf_int(3);
    for (int i = 0; i < 7; ++i)
        y = xf_div(xf_add(xf_scale(y, 1), xf_div(a, xf_mul(y, y))), three);
    y.negative = num_is_negative(x);
    return xf_to(y);
}

num_t num_hypot(const num_t *values, uint32_t count)
{
    bool nan = false;
    int32_t top = -100000;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (!num_is_finite(values[i]) && !num_is_nan(values[i]))
            return NUM_INFINITY;
        if (num_is_nan(values[i]))
            nan = true;
        else if (!num_is_zero(values[i]))
        {
            xf_t v = xf_from(values[i]);
            if (v.e > top)
                top = v.e;
        }
    }
    if (nan)
        return NUM_NAN;
    if (top == -100000)
        return 0;
    xf_t sum = XF_ZERO;
    for (uint32_t i = 0; i < count; ++i)
        if (!num_is_zero(values[i]))
        {
            xf_t v = xf_scale(xf_abs(xf_from(values[i])), -top);
            sum = xf_add(sum, xf_mul(v, v));
        }
    return xf_to(xf_scale(xf_sqrt(sum), top));
}
