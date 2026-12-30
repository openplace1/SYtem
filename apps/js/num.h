#ifndef JS_NUM_H
#define JS_NUM_H

#include <stdbool.h>
#include <stdint.h>

/* IEEE 754 doubles in software: the bits of a double in a 64-bit integer. Programs on SYtem
   leave the FPU alone, so the script engine computes numbers with integer instructions only.
   The arithmetic, sqrt and the conversions to and from text round correctly; the other
   functions of Math come within about one unit in the last place. */

typedef uint64_t num_t;

#define NUM_NAN 0x7FF8000000000000ULL
#define NUM_INFINITY 0x7FF0000000000000ULL
#define NUM_SIGN 0x8000000000000000ULL
#define NUM_ZERO 0ULL
#define NUM_ONE 0x3FF0000000000000ULL

static inline bool num_is_nan(num_t x)
{
    return (x & ~NUM_SIGN) > NUM_INFINITY;
}

static inline bool num_is_finite(num_t x)
{
    return (x & NUM_INFINITY) != NUM_INFINITY;
}

static inline bool num_is_zero(num_t x)
{
    return !(x & ~NUM_SIGN);
}

static inline bool num_is_negative(num_t x) /* the sign bit, so true for -0 */
{
    return (x & NUM_SIGN) != 0;
}

static inline num_t num_negate(num_t x)
{
    return x ^ NUM_SIGN;
}

static inline num_t num_abs(num_t x)
{
    return x & ~NUM_SIGN;
}

num_t num_add(num_t a, num_t b);
num_t num_sub(num_t a, num_t b);
num_t num_mul(num_t a, num_t b);
num_t num_div(num_t a, num_t b);
num_t num_rem(num_t a, num_t b); /* the % of scripts: the sign of a */
num_t num_sqrt(num_t x);

/* -1, 0 or 1; 2 when either is NaN. -0 equals 0. */
int num_compare(num_t a, num_t b);
bool num_equal(num_t a, num_t b);
bool num_less(num_t a, num_t b);
/* SameValueZero, and SameValue that tells -0 from 0 and NaN equals NaN */
bool num_same_zero(num_t a, num_t b);
bool num_same(num_t a, num_t b);

num_t num_from_int(int32_t value);
num_t num_from_uint(uint32_t value);
num_t num_from_int64(int64_t value);
num_t num_from_uint64(uint64_t value);
/* ToInt32 and ToUint32: modulo 2^32, 0 for NaN and the infinities */
int32_t num_to_int32(num_t x);
uint32_t num_to_uint32(num_t x);
/* Toward zero, limited to the range of int64_t; 0 for NaN */
int64_t num_to_int64(num_t x);
/* Whether x is an integer in the range of int32_t, and it */
bool num_as_int(num_t x, int32_t *out);
bool num_is_integer(num_t x);

num_t num_floor(num_t x);
num_t num_ceil(num_t x);
num_t num_trunc(num_t x);
num_t num_round(num_t x);  /* Math.round: halves up */
num_t num_fround(num_t x); /* to the nearest float */

num_t num_exp(num_t x);
num_t num_expm1(num_t x);
num_t num_log(num_t x);
num_t num_log1p(num_t x);
num_t num_log2(num_t x);
num_t num_log10(num_t x);
num_t num_pow(num_t x, num_t y); /* as ** of scripts */
num_t num_sin(num_t x);
num_t num_cos(num_t x);
num_t num_tan(num_t x);
num_t num_asin(num_t x);
num_t num_acos(num_t x);
num_t num_atan(num_t x);
num_t num_atan2(num_t y, num_t x);
num_t num_sinh(num_t x);
num_t num_cosh(num_t x);
num_t num_tanh(num_t x);
num_t num_asinh(num_t x);
num_t num_acosh(num_t x);
num_t num_atanh(num_t x);
num_t num_cbrt(num_t x);
num_t num_hypot(const num_t *values, uint32_t count);

/* Text. The buffers take NUM_TEXT bytes; num_radix needs NUM_RADIX_TEXT. Lengths come back. */
#define NUM_TEXT 128
#define NUM_RADIX_TEXT 1100
/* Number::toString: the shortest digits that give the number back */
uint32_t num_format(num_t x, char *out);
uint32_t num_format_radix(num_t x, uint32_t radix, char *out);
/* toFixed (digits 0..100; numbers from 1e21 as num_format), toExponential (digits 0..100, or
   -1 for as many as needed) and toPrecision (1..100) */
uint32_t num_format_fixed(num_t x, int32_t digits, char *out);
uint32_t num_format_exponential(num_t x, int32_t digits, char *out);
uint32_t num_format_precision(num_t x, int32_t precision, char *out);
/* A decimal number at the start of text: digits, a point and an exponent, as parseFloat
   reads it, without a sign or Infinity. used is 0 when there is none. */
num_t num_parse(const char *text, uint32_t length, uint32_t *used);
/* digits in a radix (2..36) as parseInt and 0x literals read them; used as above */
num_t num_parse_radix(const char *text, uint32_t length, uint32_t radix, uint32_t *used);

/* Parts for math.c and the engine: the double nearest to mantissa * 2^(exponent - 1085) for a
   mantissa that is not 0; a double taken apart as mantissa * 2^(exponent - 1075) with bit 52
   of the mantissa set (unless it is 0); the 128-bit product; leading zero bits of x != 0. */
num_t num_pack(bool negative, int32_t exponent, uint64_t mantissa);
int32_t num_unpack_normal(num_t x, uint64_t *mantissa);
void num_multiply64(uint64_t a, uint64_t b, uint64_t *high, uint64_t *low);
int num_leading_zeros(uint64_t x);

/* Small helpers for the engine */
static inline uint32_t num_div_small(uint64_t *n, uint32_t d) /* *n /= d; the remainder */
{
#if defined(__i386__)
    uint32_t hi = (uint32_t)(*n >> 32), lo = (uint32_t)*n;
    uint32_t qh = hi / d, r = hi % d, ql;
    __asm__("divl %4" : "=a"(ql), "=d"(r) : "a"(lo), "d"(r), "rm"(d));
    *n = ((uint64_t)qh << 32) | ql;
    return r;
#else
    uint32_t r = (uint32_t)(*n % d);
    *n /= d;
    return r;
#endif
}

#endif
