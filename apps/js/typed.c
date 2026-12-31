#include "js/engine.h"

/* ArrayBuffer, SharedArrayBuffer, the typed arrays and DataView

   Buffers own a block of the heap; resizable ones grow it when they are resized. Typed
   arrays and views keep their buffer, an offset in bytes and a length, or follow the length
   of a resizable buffer. Elements are little-endian, as the machine is. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

enum
{
    TA_INT8,
    TA_UINT8,
    TA_UINT8C,
    TA_INT16,
    TA_UINT16,
    TA_INT32,
    TA_UINT32,
    TA_FLOAT32,
    TA_FLOAT64,
    TA_BIGINT64,
    TA_BIGUINT64,
    TA_COUNT
};

static const struct
{
    const char *name;
    uint8_t size;
} kinds[TA_COUNT] = {{"Int8Array", 1},     {"Uint8Array", 1},    {"Uint8ClampedArray", 1},
                     {"Int16Array", 2},    {"Uint16Array", 2},   {"Int32Array", 4},
                     {"Uint32Array", 4},   {"Float32Array", 4},  {"Float64Array", 8},
                     {"BigInt64Array", 8}, {"BigUint64Array", 8}};

#define BUFFER_DETACHED 1u
#define BUFFER_RESIZABLE 2u
#define BUFFER_SHARED 4u

typedef struct
{
    object_t object;
    uint8_t *data;
    uint32_t length;   /* in bytes */
    uint32_t capacity; /* of data */
    uint32_t max_length;
    uint8_t flags;
} buffer_t;

typedef struct
{
    object_t object;
    value_t buffer;
    uint32_t offset; /* in bytes */
    uint32_t length; /* elements, or bytes of a DataView; unused while tracking */
    uint8_t kind;
    bool tracking; /* follows the length of a resizable buffer */
} view_t;

static bool is_bigint_kind(int kind)
{
    return kind >= TA_BIGINT64;
}

static buffer_t *buffer_of(view_t *v)
{
    return (buffer_t *)object_of(v->buffer);
}

static bool is_buffer(value_t v)
{
    return is_object(v) && class_of(object_of(v)) == CLASS_ARRAYBUFFER;
}

static bool is_typed(value_t v)
{
    return is_object(v) && class_of(object_of(v)) == CLASS_TYPEDARRAY;
}

static void buffer_finalize(js_t *js, object_t *o)
{
    buffer_t *b = (buffer_t *)o;
    gc_block_free(js, b->data, b->capacity);
    b->data = 0;
}

static void view_mark(js_t *js, object_t *o)
{
    gc_mark_value(js, ((view_t *)o)->buffer);
}

static uint32_t buffer_length(buffer_t *b)
{
    return (b->flags & BUFFER_DETACHED) ? 0 : b->length;
}

/* The length of a typed array in elements; out of bounds sets *oob */
static uint32_t ta_length(view_t *t, bool *oob)
{
    buffer_t *b = buffer_of(t);
    *oob = false;
    if (b->flags & BUFFER_DETACHED)
    {
        *oob = true;
        return 0;
    }
    uint32_t size = kinds[t->kind].size;
    if (t->tracking)
    {
        if (t->offset > b->length)
        {
            *oob = true;
            return 0;
        }
        return (b->length - t->offset) / size;
    }
    if ((uint64_t)t->offset + (uint64_t)t->length * size > b->length)
    {
        *oob = true;
        return 0;
    }
    return t->length;
}

/* The length of a DataView in bytes */
static uint32_t view_length(view_t *v, bool *oob)
{
    buffer_t *b = buffer_of(v);
    *oob = false;
    if (b->flags & BUFFER_DETACHED)
    {
        *oob = true;
        return 0;
    }
    if (v->tracking)
    {
        if (v->offset > b->length)
        {
            *oob = true;
            return 0;
        }
        return b->length - v->offset;
    }
    if ((uint64_t)v->offset + v->length > b->length)
    {
        *oob = true;
        return 0;
    }
    return v->length;
}

const uint8_t *array_buffer_data(object_t *o, uint32_t *length)
{
    buffer_t *b = (buffer_t *)o;
    *length = b->length;
    return (b->flags & BUFFER_DETACHED) ? 0 : b->data ? b->data : (const uint8_t *)"";
}

int64_t typed_array_length(js_t *js, object_t *o)
{
    bool oob;
    uint32_t n = ta_length((view_t *)o, &oob);
    if (oob)
        return js_throw_error(js, ERR_TYPE,
                              "Cannot perform this on a detached or out-of-bounds typed array"),
               -1;
    return n;
}

bool typed_array_is_bigint(object_t *o)
{
    return is_bigint_kind(((view_t *)o)->kind);
}

/* ValidateTypedArray */
static view_t *validate(js_t *js, value_t self, uint32_t *length)
{
    if (!is_typed(self))
    {
        js_throw_error(js, ERR_TYPE, "this is not a typed array.");
        return 0;
    }
    view_t *t = (view_t *)object_of(self);
    bool oob;
    uint32_t n = ta_length(t, &oob);
    if (oob)
    {
        js_throw_error(js, ERR_TYPE,
                       "Cannot perform this on a detached or out-of-bounds typed array");
        return 0;
    }
    if (length)
        *length = n;
    return t;
}

/* Floats of 32 bits */

static uint32_t float32_bits(num_t x)
{
    x = num_fround(x);
    uint32_t sign = (uint32_t)(x >> 63) << 31;
    int32_t e = (int32_t)((x >> 52) & 0x7FF);
    uint64_t m = x & 0xFFFFFFFFFFFFFULL;
    if (e == 0x7FF)
        return sign | 0x7F800000u | (m ? 0x400000u : 0);
    if (e == 0 && m == 0)
        return sign;
    int32_t fe = e - 1023 + 127;
    if (fe >= 1)
        return sign | ((uint32_t)fe << 23) | (uint32_t)(m >> 29);
    /* A subnormal float: the value is M * 2^(e - 1075) = f * 2^-149 */
    uint64_t full = m | (1ULL << 52);
    int32_t shift = 926 - e;
    return sign | (uint32_t)(shift >= 64 ? 0 : full >> shift);
}

static num_t float32_value(uint32_t bits)
{
    uint64_t sign = (uint64_t)(bits >> 31) << 63;
    int32_t e = (int32_t)((bits >> 23) & 0xFF);
    uint64_t m = bits & 0x7FFFFF;
    if (e == 0xFF)
        return m ? NUM_NAN : (sign | NUM_INFINITY);
    if (e == 0)
    {
        if (!m)
            return sign;
        /* Normalize the subnormal */
        e = 1;
        while (!(m & 0x800000))
        {
            m <<= 1;
            --e;
        }
        m &= 0x7FFFFF;
    }
    return sign | ((uint64_t)(e - 127 + 1023) << 52) | (m << 29);
}

/* Elements */

static uint64_t load(const uint8_t *p, uint32_t size, bool little)
{
    uint64_t v = 0;
    for (uint32_t i = 0; i < size; ++i)
        v |= (uint64_t)p[little ? i : size - 1 - i] << (8 * i);
    return v;
}

static void store(uint8_t *p, uint32_t size, uint64_t v, bool little)
{
    for (uint32_t i = 0; i < size; ++i)
        p[little ? i : size - 1 - i] = (uint8_t)(v >> (8 * i));
}

static value_t raw_to_value(js_t *js, int kind, uint64_t raw)
{
    switch (kind)
    {
    case TA_INT8:
        return v_int((int8_t)raw);
    case TA_UINT8:
    case TA_UINT8C:
        return v_int((uint8_t)raw);
    case TA_INT16:
        return v_int((int16_t)raw);
    case TA_UINT16:
        return v_int((uint16_t)raw);
    case TA_INT32:
        return v_int((int32_t)raw);
    case TA_UINT32:
        return v_number(num_from_uint((uint32_t)raw));
    case TA_FLOAT32:
        return v_num(float32_value((uint32_t)raw));
    case TA_FLOAT64:
        return v_num(raw);
    case TA_BIGINT64:
        return bigint_from_int64(js, (int64_t)raw);
    default:
        return bigint_from_uint64(js, raw, false);
    }
}

/* ToUint8Clamp */
static uint32_t clamp(num_t x)
{
    if (num_is_nan(x) || !num_less(0, x))
        return 0;
    if (!num_less(x, num_from_int(255)))
        return 255;
    num_t f = num_floor(x);
    num_t half = num_add(f, num_div(NUM_ONE, num_from_int(2)));
    uint32_t n = (uint32_t)num_to_int32(f);
    if (num_less(half, x))
        return n + 1;
    if (num_less(x, half))
        return n;
    return (n & 1) ? n + 1 : n;
}

/* The bits of a value already converted to the type of the elements */
static uint64_t value_to_raw(int kind, value_t v)
{
    if (is_bigint_kind(kind))
        return bigint_to_uint64(v);
    num_t x = num_of(v);
    switch (kind)
    {
    case TA_UINT8C:
        return clamp(x);
    case TA_FLOAT32:
        return float32_bits(x);
    case TA_FLOAT64:
        return num_is_nan(x) ? NUM_NAN : x;
    default:
        return num_to_uint32(x);
    }
}

/* ToNumber or ToBigInt for the kind */
static int convert(js_t *js, int kind, value_t v, value_t *out)
{
    if (is_bigint_kind(kind))
    {
        *out = js_to_bigint(js, v);
        return *out == V_EXCEPTION ? -1 : 0;
    }
    num_t x;
    if (js_to_number(js, v, &x) < 0)
        return -1;
    *out = v_num(x);
    return 0;
}

static uint8_t *element_at(view_t *t, uint32_t index)
{
    return buffer_of(t)->data + t->offset + index * kinds[t->kind].size;
}

static value_t element_get(js_t *js, view_t *t, uint32_t index)
{
    return raw_to_value(js, t->kind, load(element_at(t, index), kinds[t->kind].size, true));
}

static void element_put(view_t *t, uint32_t index, value_t converted)
{
    store(element_at(t, index), kinds[t->kind].size, value_to_raw(t->kind, converted), true);
}

static bool valid_index(view_t *t, uint32_t index)
{
    bool oob;
    uint32_t n = ta_length(t, &oob);
    return !oob && index < n;
}

/* TypedArraySetElement: converts, then writes when the index is still valid */
static int set_element(js_t *js, value_t target, uint32_t index, value_t v)
{
    js_root(js, &target);
    value_t c;
    int r = convert(js, ((view_t *)object_of(target))->kind, v, &c);
    js_unroot(js, 1);
    if (r < 0)
        return -1;
    view_t *t = (view_t *)object_of(target);
    if (valid_index(t, index))
        element_put(t, index, c);
    return 0;
}

/* Numeric keys: 0 not one, 1 an index, 2 a canonical numeric string that is no index */
static int numeric_key(js_t *js, key_t key, uint32_t *index)
{
    if (key_is_index(key))
    {
        *index = key_index(key);
        return *index == 0xFFFFFFFFu ? 2 : 1;
    }
    if (!is_string(key))
        return 0;
    string_t *s = str_flat(js, key);
    if (!s || !s->length)
        return 0;
    uint16_t c = str_at(s, 0);
    if (!(c == '-' || (c >= '0' && c <= '9') || c == 'I' || c == 'N'))
        return 0;
    if (s->length == 2 && c == '-' && str_at(s, 1) == '0')
        return 2;
    num_t x = str_to_number(js, key);
    value_t back = str_from_number(js, v_num(x));
    if (back == V_EXCEPTION)
    {
        js_catch(js);
        return 0;
    }
    return str_equal(js, back, key) ? 2 : 0;
}

/* The exotic internal methods */

static int ta_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (!numeric)
        return ordinary_get_own(js, o, key, d);
    view_t *t = (view_t *)o;
    if (numeric == 2 || !valid_index(t, index))
        return 0;
    value_t v = element_get(js, t, index);
    if (v == V_EXCEPTION)
        return -1;
    d->value = v;
    d->get = d->set = V_NONE;
    d->writable = d->enumerable = d->configurable = 1;
    return 1;
}

static int ta_has(js_t *js, object_t *o, key_t key)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (numeric)
        return numeric == 1 && valid_index((view_t *)o, index);
    descriptor_t d;
    int own = ordinary_get_own(js, o, key, &d);
    if (own)
        return own;
    return o->proto ? obj_has_property(js, o->proto, key) : 0;
}

static int ta_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                         bool throw_on_fail)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (!numeric)
        return ordinary_define_own(js, o, key, d, throw_on_fail);
    view_t *t = (view_t *)o;
    bool ok = numeric == 1 && valid_index(t, index) && d->configurable != 0 && d->enumerable != 0 &&
              d->get == V_NONE && d->set == V_NONE && d->writable != 0;
    if (!ok)
    {
        if (throw_on_fail)
            js_throw_error(js, ERR_TYPE, "Cannot redefine property: %k", key);
        return throw_on_fail ? -1 : 0;
    }
    if (d->value != V_NONE && set_element(js, v_object(o), index, d->value) < 0)
        return -1;
    return 1;
}

static value_t ta_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (!numeric)
        return ordinary_get(js, o, key, receiver);
    view_t *t = (view_t *)o;
    if (numeric == 2 || !valid_index(t, index))
        return V_UNDEFINED;
    return element_get(js, t, index);
}

static int ta_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (numeric)
    {
        if (is_object(receiver) && object_of(receiver) == o)
        {
            if (numeric == 1)
                return set_element(js, receiver, index, v) < 0 ? -1 : 1;
            /* Not an index: converted and dropped */
            value_t c;
            return convert(js, ((view_t *)o)->kind, v, &c) < 0 ? -1 : 1;
        }
        if (numeric == 2 || !valid_index((view_t *)o, index))
            return 1;
    }
    return ordinary_set(js, o, key, v, receiver, strict);
}

static int ta_delete(js_t *js, object_t *o, key_t key, bool strict)
{
    uint32_t index;
    int numeric = numeric_key(js, key, &index);
    if (!numeric)
        return ordinary_delete(js, o, key, strict);
    if (numeric == 1 && valid_index((view_t *)o, index))
    {
        if (strict)
            return js_throw_error(js, ERR_TYPE,
                                  "Cannot delete property '%k' of [object TypedArray]", key),
                   -1;
        return 0;
    }
    return 1;
}

static value_t ta_own_keys(js_t *js, object_t *o)
{
    value_t rest = ordinary_own_keys(js, o);
    if (rest == V_EXCEPTION)
        return rest;
    js_root(js, &rest);
    bool oob;
    uint32_t n = ta_length((view_t *)o, &oob);
    value_t keys = array_new(js, 0);
    js_root(js, &keys);
    for (uint32_t i = 0; keys != V_EXCEPTION && i < n; ++i)
    {
        value_t s = key_to_value(js, key_from_index(i));
        if (s == V_EXCEPTION || !array_push(js, keys, s))
            keys = s == V_EXCEPTION ? s : js_throw_memory(js);
    }
    js_unroot(js, 1);
    for (uint32_t i = 0; keys != V_EXCEPTION && i < object_of(rest)->length; ++i)
        if (!array_push(js, keys, object_of(rest)->elements[i]))
            keys = js_throw_memory(js);
    js_unroot(js, 1);
    return keys;
}

static const exotic_t typed_exotic = {0,      0,      0,      0,         ta_get_own, ta_define_own,
                                      ta_has, ta_get, ta_set, ta_delete, ta_own_keys};

/* Buffers */

static value_t buffer_new(js_t *js, object_t *proto, uint64_t length, int64_t max_length,
                          bool shared)
{
    if (length > 0x7FFFFFF0u || (max_length >= 0 && (uint64_t)max_length > 0x7FFFFFF0u))
        return js_throw_error(js, ERR_RANGE, "Array buffer allocation failed");
    buffer_t *b = (buffer_t *)object_new(js, proto, CLASS_ARRAYBUFFER, sizeof(buffer_t));
    if (!b)
        return js_throw_memory(js);
    b->data = gc_block(js, (uint32_t)length);
    if (!b->data)
    {
        js->out_of_memory = false;
        return js_throw_error(js, ERR_RANGE, "Array buffer allocation failed");
    }
    memset(b->data, 0, (size_t)length);
    b->length = b->capacity = (uint32_t)length;
    if (!length)
        b->capacity = 1;
    if (max_length >= 0)
    {
        b->flags |= BUFFER_RESIZABLE;
        b->max_length = (uint32_t)max_length;
    }
    else
        b->max_length = (uint32_t)length;
    if (shared)
        b->flags |= BUFFER_SHARED;
    return v_object(&b->object);
}

value_t array_buffer_from(js_t *js, const uint8_t *data, uint32_t length)
{
    value_t v = buffer_new(js, js->protos[PROTO_ARRAYBUFFER], length, -1, false);
    if (v != V_EXCEPTION && length)
        memcpy(((buffer_t *)object_of(v))->data, data, length);
    return v;
}

static int buffer_resize(js_t *js, buffer_t *b, uint32_t length)
{
    if (length > b->capacity)
    {
        uint8_t *data = gc_block_resize(js, b->data, b->capacity, length);
        if (!data)
        {
            js->out_of_memory = false;
            return js_throw_error(js, ERR_RANGE, "Array buffer allocation failed"), -1;
        }
        b->data = data;
        b->capacity = length;
    }
    if (length > b->length)
        memset(b->data + b->length, 0, length - b->length);
    b->length = length;
    return 0;
}

/* new ArrayBuffer(length, { maxByteLength }) and SharedArrayBuffer: magic 1 for shared */
NATIVE(buffer_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor %s requires 'new'",
                              magic ? "SharedArrayBuffer" : "ArrayBuffer");
    uint64_t length;
    if (js_to_index(js, arg(argc, argv, 0), &length) < 0)
        return V_EXCEPTION;
    int64_t max = -1;
    value_t options = arg(argc, argv, 1);
    if (is_object(options))
    {
        value_t m = js_get(js, options, atom_new(js, "maxByteLength"));
        if (m == V_EXCEPTION)
            return m;
        if (!is_undefined(m))
        {
            uint64_t ml;
            if (js_to_index(js, m, &ml) < 0)
                return V_EXCEPTION;
            if (length > ml)
                return js_throw_error(js, ERR_RANGE, "Invalid array buffer max length");
            max = (int64_t)ml;
        }
    }
    object_t *proto =
        js_proto_from(js, js->new_target, magic ? PROTO_SHAREDARRAYBUFFER : PROTO_ARRAYBUFFER);
    if (!proto)
        return V_EXCEPTION;
    return buffer_new(js, proto, length, max, magic != 0);
}

static buffer_t *this_buffer(js_t *js, value_t self, bool shared, const char *method)
{
    if (is_buffer(self) && ((((buffer_t *)object_of(self))->flags & BUFFER_SHARED) != 0) == shared)
        return (buffer_t *)object_of(self);
    js_throw_error(js, ERR_TYPE, "Method %s.prototype.%s called on incompatible receiver %v",
                   shared ? "SharedArrayBuffer" : "ArrayBuffer", method, self);
    return 0;
}

/* byteLength 0, maxByteLength 1, resizable 2, detached 3; magic & 4 for shared */
NATIVE(buffer_getter)
{
    UNUSED;
    const char *const names[] = {"byteLength", "maxByteLength",
                                 magic & 4 ? "growable" : "resizable", "detached"};
    buffer_t *b = this_buffer(js, self, magic & 4, names[magic & 3]);
    if (!b)
        return V_EXCEPTION;
    switch (magic & 3)
    {
    case 0:
        return v_number(num_from_uint(buffer_length(b)));
    case 1:
        return v_number(num_from_uint((b->flags & BUFFER_DETACHED)    ? 0
                                      : (b->flags & BUFFER_RESIZABLE) ? b->max_length
                                                                      : b->length));
    case 2:
        return v_bool(b->flags & BUFFER_RESIZABLE);
    default:
        return v_bool(b->flags & BUFFER_DETACHED);
    }
}

NATIVE(buffer_is_view)
{
    UNUSED;
    (void)js;
    value_t v = arg(argc, argv, 0);
    return v_bool(is_object(v) && (class_of(object_of(v)) == CLASS_TYPEDARRAY ||
                                   class_of(object_of(v)) == CLASS_DATAVIEW));
}

NATIVE(buffer_slice)
{
    UNUSED;
    bool shared = magic != 0;
    buffer_t *b = this_buffer(js, self, shared, "slice");
    if (!b)
        return V_EXCEPTION;
    if (b->flags & BUFFER_DETACHED)
        return js_throw_error(
            js, ERR_TYPE, "Cannot perform ArrayBuffer.prototype.slice on a detached ArrayBuffer");
    int64_t length = b->length, first, final;
    js_root(js, &self);
    value_t result = V_EXCEPTION;
    if (js_relative(js, arg(argc, argv, 0), length, 0, &first) < 0 ||
        js_relative(js, arg(argc, argv, 1), length, length, &final) < 0)
        goto done;
    int64_t count = final > first ? final - first : 0;
    value_t fallback =
        shared ? js_get(js, v_object(js->protos[PROTO_SHAREDARRAYBUFFER]), js->names[A_constructor])
               : v_object(js->ctors[CTOR_ARRAYBUFFER]);
    value_t c = fallback == V_EXCEPTION ? fallback : species_constructor(js, self, fallback);
    if (c == V_EXCEPTION)
        goto done;
    value_t n = v_number(num_from_int64(count));
    value_t fresh = js_construct(js, c, 1, &n, c);
    if (fresh == V_EXCEPTION)
        goto done;
    if (!is_buffer(fresh) ||
        ((((buffer_t *)object_of(fresh))->flags & BUFFER_SHARED) != 0) != shared)
    {
        js_throw_error(js, ERR_TYPE, "The species constructor did not make an ArrayBuffer");
        goto done;
    }
    buffer_t *nb = (buffer_t *)object_of(fresh);
    if (nb->flags & BUFFER_DETACHED)
    {
        js_throw_error(js, ERR_TYPE, "The new ArrayBuffer is detached");
        goto done;
    }
    if (nb == (buffer_t *)object_of(self))
    {
        js_throw_error(js, ERR_TYPE, "ArrayBuffer subclass returned this from species constructor");
        goto done;
    }
    if (nb->length < count)
    {
        js_throw_error(js, ERR_TYPE, "The new ArrayBuffer is too small");
        goto done;
    }
    b = (buffer_t *)object_of(self);
    if (b->flags & BUFFER_DETACHED)
    {
        js_throw_error(js, ERR_TYPE,
                       "Cannot perform ArrayBuffer.prototype.slice on a detached ArrayBuffer");
        goto done;
    }
    if (first < b->length)
    {
        int64_t end = first + count < b->length ? first + count : b->length;
        memmove(nb->data, b->data + first, (size_t)(end - first));
    }
    result = fresh;
done:
    js_unroot(js, 1);
    return result;
}

/* resize 0 of ArrayBuffer, grow 1 of SharedArrayBuffer */
NATIVE(buffer_resize_native)
{
    UNUSED;
    buffer_t *b = this_buffer(js, self, magic != 0, magic ? "grow" : "resize");
    if (!b)
        return V_EXCEPTION;
    if (!(b->flags & BUFFER_RESIZABLE))
        return js_throw_error(js, ERR_TYPE, "Method called on a non-resizable buffer");
    uint64_t length;
    js_root(js, &self);
    int r = js_to_index(js, arg(argc, argv, 0), &length);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    b = (buffer_t *)object_of(self);
    if (b->flags & BUFFER_DETACHED)
        return js_throw_error(js, ERR_TYPE, "Cannot resize a detached ArrayBuffer");
    if (length > b->max_length || (magic && length < b->length))
        return js_throw_error(js, ERR_RANGE, "Invalid length parameter");
    return buffer_resize(js, b, (uint32_t)length) < 0 ? V_EXCEPTION : V_UNDEFINED;
}

/* transfer 0, transferToFixedLength 1 */
NATIVE(buffer_transfer)
{
    UNUSED;
    buffer_t *b = this_buffer(js, self, false, magic ? "transferToFixedLength" : "transfer");
    if (!b)
        return V_EXCEPTION;
    uint64_t length = b->length;
    value_t n = arg(argc, argv, 0);
    js_root(js, &self);
    int r = is_undefined(n) ? 0 : js_to_index(js, n, &length);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    b = (buffer_t *)object_of(self);
    if (b->flags & BUFFER_DETACHED)
        return js_throw_error(
            js, ERR_TYPE,
            "Cannot perform ArrayBuffer.prototype.transfer on a detached ArrayBuffer");
    bool keep_resizable = !magic && (b->flags & BUFFER_RESIZABLE);
    if (keep_resizable && length > b->max_length)
        return js_throw_error(js, ERR_RANGE, "Invalid length parameter");
    if (length > 0x7FFFFFF0u)
        return js_throw_error(js, ERR_RANGE, "Array buffer allocation failed");
    buffer_t *nb = (buffer_t *)object_new(js, js->protos[PROTO_ARRAYBUFFER], CLASS_ARRAYBUFFER,
                                          sizeof(buffer_t));
    if (!nb)
        return js_throw_memory(js);
    b = (buffer_t *)object_of(self);
    /* The block moves to the new buffer */
    nb->data = b->data;
    nb->capacity = b->capacity;
    nb->length = b->length;
    nb->max_length = keep_resizable ? b->max_length : (uint32_t)length;
    nb->flags = keep_resizable ? BUFFER_RESIZABLE : 0;
    b->data = 0;
    b->capacity = 0;
    b->length = 0;
    b->flags |= BUFFER_DETACHED;
    if (buffer_resize(js, nb, (uint32_t)length) < 0)
        return V_EXCEPTION;
    nb->length = (uint32_t)length;
    return v_object(&nb->object);
}

/* Typed arrays */

static value_t typed_alloc(js_t *js, object_t *proto, int kind, value_t buffer, uint32_t offset,
                           uint32_t length, bool tracking)
{
    js_root(js, &buffer);
    view_t *t = (view_t *)object_new(js, proto, CLASS_TYPEDARRAY, sizeof(view_t));
    js_unroot(js, 1);
    if (!t)
        return js_throw_memory(js);
    t->buffer = buffer;
    t->offset = offset;
    t->length = length;
    t->kind = (uint8_t)kind;
    t->tracking = tracking;
    return v_object(&t->object);
}

/* A typed array with a new buffer of length elements */
static value_t typed_new(js_t *js, object_t *proto, int kind, uint64_t length)
{
    uint64_t bytes = length * kinds[kind].size;
    if (length > 0x7FFFFFF0u || bytes > 0x7FFFFFF0u)
        return js_throw_error(js, ERR_RANGE, "Invalid typed array length: %v",
                              v_number(num_from_uint64(length)));
    value_t proto_value = v_object(proto);
    js_root(js, &proto_value);
    value_t buffer = buffer_new(js, js->protos[PROTO_ARRAYBUFFER], bytes, -1, false);
    js_unroot(js, 1);
    if (buffer == V_EXCEPTION)
        return buffer;
    return typed_alloc(js, proto, kind, buffer, 0, (uint32_t)length, false);
}

/* Fills a new typed array from a list of values */
static value_t from_list(js_t *js, object_t *proto, int kind, value_t list)
{
    js_root(js, &list);
    uint32_t n = object_of(list)->length;
    value_t t = typed_new(js, proto, kind, n);
    js_root(js, &t);
    for (uint32_t i = 0; t != V_EXCEPTION && i < n; ++i)
    {
        value_t v = js_get_index(js, list, i);
        if (v == V_EXCEPTION || set_element(js, t, i, v) < 0)
            t = V_EXCEPTION;
    }
    js_unroot(js, 2);
    return t;
}

NATIVE(typed_constructor)
{
    UNUSED;
    int kind = magic;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor %s requires 'new'", kinds[kind].name);
    value_t first = arg(argc, argv, 0);
    js_root(js, &first);
    value_t result = V_EXCEPTION;
    object_t *proto = js_proto_from(js, js->new_target, PROTO_INT8 + kind);
    if (!proto)
        goto done;
    value_t pv = v_object(proto);
    js_root(js, &pv);
    if (!is_object(first))
    {
        uint64_t length;
        if (js_to_index(js, first, &length) == 0)
            result = typed_new(js, proto, kind, length);
    }
    else if (is_typed(first))
    {
        uint32_t n;
        view_t *src = validate(js, first, &n);
        if (!src)
            goto done2;
        if (is_bigint_kind(src->kind) != is_bigint_kind(kind))
        {
            js_throw_error(js, ERR_TYPE, "Content type of the source does not match");
            goto done2;
        }
        result = typed_new(js, proto, kind, n);
        if (result == V_EXCEPTION)
            goto done2;
        src = (view_t *)object_of(first);
        view_t *t = (view_t *)object_of(result);
        if (src->kind == kind)
            memcpy(element_at(t, 0), element_at(src, 0), (size_t)n * kinds[kind].size);
        else
            for (uint32_t i = 0; i < n; ++i)
            {
                uint64_t raw = load(element_at(src, i), kinds[src->kind].size, true);
                value_t v = is_bigint_kind(kind) ? V_UNDEFINED : raw_to_value(js, src->kind, raw);
                if (is_bigint_kind(kind))
                {
                    /* Between BigInt64 and BigUint64 the bits stay */
                    store(element_at(t, i), 8, raw, true);
                    continue;
                }
                element_put(t, i, v);
            }
    }
    else if (is_buffer(first))
    {
        uint32_t size = kinds[kind].size;
        uint64_t offset, new_length = 0;
        if (js_to_index(js, arg(argc, argv, 1), &offset) < 0)
            goto done2;
        if (offset & (size - 1)) /* sizes are powers of two */
        {
            js_throw_error(js, ERR_RANGE, "start offset of %s should be a multiple of %d",
                           kinds[kind].name, size);
            goto done2;
        }
        value_t length_arg = arg(argc, argv, 2);
        if (!is_undefined(length_arg) && js_to_index(js, length_arg, &new_length) < 0)
            goto done2;
        buffer_t *b = (buffer_t *)object_of(first);
        if (b->flags & BUFFER_DETACHED)
        {
            js_throw_error(js, ERR_TYPE, "Cannot perform Construct on a detached ArrayBuffer");
            goto done2;
        }
        uint32_t buffer_bytes = b->length;
        if (is_undefined(length_arg) && (b->flags & BUFFER_RESIZABLE))
        {
            if (offset > buffer_bytes)
            {
                js_throw_error(js, ERR_RANGE, "Start offset %v is outside the bounds of the buffer",
                               v_number(num_from_uint64(offset)));
                goto done2;
            }
            result = typed_alloc(js, proto, kind, first, (uint32_t)offset, 0, true);
        }
        else
        {
            uint64_t bytes;
            if (is_undefined(length_arg))
            {
                if (buffer_bytes % size)
                {
                    js_throw_error(js, ERR_RANGE, "byte length of %s should be a multiple of %d",
                                   kinds[kind].name, size);
                    goto done2;
                }
                if (offset > buffer_bytes)
                {
                    js_throw_error(js, ERR_RANGE,
                                   "Start offset %v is outside the bounds of the buffer",
                                   v_number(num_from_uint64(offset)));
                    goto done2;
                }
                bytes = buffer_bytes - offset;
            }
            else
            {
                bytes = new_length * size;
                if (offset + bytes > buffer_bytes)
                {
                    js_throw_error(js, ERR_RANGE, "Invalid typed array length: %v",
                                   v_number(num_from_uint64(new_length)));
                    goto done2;
                }
            }
            result = typed_alloc(js, proto, kind, first, (uint32_t)offset, (uint32_t)bytes / size,
                                 false);
        }
    }
    else
    {
        value_t method = js_get_method(js, first, js->symbols[SYM_ITERATOR]);
        if (method == V_EXCEPTION)
            goto done2;
        value_t list;
        if (!is_undefined(method))
            list = iterable_to_array(js, first);
        else
        {
            uint32_t count;
            value_t *values;
            list = array_like_to_list(js, first, &count, &values);
        }
        if (list != V_EXCEPTION)
            result = from_list(js, proto, kind, list);
    }
done2:
    js_unroot(js, 1);
done:
    js_unroot(js, 1);
    return result;
}

NATIVE(typed_abstract)
{
    UNUSED;
    return js_throw_error(js, ERR_TYPE, "Abstract class TypedArray not directly constructable");
}

/* TypedArrayCreateFromConstructor with one length or a list of arguments */
static value_t create_from(js_t *js, value_t c, int argc, value_t *argv, int64_t at_least)
{
    value_t t = js_construct(js, c, argc, argv, c);
    if (t == V_EXCEPTION)
        return t;
    js_root(js, &t);
    uint32_t n;
    view_t *v = validate(js, t, &n);
    js_unroot(js, 1);
    if (!v)
        return V_EXCEPTION;
    if (at_least >= 0 && n < at_least)
        return js_throw_error(js, ERR_TYPE, "The typed array made by the constructor is too short");
    return t;
}

/* TypedArraySpeciesCreate */
static value_t species_create(js_t *js, value_t exemplar, int argc, value_t *argv, int64_t at_least)
{
    view_t *e = (view_t *)object_of(exemplar);
    int kind = e->kind;
    value_t c = species_constructor(js, exemplar, v_object(js->typed_ctors[kind]));
    if (c == V_EXCEPTION)
        return c;
    value_t t = create_from(js, c, argc, argv, at_least);
    if (t != V_EXCEPTION && is_bigint_kind(((view_t *)object_of(t))->kind) != is_bigint_kind(kind))
        return js_throw_error(js, ERR_TYPE, "Content type of the species does not match");
    return t;
}

static value_t create_same_type(js_t *js, view_t *exemplar, uint32_t length)
{
    return typed_new(js, js->protos[PROTO_INT8 + exemplar->kind], exemplar->kind, length);
}

NATIVE(typed_from)
{
    UNUSED;
    value_t c = self, source = arg(argc, argv, 0), mapper = arg(argc, argv, 1),
            that = arg(argc, argv, 2);
    if (!js_is_constructor(c))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", c);
    if (!is_undefined(mapper) && !js_is_callable(mapper))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", mapper);
    js_root(js, &c);
    js_root(js, &source);
    value_t list = V_UNDEFINED, target = V_UNDEFINED, result = V_EXCEPTION;
    js_root(js, &list);
    js_root(js, &target);
    value_t method = js_get_method(js, source, js->symbols[SYM_ITERATOR]);
    if (method == V_EXCEPTION)
        goto done;
    if (!is_undefined(method))
        list = iterable_to_array(js, source);
    else
    {
        list = js_to_object(js, source);
        if (list == V_EXCEPTION)
            goto done;
    }
    if (list == V_EXCEPTION)
        goto done;
    int64_t n = js_length_of(js, list);
    if (n < 0)
        goto done;
    value_t length = v_number(num_from_int64(n));
    target = create_from(js, c, 1, &length, n);
    if (target == V_EXCEPTION)
        goto done;
    for (int64_t k = 0; k < n; ++k)
    {
        value_t v = js_get_index(js, list, (uint32_t)k);
        if (v != V_EXCEPTION && !is_undefined(mapper))
        {
            value_t args[2] = {v, v_number(num_from_int64(k))};
            v = js_call(js, mapper, that, 2, args);
        }
        if (v == V_EXCEPTION || js_set_index(js, target, (uint32_t)k, v) < 0)
            goto done;
    }
    result = target;
done:
    js_unroot(js, 4);
    return result;
}

NATIVE(typed_of)
{
    UNUSED;
    if (!js_is_constructor(self))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", self);
    js_root(js, &self);
    value_t length = v_int(argc);
    value_t t = create_from(js, self, 1, &length, argc);
    js_root(js, &t);
    for (int k = 0; t != V_EXCEPTION && k < argc; ++k)
        if (js_set_index(js, t, (uint32_t)k, argv[k]) < 0)
            t = V_EXCEPTION;
    js_unroot(js, 2);
    return t;
}

/* buffer 0, byteLength 1, byteOffset 2, length 3 */
NATIVE(typed_getter)
{
    UNUSED;
    if (!is_typed(self))
        return js_throw_error(js, ERR_TYPE, "this is not a typed array.");
    view_t *t = (view_t *)object_of(self);
    bool oob;
    uint32_t n = ta_length(t, &oob);
    switch (magic)
    {
    case 0:
        return t->buffer;
    case 1:
        return v_number(num_from_uint(n * kinds[t->kind].size));
    case 2:
        return oob ? v_int(0) : v_number(num_from_uint(t->offset));
    default:
        return v_number(num_from_uint(n));
    }
}

NATIVE(typed_tag)
{
    UNUSED;
    if (!is_typed(self))
        return V_UNDEFINED;
    return str_ascii(js, kinds[((view_t *)object_of(self))->kind].name);
}

/* The methods of Array.prototype that work on typed arrays as they are: their data is the
   function of Array.prototype, called after the check */
NATIVE(typed_generic)
{
    UNUSED;
    if (!validate(js, self, 0))
        return V_EXCEPTION;
    return js_call(js, native_data(js), self, argc, argv);
}

NATIVE(typed_set)
{
    UNUSED;
    uint32_t target_length;
    if (!is_typed(self))
        return js_throw_error(js, ERR_TYPE, "this is not a typed array.");
    value_t source = arg(argc, argv, 0);
    js_root(js, &self);
    js_root(js, &source);
    value_t result = V_EXCEPTION;
    num_t offset_num;
    if (js_to_integer(js, arg(argc, argv, 1), &offset_num) < 0)
        goto done;
    if (num_less(offset_num, 0))
    {
        js_throw_error(js, ERR_RANGE, "offset is out of bounds");
        goto done;
    }
    view_t *t = validate(js, self, &target_length);
    if (!t)
        goto done;
    if (num_less(num_from_uint(target_length), offset_num))
    {
        js_throw_error(js, ERR_RANGE, "offset is out of bounds");
        goto done;
    }
    uint32_t offset = (uint32_t)num_to_int64(offset_num);
    if (is_typed(source))
    {
        uint32_t n;
        view_t *src = validate(js, source, &n);
        if (!src)
            goto done;
        if (is_bigint_kind(src->kind) != is_bigint_kind(t->kind))
        {
            js_throw_error(js, ERR_TYPE, "Content type of the source does not match");
            goto done;
        }
        if ((uint64_t)n + offset > target_length)
        {
            js_throw_error(js, ERR_RANGE, "offset is out of bounds");
            goto done;
        }
        if (src->kind == t->kind)
            memmove(element_at(t, offset), element_at(src, 0), (size_t)n * kinds[t->kind].size);
        else
        {
            /* Elements of another kind; a copy first when they share the buffer */
            uint32_t bytes = n * kinds[src->kind].size;
            uint8_t *copy = 0;
            const uint8_t *from = element_at(src, 0);
            if (src->buffer == t->buffer && bytes)
            {
                copy = gc_block(js, bytes);
                if (!copy)
                {
                    js_throw_memory(js);
                    goto done;
                }
                memcpy(copy, from, bytes);
                from = copy;
            }
            for (uint32_t i = 0; i < n; ++i)
            {
                uint64_t raw = load(from + i * kinds[src->kind].size, kinds[src->kind].size, true);
                if (is_bigint_kind(t->kind))
                    store(element_at(t, offset + i), 8, raw, true);
                else
                    element_put(t, offset + i, raw_to_value(js, src->kind, raw));
            }
            gc_block_free(js, copy, bytes);
        }
        result = V_UNDEFINED;
        goto done;
    }
    value_t src = js_to_object(js, source);
    if (src == V_EXCEPTION)
        goto done;
    source = src;
    int64_t n = js_length_of(js, source);
    if (n < 0)
        goto done;
    if (n + offset > target_length)
    {
        js_throw_error(js, ERR_RANGE, "offset is out of bounds");
        goto done;
    }
    for (int64_t k = 0; k < n; ++k)
    {
        value_t v = js_get_index(js, source, (uint32_t)k);
        if (v == V_EXCEPTION || set_element(js, self, offset + (uint32_t)k, v) < 0)
            goto done;
    }
    result = V_UNDEFINED;
done:
    js_unroot(js, 2);
    return result;
}

NATIVE(typed_slice)
{
    UNUSED;
    uint32_t length;
    if (!validate(js, self, &length))
        return V_EXCEPTION;
    js_root(js, &self);
    value_t result = V_EXCEPTION;
    int64_t start, end;
    if (js_relative(js, arg(argc, argv, 0), length, 0, &start) < 0 ||
        js_relative(js, arg(argc, argv, 1), length, length, &end) < 0)
        goto done;
    int64_t count = end > start ? end - start : 0;
    value_t n = v_number(num_from_int64(count));
    value_t a = species_create(js, self, 1, &n, count);
    if (a == V_EXCEPTION)
        goto done;
    js_root(js, &a);
    if (count > 0)
    {
        uint32_t now;
        view_t *t = validate(js, self, &now);
        if (!t)
        {
            js_unroot(js, 1);
            goto done;
        }
        if (end > now)
            end = now;
        view_t *target = (view_t *)object_of(a);
        if (target->kind == t->kind)
        {
            uint32_t size = kinds[t->kind].size;
            if (end > start)
                memmove(element_at(target, 0), element_at(t, (uint32_t)start),
                        (size_t)(end - start) * size);
        }
        else
            for (int64_t k = start, i = 0; k < end; ++k, ++i)
            {
                value_t v = element_get(js, (view_t *)object_of(self), (uint32_t)k);
                if (v == V_EXCEPTION || js_set_index(js, a, (uint32_t)i, v) < 0)
                {
                    js_unroot(js, 1);
                    goto done;
                }
            }
    }
    result = a;
    js_unroot(js, 1);
done:
    js_unroot(js, 1);
    return result;
}

NATIVE(typed_subarray)
{
    UNUSED;
    if (!is_typed(self))
        return js_throw_error(js, ERR_TYPE, "this is not a typed array.");
    view_t *t = (view_t *)object_of(self);
    bool oob;
    uint32_t length = ta_length(t, &oob);
    js_root(js, &self);
    value_t result = V_EXCEPTION;
    int64_t begin, end = length;
    value_t end_arg = arg(argc, argv, 1);
    if (js_relative(js, arg(argc, argv, 0), length, 0, &begin) < 0 ||
        (!is_undefined(end_arg) && js_relative(js, end_arg, length, length, &end) < 0))
        goto done;
    t = (view_t *)object_of(self);
    uint32_t size = kinds[t->kind].size;
    value_t args[3] = {t->buffer, v_number(num_from_int64(t->offset + begin * size)), V_UNDEFINED};
    int count = 2;
    if (!(t->tracking && is_undefined(end_arg)))
    {
        args[2] = v_number(num_from_int64(end > begin ? end - begin : 0));
        count = 3;
    }
    result = species_create(js, self, count, args, -1);
done:
    js_unroot(js, 1);
    return result;
}

/* map 0, filter 1 */
NATIVE(typed_map)
{
    UNUSED;
    uint32_t length;
    if (!validate(js, self, &length))
        return V_EXCEPTION;
    value_t callback = arg(argc, argv, 0), that = arg(argc, argv, 1);
    if (!js_is_callable(callback))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", callback);
    js_root(js, &self);
    value_t result = V_EXCEPTION, a = V_UNDEFINED;
    js_root(js, &a);
    if (magic == 0)
    {
        value_t n = v_number(num_from_uint(length));
        a = species_create(js, self, 1, &n, length);
        if (a == V_EXCEPTION)
            goto done;
    }
    else
    {
        a = array_new(js, 0);
        if (a == V_EXCEPTION)
            goto done;
    }
    for (uint32_t k = 0; k < length; ++k)
    {
        value_t v = js_get_index(js, self, k);
        if (v == V_EXCEPTION)
            goto done;
        js_root(js, &v);
        value_t args[3] = {v, v_number(num_from_uint(k)), self};
        value_t r = js_call(js, callback, that, 3, args);
        js_unroot(js, 1);
        if (r == V_EXCEPTION)
            goto done;
        if (magic == 0)
        {
            if (js_set_index(js, a, k, r) < 0)
                goto done;
        }
        else if (js_truthy(r) && !array_push(js, a, v))
        {
            js_throw_memory(js);
            goto done;
        }
    }
    if (magic == 1)
    {
        value_t kept = a;
        js_root(js, &kept);
        value_t n = v_number(num_from_uint(object_of(kept)->length));
        a = species_create(js, self, 1, &n, object_of(kept)->length);
        for (uint32_t i = 0; a != V_EXCEPTION && i < object_of(kept)->length; ++i)
            if (js_set_index(js, a, i, object_of(kept)->elements[i]) < 0)
                a = V_EXCEPTION;
        js_unroot(js, 1);
        if (a == V_EXCEPTION)
            goto done;
    }
    result = a;
done:
    js_unroot(js, 2);
    return result;
}

NATIVE(typed_fill)
{
    UNUSED;
    uint32_t length;
    view_t *t = validate(js, self, &length);
    if (!t)
        return V_EXCEPTION;
    js_root(js, &self);
    value_t v;
    value_t result = V_EXCEPTION;
    if (convert(js, t->kind, arg(argc, argv, 0), &v) < 0)
        goto done;
    js_root(js, &v);
    int64_t start, end;
    int r = js_relative(js, arg(argc, argv, 1), length, 0, &start);
    if (r == 0)
        r = js_relative(js, arg(argc, argv, 2), length, length, &end);
    js_unroot(js, 1);
    if (r < 0)
        goto done;
    t = validate(js, self, &length);
    if (!t)
        goto done;
    if (end > length)
        end = length;
    for (int64_t k = start; k < end; ++k)
        element_put(t, (uint32_t)k, v);
    result = self;
done:
    js_unroot(js, 1);
    return result;
}

/* Sorting: the default order of numbers, with -0 before +0 and NaN last */
static int default_compare(js_t *js, value_t a, value_t b)
{
    if (is_bigint(a))
        return bigint_compare(a, b);
    num_t x = num_of(a), y = num_of(b);
    if (num_is_nan(x))
        return num_is_nan(y) ? 0 : 1;
    if (num_is_nan(y))
        return -1;
    if (num_less(x, y))
        return -1;
    if (num_less(y, x))
        return 1;
    if (num_is_zero(x) && num_is_zero(y))
        return (int)num_is_negative(y) - (int)num_is_negative(x);
    (void)js;
    return 0;
}

/* -1 thrown, else the order */
static int compare(js_t *js, value_t comparator, value_t a, value_t b, int *order)
{
    if (is_undefined(comparator))
    {
        *order = default_compare(js, a, b);
        return 0;
    }
    value_t args[2] = {a, b};
    value_t r = js_call(js, comparator, V_UNDEFINED, 2, args);
    if (r == V_EXCEPTION)
        return -1;
    num_t x;
    if (js_to_number(js, r, &x) < 0)
        return -1;
    *order = num_is_nan(x) ? 0 : num_less(x, 0) ? -1 : num_less(0, x) ? 1 : 0;
    return 0;
}

/* Stable merge sort of the elements of an array */
static int sort_values(js_t *js, value_t list, value_t comparator)
{
    uint32_t n = object_of(list)->length;
    if (n < 2)
        return 0;
    value_t scratch = array_new(js, 0);
    if (scratch == V_EXCEPTION)
        return -1;
    js_root(js, &list);
    js_root(js, &scratch);
    int result = 0;
    for (uint32_t i = 0; i < n; ++i)
        if (!array_push(js, scratch, V_UNDEFINED))
        {
            result = (js_throw_memory(js), -1);
            break;
        }
    for (uint32_t width = 1; !result && width < n; width *= 2)
    {
        for (uint32_t lo = 0; lo < n; lo += 2 * width)
        {
            uint32_t mid = lo + width < n ? lo + width : n,
                     hi = lo + 2 * width < n ? lo + 2 * width : n;
            uint32_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi)
            {
                int order;
                value_t *a = object_of(list)->elements;
                if (compare(js, comparator, a[i], a[j], &order) < 0)
                {
                    result = -1;
                    break;
                }
                a = object_of(list)->elements;
                object_of(scratch)->elements[k++] = order > 0 ? a[j++] : a[i++];
            }
            if (result)
                break;
            value_t *a = object_of(list)->elements, *s = object_of(scratch)->elements;
            while (i < mid)
                s[k++] = a[i++];
            while (j < hi)
                s[k++] = a[j++];
            for (uint32_t m = lo; m < hi; ++m)
                a[m] = s[m];
        }
    }
    js_unroot(js, 2);
    return result;
}

static value_t values_of(js_t *js, view_t *t, uint32_t length)
{
    value_t list = array_new(js, 0);
    value_t tv = v_object(&t->object);
    js_root(js, &tv);
    js_root(js, &list);
    for (uint32_t i = 0; list != V_EXCEPTION && i < length; ++i)
    {
        value_t v = element_get(js, (view_t *)object_of(tv), i);
        if (v == V_EXCEPTION || !array_push(js, list, v))
            list = v == V_EXCEPTION ? v : js_throw_memory(js);
    }
    js_unroot(js, 2);
    return list;
}

/* sort 0, toSorted 1 */
NATIVE(typed_sort)
{
    UNUSED;
    value_t comparator = arg(argc, argv, 0);
    if (!is_undefined(comparator) && !js_is_callable(comparator))
        return js_throw_error(js, ERR_TYPE,
                              "The comparison function must be either a function or undefined");
    uint32_t length;
    view_t *t = validate(js, self, &length);
    if (!t)
        return V_EXCEPTION;
    js_root(js, &self);
    value_t result = V_EXCEPTION, target = self;
    js_root(js, &target);
    if (magic)
    {
        target = create_same_type(js, t, length);
        if (target == V_EXCEPTION)
            goto done;
    }
    value_t list = values_of(js, (view_t *)object_of(self), length);
    if (list == V_EXCEPTION)
        goto done;
    js_root(js, &list);
    if (sort_values(js, list, comparator) == 0)
    {
        view_t *out = (view_t *)object_of(target);
        bool oob;
        uint32_t now = ta_length(out, &oob);
        for (uint32_t i = 0; i < length && i < now; ++i)
            element_put(out, i, object_of(list)->elements[i]);
        result = target;
    }
    js_unroot(js, 1);
done:
    js_unroot(js, 2);
    return result;
}

NATIVE(typed_to_reversed)
{
    UNUSED;
    uint32_t length;
    view_t *t = validate(js, self, &length);
    if (!t)
        return V_EXCEPTION;
    js_root(js, &self);
    value_t a = create_same_type(js, t, length);
    if (a != V_EXCEPTION)
    {
        view_t *src = (view_t *)object_of(self), *out = (view_t *)object_of(a);
        uint32_t size = kinds[src->kind].size;
        for (uint32_t i = 0; i < length; ++i)
            memcpy(element_at(out, i), element_at(src, length - 1 - i), size);
    }
    js_unroot(js, 1);
    return a;
}

NATIVE(typed_with)
{
    UNUSED;
    uint32_t length;
    view_t *t = validate(js, self, &length);
    if (!t)
        return V_EXCEPTION;
    js_root(js, &self);
    value_t result = V_EXCEPTION, v = V_UNDEFINED;
    js_root(js, &v);
    num_t rel;
    if (js_to_integer(js, arg(argc, argv, 0), &rel) < 0)
        goto done;
    num_t actual = num_less(rel, 0) ? num_add(num_from_uint(length), rel) : rel;
    if (convert(js, t->kind, arg(argc, argv, 1), &v) < 0)
        goto done;
    t = (view_t *)object_of(self);
    bool oob;
    uint32_t now = ta_length(t, &oob);
    if (oob || num_less(actual, 0) || !num_less(actual, num_from_uint(now)))
    {
        js_throw_error(js, ERR_RANGE, "Invalid typed array index");
        goto done;
    }
    uint32_t index = (uint32_t)num_to_int64(actual);
    value_t a = create_same_type(js, t, length);
    if (a == V_EXCEPTION)
        goto done;
    view_t *src = (view_t *)object_of(self), *out = (view_t *)object_of(a);
    uint32_t size = kinds[src->kind].size;
    for (uint32_t i = 0; i < length; ++i)
    {
        if (i == index)
            element_put(out, i, v);
        else if (i < now)
            memcpy(element_at(out, i), element_at(src, i), size);
    }
    result = a;
done:
    js_unroot(js, 2);
    return result;
}

/* DataView */

NATIVE(view_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor DataView requires 'new'");
    value_t buffer = arg(argc, argv, 0);
    if (!is_buffer(buffer))
        return js_throw_error(js, ERR_TYPE,
                              "First argument to DataView constructor must be an ArrayBuffer");
    js_root(js, &buffer);
    value_t result = V_EXCEPTION;
    uint64_t offset, length = 0;
    if (js_to_index(js, arg(argc, argv, 1), &offset) < 0)
        goto done;
    buffer_t *b = (buffer_t *)object_of(buffer);
    if (b->flags & BUFFER_DETACHED)
    {
        js_throw_error(js, ERR_TYPE,
                       "Cannot perform DataView constructor on a detached ArrayBuffer");
        goto done;
    }
    if (offset > b->length)
    {
        js_throw_error(js, ERR_RANGE, "Start offset %v is outside the bounds of the buffer",
                       v_number(num_from_uint64(offset)));
        goto done;
    }
    value_t length_arg = arg(argc, argv, 2);
    bool tracking = is_undefined(length_arg) && (b->flags & BUFFER_RESIZABLE);
    if (is_undefined(length_arg))
        length = b->length - offset;
    else
    {
        if (js_to_index(js, length_arg, &length) < 0)
            goto done;
        if (offset + length > b->length)
        {
            js_throw_error(js, ERR_RANGE, "Invalid DataView length %v",
                           v_number(num_from_uint64(length)));
            goto done;
        }
    }
    object_t *proto = js_proto_from(js, js->new_target, PROTO_DATAVIEW);
    if (!proto)
        goto done;
    b = (buffer_t *)object_of(buffer);
    if ((b->flags & BUFFER_DETACHED) || offset > b->length ||
        (!is_undefined(length_arg) && offset + length > b->length))
    {
        js_throw_error(js, (b->flags & BUFFER_DETACHED) ? ERR_TYPE : ERR_RANGE,
                       "The buffer changed");
        goto done;
    }
    view_t *v = (view_t *)object_new(js, proto, CLASS_DATAVIEW, sizeof(view_t));
    if (!v)
    {
        js_throw_memory(js);
        goto done;
    }
    v->buffer = buffer;
    v->offset = (uint32_t)offset;
    v->length = (uint32_t)length;
    v->tracking = tracking;
    result = v_object(&v->object);
done:
    js_unroot(js, 1);
    return result;
}

static view_t *this_view(js_t *js, value_t self)
{
    if (is_object(self) && class_of(object_of(self)) == CLASS_DATAVIEW)
        return (view_t *)object_of(self);
    js_throw_error(js, ERR_TYPE, "Receiver is not a DataView");
    return 0;
}

/* buffer 0, byteLength 1, byteOffset 2 */
NATIVE(view_getter)
{
    UNUSED;
    view_t *v = this_view(js, self);
    if (!v)
        return V_EXCEPTION;
    if (magic == 0)
        return v->buffer;
    bool oob;
    uint32_t n = view_length(v, &oob);
    if (oob)
        return js_throw_error(js, ERR_TYPE,
                              "Cannot perform this on a detached or out-of-bounds DataView");
    return v_number(num_from_uint(magic == 1 ? n : v->offset));
}

/* get and set of each kind (magic), with magic & 16 for set */
NATIVE(view_access)
{
    UNUSED;
    view_t *v = this_view(js, self);
    if (!v)
        return V_EXCEPTION;
    int kind = magic & 15;
    bool set = (magic & 16) != 0;
    js_root(js, &self);
    value_t result = V_EXCEPTION, value = V_UNDEFINED;
    js_root(js, &value);
    uint64_t index;
    if (js_to_index(js, arg(argc, argv, 0), &index) < 0)
        goto done;
    if (set && convert(js, kind, arg(argc, argv, 1), &value) < 0)
        goto done;
    bool little = js_truthy(arg(argc, argv, set ? 2 : 1));
    v = (view_t *)object_of(self);
    bool oob;
    uint32_t n = view_length(v, &oob);
    if (oob)
    {
        js_throw_error(js, ERR_TYPE, "Cannot perform this on a detached or out-of-bounds DataView");
        goto done;
    }
    uint32_t size = kinds[kind].size;
    if (index + size > n)
    {
        js_throw_error(js, ERR_RANGE, "Offset is outside the bounds of the DataView");
        goto done;
    }
    uint8_t *p = buffer_of(v)->data + v->offset + (uint32_t)index;
    if (set)
    {
        store(p, size, value_to_raw(kind, value), little);
        result = V_UNDEFINED;
    }
    else
        result = raw_to_value(js, kind, load(p, size, little));
done:
    js_unroot(js, 2);
    return result;
}

void init_typed(js_t *js)
{
    class_ops[CLASS_ARRAYBUFFER].finalize = buffer_finalize;
    class_ops[CLASS_TYPEDARRAY].exotic = &typed_exotic;
    class_ops[CLASS_TYPEDARRAY].mark = view_mark;
    class_ops[CLASS_DATAVIEW].mark = view_mark;

    /* ArrayBuffer and SharedArrayBuffer */
    object_t *ab = js->protos[PROTO_ARRAYBUFFER];
    object_t *ab_ctor = make_constructor(js, "ArrayBuffer", buffer_constructor, 1, ab, 0);
    if (!ab_ctor)
        return;
    js->ctors[CTOR_ARRAYBUFFER] = ab_ctor;
    js_method(js, ab_ctor, "isView", buffer_is_view, 1, 0);
    js_method(js, ab_ctor, "get @@species", return_this, 0, 0);
    js_method(js, ab, "get byteLength", buffer_getter, 0, 0);
    js_method(js, ab, "get maxByteLength", buffer_getter, 0, 1);
    js_method(js, ab, "get resizable", buffer_getter, 0, 2);
    js_method(js, ab, "get detached", buffer_getter, 0, 3);
    js_method(js, ab, "slice", buffer_slice, 2, 0);
    js_method(js, ab, "resize", buffer_resize_native, 1, 0);
    js_method(js, ab, "transfer", buffer_transfer, 0, 0);
    js_method(js, ab, "transferToFixedLength", buffer_transfer, 0, 1);
    js_define_tag(js, ab, "ArrayBuffer");
    object_t *sab = js->protos[PROTO_SHAREDARRAYBUFFER];
    object_t *sab_ctor = make_constructor(js, "SharedArrayBuffer", buffer_constructor, 1, sab, 0);
    if (sab_ctor)
    {
        ((native_function_t *)sab_ctor)->magic = 1;
        js_method(js, sab_ctor, "get @@species", return_this, 0, 0);
    }
    js_method(js, sab, "get byteLength", buffer_getter, 0, 4);
    js_method(js, sab, "get maxByteLength", buffer_getter, 0, 5);
    js_method(js, sab, "get growable", buffer_getter, 0, 6);
    js_method(js, sab, "slice", buffer_slice, 2, 1);
    js_method(js, sab, "grow", buffer_resize_native, 1, 1);
    js_define_tag(js, sab, "SharedArrayBuffer");

    /* %TypedArray% */
    object_t *ta = js->protos[PROTO_TYPEDARRAY];
    object_t *ta_ctor = make_constructor(js, "TypedArray", typed_abstract, 0, ta, 0);
    if (!ta_ctor)
        return;
    js->ctors[CTOR_TYPEDARRAY] = ta_ctor;
    /* Not a global */
    obj_delete(js, js->global, atom_new(js, "TypedArray"), false);
    js_method(js, ta_ctor, "from", typed_from, 1, 0);
    js_method(js, ta_ctor, "of", typed_of, 0, 0);
    js_method(js, ta_ctor, "get @@species", return_this, 0, 0);
    js_method(js, ta, "get buffer", typed_getter, 0, 0);
    js_method(js, ta, "get byteLength", typed_getter, 0, 1);
    js_method(js, ta, "get byteOffset", typed_getter, 0, 2);
    js_method(js, ta, "get length", typed_getter, 0, 3);
    js_method(js, ta, "get @@toStringTag", typed_tag, 0, 0);
    js_method(js, ta, "set", typed_set, 1, 0);
    js_method(js, ta, "slice", typed_slice, 2, 0);
    js_method(js, ta, "subarray", typed_subarray, 2, 0);
    js_method(js, ta, "map", typed_map, 1, 0);
    js_method(js, ta, "filter", typed_map, 1, 1);
    js_method(js, ta, "fill", typed_fill, 1, 0);
    js_method(js, ta, "sort", typed_sort, 1, 0);
    js_method(js, ta, "toSorted", typed_sort, 1, 1);
    js_method(js, ta, "toReversed", typed_to_reversed, 0, 0);
    js_method(js, ta, "with", typed_with, 2, 0);
    static const struct
    {
        const char *name;
        int length;
    } generic[] = {{"at", 1},      {"copyWithin", 2},  {"entries", 0},        {"every", 1},
                   {"find", 1},    {"findIndex", 1},   {"findLast", 1},       {"findLastIndex", 1},
                   {"forEach", 1}, {"includes", 1},    {"indexOf", 1},        {"join", 1},
                   {"keys", 0},    {"lastIndexOf", 1}, {"reduce", 1},         {"reduceRight", 1},
                   {"reverse", 0}, {"some", 1},        {"toLocaleString", 0}, {"values", 0}};
    object_t *ap = js->protos[PROTO_ARRAY];
    for (uint32_t i = 0; i < sizeof(generic) / sizeof(generic[0]); ++i)
    {
        value_t key = atom_new(js, generic[i].name);
        entry_t *e = key == V_EXCEPTION ? 0 : prop_find(js, ap, key);
        if (!e)
            continue;
        value_t f = native_with_name(js, typed_generic, key, generic[i].length, 0);
        if (f == V_EXCEPTION)
            return;
        ((native_function_t *)object_of(f))->data = e->value;
        js_define(js, ta, key, f, PROP_HIDDEN);
    }
    js_define(js, ta, js->symbols[SYM_ITERATOR], js_get(js, v_object(ta), js->names[A_values]),
              PROP_HIDDEN);
    js_define(js, ta, js->names[A_toString], js_get(js, v_object(ap), js->names[A_toString]),
              PROP_HIDDEN);

    for (int k = 0; k < TA_COUNT; ++k)
    {
        object_t *proto = js->protos[PROTO_INT8 + k];
        object_t *ctor = make_constructor(js, kinds[k].name, typed_constructor, 3, proto, ta_ctor);
        if (!ctor)
            return;
        ((native_function_t *)ctor)->magic = (int16_t)k;
        js->typed_ctors[k] = ctor;
        js_define(js, ctor, js->names[A_BYTES_PER_ELEMENT], v_int(kinds[k].size), 0);
        js_define(js, proto, js->names[A_BYTES_PER_ELEMENT], v_int(kinds[k].size), 0);
    }

    /* DataView */
    object_t *dv = js->protos[PROTO_DATAVIEW];
    make_constructor(js, "DataView", view_constructor, 1, dv, 0);
    js_method(js, dv, "get buffer", view_getter, 0, 0);
    js_method(js, dv, "get byteLength", view_getter, 0, 1);
    js_method(js, dv, "get byteOffset", view_getter, 0, 2);
    static const char *const names[TA_COUNT] = {"Int8",    "Uint8",    "",         "Int16",
                                                "Uint16",  "Int32",    "Uint32",   "Float32",
                                                "Float64", "BigInt64", "BigUint64"};
    for (int k = 0; k < TA_COUNT; ++k)
    {
        if (k == TA_UINT8C)
            continue;
        char get[24] = "get", set[24] = "set";
        uint32_t n = 3;
        for (const char *p = names[k]; *p; ++p, ++n)
            get[n] = set[n] = *p;
        get[n] = set[n] = '\0';
        js_method(js, dv, get, view_access, 1, k);
        js_method(js, dv, set, view_access, 2, k | 16);
    }
    js_define_tag(js, dv, "DataView");
}
