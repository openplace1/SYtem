#include "js/engine.h"
#include "lib/heap.h"

/* BigInts: a sign and a magnitude of 32-bit limbs, lowest first, without leading zero limbs.
   Zero has no limbs and is never negative. Cells do not change once made. */

#define LIMB_LIMIT 32768u /* a million bits */

static bigint_t *big_of(value_t v)
{
    return (bigint_t *)pointer_of(v);
}

static value_t v_big(bigint_t *b)
{
    return MAKE(TAG_BIGINT, (uintptr_t)b);
}

static bigint_t *big_alloc(js_t *js, uint32_t count)
{
    if (count > LIMB_LIMIT)
    {
        js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
        return 0;
    }
    bigint_t *b =
        gc_alloc(js, CELL_BIGINT, (uint32_t)offsetof(bigint_t, limbs) + (count ? count : 1) * 4u);
    if (!b)
        js_throw_memory(js);
    else
        b->count = count;
    return b;
}

/* Drops leading zeros; zero is not negative */
static value_t big_finish(bigint_t *b)
{
    while (b->count && !b->limbs[b->count - 1])
        --b->count;
    if (!b->count)
        b->negative = false;
    return v_big(b);
}

static value_t big_from_limbs(js_t *js, const uint32_t *limbs, uint32_t count, bool negative)
{
    while (count && !limbs[count - 1])
        --count;
    bigint_t *b = big_alloc(js, count);
    if (!b)
        return V_EXCEPTION;
    for (uint32_t i = 0; i < count; ++i)
        b->limbs[i] = limbs[i];
    b->negative = negative && count;
    return v_big(b);
}

value_t bigint_from_uint64(js_t *js, uint64_t v, bool negative)
{
    uint32_t limbs[2] = {(uint32_t)v, (uint32_t)(v >> 32)};
    return big_from_limbs(js, limbs, 2, negative);
}

value_t bigint_from_int64(js_t *js, int64_t v)
{
    return bigint_from_uint64(js, v < 0 ? 0 - (uint64_t)v : (uint64_t)v, v < 0);
}

/* x is an integer */
value_t bigint_from_num(js_t *js, num_t x)
{
    if (num_is_zero(x))
        return bigint_from_uint64(js, 0, false);
    bool negative = num_is_negative(x);
    uint64_t m;
    int32_t e = num_unpack_normal(num_abs(x), &m) - 1075;
    if (e <= 0)
        return bigint_from_uint64(js, m >> -e, negative);
    uint32_t shift_limbs = (uint32_t)e / 32, shift = (uint32_t)e % 32;
    uint32_t count = shift_limbs + 3;
    bigint_t *b = big_alloc(js, count);
    if (!b)
        return V_EXCEPTION;
    for (uint32_t i = 0; i < count; ++i)
        b->limbs[i] = 0;
    uint32_t lo = (uint32_t)m, hi = (uint32_t)(m >> 32);
    b->limbs[shift_limbs] = lo << shift;
    b->limbs[shift_limbs + 1] = shift ? (hi << shift) | (lo >> (32 - shift)) : hi;
    b->limbs[shift_limbs + 2] = shift ? hi >> (32 - shift) : 0;
    b->negative = negative;
    return big_finish(b);
}

bool bigint_is_zero(value_t v)
{
    return big_of(v)->count == 0;
}

/* Magnitudes */

static int mag_compare(const uint32_t *a, uint32_t an, const uint32_t *b, uint32_t bn)
{
    if (an != bn)
        return an < bn ? -1 : 1;
    for (uint32_t i = an; i-- > 0;)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

/* out = a + b; out has room for max(an, bn) + 1 */
static uint32_t mag_add(uint32_t *out, const uint32_t *a, uint32_t an, const uint32_t *b,
                        uint32_t bn)
{
    if (an < bn)
    {
        const uint32_t *t = a;
        a = b;
        b = t;
        uint32_t n = an;
        an = bn;
        bn = n;
    }
    uint64_t carry = 0;
    for (uint32_t i = 0; i < an; ++i)
    {
        carry += (uint64_t)a[i] + (i < bn ? b[i] : 0);
        out[i] = (uint32_t)carry;
        carry >>= 32;
    }
    out[an] = (uint32_t)carry;
    return an + 1;
}

/* out = a - b with a >= b */
static uint32_t mag_sub(uint32_t *out, const uint32_t *a, uint32_t an, const uint32_t *b,
                        uint32_t bn)
{
    int64_t borrow = 0;
    for (uint32_t i = 0; i < an; ++i)
    {
        int64_t d = (int64_t)a[i] - (i < bn ? b[i] : 0) - borrow;
        borrow = d < 0;
        out[i] = (uint32_t)(d + (borrow << 32));
    }
    return an;
}

/* Signed addition: magnitudes with signs */
static value_t big_add(js_t *js, bigint_t *a, bool an, bigint_t *b, bool bn)
{
    if (an == bn)
    {
        uint32_t n = (a->count > b->count ? a->count : b->count) + 1;
        bigint_t *r = big_alloc(js, n);
        if (!r)
            return V_EXCEPTION;
        r->count = mag_add(r->limbs, a->limbs, a->count, b->limbs, b->count);
        r->negative = an;
        return big_finish(r);
    }
    int c = mag_compare(a->limbs, a->count, b->limbs, b->count);
    if (c < 0)
    {
        bigint_t *t = a;
        a = b;
        b = t;
        an = bn;
    }
    bigint_t *r = big_alloc(js, a->count);
    if (!r)
        return V_EXCEPTION;
    r->count = mag_sub(r->limbs, a->limbs, a->count, b->limbs, b->count);
    r->negative = an;
    return big_finish(r);
}

static value_t big_mul(js_t *js, bigint_t *a, bigint_t *b)
{
    if (!a->count || !b->count)
        return bigint_from_uint64(js, 0, false);
    uint32_t n = a->count + b->count;
    bigint_t *r = big_alloc(js, n);
    if (!r)
        return V_EXCEPTION;
    for (uint32_t i = 0; i < n; ++i)
        r->limbs[i] = 0;
    for (uint32_t i = 0; i < a->count; ++i)
    {
        uint64_t carry = 0, x = a->limbs[i];
        for (uint32_t j = 0; j < b->count; ++j)
        {
            carry += x * b->limbs[j] + r->limbs[i + j];
            r->limbs[i + j] = (uint32_t)carry;
            carry >>= 32;
        }
        r->limbs[i + b->count] = (uint32_t)carry;
    }
    r->negative = a->negative != b->negative;
    return big_finish(r);
}

/* Knuth's algorithm D: q = a / b, rem = a % b of magnitudes; q has an - bn + 1 limbs and rem
   bn; either may be 0 */
static bool mag_divide(const uint32_t *a, uint32_t an, const uint32_t *b, uint32_t bn, uint32_t *q,
                       uint32_t *rem)
{
    if (bn == 1)
    {
        uint64_t r = 0;
        for (uint32_t i = an; i-- > 0;)
        {
            uint64_t cur = (r << 32) | a[i];
            uint32_t rr = num_div_small(&cur, b[0]);
            if (q)
                q[i] = (uint32_t)cur;
            r = rr;
        }
        if (rem)
            rem[0] = (uint32_t)r;
        return true;
    }
    uint32_t *u = heap_alloc((an + 1) * 4u), *v = heap_alloc(bn * 4u);
    if (!u || !v)
    {
        heap_free(u);
        heap_free(v);
        return false;
    }
    int s = num_leading_zeros(b[bn - 1]) - 32;
    for (uint32_t i = bn; i-- > 0;)
        v[i] = (b[i] << s) | (s && i ? b[i - 1] >> (32 - s) : 0);
    u[an] = s ? a[an - 1] >> (32 - s) : 0;
    for (uint32_t i = an; i-- > 0;)
        u[i] = (a[i] << s) | (s && i ? a[i - 1] >> (32 - s) : 0);
    for (uint32_t j = an - bn + 1; j-- > 0;)
    {
        uint64_t top = ((uint64_t)u[j + bn] << 32) | u[j + bn - 1];
        uint64_t qhat = top;
        uint64_t rhat = num_div_small(&qhat, v[bn - 1]);
        while (qhat >> 32 || qhat * v[bn - 2] > ((rhat << 32) | u[j + bn - 2]))
        {
            --qhat;
            rhat += v[bn - 1];
            if (rhat >> 32)
                break;
        }
        /* Multiply and subtract */
        int64_t borrow = 0;
        uint64_t carry = 0;
        for (uint32_t i = 0; i < bn; ++i)
        {
            uint64_t p = qhat * v[i] + carry;
            carry = p >> 32;
            int64_t t = (int64_t)u[i + j] - borrow - (int64_t)(uint32_t)p;
            u[i + j] = (uint32_t)t;
            borrow = t < 0;
        }
        int64_t t = (int64_t)u[j + bn] - borrow - (int64_t)carry;
        u[j + bn] = (uint32_t)t;
        if (t < 0)
        {
            /* Added back */
            --qhat;
            uint64_t c = 0;
            for (uint32_t i = 0; i < bn; ++i)
            {
                c += (uint64_t)u[i + j] + v[i];
                u[i + j] = (uint32_t)c;
                c >>= 32;
            }
            u[j + bn] += (uint32_t)c;
        }
        if (q)
            q[j] = (uint32_t)qhat;
    }
    if (rem)
        for (uint32_t i = 0; i < bn; ++i)
            rem[i] = (u[i] >> s) |
                     (s && i + 1 < bn + 1 ? (uint32_t)((uint64_t)u[i + 1] << (32 - s)) : 0);
    heap_free(u);
    heap_free(v);
    return true;
}

static value_t big_divmod(js_t *js, bigint_t *a, bigint_t *b, bool want_remainder)
{
    if (!b->count)
        return js_throw_error(js, ERR_RANGE, "Division by zero");
    if (mag_compare(a->limbs, a->count, b->limbs, b->count) < 0)
        return want_remainder ? v_big(a) : bigint_from_uint64(js, 0, false);
    bigint_t *r = big_alloc(js, want_remainder ? b->count : a->count - b->count + 1);
    if (!r)
        return V_EXCEPTION;
    bool ok = want_remainder ? mag_divide(a->limbs, a->count, b->limbs, b->count, 0, r->limbs)
                             : mag_divide(a->limbs, a->count, b->limbs, b->count, r->limbs, 0);
    if (!ok)
        return js_throw_memory(js);
    r->negative = want_remainder ? a->negative : a->negative != b->negative;
    return big_finish(r);
}

/* Two's complement, for the bitwise operators: n limbs of a with sign extension */
static void to_twos(const bigint_t *a, uint32_t *out, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
        out[i] = i < a->count ? a->limbs[i] : 0;
    if (a->negative)
    {
        uint64_t carry = 1;
        for (uint32_t i = 0; i < n; ++i)
        {
            carry += (uint32_t)~out[i];
            out[i] = (uint32_t)carry;
            carry >>= 32;
        }
    }
}

static value_t from_twos(js_t *js, uint32_t *limbs, uint32_t n)
{
    bool negative = n && (limbs[n - 1] >> 31);
    if (negative)
    {
        uint64_t carry = 1;
        for (uint32_t i = 0; i < n; ++i)
        {
            carry += (uint32_t)~limbs[i];
            limbs[i] = (uint32_t)carry;
            carry >>= 32;
        }
    }
    return big_from_limbs(js, limbs, n, negative);
}

static value_t big_bitwise(js_t *js, int op, bigint_t *a, bigint_t *b)
{
    uint32_t n = (a->count > b->count ? a->count : b->count) + 1;
    uint32_t *x = heap_alloc(n * 4u), *y = heap_alloc(n * 4u);
    if (!x || !y)
    {
        heap_free(x);
        heap_free(y);
        return js_throw_memory(js);
    }
    to_twos(a, x, n);
    to_twos(b, y, n);
    for (uint32_t i = 0; i < n; ++i)
        x[i] = op == ARITH_AND ? x[i] & y[i] : op == ARITH_OR ? x[i] | y[i] : x[i] ^ y[i];
    value_t r = from_twos(js, x, n);
    heap_free(x);
    heap_free(y);
    return r;
}

/* a << count of magnitudes, then the sign */
static value_t big_shift_left(js_t *js, bigint_t *a, uint64_t count)
{
    if (!a->count)
        return v_big(a);
    if (count >= (uint64_t)LIMB_LIMIT * 32)
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    uint32_t limbs = (uint32_t)(count / 32), bits = (uint32_t)(count % 32);
    bigint_t *r = big_alloc(js, a->count + limbs + 1);
    if (!r)
        return V_EXCEPTION;
    for (uint32_t i = 0; i < r->count; ++i)
        r->limbs[i] = 0;
    for (uint32_t i = 0; i < a->count; ++i)
    {
        r->limbs[i + limbs] |= a->limbs[i] << bits;
        if (bits)
            r->limbs[i + limbs + 1] = a->limbs[i] >> (32 - bits);
    }
    r->negative = a->negative;
    return big_finish(r);
}

/* a >> count, rounding to minus infinity */
static value_t big_shift_right(js_t *js, bigint_t *a, uint64_t count)
{
    uint64_t total = (uint64_t)a->count * 32;
    if (count >= total)
        return bigint_from_int64(js, a->negative ? -1 : 0);
    uint32_t limbs = (uint32_t)(count / 32), bits = (uint32_t)(count % 32);
    uint32_t n = a->count - limbs;
    bigint_t *r = big_alloc(js, n + 1);
    if (!r)
        return V_EXCEPTION;
    bool lost = false;
    for (uint32_t i = 0; i < limbs; ++i)
        lost |= a->limbs[i] != 0;
    if (bits && (a->limbs[limbs] << (32 - bits)))
        lost = true;
    for (uint32_t i = 0; i < n; ++i)
    {
        uint32_t lo = a->limbs[i + limbs] >> bits;
        uint32_t hi = bits && i + limbs + 1 < a->count ? a->limbs[i + limbs + 1] << (32 - bits) : 0;
        r->limbs[i] = lo | hi;
    }
    r->limbs[n] = 0;
    if (a->negative && lost)
    {
        /* One more away from zero */
        for (uint32_t i = 0; i <= n; ++i)
            if (++r->limbs[i])
                break;
    }
    r->negative = a->negative;
    return big_finish(r);
}

static value_t big_shift(js_t *js, bigint_t *a, bigint_t *b, bool left)
{
    bool towards_left = left != b->negative;
    uint64_t count;
    if (b->count > 2)
    {
        if (!towards_left)
            return bigint_from_int64(js, a->negative ? -1 : 0);
        if (!a->count)
            return v_big(a);
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    }
    count = b->count ? b->limbs[0] : 0;
    if (b->count == 2)
        count |= (uint64_t)b->limbs[1] << 32;
    return towards_left ? big_shift_left(js, a, count) : big_shift_right(js, a, count);
}

static value_t big_pow(js_t *js, value_t base, bigint_t *e)
{
    if (e->negative)
        return js_throw_error(js, ERR_RANGE, "Exponent must be non-negative");
    bigint_t *b = big_of(base);
    if (!e->count)
        return bigint_from_uint64(js, 1, false);
    if (!b->count || (b->count == 1 && b->limbs[0] == 1))
    {
        if (b->negative && !(e->limbs[0] & 1))
            return bigint_from_uint64(js, 1, false);
        return base;
    }
    if (e->count > 1 || e->limbs[0] > LIMB_LIMIT * 32u)
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    uint32_t n = e->limbs[0];
    /* A power of 2: a shift */
    if (b->count == 1 && !(b->limbs[0] & (b->limbs[0] - 1)))
    {
        uint32_t log = 31 - (uint32_t)(num_leading_zeros(b->limbs[0]) - 32);
        value_t one = bigint_from_uint64(js, 1, b->negative && (n & 1));
        if (one == V_EXCEPTION)
            return one;
        return big_shift_left(js, big_of(one), (uint64_t)log * n);
    }
    value_t result = bigint_from_uint64(js, 1, false);
    value_t square = base;
    js_root(js, &result);
    js_root(js, &square);
    for (;;)
    {
        if (n & 1)
        {
            result = big_mul(js, big_of(result), big_of(square));
            if (result == V_EXCEPTION)
                break;
        }
        n >>= 1;
        if (!n)
            break;
        square = big_mul(js, big_of(square), big_of(square));
        if (square == V_EXCEPTION)
        {
            result = square;
            break;
        }
    }
    js_unroot(js, 2);
    return result;
}

value_t bigint_binary(js_t *js, int op, value_t a, value_t b)
{
    bigint_t *x = big_of(a), *y = big_of(b);
    switch (op)
    {
    case ARITH_ADD:
        return big_add(js, x, x->negative, y, y->negative);
    case ARITH_SUB:
        return big_add(js, x, x->negative, y, !y->negative && y->count);
    case ARITH_MUL:
        return big_mul(js, x, y);
    case ARITH_DIV:
        return big_divmod(js, x, y, false);
    case ARITH_MOD:
        return big_divmod(js, x, y, true);
    case ARITH_POW:
        return big_pow(js, a, y);
    case ARITH_AND:
    case ARITH_OR:
    case ARITH_XOR:
        return big_bitwise(js, op, x, y);
    case ARITH_SHL:
        return big_shift(js, x, y, true);
    case ARITH_SAR:
        return big_shift(js, x, y, false);
    default:
        return js_throw_error(js, ERR_TYPE, "BigInts have no unsigned right shift, use >> instead");
    }
}

value_t bigint_negate(js_t *js, value_t a)
{
    bigint_t *x = big_of(a);
    if (!x->count)
        return a;
    return big_from_limbs(js, x->limbs, x->count, !x->negative);
}

/* ~a = -a - 1 */
value_t bigint_not(js_t *js, value_t a)
{
    value_t minus_one = bigint_from_int64(js, -1);
    if (minus_one == V_EXCEPTION)
        return minus_one;
    bigint_t *x = big_of(a);
    return big_add(js, x, !x->negative && x->count, big_of(minus_one), true);
}

int bigint_compare(value_t a, value_t b)
{
    bigint_t *x = big_of(a), *y = big_of(b);
    if (x->negative != y->negative)
        return x->negative ? -1 : 1;
    int c = mag_compare(x->limbs, x->count, y->limbs, y->count);
    return x->negative ? -c : c;
}

bool bigint_equal(value_t a, value_t b)
{
    return bigint_compare(a, b) == 0;
}

/* Compares with a double exactly: 2 for NaN */
int bigint_compare_num(value_t a, num_t y)
{
    if (num_is_nan(y))
        return 2;
    bigint_t *x = big_of(a);
    if (!num_is_finite(y))
        return num_is_negative(y) ? 1 : -1;
    bool yneg = num_is_negative(y) && !num_is_zero(y);
    if (!x->count)
        return num_is_zero(y) ? 0 : yneg ? 1 : -1;
    if (num_is_zero(y))
        return x->negative ? -1 : 1;
    if (x->negative != yneg)
        return x->negative ? -1 : 1;
    int sign = x->negative ? -1 : 1;
    /* Magnitudes: the integer part of |y| as limbs, and whether it had a fraction */
    uint64_t m;
    int32_t e = num_unpack_normal(num_abs(y), &m) - 1075;
    uint32_t ylimbs[LIMB_LIMIT / 512 + 4];
    uint32_t yn;
    bool fraction = false;
    if (e < 0)
    {
        uint32_t s = (uint32_t)-e;
        uint64_t whole = s >= 64 ? 0 : m >> s;
        fraction = s >= 64 ? m != 0 : (m & ((1ull << s) - 1)) != 0;
        ylimbs[0] = (uint32_t)whole;
        ylimbs[1] = (uint32_t)(whole >> 32);
        yn = 2;
    }
    else
    {
        uint32_t shift_limbs = (uint32_t)e / 32, shift = (uint32_t)e % 32;
        if (shift_limbs + 3 > x->count + 3)
            return -sign; /* |y| has more limbs */
        yn = shift_limbs + 3;
        for (uint32_t i = 0; i < yn; ++i)
            ylimbs[i] = 0;
        uint32_t lo = (uint32_t)m, hi = (uint32_t)(m >> 32);
        ylimbs[shift_limbs] = lo << shift;
        ylimbs[shift_limbs + 1] = shift ? (hi << shift) | (lo >> (32 - shift)) : hi;
        ylimbs[shift_limbs + 2] = shift ? hi >> (32 - shift) : 0;
    }
    while (yn && !ylimbs[yn - 1])
        --yn;
    int c = mag_compare(x->limbs, x->count, ylimbs, yn);
    if (c == 0 && fraction)
        c = -1;
    return c * sign;
}

/* The double nearest to a */
num_t bigint_to_num(value_t a)
{
    bigint_t *x = big_of(a);
    if (!x->count)
        return 0;
    uint32_t n = x->count;
    uint32_t top_zeros = (uint32_t)num_leading_zeros(x->limbs[n - 1]) - 32;
    uint64_t bits = (uint64_t)n * 32 - top_zeros;
    if (bits > 1100)
        return x->negative ? (NUM_SIGN | NUM_INFINITY) : NUM_INFINITY;
    /* The top 64 bits, with a sticky bit for the rest */
    uint64_t top = 0;
    bool sticky = false;
    int64_t shift = (int64_t)bits - 64; /* value = top * 2^shift */
    for (uint32_t i = n; i-- > 0;)
    {
        int64_t at = (int64_t)i * 32 - shift; /* where limb i lands in top */
        uint32_t limb = x->limbs[i];
        if (at >= 0)
            top |= (uint64_t)limb << at;
        else if (at > -32)
        {
            top |= (uint64_t)limb >> -at;
            sticky |= (limb << (32 + at)) != 0;
        }
        else
            sticky |= limb != 0;
    }
    if (sticky)
        top |= 1;
    return num_pack(x->negative, (int32_t)(1085 + shift), top);
}

uint64_t bigint_to_uint64(value_t a)
{
    bigint_t *x = big_of(a);
    uint64_t v = x->count ? x->limbs[0] : 0;
    if (x->count > 1)
        v |= (uint64_t)x->limbs[1] << 32;
    return x->negative ? 0 - v : v;
}

int64_t bigint_to_int64(value_t a)
{
    return (int64_t)bigint_to_uint64(a);
}

/* BigInt.asIntN and asUintN */
value_t bigint_as_int_n(js_t *js, value_t a, uint64_t bits, bool is_signed)
{
    bigint_t *x = big_of(a);
    if (!bits)
        return bigint_from_uint64(js, 0, false);
    if (!x->count)
        return a;
    if (!is_signed && !x->negative && (uint64_t)x->count * 32 <= bits)
        return a;
    if (is_signed && !x->negative && (uint64_t)x->count * 32 < bits)
        return a;
    if (bits > (uint64_t)LIMB_LIMIT * 32)
    {
        if (!x->negative || is_signed)
            return a;
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    }
    uint32_t n = (uint32_t)((bits + 31) / 32);
    uint32_t room = n > x->count + 1 ? n : x->count + 1;
    uint32_t *t = heap_alloc(room * 4u);
    if (!t)
        return js_throw_memory(js);
    to_twos(x, t, room);
    uint32_t extra = (uint32_t)(bits % 32);
    if (extra)
        t[n - 1] &= (1u << extra) - 1;
    value_t r;
    bool top = (t[n - 1] >> ((extra ? extra : 32) - 1)) & 1;
    if (is_signed && top)
    {
        /* Negative: sign-extend to n limbs and convert back */
        if (extra)
            t[n - 1] |= ~((1u << extra) - 1);
        r = from_twos(js, t, n);
    }
    else
        r = big_from_limbs(js, t, n, false);
    heap_free(t);
    return r;
}

/* Text */

static int digit_of(uint16_t c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c |= 0x20;
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 10;
    return 99;
}

/* StringToBigInt, or a literal of the lexer (with separators and a prefix, no space) */
value_t bigint_parse(js_t *js, value_t s, bool literal)
{
    string_t *str = str_flat(js, s);
    if (!str)
        return js_throw_memory(js);
    uint32_t n = str->length, start = 0, end = n;
    if (!literal)
    {
        while (start < end && js_white_space(str_at(str, start)))
            ++start;
        while (end > start && js_white_space(str_at(str, end - 1)))
            --end;
    }
    bool negative = false;
    uint32_t radix = 10;
    if (start == end)
        return literal ? V_UNDEFINED : bigint_from_uint64(js, 0, false);
    if (end - start > 2 && str_at(str, start) == '0')
    {
        uint16_t p = str_at(str, start + 1) | 0x20;
        if (p == 'x')
            radix = 16;
        else if (p == 'o')
            radix = 8;
        else if (p == 'b')
            radix = 2;
        if (radix != 10)
            start += 2;
    }
    if (radix == 10 && !literal && (str_at(str, start) == '+' || str_at(str, start) == '-'))
    {
        negative = str_at(str, start) == '-';
        ++start;
    }
    if (start == end)
        return V_UNDEFINED;
    /* Limbs: bits per digit at most 4, or log2(10) < 3.33 */
    uint64_t digits = end - start;
    if (digits > 0x1000000u)
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    uint32_t room = (uint32_t)digits * (radix == 10 ? 10u : 4u) / (radix == 10 ? 3u : 1u) / 32 + 2;
    if (room > LIMB_LIMIT + 2)
        return js_throw_error(js, ERR_RANGE, "Maximum BigInt size exceeded");
    bigint_t *b = big_alloc(js, room);
    if (!b)
        return V_EXCEPTION;
    uint32_t count = 0;
    /* Groups of digits multiply in at once */
    uint32_t group = 0, group_scale = 1, group_digits = 0;
    uint32_t max_digits = radix == 10 ? 9 : radix == 16 ? 7 : radix == 8 ? 10 : 31;
    for (uint32_t i = start; i <= end; ++i)
    {
        bool last = i == end;
        if (!last)
        {
            uint16_t c = str_at(str, i);
            if (literal && c == '_')
                continue;
            int d = digit_of(c);
            if (d >= (int)radix)
                return V_UNDEFINED;
            group = group * radix + (uint32_t)d;
            group_scale *= radix;
            ++group_digits;
        }
        if (group_digits == max_digits || (last && group_digits))
        {
            uint64_t carry = group;
            for (uint32_t k = 0; k < count; ++k)
            {
                carry += (uint64_t)b->limbs[k] * group_scale;
                b->limbs[k] = (uint32_t)carry;
                carry >>= 32;
            }
            if (carry && count < room)
                b->limbs[count++] = (uint32_t)carry;
            group = 0;
            group_scale = 1;
            group_digits = 0;
        }
    }
    b->count = count;
    b->negative = negative;
    return big_finish(b);
}

value_t bigint_to_string(js_t *js, value_t a, uint32_t radix)
{
    bigint_t *x = big_of(a);
    if (!x->count)
        return str_ascii(js, "0");
    /* Digits come out lowest first by division with a big power of the radix */
    uint32_t chunk = radix, chunk_digits = 1;
    while ((uint64_t)chunk * radix <= 0xFFFFFFFFu)
    {
        chunk *= radix;
        ++chunk_digits;
    }
    uint32_t n = x->count;
    uint32_t *t = heap_alloc(n * 4u);
    /* bits / log2(radix) + 2 */
    uint32_t room = n * 32 + 2;
    char *text = heap_alloc(room);
    if (!t || !text)
    {
        heap_free(t);
        heap_free(text);
        return js_throw_memory(js);
    }
    for (uint32_t i = 0; i < n; ++i)
        t[i] = x->limbs[i];
    uint32_t length = 0;
    while (n)
    {
        uint64_t r = 0;
        for (uint32_t i = n; i-- > 0;)
        {
            uint64_t cur = (r << 32) | t[i];
            r = num_div_small(&cur, chunk);
            t[i] = (uint32_t)cur;
        }
        while (n && !t[n - 1])
            --n;
        uint32_t rest = (uint32_t)r;
        for (uint32_t k = 0; k < chunk_digits; ++k)
        {
            if (!n && !rest)
                break;
            uint32_t d = rest % radix;
            rest /= radix;
            text[length++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        }
    }
    if (x->negative)
        text[length++] = '-';
    for (uint32_t i = 0; i < length / 2; ++i)
    {
        char c = text[i];
        text[i] = text[length - 1 - i];
        text[length - 1 - i] = c;
    }
    value_t s = str_latin1(js, (const uint8_t *)text, length);
    heap_free(t);
    heap_free(text);
    return s;
}
