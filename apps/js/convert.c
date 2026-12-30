#include "js/engine.h"
#include "lib/heap.h"

/* Conversions between types, equality and the operators of the language, and errors */

bool js_truthy(value_t v)
{
    if (is_int(v))
        return int_of(v) != 0;
    if (is_double(v))
        return !num_is_zero(v) && !num_is_nan(v);
    if (v == V_TRUE)
        return true;
    if (v == V_FALSE || is_nullish(v))
        return false;
    if (is_string(v))
        return str_length(v) != 0;
    if (is_bigint(v))
        return !bigint_is_zero(v);
    if (is_object(v))
        return !(object_of(v)->flags & OBJECT_HTMLDDA);
    return true;
}

bool js_is_callable(value_t v)
{
    return is_object(v) && (object_of(v)->flags & OBJECT_CALLABLE);
}

bool js_is_constructor(value_t v)
{
    return is_object(v) && (object_of(v)->flags & OBJECT_CONSTRUCTOR);
}

value_t js_typeof(js_t *js, value_t v)
{
    int a;
    if (is_number(v))
        a = A_number;
    else if (is_string(v))
        a = A_string;
    else if (is_bool(v))
        a = A_boolean;
    else if (v == V_UNDEFINED)
        a = A_undefined;
    else if (v == V_NULL)
        a = A_object;
    else if (is_symbol(v))
        a = A_symbol;
    else if (is_bigint(v))
        a = A_bigint;
    else if (object_of(v)->flags & OBJECT_HTMLDDA)
        a = A_undefined;
    else
        a = js_is_callable(v) ? A_function : A_object;
    return js->names[a];
}

/* ToPrimitive */

static value_t ordinary_to_primitive(js_t *js, value_t o, int hint)
{
    int first = hint == 2 ? A_toString : A_valueOf, second = hint == 2 ? A_valueOf : A_toString;
    js_root(js, &o);
    for (int i = 0; i < 2; ++i)
    {
        value_t f = js_get(js, o, js->names[i ? second : first]);
        if (f == V_EXCEPTION)
        {
            js_unroot(js, 1);
            return f;
        }
        if (js_is_callable(f))
        {
            value_t r = js_call(js, f, o, 0, 0);
            if (r == V_EXCEPTION || !is_object(r))
            {
                js_unroot(js, 1);
                return r;
            }
        }
    }
    js_unroot(js, 1);
    return js_throw_error(js, ERR_TYPE, "Cannot convert object to primitive value");
}

value_t js_to_primitive(js_t *js, value_t v, int hint)
{
    if (!is_object(v))
        return v;
    js_root(js, &v);
    value_t exotic = js_get_method(js, v, js->symbols[SYM_TO_PRIMITIVE]);
    js_unroot(js, 1);
    if (exotic == V_EXCEPTION)
        return exotic;
    if (!is_undefined(exotic))
    {
        value_t h = js->names[hint == 1 ? A_number : hint == 2 ? A_string : A_default];
        value_t r = js_call(js, exotic, v, 1, &h);
        if (r == V_EXCEPTION)
            return r;
        if (is_object(r))
            return js_throw_error(js, ERR_TYPE, "Cannot convert object to primitive value");
        return r;
    }
    return ordinary_to_primitive(js, v, hint ? hint : 1);
}

value_t js_to_numeric(js_t *js, value_t v)
{
    if (is_number(v) || is_bigint(v))
        return v;
    if (is_object(v))
    {
        v = js_to_primitive(js, v, 1);
        if (v == V_EXCEPTION || is_bigint(v) || is_number(v))
            return v;
    }
    num_t x;
    if (js_to_number(js, v, &x) < 0)
        return V_EXCEPTION;
    return v_number(x);
}

int js_to_number(js_t *js, value_t v, num_t *out)
{
    for (;;)
    {
        if (is_int(v))
        {
            *out = num_from_int(int_of(v));
            return 0;
        }
        if (is_double(v))
        {
            *out = v;
            return 0;
        }
        if (is_string(v))
        {
            *out = str_to_number(js, v);
            return 0;
        }
        if (v == V_UNDEFINED)
        {
            *out = NUM_NAN;
            return 0;
        }
        if (v == V_NULL || v == V_FALSE)
        {
            *out = 0;
            return 0;
        }
        if (v == V_TRUE)
        {
            *out = NUM_ONE;
            return 0;
        }
        if (is_symbol(v))
        {
            js_throw_error(js, ERR_TYPE, "Cannot convert a Symbol value to a number");
            return -1;
        }
        if (is_bigint(v))
        {
            js_throw_error(js, ERR_TYPE, "Cannot convert a BigInt value to a number");
            return -1;
        }
        v = js_to_primitive(js, v, 1);
        if (v == V_EXCEPTION)
            return -1;
    }
}

value_t js_to_string(js_t *js, value_t v)
{
    for (;;)
    {
        if (is_string(v))
            return v;
        if (is_number(v))
            return str_from_number(js, v);
        if (v == V_UNDEFINED)
            return js->names[A_undefined];
        if (v == V_NULL)
            return js->names[A_null];
        if (v == V_TRUE)
            return js->names[A_true];
        if (v == V_FALSE)
            return js->names[A_false];
        if (is_symbol(v))
            return js_throw_error(js, ERR_TYPE, "Cannot convert a Symbol value to a string");
        if (is_bigint(v))
            return bigint_to_string(js, v, 10);
        v = js_to_primitive(js, v, 2);
        if (v == V_EXCEPTION)
            return v;
    }
}

value_t js_wrap(js_t *js, value_t v, int proto, object_class_t class)
{
    object_t *o = object_new(js, js->protos[proto], class, sizeof(wrapper_t));
    if (!o)
        return js_throw_memory(js);
    ((wrapper_t *)o)->value = v;
    return v_object(o);
}

value_t js_to_object(js_t *js, value_t v)
{
    if (is_object(v))
        return v;
    if (is_nullish(v))
        return js_throw_error(js, ERR_TYPE, "Cannot convert undefined or null to object");
    if (is_number(v))
        return js_wrap(js, v, PROTO_NUMBER, CLASS_NUMBER);
    if (is_string(v))
        return js_wrap(js, v, PROTO_STRING, CLASS_STRING);
    if (is_bool(v))
        return js_wrap(js, v, PROTO_BOOLEAN, CLASS_BOOLEAN);
    if (is_symbol(v))
        return js_wrap(js, v, PROTO_SYMBOL, CLASS_SYMBOL);
    return js_wrap(js, v, PROTO_BIGINT, CLASS_BIGINT);
}

key_t js_to_key(js_t *js, value_t v)
{
    if (is_string(v) || is_symbol(v) || is_number(v))
        return key_of(js, v);
    v = js_to_primitive(js, v, 2);
    if (v == V_EXCEPTION)
        return v;
    if (is_symbol(v))
        return v;
    v = js_to_string(js, v);
    if (v == V_EXCEPTION)
        return v;
    return key_of(js, v);
}

int js_to_int32(js_t *js, value_t v, int32_t *out)
{
    if (is_int(v))
    {
        *out = int_of(v);
        return 0;
    }
    num_t x;
    if (js_to_number(js, v, &x) < 0)
        return -1;
    *out = num_to_int32(x);
    return 0;
}

int js_to_uint32(js_t *js, value_t v, uint32_t *out)
{
    int32_t i;
    if (js_to_int32(js, v, &i) < 0)
        return -1;
    *out = (uint32_t)i;
    return 0;
}

int js_to_integer(js_t *js, value_t v, num_t *out)
{
    if (is_int(v))
    {
        *out = num_from_int(int_of(v));
        return 0;
    }
    num_t x;
    if (js_to_number(js, v, &x) < 0)
        return -1;
    if (num_is_nan(x))
        x = 0;
    else
        x = num_trunc(x);
    if (x == NUM_SIGN)
        x = 0;
    *out = x;
    return 0;
}

int js_to_length(js_t *js, value_t v, uint64_t *out)
{
    if (is_int(v))
    {
        *out = int_of(v) < 0 ? 0 : (uint64_t)int_of(v);
        return 0;
    }
    num_t x;
    if (js_to_integer(js, v, &x) < 0)
        return -1;
    if (num_less(x, 0) || num_is_zero(x))
        *out = 0;
    else if (!num_less(x, num_from_uint64(0x1FFFFFFFFFFFFFull)))
        *out = 0x1FFFFFFFFFFFFFull;
    else
        *out = (uint64_t)num_to_int64(x);
    return 0;
}

int js_to_index(js_t *js, value_t v, uint64_t *out)
{
    if (is_undefined(v))
    {
        *out = 0;
        return 0;
    }
    num_t x;
    if (js_to_integer(js, v, &x) < 0)
        return -1;
    if (num_less(x, 0) || !num_less(x, num_from_uint64(0x20000000000000ull)))
    {
        js_throw_error(js, ERR_RANGE, "Invalid index");
        return -1;
    }
    *out = (uint64_t)num_to_int64(x);
    return 0;
}

int js_relative(js_t *js, value_t v, int64_t length, int64_t fallback, int64_t *out)
{
    if (is_undefined(v))
    {
        *out = fallback;
        return 0;
    }
    if (is_int(v))
    {
        int64_t i = int_of(v);
        if (i < 0)
            i = i + length < 0 ? 0 : i + length;
        else if (i > length)
            i = length;
        *out = i;
        return 0;
    }
    num_t x;
    if (js_to_integer(js, v, &x) < 0)
        return -1;
    num_t n = num_from_int64(length);
    if (num_less(x, 0))
    {
        x = num_add(x, n);
        *out = num_less(x, 0) ? 0 : num_to_int64(x);
    }
    else
        *out = num_less(x, n) ? num_to_int64(x) : length;
    return 0;
}

bool js_is_array(js_t *js, value_t v, bool *out)
{
    if (!is_object(v))
    {
        *out = false;
        return true;
    }
    object_t *o = object_of(v);
    if (class_of(o) == CLASS_PROXY)
        return proxy_is_array(js, o, out);
    *out = class_of(o) == CLASS_ARRAY;
    return true;
}

/* Equality */

static bool number_equal(value_t a, value_t b)
{
    if (is_int(a) && is_int(b))
        return a == b;
    return num_equal(num_of(a), num_of(b));
}

bool js_strict_equal(js_t *js, value_t a, value_t b)
{
    if (is_number(a) && is_number(b))
        return number_equal(a, b);
    if (is_string(a) && is_string(b))
        return str_equal(js, a, b);
    if (is_bigint(a) && is_bigint(b))
        return bigint_equal(a, b);
    return a == b;
}

bool js_same_value_zero(js_t *js, value_t a, value_t b)
{
    if (is_number(a) && is_number(b))
    {
        num_t x = num_of(a), y = num_of(b);
        if (num_is_nan(x))
            return num_is_nan(y);
        return num_equal(x, y);
    }
    return js_strict_equal(js, a, b);
}

bool js_same_value(js_t *js, value_t a, value_t b)
{
    if (is_number(a) && is_number(b))
    {
        num_t x = num_of(a), y = num_of(b);
        if (num_is_nan(x))
            return num_is_nan(y);
        return x == y; /* bits: -0 and 0 differ */
    }
    return js_strict_equal(js, a, b);
}

int js_loose_equal(js_t *js, value_t a, value_t b)
{
    for (;;)
    {
        if (is_number(a) && is_number(b))
            return number_equal(a, b);
        bool an = is_nullish(a) || (is_object(a) && (object_of(a)->flags & OBJECT_HTMLDDA));
        bool bn = is_nullish(b) || (is_object(b) && (object_of(b)->flags & OBJECT_HTMLDDA));
        if (is_nullish(a) || is_nullish(b))
            return an && bn;
        if (tag_of(a) == tag_of(b) && !is_number(a))
            return js_strict_equal(js, a, b);
        if (is_number(a) && is_string(b))
            return num_equal(num_of(a), str_to_number(js, b));
        if (is_string(a) && is_number(b))
            return num_equal(str_to_number(js, a), num_of(b));
        if (is_bigint(a) && is_string(b))
        {
            value_t n = bigint_parse(js, b, false);
            if (n == V_EXCEPTION)
                return -1;
            return !is_undefined(n) && bigint_equal(a, n);
        }
        if (is_string(a) && is_bigint(b))
        {
            value_t t = a;
            a = b;
            b = t;
            continue;
        }
        if (is_bool(a))
        {
            a = v_int(a == V_TRUE);
            continue;
        }
        if (is_bool(b))
        {
            b = v_int(b == V_TRUE);
            continue;
        }
        if (is_object(b) && !is_object(a))
        {
            b = js_to_primitive(js, b, 0);
            if (b == V_EXCEPTION)
                return -1;
            continue;
        }
        if (is_object(a) && !is_object(b))
        {
            a = js_to_primitive(js, a, 0);
            if (a == V_EXCEPTION)
                return -1;
            continue;
        }
        if (is_bigint(a) && is_number(b))
            return bigint_compare_num(a, num_of(b)) == 0;
        if (is_number(a) && is_bigint(b))
            return bigint_compare_num(b, num_of(a)) == 0;
        return 0;
    }
}

/* Operators */

/* a + b */
value_t js_add(js_t *js, value_t a, value_t b)
{
    if (is_int(a) && is_int(b))
    {
        int64_t r = (int64_t)int_of(a) + int_of(b);
        if (r >= INT32_MIN && r <= INT32_MAX)
            return v_int((int32_t)r);
        return v_num(num_from_int64(r));
    }
    if (is_number(a) && is_number(b))
        return v_number(num_add(num_of(a), num_of(b)));
    if (is_string(a) && is_string(b))
        return str_concat(js, a, b);
    js_root(js, &a);
    js_root(js, &b);
    value_t pa = js_to_primitive(js, a, 0);
    if (pa == V_EXCEPTION)
        goto failed;
    a = pa;
    value_t pb = js_to_primitive(js, b, 0);
    if (pb == V_EXCEPTION)
        goto failed;
    b = pb;
    if (is_string(a) || is_string(b))
    {
        value_t sa = js_to_string(js, a);
        if (sa == V_EXCEPTION)
            goto failed;
        a = sa;
        value_t sb = js_to_string(js, b);
        if (sb == V_EXCEPTION)
            goto failed;
        js_unroot(js, 2);
        return str_concat(js, a, sb);
    }
    js_unroot(js, 2);
    return js_arithmetic(js, ARITH_ADD, a, b);
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

static uint32_t shift_count(num_t x)
{
    return (uint32_t)num_to_int32(x) & 31;
}

/* The other binary numeric operators */
value_t js_arithmetic(js_t *js, int op, value_t a, value_t b)
{
    if (is_int(a) && is_int(b))
    {
        int32_t x = int_of(a), y = int_of(b);
        switch (op)
        {
        case ARITH_ADD:
        {
            int64_t r = (int64_t)x + y;
            if (r >= INT32_MIN && r <= INT32_MAX)
                return v_int((int32_t)r);
            return v_num(num_from_int64(r));
        }
        case ARITH_SUB:
        {
            int64_t r = (int64_t)x - y;
            if (r >= INT32_MIN && r <= INT32_MAX)
                return v_int((int32_t)r);
            return v_num(num_from_int64(r));
        }
        case ARITH_MUL:
        {
            int64_t r = (int64_t)x * y;
            if (r >= INT32_MIN && r <= INT32_MAX && !(r == 0 && (x < 0 || y < 0)))
                return v_int((int32_t)r);
            break;
        }
        case ARITH_MOD:
            if (y > 0 && x >= 0)
                return v_int(x % y);
            break;
        case ARITH_AND:
            return v_int(x & y);
        case ARITH_OR:
            return v_int(x | y);
        case ARITH_XOR:
            return v_int(x ^ y);
        case ARITH_SHL:
            return v_int((int32_t)((uint32_t)x << (y & 31)));
        case ARITH_SAR:
            return v_int(x >> (y & 31));
        case ARITH_SHR:
            return v_number(num_from_uint((uint32_t)x >> (y & 31)));
        default:
            break;
        }
    }
    if (!is_number(a) || !is_number(b))
    {
        js_root(js, &a);
        js_root(js, &b);
        value_t na = js_to_numeric(js, a);
        if (na == V_EXCEPTION)
        {
            js_unroot(js, 2);
            return na;
        }
        a = na;
        value_t nb = js_to_numeric(js, b);
        js_unroot(js, 2);
        if (nb == V_EXCEPTION)
            return nb;
        b = nb;
        if (is_bigint(a) || is_bigint(b))
        {
            if (!is_bigint(a) || !is_bigint(b))
                return js_throw_error(
                    js, ERR_TYPE, "Cannot mix BigInt and other types, use explicit conversions");
            return bigint_binary(js, op, a, b);
        }
    }
    num_t x = num_of(a), y = num_of(b);
    switch (op)
    {
    case ARITH_ADD:
        return v_number(num_add(x, y));
    case ARITH_SUB:
        return v_number(num_sub(x, y));
    case ARITH_MUL:
        return v_number(num_mul(x, y));
    case ARITH_DIV:
        return v_number(num_div(x, y));
    case ARITH_MOD:
        return v_number(num_rem(x, y));
    case ARITH_POW:
        return v_number(num_pow(x, y));
    case ARITH_AND:
        return v_int(num_to_int32(x) & num_to_int32(y));
    case ARITH_OR:
        return v_int(num_to_int32(x) | num_to_int32(y));
    case ARITH_XOR:
        return v_int(num_to_int32(x) ^ num_to_int32(y));
    case ARITH_SHL:
        return v_int((int32_t)((uint32_t)num_to_int32(x) << shift_count(y)));
    case ARITH_SAR:
        return v_int(num_to_int32(x) >> shift_count(y));
    case ARITH_SHR:
        return v_number(num_from_uint(num_to_uint32(x) >> shift_count(y)));
    default:
        return V_UNDEFINED;
    }
}

/* a < b: 1 true, 0 false, 2 undefined (NaN), -1 thrown */
int js_less(js_t *js, value_t a, value_t b, bool left_first)
{
    if (is_int(a) && is_int(b))
        return int_of(a) < int_of(b);
    if (is_number(a) && is_number(b))
    {
        int c = num_compare(num_of(a), num_of(b));
        return c == 2 ? 2 : c < 0;
    }
    js_root(js, &a);
    js_root(js, &b);
    if (left_first)
    {
        value_t pa = js_to_primitive(js, a, 1);
        if (pa == V_EXCEPTION)
            goto failed;
        a = pa;
        value_t pb = js_to_primitive(js, b, 1);
        if (pb == V_EXCEPTION)
            goto failed;
        b = pb;
    }
    else
    {
        value_t pb = js_to_primitive(js, b, 1);
        if (pb == V_EXCEPTION)
            goto failed;
        b = pb;
        value_t pa = js_to_primitive(js, a, 1);
        if (pa == V_EXCEPTION)
            goto failed;
        a = pa;
    }
    js_unroot(js, 2);
    if (is_string(a) && is_string(b))
        return str_compare(js, a, b) < 0;
    if (is_bigint(a) && is_string(b))
    {
        value_t n = bigint_parse(js, b, false);
        if (n == V_EXCEPTION)
            return -1;
        return is_undefined(n) ? 2 : bigint_compare(a, n) < 0;
    }
    if (is_string(a) && is_bigint(b))
    {
        value_t n = bigint_parse(js, a, false);
        if (n == V_EXCEPTION)
            return -1;
        return is_undefined(n) ? 2 : bigint_compare(n, b) < 0;
    }
    value_t na = js_to_numeric(js, a);
    if (na == V_EXCEPTION)
        return -1;
    value_t nb = js_to_numeric(js, b);
    if (nb == V_EXCEPTION)
        return -1;
    if (is_bigint(na) && is_bigint(nb))
        return bigint_compare(na, nb) < 0;
    if (is_bigint(na))
    {
        int c = bigint_compare_num(na, num_of(nb));
        return c == 2 ? 2 : c < 0;
    }
    if (is_bigint(nb))
    {
        int c = bigint_compare_num(nb, num_of(na));
        return c == 2 ? 2 : c > 0;
    }
    int c = num_compare(num_of(na), num_of(nb));
    return c == 2 ? 2 : c < 0;
failed:
    js_unroot(js, 2);
    return -1;
}

/* Names of classes, for messages and Object.prototype.toString */
const char *js_class_name(js_t *js, value_t v)
{
    (void)js;
    if (!is_object(v))
        return "Object";
    switch (class_of(object_of(v)))
    {
    case CLASS_ARRAY:
        return "Array";
    case CLASS_FUNCTION:
    case CLASS_NATIVE:
    case CLASS_BOUND:
        return "Function";
    case CLASS_ERROR:
        return "Error";
    case CLASS_BOOLEAN:
        return "Boolean";
    case CLASS_NUMBER:
        return "Number";
    case CLASS_STRING:
        return "String";
    case CLASS_DATE:
        return "Date";
    case CLASS_REGEXP:
        return "RegExp";
    case CLASS_ARGUMENTS:
        return "Arguments";
    default:
        return "Object";
    }
}

/* Messages */

/* A short text of a value for messages: strings as they are, objects by kind */
static void describe(js_t *js, builder_t *b, value_t v)
{
    if (is_string(v))
    {
        if (str_length(v) > 200)
        {
            string_t *s = str_flat(js, v);
            if (s)
                builder_units(b, s, 0, 200);
            builder_ascii(b, "...");
        }
        else
            builder_string(b, v);
        return;
    }
    if (is_symbol(v))
    {
        symbol_t *s = pointer_of(v);
        builder_ascii(b, "Symbol(");
        if (is_string(s->description))
            builder_string(b, s->description);
        builder_ascii(b, ")");
        return;
    }
    if (is_object(v))
    {
        object_t *o = object_of(v);
        if (o->flags & OBJECT_CALLABLE)
        {
            builder_ascii(b, "function");
            return;
        }
        if (class_of(o) == CLASS_ARRAY)
        {
            builder_ascii(b, "[object Array]");
            return;
        }
        builder_ascii(b, "#<");
        builder_ascii(b, js_class_name(js, v));
        builder_ascii(b, ">");
        return;
    }
    if (is_bigint(v))
    {
        value_t s = bigint_to_string(js, v, 10);
        if (s != V_EXCEPTION)
            builder_string(b, s);
        return;
    }
    /* Numbers, booleans, null and undefined */
    value_t s = js_to_string(js, v);
    if (s != V_EXCEPTION)
        builder_string(b, s);
}

value_t js_vformat(js_t *js, const char *format, va_list args)
{
    builder_t b;
    builder_init(js, &b);
    for (const char *f = format; *f; ++f)
    {
        if (*f != '%' || !f[1])
        {
            builder_unit(&b, (uint8_t)*f);
            continue;
        }
        ++f;
        switch (*f)
        {
        case 's':
        {
            const char *s = va_arg(args, const char *);
            /* UTF-8 */
            uint32_t n = cstring_length(s);
            for (uint32_t i = 0; i < n;)
                builder_code_point(&b, utf8_decode((const uint8_t *)s, n, &i));
            break;
        }
        case 'd':
        {
            int d = va_arg(args, int);
            char text[16];
            uint32_t n = 0;
            uint32_t u = d < 0 ? 0u - (uint32_t)d : (uint32_t)d;
            do
            {
                text[n++] = (char)('0' + u % 10);
                u /= 10;
            } while (u);
            if (d < 0)
                builder_unit(&b, '-');
            while (n)
                builder_unit(&b, (uint8_t)text[--n]);
            break;
        }
        case 'c':
            builder_code_point(&b, (uint32_t)va_arg(args, int));
            break;
        case 'v':
            describe(js, &b, va_arg(args, value_t));
            break;
        case 'k':
        {
            value_t k = va_arg(args, value_t);
            if (key_is_index(k))
            {
                value_t s = key_to_value(js, k);
                if (s != V_EXCEPTION)
                    builder_string(&b, s);
            }
            else
                describe(js, &b, k);
            break;
        }
        default:
            builder_unit(&b, (uint8_t)*f);
            break;
        }
    }
    return builder_finish(&b);
}

value_t js_format(js_t *js, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    value_t r = js_vformat(js, format, args);
    va_end(args);
    return r;
}

/* Errors */

value_t js_throw(js_t *js, value_t exception)
{
    js->exception = exception;
    js->throwing = true;
    return V_EXCEPTION;
}

value_t js_catch(js_t *js)
{
    value_t e = js->exception;
    js->exception = V_UNDEFINED;
    js->throwing = false;
    return e;
}

static const int error_protos[] = {PROTO_ERROR,           PROTO_EVAL_ERROR,     PROTO_RANGE_ERROR,
                                   PROTO_REFERENCE_ERROR, PROTO_SYNTAX_ERROR,   PROTO_TYPE_ERROR,
                                   PROTO_URI_ERROR,       PROTO_AGGREGATE_ERROR};

value_t js_make_error(js_t *js, error_kind_t kind, value_t message)
{
    object_t *o = object_new(js, js->protos[error_protos[kind]], CLASS_ERROR, sizeof(object_t));
    if (!o)
        return js_throw_memory(js);
    if (message != V_UNDEFINED)
        js_define(js, o, js->names[A_message], message, PROP_HIDDEN);
    error_capture_stack(js, o);
    return v_object(o);
}

value_t js_throw_error(js_t *js, error_kind_t kind, const char *format, ...)
{
    if (js->out_of_memory)
        return js_throw_memory(js);
    va_list args;
    va_start(args, format);
    value_t message = js_vformat(js, format, args);
    va_end(args);
    if (message == V_EXCEPTION)
        return js_throw_memory(js);
    value_t e = js_make_error(js, kind, message);
    if (e == V_EXCEPTION)
        return e;
    return js_throw(js, e);
}

/* Out of memory: a preallocated error, as nothing else may fit */
value_t js_throw_memory(js_t *js)
{
    js->out_of_memory = true;
    return js_throw(js, js->memory_error);
}

value_t arg(int argc, value_t *argv, int i)
{
    return i < argc ? argv[i] : V_UNDEFINED;
}
