#include "js/engine.h"

/* Array, its iterators and %IteratorPrototype% */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

key_t key_from_int64(js_t *js, int64_t i)
{
    if (i >= 0 && i < 0xFFFFFFFFll)
        return key_from_index((uint32_t)i);
    value_t s = str_from_number(js, v_number(num_from_int64(i)));
    if (s == V_EXCEPTION)
        return s;
    return atom_of(js, s);
}

static value_t get_at(js_t *js, value_t o, int64_t i)
{
    if (i >= 0 && i < 0xFFFFFFFFll)
        return js_get_index(js, o, (uint32_t)i);
    key_t k = key_from_int64(js, i);
    return k == V_EXCEPTION ? k : js_get(js, o, k);
}

static int has_at(js_t *js, value_t o, int64_t i)
{
    key_t k = key_from_int64(js, i);
    if (k == V_EXCEPTION)
        return -1;
    return obj_has_property(js, object_of(o), k);
}

static int set_at(js_t *js, value_t o, int64_t i, value_t v)
{
    key_t k = key_from_int64(js, i);
    if (k == V_EXCEPTION)
        return -1;
    return js_set(js, o, k, v, true) < 0 ? -1 : 0;
}

static int delete_at(js_t *js, value_t o, int64_t i)
{
    key_t k = key_from_int64(js, i);
    if (k == V_EXCEPTION)
        return -1;
    return obj_delete(js, object_of(o), k, true) < 0 ? -1 : 0;
}

static int create_at(js_t *js, value_t o, int64_t i, value_t v)
{
    key_t k = key_from_int64(js, i);
    if (k == V_EXCEPTION)
        return -1;
    int r = js_create_data(js, object_of(o), k, v);
    if (r < 0)
        return -1;
    if (!r)
        return js_throw_error(js, ERR_TYPE, "Cannot add property %k", k), -1;
    return 0;
}

static int set_length(js_t *js, value_t o, int64_t length)
{
    return js_set(js, o, js->names[A_length], v_number(num_from_int64(length)), true) < 0 ? -1 : 0;
}

/* ToObject of this and its length */
static int object_and_length(js_t *js, value_t self, value_t *o, int64_t *length)
{
    *o = js_to_object(js, self);
    if (*o == V_EXCEPTION)
        return -1;
    *length = js_length_of(js, *o);
    return *length < 0 ? -1 : 0;
}

/* A plain array whose elements are all there: loops may read them directly */
static bool plain(value_t o)
{
    return is_object(o) && array_dense(object_of(o));
}

bool array_iteration_plain(js_t *js, object_t *a)
{
    if (!array_dense(a) || a->proto != js->protos[PROTO_ARRAY] ||
        prop_find(js, a, js->symbols[SYM_ITERATOR]))
        return false;
    entry_t *e = prop_find(js, js->protos[PROTO_ARRAY], js->symbols[SYM_ITERATOR]);
    if (!e || e->value != js->array_proto_values)
        return false;
    entry_t *n = prop_find(js, js->protos[PROTO_ARRAY_ITERATOR], js->names[A_next]);
    return n && n->value == js->array_iterator_next;
}

bool array_append_plain(js_t *js, object_t *a)
{
    object_t *p = js->protos[PROTO_ARRAY], *o = js->protos[PROTO_OBJECT];
    return a->proto == p && !p->element_count && !(p->flags & OBJECT_SPARSE) && !o->element_count &&
           !(o->flags & OBJECT_SPARSE);
}

/* SpeciesConstructor */
value_t species_constructor(js_t *js, value_t o, value_t fallback)
{
    value_t c = js_get(js, o, js->names[A_constructor]);
    if (c == V_EXCEPTION || is_undefined(c))
        return c == V_EXCEPTION ? c : fallback;
    if (!is_object(c))
        return js_throw_error(js, ERR_TYPE, "object.constructor is not an object");
    value_t s = js_get(js, c, js->symbols[SYM_SPECIES]);
    if (s == V_EXCEPTION || is_nullish(s))
        return s == V_EXCEPTION ? s : fallback;
    if (!js_is_constructor(s))
        return js_throw_error(js, ERR_TYPE,
                              "object.constructor[Symbol.species] is not a constructor");
    return s;
}

/* ArraySpeciesCreate */
static value_t species_create(js_t *js, value_t original, int64_t length)
{
    bool array;
    if (!js_is_array(js, original, &array))
        return V_EXCEPTION;
    value_t c = V_UNDEFINED;
    if (array)
    {
        c = js_get(js, original, js->names[A_constructor]);
        if (c == V_EXCEPTION)
            return c;
        if (is_object(c))
        {
            c = js_get(js, c, js->symbols[SYM_SPECIES]);
            if (c == V_EXCEPTION)
                return c;
            if (c == V_NULL)
                c = V_UNDEFINED;
        }
    }
    if (is_undefined(c) || c == v_object(js->ctors[CTOR_ARRAY]))
    {
        if (length > 0xFFFFFFFFll)
            return js_throw_error(js, ERR_RANGE, "Invalid array length");
        return array_new(js, (uint32_t)length);
    }
    if (!js_is_constructor(c))
        return js_throw_error(js, ERR_TYPE,
                              "object.constructor[Symbol.species] is not a constructor");
    value_t n = v_number(num_from_int64(length));
    return js_construct(js, c, 1, &n, c);
}

static value_t require_callable(js_t *js, value_t f)
{
    if (!js_is_callable(f))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", f);
    return f;
}

/* Array */

NATIVE(array_constructor)
{
    UNUSED;
    value_t nt = is_undefined(js->new_target) ? v_object(js->ctors[CTOR_ARRAY]) : js->new_target;
    object_t *proto = js_proto_from(js, nt, PROTO_ARRAY);
    if (!proto)
        return V_EXCEPTION;
    value_t a;
    if (argc == 1 && is_number(argv[0]))
    {
        uint32_t length;
        js_to_uint32(js, argv[0], &length);
        if (!num_equal(num_from_uint(length), num_of(argv[0])))
            return js_throw_error(js, ERR_RANGE, "Invalid array length");
        a = array_new(js, length);
    }
    else if (argc == 1)
        a = array_from(js, argv, 1);
    else
        a = array_from(js, argv, (uint32_t)argc);
    if (a != V_EXCEPTION)
        object_of(a)->proto = proto;
    return a;
}

NATIVE(array_is_array)
{
    UNUSED;
    bool r;
    if (!js_is_array(js, arg(argc, argv, 0), &r))
        return V_EXCEPTION;
    return v_bool(r);
}

NATIVE(array_of)
{
    UNUSED;
    value_t a;
    if (js_is_constructor(self) && self != v_object(js->ctors[CTOR_ARRAY]))
    {
        value_t n = v_int(argc);
        a = js_construct(js, self, 1, &n, self);
    }
    else
        return array_from(js, argv, (uint32_t)argc);
    if (a == V_EXCEPTION)
        return a;
    js_root(js, &a);
    for (int i = 0; i < argc; ++i)
        if (create_at(js, a, i, argv[i]) < 0)
        {
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
    int r = set_length(js, a, argc);
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : a;
}

NATIVE(array_from_items)
{
    UNUSED;
    value_t items = arg(argc, argv, 0), map = arg(argc, argv, 1), this_arg = arg(argc, argv, 2);
    if (!is_undefined(map) && !js_is_callable(map))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", map);
    bool custom = js_is_constructor(self) && self != v_object(js->ctors[CTOR_ARRAY]);
    value_t using = js_get_method(js, items, js->symbols[SYM_ITERATOR]);
    if (using == V_EXCEPTION)
        return using;
    value_t a = V_UNDEFINED;
    js_root(js, &a);
    js_root(js, &items);
    if (!is_undefined(using))
    {
        a = custom ? js_construct(js, self, 0, 0, self) : array_new(js, 0);
        if (a == V_EXCEPTION)
            goto failed;
        iter_t it;
        js_root(js, &using);
        it.iterator = js_call(js, using, items, 0, 0);
        js_unroot(js, 1);
        if (it.iterator == V_EXCEPTION)
            goto failed;
        if (!is_object(it.iterator))
        {
            js_throw_error(js, ERR_TYPE, "Result of the Symbol.iterator method is not an object");
            goto failed;
        }
        js_root(js, &it.iterator);
        it.next = js_get(js, it.iterator, js->names[A_next]);
        it.done = false;
        js_root(js, &it.next);
        if (it.next == V_EXCEPTION)
        {
            js_unroot(js, 2);
            goto failed;
        }
        int64_t k = 0;
        for (;; ++k)
        {
            value_t v;
            int s = iter_step(js, &it, &v);
            if (s < 0)
            {
                js_unroot(js, 2);
                goto failed;
            }
            if (!s)
                break;
            if (!is_undefined(map))
            {
                value_t args[2] = {v, v_number(num_from_int64(k))};
                v = js_call(js, map, this_arg, 2, args);
                if (v == V_EXCEPTION)
                {
                    iter_close(js, &it, true);
                    js_unroot(js, 2);
                    goto failed;
                }
            }
            if ((custom || !array_push(js, a, v)) && (!custom || create_at(js, a, k, v) < 0))
            {
                if (!custom)
                    js_throw_memory(js);
                iter_close(js, &it, true);
                js_unroot(js, 2);
                goto failed;
            }
        }
        js_unroot(js, 2);
        if (custom && set_length(js, a, k) < 0)
            goto failed;
        js_unroot(js, 2);
        return a;
    }
    value_t o = js_to_object(js, items);
    if (o == V_EXCEPTION)
        goto failed;
    items = o;
    int64_t length = js_length_of(js, o);
    if (length < 0)
        goto failed;
    if (custom)
    {
        value_t n = v_number(num_from_int64(length));
        a = js_construct(js, self, 1, &n, self);
    }
    else
        a = length > 0xFFFFFFFFll ? js_throw_error(js, ERR_RANGE, "Invalid array length")
                                  : array_new(js, 0);
    if (a == V_EXCEPTION)
        goto failed;
    for (int64_t k = 0; k < length; ++k)
    {
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        if (!is_undefined(map))
        {
            value_t args[2] = {v, v_number(num_from_int64(k))};
            v = js_call(js, map, this_arg, 2, args);
            if (v == V_EXCEPTION)
                goto failed;
        }
        if (create_at(js, a, k, v) < 0)
            goto failed;
    }
    if (set_length(js, a, length) < 0)
        goto failed;
    js_unroot(js, 2);
    return a;
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

value_t return_this(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    UNUSED;
    (void)js;
    return self;
}

/* Array.prototype */

NATIVE(array_at)
{
    UNUSED;
    value_t o;
    int64_t length, k;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    num_t x;
    int r = js_to_integer(js, arg(argc, argv, 0), &x);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    if (!num_is_finite(x))
        return V_UNDEFINED;
    k = num_to_int64(x);
    if (k < 0)
        k += length;
    if (k < 0 || k >= length)
        return V_UNDEFINED;
    return get_at(js, o, k);
}

static int is_spreadable(js_t *js, value_t o)
{
    if (!is_object(o))
        return 0;
    value_t s = js_get(js, o, js->symbols[SYM_IS_CONCAT_SPREADABLE]);
    if (s == V_EXCEPTION)
        return -1;
    if (!is_undefined(s))
        return js_truthy(s);
    bool array;
    if (!js_is_array(js, o, &array))
        return -1;
    return array;
}

NATIVE(array_concat)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    value_t a = species_create(js, o, 0);
    js_root(js, &a);
    int64_t n = 0;
    if (a == V_EXCEPTION)
        goto failed;
    for (int i = -1; i < argc; ++i)
    {
        value_t e = i < 0 ? o : argv[i];
        int spread = is_spreadable(js, e);
        if (spread < 0)
            goto failed;
        if (spread)
        {
            int64_t length = js_length_of(js, e);
            if (length < 0)
                goto failed;
            if (n + length > 0x1FFFFFFFFFFFFFll)
            {
                js_throw_error(js, ERR_TYPE, "Invalid array length");
                goto failed;
            }
            if (plain(e) && plain(a) && object_of(a)->length == n)
            {
                object_t *src = object_of(e);
                for (uint32_t k = 0; k < src->length; ++k)
                    if (!array_push(js, a, src->elements[k]))
                    {
                        js_throw_memory(js);
                        goto failed;
                    }
                n += length;
                continue;
            }
            for (int64_t k = 0; k < length; ++k, ++n)
            {
                int has = has_at(js, e, k);
                if (has < 0)
                    goto failed;
                if (!has)
                    continue;
                value_t v = get_at(js, e, k);
                if (v == V_EXCEPTION || create_at(js, a, n, v) < 0)
                    goto failed;
            }
        }
        else
        {
            if (create_at(js, a, n++, e) < 0)
                goto failed;
        }
    }
    if (set_length(js, a, n) < 0)
        goto failed;
    js_unroot(js, 2);
    return a;
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

static int64_t clamp_relative(js_t *js, value_t v, int64_t length, int64_t fallback, bool *failed)
{
    int64_t r;
    if (js_relative(js, v, length, fallback, &r) < 0)
        *failed = true;
    return r;
}

NATIVE(array_copy_within)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    bool failed = false;
    int64_t to = clamp_relative(js, arg(argc, argv, 0), length, 0, &failed);
    int64_t from = failed ? 0 : clamp_relative(js, arg(argc, argv, 1), length, 0, &failed);
    int64_t end = failed ? 0 : clamp_relative(js, arg(argc, argv, 2), length, length, &failed);
    if (failed)
    {
        js_unroot(js, 1);
        return V_EXCEPTION;
    }
    int64_t count = end - from < length - to ? end - from : length - to;
    int64_t dir = 1;
    if (from < to && to < from + count)
    {
        dir = -1;
        from += count - 1;
        to += count - 1;
    }
    for (; count > 0; --count, from += dir, to += dir)
    {
        int has = has_at(js, o, from);
        if (has < 0)
            goto out;
        if (has)
        {
            value_t v = get_at(js, o, from);
            if (v == V_EXCEPTION || set_at(js, o, to, v) < 0)
                goto out;
        }
        else if (delete_at(js, o, to) < 0)
            goto out;
    }
    js_unroot(js, 1);
    return o;
out:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(array_fill)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    bool failed = false;
    int64_t k = clamp_relative(js, arg(argc, argv, 1), length, 0, &failed);
    int64_t end = failed ? 0 : clamp_relative(js, arg(argc, argv, 2), length, length, &failed);
    for (; !failed && k < end; ++k)
        if (set_at(js, o, k, arg(argc, argv, 0)) < 0)
            failed = true;
    js_unroot(js, 1);
    return failed ? V_EXCEPTION : o;
}

/* every, some, forEach, map, filter, find, findIndex, findLast, findLastIndex */
enum
{
    EACH_EVERY,
    EACH_SOME,
    EACH_FOR_EACH,
    EACH_MAP,
    EACH_FILTER,
    EACH_FIND,
    EACH_FIND_INDEX,
    EACH_FIND_LAST,
    EACH_FIND_LAST_INDEX
};

NATIVE(array_each)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    value_t f = require_callable(js, arg(argc, argv, 0));
    if (f == V_EXCEPTION)
        return f;
    value_t this_arg = arg(argc, argv, 1);
    value_t result = V_UNDEFINED;
    js_root(js, &o);
    js_root(js, &result);
    if (magic == EACH_MAP)
        result = species_create(js, o, length);
    else if (magic == EACH_FILTER)
        result = species_create(js, o, 0);
    if (result == V_EXCEPTION)
        goto failed;
    bool find = magic >= EACH_FIND;
    bool last = magic == EACH_FIND_LAST || magic == EACH_FIND_LAST_INDEX;
    int64_t kept = 0;
    for (int64_t i = 0; i < length; ++i)
    {
        int64_t k = last ? length - 1 - i : i;
        if (!find)
        {
            int has = has_at(js, o, k);
            if (has < 0)
                goto failed;
            if (!has)
                continue;
        }
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        js_root(js, &v);
        value_t args[3] = {v, v_number(num_from_int64(k)), o};
        value_t r = js_call(js, f, this_arg, 3, args);
        js_unroot(js, 1);
        if (r == V_EXCEPTION)
            goto failed;
        switch (magic)
        {
        case EACH_EVERY:
            if (!js_truthy(r))
            {
                js_unroot(js, 2);
                return V_FALSE;
            }
            break;
        case EACH_SOME:
            if (js_truthy(r))
            {
                js_unroot(js, 2);
                return V_TRUE;
            }
            break;
        case EACH_MAP:
            if (create_at(js, result, k, r) < 0)
                goto failed;
            break;
        case EACH_FILTER:
            if (js_truthy(r) && create_at(js, result, kept++, v) < 0)
                goto failed;
            break;
        case EACH_FIND:
        case EACH_FIND_LAST:
            if (js_truthy(r))
            {
                js_unroot(js, 2);
                return v;
            }
            break;
        case EACH_FIND_INDEX:
        case EACH_FIND_LAST_INDEX:
            if (js_truthy(r))
            {
                js_unroot(js, 2);
                return v_number(num_from_int64(k));
            }
            break;
        default:
            break;
        }
    }
    js_unroot(js, 2);
    switch (magic)
    {
    case EACH_EVERY:
        return V_TRUE;
    case EACH_SOME:
        return V_FALSE;
    case EACH_MAP:
    case EACH_FILTER:
        return result;
    case EACH_FIND_INDEX:
    case EACH_FIND_LAST_INDEX:
        return v_int(-1);
    default:
        return V_UNDEFINED;
    }
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

/* FlattenIntoArray */
static int64_t flatten(js_t *js, value_t target, value_t source, int64_t length, int64_t start,
                       num_t depth, value_t mapper, value_t this_arg)
{
    int64_t at = start;
    for (int64_t k = 0; k < length; ++k)
    {
        int has = has_at(js, source, k);
        if (has < 0)
            return -1;
        if (!has)
            continue;
        value_t e = get_at(js, source, k);
        if (e == V_EXCEPTION)
            return -1;
        if (!is_undefined(mapper))
        {
            value_t args[3] = {e, v_number(num_from_int64(k)), source};
            e = js_call(js, mapper, this_arg, 3, args);
            if (e == V_EXCEPTION)
                return -1;
        }
        bool array = false;
        if (num_less(0, depth) && !js_is_array(js, e, &array))
            return -1;
        if (array)
        {
            js_root(js, &e);
            int64_t n = js_length_of(js, e);
            int64_t r = n < 0 ? -1
                              : flatten(js, target, e, n, at, num_sub(depth, NUM_ONE), V_UNDEFINED,
                                        V_UNDEFINED);
            js_unroot(js, 1);
            if (r < 0)
                return -1;
            at = r;
        }
        else if (create_at(js, target, at++, e) < 0)
            return -1;
    }
    return at;
}

NATIVE(array_flat)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    num_t depth = NUM_ONE;
    value_t mapper = V_UNDEFINED, this_arg = V_UNDEFINED;
    if (magic)
    {
        mapper = require_callable(js, arg(argc, argv, 0));
        this_arg = arg(argc, argv, 1);
    }
    else if (!is_undefined(arg(argc, argv, 0)) && js_to_integer(js, argv[0], &depth) < 0)
        mapper = V_EXCEPTION;
    value_t a = mapper == V_EXCEPTION ? mapper : species_create(js, o, 0);
    js_root(js, &a);
    if (a != V_EXCEPTION && flatten(js, a, o, length, 0, depth, mapper, this_arg) < 0)
        a = V_EXCEPTION;
    js_unroot(js, 2);
    return a;
}

NATIVE(array_includes)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    /* magic 0 includes, 1 indexOf, 2 lastIndexOf */
    if (!length)
        return magic ? v_int(-1) : V_FALSE;
    js_root(js, &o);
    int64_t k;
    value_t target = arg(argc, argv, 0);
    if (magic == 2)
    {
        k = length - 1;
        if (argc > 1)
        {
            num_t x;
            if (js_to_integer(js, argv[1], &x) < 0)
            {
                js_unroot(js, 1);
                return V_EXCEPTION;
            }
            if (num_less(x, 0))
            {
                x = num_add(x, num_from_int64(length));
                k = num_less(x, 0) ? -1 : num_to_int64(x);
            }
            else if (num_less(x, num_from_int64(length - 1)))
                k = num_to_int64(x);
        }
        for (; k >= 0; --k)
        {
            int has = has_at(js, o, k);
            if (has < 0)
                goto failed;
            if (!has)
                continue;
            value_t v = get_at(js, o, k);
            if (v == V_EXCEPTION)
                goto failed;
            if (js_strict_equal(js, v, target))
            {
                js_unroot(js, 1);
                return v_number(num_from_int64(k));
            }
        }
        js_unroot(js, 1);
        return v_int(-1);
    }
    bool failed = false;
    k = clamp_relative(js, arg(argc, argv, 1), length, 0, &failed);
    if (failed)
        goto failed;
    if (plain(o))
    {
        object_t *a = object_of(o);
        for (; k < a->length; ++k)
        {
            value_t v = a->elements[k];
            if (magic ? js_strict_equal(js, v, target) : js_same_value_zero(js, v, target))
            {
                js_unroot(js, 1);
                return magic ? v_number(num_from_int64(k)) : V_TRUE;
            }
        }
        js_unroot(js, 1);
        return magic ? v_int(-1) : V_FALSE;
    }
    for (; k < length; ++k)
    {
        if (magic)
        {
            int has = has_at(js, o, k);
            if (has < 0)
                goto failed;
            if (!has)
                continue;
        }
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        if (magic ? js_strict_equal(js, v, target) : js_same_value_zero(js, v, target))
        {
            js_unroot(js, 1);
            return magic ? v_number(num_from_int64(k)) : V_TRUE;
        }
    }
    js_unroot(js, 1);
    return magic ? v_int(-1) : V_FALSE;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* join and toLocaleString (magic 1) */
NATIVE(array_join)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    value_t separator = magic ? str_ascii(js, ",") : arg(argc, argv, 0);
    separator = is_undefined(separator) ? str_ascii(js, ",") : js_to_string(js, separator);
    if (separator == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return separator;
    }
    js_root(js, &separator);
    /* Cycles: arrays already being joined give "" */
    object_t *seen = object_of(o);
    if (seen->flags & OBJECT_JOINING)
    {
        js_unroot(js, 2);
        return js->names[A_empty];
    }
    seen->flags |= OBJECT_JOINING;
    builder_t b;
    builder_init(js, &b);
    value_t result = V_UNDEFINED;
    for (int64_t k = 0; k < length; ++k)
    {
        if (k)
            builder_string(&b, separator);
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        if (is_nullish(v))
            continue;
        if (magic)
            v = js_invoke(js, v, atom_new(js, "toLocaleString"), 0, 0);
        if (v != V_EXCEPTION)
            v = js_to_string(js, v);
        if (v == V_EXCEPTION)
            goto failed;
        builder_string(&b, v);
        if (b.failed)
        {
            js_throw_error(js, ERR_RANGE, "Invalid string length");
            goto failed;
        }
    }
    result = builder_finish(&b);
    seen->flags &= (uint16_t)~OBJECT_JOINING;
    js_unroot(js, 2);
    return result;
failed:
    builder_free(&b);
    seen->flags &= (uint16_t)~OBJECT_JOINING;
    js_unroot(js, 2);
    return V_EXCEPTION;
}

NATIVE(array_to_string)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    value_t f = js_get(js, o, js->names[A_join]);
    js_unroot(js, 1);
    if (f == V_EXCEPTION)
        return f;
    if (!js_is_callable(f))
        return object_to_string(js, o);
    return js_call(js, f, o, 0, 0);
}

NATIVE(array_pop)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    /* Not plain(o), which looks at every element: loops pop and push. */
    if (is_object(o) && array_simple(object_of(o)) && length &&
        !(object_of(o)->flags & OBJECT_FROZEN_LENGTH) &&
        object_of(o)->elements[length - 1] != V_HOLE)
    {
        object_t *a = object_of(o);
        value_t v = a->elements[--a->element_count];
        a->length--;
        return v;
    }
    js_root(js, &o);
    value_t v = V_UNDEFINED;
    if (length)
    {
        v = get_at(js, o, length - 1);
        js_root(js, &v);
        if (v == V_EXCEPTION || delete_at(js, o, length - 1) < 0)
            v = V_EXCEPTION;
        js_unroot(js, 1);
        --length;
    }
    if (v != V_EXCEPTION && set_length(js, o, length) < 0)
        v = V_EXCEPTION;
    js_unroot(js, 1);
    return v;
}

NATIVE(array_proto_push)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    if (is_object(o) && array_simple(object_of(o)) &&
        !(object_of(o)->flags & OBJECT_FROZEN_LENGTH) &&
        (object_of(o)->flags & OBJECT_EXTENSIBLE) && array_append_plain(js, object_of(o)))
    {
        for (int i = 0; i < argc; ++i)
            if (!array_push(js, o, argv[i]))
                return js_throw_memory(js);
        return v_number(num_from_uint(object_of(o)->length));
    }
    if (length + argc > 0x1FFFFFFFFFFFFFll)
        return js_throw_error(js, ERR_TYPE,
                              "Pushing %d elements on an array-like of length %v is disallowed",
                              argc, v_number(num_from_int64(length)));
    js_root(js, &o);
    for (int i = 0; i < argc; ++i)
        if (set_at(js, o, length++, argv[i]) < 0)
        {
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
    int r = set_length(js, o, length);
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : v_number(num_from_int64(length));
}

/* reduce and reduceRight (magic 1) */
NATIVE(array_reduce)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    value_t f = require_callable(js, arg(argc, argv, 0));
    if (f == V_EXCEPTION)
        return f;
    js_root(js, &o);
    value_t acc = V_UNDEFINED;
    js_root(js, &acc);
    int64_t i = 0;
    if (argc > 1)
        acc = argv[1];
    else
    {
        bool found = false;
        for (; i < length && !found; ++i)
        {
            int64_t k = magic ? length - 1 - i : i;
            int has = has_at(js, o, k);
            if (has < 0)
                goto failed;
            if (has)
            {
                acc = get_at(js, o, k);
                if (acc == V_EXCEPTION)
                    goto failed;
                found = true;
            }
        }
        if (!found)
        {
            js_throw_error(js, ERR_TYPE, "Reduce of empty array with no initial value");
            goto failed;
        }
    }
    for (; i < length; ++i)
    {
        int64_t k = magic ? length - 1 - i : i;
        int has = has_at(js, o, k);
        if (has < 0)
            goto failed;
        if (!has)
            continue;
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        value_t args[4] = {acc, v, v_number(num_from_int64(k)), o};
        acc = js_call(js, f, V_UNDEFINED, 4, args);
        if (acc == V_EXCEPTION)
            goto failed;
    }
    js_unroot(js, 2);
    return acc;
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

NATIVE(array_reverse)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    if (plain(o))
    {
        object_t *a = object_of(o);
        for (uint32_t i = 0, j = a->length; i + 1 < j; ++i, --j)
        {
            value_t t = a->elements[i];
            a->elements[i] = a->elements[j - 1];
            a->elements[j - 1] = t;
        }
        return o;
    }
    js_root(js, &o);
    for (int64_t lower = 0; lower < length / 2; ++lower)
    {
        int64_t upper = length - 1 - lower;
        int hl = has_at(js, o, lower);
        value_t lv = hl > 0 ? get_at(js, o, lower) : V_UNDEFINED;
        if (hl < 0 || lv == V_EXCEPTION)
            goto failed;
        js_root(js, &lv);
        int hu = has_at(js, o, upper);
        value_t uv = hu > 0 ? get_at(js, o, upper) : V_UNDEFINED;
        int r = hu < 0 || uv == V_EXCEPTION ? -1 : 0;
        if (!r)
        {
            if (hu)
                r = set_at(js, o, lower, uv);
            else
                r = delete_at(js, o, lower);
        }
        if (!r)
        {
            if (hl)
                r = set_at(js, o, upper, lv);
            else
                r = delete_at(js, o, upper);
        }
        js_unroot(js, 1);
        if (r < 0)
            goto failed;
    }
    js_unroot(js, 1);
    return o;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(array_shift)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    if (!length)
        return set_length(js, o, 0) < 0 ? V_EXCEPTION : V_UNDEFINED;
    if (plain(o) && !(object_of(o)->flags & OBJECT_FROZEN_LENGTH))
    {
        object_t *a = object_of(o);
        value_t first = a->elements[0];
        memmove(a->elements, a->elements + 1, (a->element_count - 1) * sizeof(value_t));
        --a->element_count;
        --a->length;
        return first;
    }
    js_root(js, &o);
    value_t first = get_at(js, o, 0);
    js_root(js, &first);
    if (first == V_EXCEPTION)
        goto failed;
    for (int64_t k = 1; k < length; ++k)
    {
        int has = has_at(js, o, k);
        if (has < 0)
            goto failed;
        if (has)
        {
            value_t v = get_at(js, o, k);
            if (v == V_EXCEPTION || set_at(js, o, k - 1, v) < 0)
                goto failed;
        }
        else if (delete_at(js, o, k - 1) < 0)
            goto failed;
    }
    if (delete_at(js, o, length - 1) < 0 || set_length(js, o, length - 1) < 0)
        goto failed;
    js_unroot(js, 2);
    return first;
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

NATIVE(array_unshift)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    if (argc)
    {
        if (length + argc > 0x1FFFFFFFFFFFFFll)
        {
            js_unroot(js, 1);
            return js_throw_error(js, ERR_TYPE, "Invalid array length");
        }
        for (int64_t k = length; k > 0; --k)
        {
            int has = has_at(js, o, k - 1);
            if (has < 0)
                goto failed;
            if (has)
            {
                value_t v = get_at(js, o, k - 1);
                if (v == V_EXCEPTION || set_at(js, o, k - 1 + argc, v) < 0)
                    goto failed;
            }
            else if (delete_at(js, o, k - 1 + argc) < 0)
                goto failed;
        }
        for (int i = 0; i < argc; ++i)
            if (set_at(js, o, i, argv[i]) < 0)
                goto failed;
    }
    if (set_length(js, o, length + argc) < 0)
        goto failed;
    js_unroot(js, 1);
    return v_number(num_from_int64(length + argc));
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(array_slice)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    bool failed = false;
    int64_t k = clamp_relative(js, arg(argc, argv, 0), length, 0, &failed);
    int64_t end = failed ? 0 : clamp_relative(js, arg(argc, argv, 1), length, length, &failed);
    int64_t count = end > k ? end - k : 0;
    value_t a = failed ? V_EXCEPTION : species_create(js, o, count);
    js_root(js, &a);
    if (a == V_EXCEPTION)
        goto failed;
    if (plain(o) && plain(a) && !object_of(a)->length && object_of(o)->length == length)
    {
        for (int64_t i = 0; i < count; ++i)
            if (!array_push(js, a, object_of(o)->elements[k + i]))
            {
                js_throw_memory(js);
                goto failed;
            }
        js_unroot(js, 2);
        return a;
    }
    for (int64_t n = 0; k < end; ++k, ++n)
    {
        int has = has_at(js, o, k);
        if (has < 0)
            goto failed;
        if (!has)
            continue;
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION || create_at(js, a, n, v) < 0)
            goto failed;
    }
    if (set_length(js, a, count) < 0)
        goto failed;
    js_unroot(js, 2);
    return a;
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

/* Sorting: a merge sort of a list, stable as the standard wants */
static int sort_compare(js_t *js, value_t f, value_t a, value_t b, int *out)
{
    if (is_undefined(a) || is_undefined(b))
    {
        *out = is_undefined(a) ? (is_undefined(b) ? 0 : 1) : -1;
        return 0;
    }
    if (!is_undefined(f))
    {
        value_t args[2] = {a, b};
        value_t r = js_call(js, f, V_UNDEFINED, 2, args);
        if (r == V_EXCEPTION)
            return -1;
        num_t x;
        if (js_to_number(js, r, &x) < 0)
            return -1;
        *out = num_is_nan(x) || num_is_zero(x) ? 0 : num_is_negative(x) ? -1 : 1;
        return 0;
    }
    if (is_int(a) && is_int(b))
    {
        /* As strings: compare the digits */
        int32_t x = int_of(a), y = int_of(b);
        if ((x >= 0) == (y >= 0) && x >= 0 && x < 10 && y < 10)
        {
            *out = x < y ? -1 : x > y;
            return 0;
        }
    }
    value_t sa = js_to_string(js, a);
    if (sa == V_EXCEPTION)
        return -1;
    js_root(js, &sa);
    value_t sb = js_to_string(js, b);
    js_unroot(js, 1);
    if (sb == V_EXCEPTION)
        return -1;
    *out = str_compare(js, sa, sb);
    return 0;
}

/* Sorts list in place, with temp as room of the same size */
static int merge_sort(js_t *js, value_t f, value_t *list, value_t *temp, uint32_t n)
{
    for (uint32_t width = 1; width < n; width *= 2)
    {
        for (uint32_t start = 0; start < n; start += 2 * width)
        {
            uint32_t middle = start + width < n ? start + width : n;
            uint32_t end = start + 2 * width < n ? start + 2 * width : n;
            uint32_t i = start, j = middle, k = start;
            while (i < middle && j < end)
            {
                int c;
                if (sort_compare(js, f, list[j], list[i], &c) < 0)
                    return -1;
                temp[k++] = c < 0 ? list[j++] : list[i++];
            }
            while (i < middle)
                temp[k++] = list[i++];
            while (j < end)
                temp[k++] = list[j++];
        }
        for (uint32_t i = 0; i < n; ++i)
            list[i] = temp[i];
    }
    return 0;
}

/* The values of o without holes, sorted; an array */
static value_t sorted_list(js_t *js, value_t o, int64_t length, value_t f, bool skip_holes)
{
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    for (int64_t k = 0; k < length; ++k)
    {
        if (skip_holes)
        {
            int has = has_at(js, o, k);
            if (has < 0)
                goto failed;
            if (!has)
                continue;
        }
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION)
            goto failed;
        if (!array_push(js, list, v))
        {
            js_throw_memory(js);
            goto failed;
        }
    }
    {
        uint32_t n = object_of(list)->length;
        value_t temp = array_new(js, 0);
        if (temp == V_EXCEPTION)
            goto failed;
        js_root(js, &temp);
        for (uint32_t i = 0; i < n; ++i)
            if (!array_push(js, temp, V_UNDEFINED))
            {
                js_unroot(js, 1);
                js_throw_memory(js);
                goto failed;
            }
        /* Comparators may change the arrays; the lists are ours */
        object_t *l = object_of(list);
        int r = merge_sort(js, f, l->elements, object_of(temp)->elements, n);
        js_unroot(js, 1);
        if (r < 0)
            goto failed;
    }
    js_unroot(js, 1);
    return list;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(array_sort)
{
    UNUSED;
    value_t f = arg(argc, argv, 0);
    if (!is_undefined(f) && !js_is_callable(f))
        return js_throw_error(js, ERR_TYPE,
                              "The comparison function must be either a function or undefined");
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    value_t list = sorted_list(js, o, length, f, !magic);
    js_root(js, &list);
    value_t result = o;
    if (list == V_EXCEPTION)
        result = V_EXCEPTION;
    else if (magic)
        result = list; /* toSorted */
    else
    {
        object_t *l = object_of(list);
        int64_t k = 0;
        for (; k < l->length; ++k)
            if (set_at(js, o, k, l->elements[k]) < 0)
            {
                result = V_EXCEPTION;
                break;
            }
        for (; result != V_EXCEPTION && k < length; ++k)
            if (delete_at(js, o, k) < 0)
                result = V_EXCEPTION;
    }
    js_unroot(js, 2);
    return result;
}

NATIVE(array_splice)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    bool failed = false;
    int64_t start = clamp_relative(js, arg(argc, argv, 0), length, 0, &failed);
    int64_t remove;
    int insert = argc > 2 ? argc - 2 : 0;
    if (!argc)
        remove = 0;
    else if (argc == 1)
        remove = length - start;
    else
    {
        num_t x;
        if (!failed && js_to_integer(js, argv[1], &x) < 0)
            failed = true;
        remove = failed || num_less(x, 0)                      ? 0
                 : num_less(x, num_from_int64(length - start)) ? num_to_int64(x)
                                                               : length - start;
    }
    if (failed)
        goto failed;
    if (length + insert - remove > 0x1FFFFFFFFFFFFFll)
    {
        js_throw_error(js, ERR_TYPE, "Invalid array length");
        goto failed;
    }
    value_t removed = species_create(js, o, remove);
    js_root(js, &removed);
    if (removed == V_EXCEPTION)
        goto failed2;
    for (int64_t k = 0; k < remove; ++k)
    {
        int has = has_at(js, o, start + k);
        if (has < 0)
            goto failed2;
        if (has)
        {
            value_t v = get_at(js, o, start + k);
            if (v == V_EXCEPTION || create_at(js, removed, k, v) < 0)
                goto failed2;
        }
    }
    if (set_length(js, removed, remove) < 0)
        goto failed2;
    if (insert < remove)
    {
        for (int64_t k = start; k < length - remove; ++k)
        {
            int has = has_at(js, o, k + remove);
            if (has < 0)
                goto failed2;
            if (has)
            {
                value_t v = get_at(js, o, k + remove);
                if (v == V_EXCEPTION || set_at(js, o, k + insert, v) < 0)
                    goto failed2;
            }
            else if (delete_at(js, o, k + insert) < 0)
                goto failed2;
        }
        for (int64_t k = length; k > length - remove + insert; --k)
            if (delete_at(js, o, k - 1) < 0)
                goto failed2;
    }
    else if (insert > remove)
    {
        for (int64_t k = length - remove; k > start; --k)
        {
            int has = has_at(js, o, k + remove - 1);
            if (has < 0)
                goto failed2;
            if (has)
            {
                value_t v = get_at(js, o, k + remove - 1);
                if (v == V_EXCEPTION || set_at(js, o, k + insert - 1, v) < 0)
                    goto failed2;
            }
            else if (delete_at(js, o, k + insert - 1) < 0)
                goto failed2;
        }
    }
    for (int i = 0; i < insert; ++i)
        if (set_at(js, o, start + i, argv[i + 2]) < 0)
            goto failed2;
    if (set_length(js, o, length - remove + insert) < 0)
        goto failed2;
    js_unroot(js, 2);
    return removed;
failed2:
    js_unroot(js, 1);
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* toReversed, toSpliced, with */
NATIVE(array_to_reversed)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    if (length > 0xFFFFFFFFll)
        return js_throw_error(js, ERR_RANGE, "Invalid array length");
    js_root(js, &o);
    value_t a = array_new(js, 0);
    js_root(js, &a);
    for (int64_t k = 0; a != V_EXCEPTION && k < length; ++k)
    {
        value_t v = get_at(js, o, length - 1 - k);
        if (v == V_EXCEPTION || !array_push(js, a, v))
            a = v == V_EXCEPTION ? v : js_throw_memory(js);
    }
    js_unroot(js, 2);
    return a;
}

NATIVE(array_with)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    num_t x;
    if (js_to_integer(js, arg(argc, argv, 0), &x) < 0)
    {
        js_unroot(js, 1);
        return V_EXCEPTION;
    }
    if (num_less(x, 0))
        x = num_add(x, num_from_int64(length));
    if (num_less(x, 0) || !num_less(x, num_from_int64(length)))
    {
        js_unroot(js, 1);
        return js_throw_error(js, ERR_RANGE, "Invalid index : %v", v_number(x));
    }
    int64_t index = num_to_int64(x);
    if (length > 0xFFFFFFFFll)
    {
        js_unroot(js, 1);
        return js_throw_error(js, ERR_RANGE, "Invalid array length");
    }
    value_t a = array_new(js, 0);
    js_root(js, &a);
    for (int64_t k = 0; a != V_EXCEPTION && k < length; ++k)
    {
        value_t v = k == index ? arg(argc, argv, 1) : get_at(js, o, k);
        if (v == V_EXCEPTION || !array_push(js, a, v))
            a = v == V_EXCEPTION ? v : js_throw_memory(js);
    }
    js_unroot(js, 2);
    return a;
}

NATIVE(array_to_spliced)
{
    UNUSED;
    value_t o;
    int64_t length;
    if (object_and_length(js, self, &o, &length) < 0)
        return V_EXCEPTION;
    js_root(js, &o);
    bool failed = false;
    int64_t start = clamp_relative(js, arg(argc, argv, 0), length, 0, &failed);
    int64_t skip;
    int insert = argc > 2 ? argc - 2 : 0;
    if (!argc)
        skip = 0;
    else if (argc == 1)
        skip = length - start;
    else
    {
        num_t x;
        if (!failed && js_to_integer(js, argv[1], &x) < 0)
            failed = true;
        skip = failed || num_less(x, 0)                      ? 0
               : num_less(x, num_from_int64(length - start)) ? num_to_int64(x)
                                                             : length - start;
    }
    int64_t total = length + insert - skip;
    if (!failed && total > 0x1FFFFFFFFFFFFFll)
        failed = js_throw_error(js, ERR_TYPE, "Invalid array length") == V_EXCEPTION;
    if (!failed && total > 0xFFFFFFFFll)
        failed = js_throw_error(js, ERR_RANGE, "Invalid array length") == V_EXCEPTION;
    value_t a = failed ? V_EXCEPTION : array_new(js, 0);
    js_root(js, &a);
    for (int64_t k = 0; a != V_EXCEPTION && k < start; ++k)
    {
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION || !array_push(js, a, v))
            a = v == V_EXCEPTION ? v : js_throw_memory(js);
    }
    for (int i = 0; a != V_EXCEPTION && i < insert; ++i)
        if (!array_push(js, a, argv[i + 2]))
            a = js_throw_memory(js);
    for (int64_t k = start + skip; a != V_EXCEPTION && k < length; ++k)
    {
        value_t v = get_at(js, o, k);
        if (v == V_EXCEPTION || !array_push(js, a, v))
            a = v == V_EXCEPTION ? v : js_throw_memory(js);
    }
    js_unroot(js, 2);
    return a;
}

/* Iterators */

static void iterator_mark(js_t *js, object_t *o)
{
    builtin_iterator_t *it = (builtin_iterator_t *)o;
    gc_mark_value(js, it->target);
    gc_mark_value(js, it->extra);
}

value_t builtin_iterator_new(js_t *js, int proto, value_t target, int kind)
{
    builtin_iterator_t *it = (builtin_iterator_t *)object_new(js, js->protos[proto], CLASS_ITERATOR,
                                                              sizeof(builtin_iterator_t));
    if (!it)
        return js_throw_memory(js);
    it->target = target;
    it->extra = V_UNDEFINED;
    it->kind = (uint8_t)kind;
    return v_object(&it->object);
}

/* keys, values, entries: magic is the kind */
NATIVE(array_iterate)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    return builtin_iterator_new(js, PROTO_ARRAY_ITERATOR, o, magic);
}

static bool is_typed_array(value_t v)
{
    return is_object(v) && class_of(object_of(v)) == CLASS_TYPEDARRAY;
}

NATIVE(array_iterator_next)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ITERATOR ||
        object_of(self)->proto == 0)
        return js_throw_error(js, ERR_TYPE, "next method called on incompatible %v", self);
    builtin_iterator_t *it = (builtin_iterator_t *)object_of(self);
    value_t target = it->target;
    if (is_undefined(target))
        return iter_result(js, V_UNDEFINED, true);
    int64_t length;
    if (is_typed_array(target))
        length = typed_array_length(js, object_of(target));
    else
        length = js_length_of(js, target);
    if (length < 0)
        return V_EXCEPTION;
    if (it->index >= length)
    {
        it->target = V_UNDEFINED;
        return iter_result(js, V_UNDEFINED, true);
    }
    uint32_t index = it->index++;
    if (it->kind == ITER_KEYS)
        return iter_result(js, v_number(num_from_uint(index)), false);
    value_t v = js_get_index(js, target, index);
    if (v == V_EXCEPTION)
        return v;
    if (it->kind == ITER_ENTRIES)
    {
        value_t pair[2] = {v_number(num_from_uint(index)), v};
        v = array_from(js, pair, 2);
        if (v == V_EXCEPTION)
            return v;
    }
    return iter_result(js, v, false);
}

NATIVE(iterator_self)
{
    UNUSED;
    (void)js;
    return self;
}

void init_array(js_t *js)
{
    class_ops[CLASS_ITERATOR].mark = iterator_mark;
    object_t *proto = js->protos[PROTO_ARRAY];
    object_t *ctor = make_constructor(js, "Array", array_constructor, 1, proto, 0);
    js->ctors[CTOR_ARRAY] = ctor;
    js_method(js, ctor, "from", array_from_items, 1, 0);
    js_method(js, ctor, "isArray", array_is_array, 1, 0);
    js_method(js, ctor, "of", array_of, 0, 0);
    js_method(js, ctor, "get @@species", return_this, 0, 0);

    js_method(js, proto, "at", array_at, 1, 0);
    js_method(js, proto, "concat", array_concat, 1, 0);
    js_method(js, proto, "copyWithin", array_copy_within, 2, 0);
    js_method(js, proto, "entries", array_iterate, 0, ITER_ENTRIES);
    js_method(js, proto, "every", array_each, 1, EACH_EVERY);
    js_method(js, proto, "fill", array_fill, 1, 0);
    js_method(js, proto, "filter", array_each, 1, EACH_FILTER);
    js_method(js, proto, "find", array_each, 1, EACH_FIND);
    js_method(js, proto, "findIndex", array_each, 1, EACH_FIND_INDEX);
    js_method(js, proto, "findLast", array_each, 1, EACH_FIND_LAST);
    js_method(js, proto, "findLastIndex", array_each, 1, EACH_FIND_LAST_INDEX);
    js_method(js, proto, "flat", array_flat, 0, 0);
    js_method(js, proto, "flatMap", array_flat, 1, 1);
    js_method(js, proto, "forEach", array_each, 1, EACH_FOR_EACH);
    js_method(js, proto, "includes", array_includes, 1, 0);
    js_method(js, proto, "indexOf", array_includes, 1, 1);
    js_method(js, proto, "join", array_join, 1, 0);
    js_method(js, proto, "keys", array_iterate, 0, ITER_KEYS);
    js_method(js, proto, "lastIndexOf", array_includes, 1, 2);
    js_method(js, proto, "map", array_each, 1, EACH_MAP);
    js_method(js, proto, "pop", array_pop, 0, 0);
    js_method(js, proto, "push", array_proto_push, 1, 0);
    js_method(js, proto, "reduce", array_reduce, 1, 0);
    js_method(js, proto, "reduceRight", array_reduce, 1, 1);
    js_method(js, proto, "reverse", array_reverse, 0, 0);
    js_method(js, proto, "shift", array_shift, 0, 0);
    js_method(js, proto, "slice", array_slice, 2, 0);
    js_method(js, proto, "some", array_each, 1, EACH_SOME);
    js_method(js, proto, "sort", array_sort, 1, 0);
    js_method(js, proto, "splice", array_splice, 2, 0);
    js_method(js, proto, "toLocaleString", array_join, 0, 1);
    js_method(js, proto, "toReversed", array_to_reversed, 0, 0);
    js_method(js, proto, "toSorted", array_sort, 1, 1);
    js_method(js, proto, "toSpliced", array_to_spliced, 2, 0);
    js_method(js, proto, "toString", array_to_string, 0, 0);
    js_method(js, proto, "unshift", array_unshift, 1, 0);
    js_method(js, proto, "values", array_iterate, 0, ITER_VALUES);
    js_method(js, proto, "with", array_with, 2, 0);
    js->array_proto_values = js_get(js, v_object(proto), js->names[A_values]);
    js_define(js, proto, js->symbols[SYM_ITERATOR], js->array_proto_values, PROP_HIDDEN);
    object_t *unscopables = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
    if (unscopables)
    {
        static const char *const names[] = {
            "at",         "copyWithin",    "entries",   "fill",    "find",     "findIndex",
            "findLast",   "findLastIndex", "flat",      "flatMap", "includes", "keys",
            "toReversed", "toSorted",      "toSpliced", "values"};
        for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        {
            value_t k = atom_new(js, names[i]);
            if (k != V_EXCEPTION)
                js_define(js, unscopables, k, V_TRUE, PROP_DEFAULT);
        }
        js_define(js, proto, js->symbols[SYM_UNSCOPABLES], v_object(unscopables),
                  PROP_CONFIGURABLE);
    }

    object_t *iterator = js->protos[PROTO_ITERATOR];
    js_method(js, iterator, "@@iterator", iterator_self, 0, 0);
    object_t *async_iterator = js->protos[PROTO_ASYNC_ITERATOR];
    js_method(js, async_iterator, "@@asyncIterator", iterator_self, 0, 0);
    object_t *ai = js->protos[PROTO_ARRAY_ITERATOR];
    js_method(js, ai, "next", array_iterator_next, 0, 0);
    js->array_iterator_next = js_get(js, v_object(ai), js->names[A_next]);
    js_define_tag(js, ai, "Array Iterator");
}
