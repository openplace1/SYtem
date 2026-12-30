#include "js/engine.h"

/* Number, Math and BigInt */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

/* Number */

NATIVE(number_constructor)
{
    UNUSED;
    value_t n = v_int(0);
    if (argc)
    {
        n = js_to_numeric(js, argv[0]);
        if (n == V_EXCEPTION)
            return n;
        if (is_bigint(n))
            n = v_number(bigint_to_num(n));
    }
    if (is_undefined(js->new_target))
        return n;
    object_t *proto = js_proto_from(js, js->new_target, PROTO_NUMBER);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_NUMBER, sizeof(wrapper_t));
    if (!o)
        return js_throw_memory(js);
    ((wrapper_t *)o)->value = n;
    return v_object(o);
}

static int this_number(js_t *js, value_t self, num_t *out)
{
    if (is_number(self))
    {
        *out = num_of(self);
        return 0;
    }
    if (is_object(self) && class_of(object_of(self)) == CLASS_NUMBER)
    {
        *out = num_of(((wrapper_t *)object_of(self))->value);
        return 0;
    }
    js_throw_error(js, ERR_TYPE, "Number.prototype method called on incompatible %v", self);
    return -1;
}

/* isFinite, isInteger, isNaN, isSafeInteger: magic 0..3 */
NATIVE(number_is)
{
    UNUSED;
    (void)js;
    value_t v = arg(argc, argv, 0);
    if (!is_number(v))
        return V_FALSE;
    num_t x = num_of(v);
    switch (magic)
    {
    case 0:
        return v_bool(num_is_finite(x));
    case 1:
        return v_bool(num_is_finite(x) && num_is_integer(x));
    case 2:
        return v_bool(num_is_nan(x));
    default:
        return v_bool(num_is_finite(x) && num_is_integer(x) &&
                      !num_less(num_from_uint64(0x1FFFFFFFFFFFFFull), num_abs(x)));
    }
}

NATIVE(number_to_string)
{
    UNUSED;
    num_t x;
    if (this_number(js, self, &x) < 0)
        return V_EXCEPTION;
    int32_t radix = 10;
    if (magic == 0 && !is_undefined(arg(argc, argv, 0)))
    {
        num_t r;
        if (js_to_integer(js, argv[0], &r) < 0)
            return V_EXCEPTION;
        if (num_less(r, num_from_int(2)) || num_less(num_from_int(36), r))
            return js_throw_error(js, ERR_RANGE, "toString() radix must be between 2 and 36");
        radix = num_to_int32(r);
    }
    if (radix == 10)
        return str_from_number(js, v_number(x));
    static char text[NUM_RADIX_TEXT];
    uint32_t n = num_format_radix(x, (uint32_t)radix, text);
    return str_latin1(js, (const uint8_t *)text, n);
}

NATIVE(number_value_of)
{
    UNUSED;
    num_t x;
    if (this_number(js, self, &x) < 0)
        return V_EXCEPTION;
    return v_number(x);
}

/* toFixed 0, toExponential 1, toPrecision 2 */
NATIVE(number_format)
{
    UNUSED;
    num_t x;
    if (this_number(js, self, &x) < 0)
        return V_EXCEPTION;
    value_t d = arg(argc, argv, 0);
    if (magic == 2 && is_undefined(d))
        return str_from_number(js, v_number(x));
    num_t f;
    if (js_to_integer(js, d, &f) < 0)
        return V_EXCEPTION;
    if (!num_is_finite(x) && magic)
        return str_from_number(js, v_number(x));
    int32_t low = magic == 2 ? 1 : 0;
    if (num_less(f, num_from_int(low)) || num_less(num_from_int(100), f))
        return js_throw_error(js, ERR_RANGE, "%s argument must be between %d and 100",
                              magic == 0   ? "toFixed() digits"
                              : magic == 1 ? "toExponential()"
                                           : "toPrecision()",
                              low);
    if (!num_is_finite(x))
        return str_from_number(js, v_number(x));
    char text[NUM_TEXT + 8];
    int32_t digits = num_to_int32(f);
    uint32_t n;
    if (magic == 0)
        n = num_format_fixed(x, digits, text);
    else if (magic == 1)
        n = num_format_exponential(x, is_undefined(d) ? -1 : digits, text);
    else
        n = num_format_precision(x, digits, text);
    return str_latin1(js, (const uint8_t *)text, n);
}

NATIVE(number_to_locale_string)
{
    UNUSED;
    num_t x;
    if (this_number(js, self, &x) < 0)
        return V_EXCEPTION;
    if (!num_is_finite(x))
        return str_from_number(js, v_number(x));
    /* Groups of three digits and at most three fraction digits, as en-US does */
    char text[NUM_TEXT + 8];
    uint32_t n = num_format_fixed(num_abs(x), 3, text);
    while (n && text[n - 1] == '0')
        --n;
    if (n && text[n - 1] == '.')
        --n;
    uint32_t point = 0;
    while (point < n && text[point] != '.')
        ++point;
    char out[NUM_TEXT * 2];
    uint32_t m = 0;
    if (num_is_negative(x) && !num_is_zero(x))
        out[m++] = '-';
    for (uint32_t i = 0; i < n; ++i)
    {
        if (i && i < point && (point - i) % 3 == 0)
            out[m++] = ',';
        out[m++] = text[i];
    }
    return str_latin1(js, (const uint8_t *)out, m);
}

/* Math */

static int numbers(js_t *js, int argc, value_t *argv, num_t *x, int count)
{
    for (int i = 0; i < count; ++i)
        if (js_to_number(js, arg(argc, argv, i), &x[i]) < 0)
            return -1;
    return 0;
}

enum
{
    M_ABS,
    M_ACOS,
    M_ACOSH,
    M_ASIN,
    M_ASINH,
    M_ATAN,
    M_ATANH,
    M_CBRT,
    M_CEIL,
    M_COS,
    M_COSH,
    M_EXP,
    M_EXPM1,
    M_FLOOR,
    M_FROUND,
    M_LOG,
    M_LOG1P,
    M_LOG10,
    M_LOG2,
    M_ROUND,
    M_SIGN,
    M_SIN,
    M_SINH,
    M_SQRT,
    M_TAN,
    M_TANH,
    M_TRUNC,
    M_CLZ32
};

NATIVE(math_one)
{
    UNUSED;
    num_t x;
    if (numbers(js, argc, argv, &x, 1) < 0)
        return V_EXCEPTION;
    num_t r;
    switch (magic)
    {
    case M_ABS:
        r = num_abs(x);
        break;
    case M_ACOS:
        r = num_acos(x);
        break;
    case M_ACOSH:
        r = num_acosh(x);
        break;
    case M_ASIN:
        r = num_asin(x);
        break;
    case M_ASINH:
        r = num_asinh(x);
        break;
    case M_ATAN:
        r = num_atan(x);
        break;
    case M_ATANH:
        r = num_atanh(x);
        break;
    case M_CBRT:
        r = num_cbrt(x);
        break;
    case M_CEIL:
        r = num_ceil(x);
        break;
    case M_COS:
        r = num_cos(x);
        break;
    case M_COSH:
        r = num_cosh(x);
        break;
    case M_EXP:
        r = num_exp(x);
        break;
    case M_EXPM1:
        r = num_expm1(x);
        break;
    case M_FLOOR:
        r = num_floor(x);
        break;
    case M_FROUND:
        r = num_fround(x);
        break;
    case M_LOG:
        r = num_log(x);
        break;
    case M_LOG1P:
        r = num_log1p(x);
        break;
    case M_LOG10:
        r = num_log10(x);
        break;
    case M_LOG2:
        r = num_log2(x);
        break;
    case M_ROUND:
        r = num_round(x);
        break;
    case M_SIGN:
        r = num_is_nan(x) || num_is_zero(x) ? x
            : num_is_negative(x)            ? (NUM_ONE | NUM_SIGN)
                                            : NUM_ONE;
        break;
    case M_SIN:
        r = num_sin(x);
        break;
    case M_SINH:
        r = num_sinh(x);
        break;
    case M_SQRT:
        r = num_sqrt(x);
        break;
    case M_TAN:
        r = num_tan(x);
        break;
    case M_TANH:
        r = num_tanh(x);
        break;
    case M_TRUNC:
        r = num_trunc(x);
        break;
    default:
    {
        uint32_t u = num_to_uint32(x);
        return v_int(u ? num_leading_zeros(u) - 32 : 32);
    }
    }
    return v_number(r);
}

NATIVE(math_atan2)
{
    UNUSED;
    num_t x[2];
    if (numbers(js, argc, argv, x, 2) < 0)
        return V_EXCEPTION;
    return v_number(num_atan2(x[0], x[1]));
}

NATIVE(math_pow)
{
    UNUSED;
    num_t x[2];
    if (numbers(js, argc, argv, x, 2) < 0)
        return V_EXCEPTION;
    return v_number(num_pow(x[0], x[1]));
}

NATIVE(math_imul)
{
    UNUSED;
    int32_t a, b;
    if (js_to_int32(js, arg(argc, argv, 0), &a) < 0 || js_to_int32(js, arg(argc, argv, 1), &b) < 0)
        return V_EXCEPTION;
    return v_int((int32_t)((uint32_t)a * (uint32_t)b));
}

/* max 0, min 1 */
NATIVE(math_max)
{
    UNUSED;
    num_t r = magic ? NUM_INFINITY : (NUM_INFINITY | NUM_SIGN);
    bool nan = false;
    for (int i = 0; i < argc; ++i)
    {
        num_t x;
        if (js_to_number(js, argv[i], &x) < 0)
            return V_EXCEPTION;
        if (num_is_nan(x))
            nan = true;
        else if (magic
                     ? num_less(x, r) || (num_is_zero(x) && num_is_zero(r) && num_is_negative(x))
                     : num_less(r, x) || (num_is_zero(x) && num_is_zero(r) && !num_is_negative(x)))
            r = x;
    }
    return nan ? v_num(NUM_NAN) : v_number(r);
}

NATIVE(math_hypot)
{
    UNUSED;
    num_t local[8] = {0};
    num_t *x = argc <= 8 ? local : gc_block(js, (uint32_t)argc * 8u);
    if (!x)
        return js_throw_memory(js);
    int r = numbers(js, argc, argv, x, argc);
    num_t h = r < 0 ? 0 : num_hypot(x, (uint32_t)argc);
    if (x != local)
        gc_block_free(js, x, (uint32_t)argc * 8u);
    return r < 0 ? V_EXCEPTION : v_number(h);
}

/* xorshift128+ */
static uint64_t random_state[2] = {0x9E3779B97F4A7C15ull, 0xBF58476D1CE4E5B9ull};

void math_seed(uint64_t seed)
{
    random_state[0] ^= seed * 0x94D049BB133111EBull;
    random_state[1] ^= (seed << 17) | (seed >> 47);
    if (!random_state[0] && !random_state[1])
        random_state[0] = 1;
}

NATIVE(math_random)
{
    UNUSED;
    (void)js;
    uint64_t s1 = random_state[0];
    const uint64_t s0 = random_state[1];
    random_state[0] = s0;
    s1 ^= s1 << 23;
    random_state[1] = s1 ^ s0 ^ (s1 >> 17) ^ (s0 >> 26);
    uint64_t bits = (random_state[1] + s0) >> 11; /* 53 bits */
    if (!bits)
        return v_int(0);
    return v_num(num_pack(false, 1085 - 64, bits << 11));
}

/* BigInt */

NATIVE(bigint_constructor)
{
    UNUSED;
    if (!is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "BigInt is not a constructor");
    value_t v = js_to_primitive(js, arg(argc, argv, 0), 1);
    if (v == V_EXCEPTION)
        return v;
    if (is_number(v))
    {
        num_t x = num_of(v);
        if (!num_is_finite(x) || !num_is_integer(x))
            return js_throw_error(
                js, ERR_RANGE,
                "The number %v cannot be converted to a BigInt because it is not an integer", v);
        return bigint_from_num(js, x);
    }
    return js_to_bigint(js, v);
}

value_t js_to_bigint(js_t *js, value_t v)
{
    v = js_to_primitive(js, v, 1);
    if (v == V_EXCEPTION)
        return v;
    if (is_bigint(v))
        return v;
    if (is_bool(v))
        return bigint_from_int64(js, v == V_TRUE);
    if (is_string(v))
    {
        value_t r = bigint_parse(js, v, false);
        if (r == V_EXCEPTION)
            return r;
        if (is_undefined(r))
            return js_throw_error(js, ERR_SYNTAX, "Cannot convert %v to a BigInt", v);
        return r;
    }
    return js_throw_error(js, ERR_TYPE, "Cannot convert %v to a BigInt", v);
}

static value_t this_bigint(js_t *js, value_t self)
{
    if (is_bigint(self))
        return self;
    if (is_object(self) && class_of(object_of(self)) == CLASS_BIGINT)
        return ((wrapper_t *)object_of(self))->value;
    return js_throw_error(js, ERR_TYPE, "BigInt.prototype method called on incompatible %v", self);
}

NATIVE(bigint_to_string_native)
{
    UNUSED;
    value_t b = this_bigint(js, self);
    if (b == V_EXCEPTION)
        return b;
    int32_t radix = 10;
    if (magic == 0 && !is_undefined(arg(argc, argv, 0)))
    {
        num_t r;
        js_root(js, &b);
        int ok = js_to_integer(js, argv[0], &r);
        js_unroot(js, 1);
        if (ok < 0)
            return V_EXCEPTION;
        if (num_less(r, num_from_int(2)) || num_less(num_from_int(36), r))
            return js_throw_error(js, ERR_RANGE, "toString() radix must be between 2 and 36");
        radix = num_to_int32(r);
    }
    return bigint_to_string(js, b, (uint32_t)radix);
}

NATIVE(bigint_value_of)
{
    UNUSED;
    return this_bigint(js, self);
}

/* asIntN 1, asUintN 0 */
NATIVE(bigint_as_n)
{
    UNUSED;
    uint64_t bits;
    if (js_to_index(js, arg(argc, argv, 0), &bits) < 0)
        return V_EXCEPTION;
    value_t b = js_to_bigint(js, arg(argc, argv, 1));
    if (b == V_EXCEPTION)
        return b;
    return bigint_as_int_n(js, b, bits, magic == 1);
}

static void define_number(js_t *js, object_t *o, const char *name, num_t x)
{
    value_t k = atom_new(js, name);
    if (k != V_EXCEPTION)
        js_define(js, o, k, v_number(x), 0);
}

void init_number(js_t *js)
{
    object_t *proto = js->protos[PROTO_NUMBER];
    object_t *ctor = make_constructor(js, "Number", number_constructor, 1, proto, 0);
    define_number(js, ctor, "EPSILON", 0x3CB0000000000000ull);
    define_number(js, ctor, "MAX_SAFE_INTEGER", num_from_uint64(0x1FFFFFFFFFFFFFull));
    define_number(js, ctor, "MIN_SAFE_INTEGER", num_negate(num_from_uint64(0x1FFFFFFFFFFFFFull)));
    define_number(js, ctor, "MAX_VALUE", 0x7FEFFFFFFFFFFFFFull);
    define_number(js, ctor, "MIN_VALUE", 1);
    define_number(js, ctor, "NaN", NUM_NAN);
    define_number(js, ctor, "NEGATIVE_INFINITY", NUM_INFINITY | NUM_SIGN);
    define_number(js, ctor, "POSITIVE_INFINITY", NUM_INFINITY);
    js_method(js, ctor, "isFinite", number_is, 1, 0);
    js_method(js, ctor, "isInteger", number_is, 1, 1);
    js_method(js, ctor, "isNaN", number_is, 1, 2);
    js_method(js, ctor, "isSafeInteger", number_is, 1, 3);
    value_t pf = js_get(js, v_object(js->global), atom_new(js, "parseFloat"));
    value_t pi = js_get(js, v_object(js->global), atom_new(js, "parseInt"));
    js_define(js, ctor, atom_new(js, "parseFloat"), pf, PROP_HIDDEN);
    js_define(js, ctor, atom_new(js, "parseInt"), pi, PROP_HIDDEN);
    js_method(js, proto, "toExponential", number_format, 1, 1);
    js_method(js, proto, "toFixed", number_format, 1, 0);
    js_method(js, proto, "toLocaleString", number_to_locale_string, 0, 0);
    js_method(js, proto, "toPrecision", number_format, 1, 2);
    js_method(js, proto, "toString", number_to_string, 1, 0);
    js_method(js, proto, "valueOf", number_value_of, 0, 0);

    object_t *math = object_new(js, js->protos[PROTO_OBJECT], CLASS_OBJECT, sizeof(object_t));
    if (!math)
        return;
    js_define(js, js->global, js->names[A_Math], v_object(math), PROP_HIDDEN);
    js_define_tag(js, math, "Math");
    define_number(js, math, "E", 0x4005BF0A8B145769ull);
    define_number(js, math, "LN10", 0x40026BB1BBB55516ull);
    define_number(js, math, "LN2", 0x3FE62E42FEFA39EFull);
    define_number(js, math, "LOG10E", 0x3FDBCB7B1526E50Eull);
    define_number(js, math, "LOG2E", 0x3FF71547652B82FEull);
    define_number(js, math, "PI", 0x400921FB54442D18ull);
    define_number(js, math, "SQRT1_2", 0x3FE6A09E667F3BCDull);
    define_number(js, math, "SQRT2", 0x3FF6A09E667F3BCDull);
    static const char *const ones[] = {
        "abs",  "acos", "acosh", "asin",  "asinh",  "atan", "atanh", "cbrt",  "ceil", "cos",
        "cosh", "exp",  "expm1", "floor", "fround", "log",  "log1p", "log10", "log2", "round",
        "sign", "sin",  "sinh",  "sqrt",  "tan",    "tanh", "trunc", "clz32"};
    for (int i = 0; i < (int)(sizeof(ones) / sizeof(ones[0])); ++i)
        js_method(js, math, ones[i], math_one, 1, i);
    js_method(js, math, "atan2", math_atan2, 2, 0);
    js_method(js, math, "hypot", math_hypot, 2, 0);
    js_method(js, math, "imul", math_imul, 2, 0);
    js_method(js, math, "max", math_max, 2, 0);
    js_method(js, math, "min", math_max, 2, 1);
    js_method(js, math, "pow", math_pow, 2, 0);
    js_method(js, math, "random", math_random, 0, 0);

    object_t *bproto = js->protos[PROTO_BIGINT];
    object_t *bctor = make_constructor(js, "BigInt", bigint_constructor, 1, bproto, 0);
    js_method(js, bctor, "asIntN", bigint_as_n, 2, 1);
    js_method(js, bctor, "asUintN", bigint_as_n, 2, 0);
    js_method(js, bproto, "toString", bigint_to_string_native, 0, 0);
    js_method(js, bproto, "toLocaleString", bigint_to_string_native, 0, 1);
    js_method(js, bproto, "valueOf", bigint_value_of, 0, 0);
    js_define_tag(js, bproto, "BigInt");
}
