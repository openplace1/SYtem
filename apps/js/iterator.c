#include "js/engine.h"

/* The Iterator global and the helpers of Iterator.prototype: map, filter, take, drop,
   flatMap and the ones that use the iterator up. Helpers are state machines, not generators. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

enum
{
    HELP_MAP,
    HELP_FILTER,
    HELP_TAKE,
    HELP_DROP,
    HELP_FLAT_MAP,
    HELP_WRAP /* Iterator.from of an iterator that does not inherit from Iterator.prototype */
};

enum
{
    STATE_START,
    STATE_SUSPENDED,
    STATE_RUNNING,
    STATE_DONE
};

typedef struct
{
    object_t object;
    value_t iterator, next;
    value_t function;
    value_t inner, inner_next; /* flatMap: the iterator of the value now */
    num_t remaining;           /* take and drop */
    uint32_t counter;
    uint8_t kind, state;
} helper_t;

static void helper_mark(js_t *js, object_t *o)
{
    helper_t *h = (helper_t *)o;
    gc_mark_value(js, h->iterator);
    gc_mark_value(js, h->next);
    gc_mark_value(js, h->function);
    gc_mark_value(js, h->inner);
    gc_mark_value(js, h->inner_next);
}

/* Closes the iterator because of a thrown exception, which stays */
static value_t close_throwing(js_t *js, value_t iterator)
{
    iter_t it = {iterator, V_UNDEFINED, false};
    iter_close(js, &it, true);
    return V_EXCEPTION;
}

static bool this_object(js_t *js, value_t self, const char *method)
{
    if (is_object(self))
        return true;
    js_throw_error(js, ERR_TYPE, "Iterator.prototype.%s called on non-object %v", method, self);
    return false;
}

/* The next of an iterator record: 1 a value, 0 done, -1 thrown */
static int step(js_t *js, value_t iterator, value_t next, value_t *out)
{
    iter_t it = {iterator, next, false};
    return iter_step(js, &it, out);
}

static value_t helper_new(js_t *js, value_t iterator, value_t next, value_t function, int kind,
                          num_t remaining)
{
    js_root(js, &iterator);
    js_root(js, &next);
    js_root(js, &function);
    int proto = kind == HELP_WRAP ? PROTO_WRAP_FOR_VALID_ITERATOR : PROTO_ITERATOR_HELPER;
    helper_t *h =
        (helper_t *)object_new(js, js->protos[proto], CLASS_ITERATOR_HELPER, sizeof(helper_t));
    js_unroot(js, 3);
    if (!h)
        return js_throw_memory(js);
    h->iterator = iterator;
    h->next = next;
    h->function = function;
    h->inner = h->inner_next = V_UNDEFINED;
    h->remaining = remaining;
    h->kind = (uint8_t)kind;
    h->state = STATE_START;
    return v_object(&h->object);
}

static helper_t *helper_of(js_t *js, value_t self, int proto)
{
    if (is_object(self) && class_of(object_of(self)) == CLASS_ITERATOR_HELPER)
    {
        helper_t *h = (helper_t *)object_of(self);
        if ((h->kind == HELP_WRAP) == (proto == PROTO_WRAP_FOR_VALID_ITERATOR))
            return h;
    }
    js_throw_error(js, ERR_TYPE, "Iterator helper method called on incompatible receiver %v", self);
    return 0;
}

/* GetIteratorFlattenable: an iterator of the value, strings allowed or not */
static int flattenable(js_t *js, value_t v, bool strings, value_t *iterator, value_t *next)
{
    if (!is_object(v) && !(strings && is_string(v)))
        return js_throw_error(js, ERR_TYPE, "%v is not an object", v), -1;
    js_root(js, &v);
    value_t method = js_get_method(js, v, js->symbols[SYM_ITERATOR]);
    value_t it = method == V_EXCEPTION  ? method
                 : is_undefined(method) ? v
                                        : js_call(js, method, v, 0, 0);
    js_unroot(js, 1);
    if (it == V_EXCEPTION)
        return -1;
    if (!is_object(it))
        return js_throw_error(js, ERR_TYPE, "%v is not an object", it), -1;
    js_root(js, &it);
    value_t n = js_get(js, it, js->names[A_next]);
    js_unroot(js, 1);
    if (n == V_EXCEPTION)
        return -1;
    *iterator = it;
    *next = n;
    return 0;
}

NATIVE(helper_next)
{
    UNUSED;
    helper_t *h = helper_of(js, self, PROTO_ITERATOR_HELPER);
    if (!h)
        return V_EXCEPTION;
    if (h->state == STATE_RUNNING)
        return js_throw_error(js, ERR_TYPE, "Generator is already running");
    if (h->state == STATE_DONE)
        return iter_result(js, V_UNDEFINED, true);
    h->state = STATE_RUNNING;
    js_root(js, &self);
    value_t result = V_EXCEPTION, v = V_UNDEFINED;
    js_root(js, &v);
    for (;;)
    {
        h = (helper_t *)object_of(self);
        if (h->kind == HELP_TAKE)
        {
            if (num_is_zero(h->remaining))
            {
                h->state = STATE_DONE;
                iter_t it = {h->iterator, h->next, false};
                if (iter_close(js, &it, false) < 0)
                    goto failed;
                result = iter_result(js, V_UNDEFINED, true);
                goto done;
            }
            if (num_is_finite(h->remaining))
                h->remaining = num_sub(h->remaining, NUM_ONE);
        }
        if (h->kind == HELP_DROP)
            while (!num_is_zero(h->remaining))
            {
                if (num_is_finite(h->remaining))
                    h->remaining = num_sub(h->remaining, NUM_ONE);
                int s = step(js, h->iterator, h->next, &v);
                h = (helper_t *)object_of(self);
                if (s < 0)
                    goto failed;
                if (!s)
                    goto exhausted;
            }
        if (h->kind == HELP_FLAT_MAP && is_object(h->inner))
        {
            int s = step(js, h->inner, h->inner_next, &v);
            h = (helper_t *)object_of(self);
            if (s < 0)
            {
                h->inner = V_UNDEFINED;
                close_throwing(js, h->iterator);
                goto failed;
            }
            if (s)
            {
                result = iter_result(js, v, false);
                goto yielded;
            }
            h->inner = V_UNDEFINED;
            continue;
        }
        int s = step(js, h->iterator, h->next, &v);
        h = (helper_t *)object_of(self);
        if (s < 0)
            goto failed;
        if (!s)
            goto exhausted;
        uint32_t counter = h->counter++;
        if (h->kind == HELP_TAKE || h->kind == HELP_DROP)
        {
            result = iter_result(js, v, false);
            goto yielded;
        }
        value_t args[2] = {v, v_number(num_from_uint(counter))};
        value_t r = js_call(js, h->function, V_UNDEFINED, 2, args);
        h = (helper_t *)object_of(self);
        if (r == V_EXCEPTION)
        {
            close_throwing(js, h->iterator);
            goto failed;
        }
        if (h->kind == HELP_MAP)
        {
            result = iter_result(js, r, false);
            goto yielded;
        }
        if (h->kind == HELP_FILTER)
        {
            if (js_truthy(r))
            {
                result = iter_result(js, v, false);
                goto yielded;
            }
            continue;
        }
        /* flatMap */
        value_t inner, inner_next;
        if (flattenable(js, r, false, &inner, &inner_next) < 0)
        {
            close_throwing(js, ((helper_t *)object_of(self))->iterator);
            goto failed;
        }
        h = (helper_t *)object_of(self);
        h->inner = inner;
        h->inner_next = inner_next;
    }
exhausted:
    ((helper_t *)object_of(self))->state = STATE_DONE;
    result = iter_result(js, V_UNDEFINED, true);
    goto done;
yielded:
    ((helper_t *)object_of(self))->state = STATE_SUSPENDED;
    goto done;
failed:
    ((helper_t *)object_of(self))->state = STATE_DONE;
    result = V_EXCEPTION;
done:
    js_unroot(js, 2);
    return result;
}

NATIVE(helper_return)
{
    UNUSED;
    helper_t *h = helper_of(js, self, PROTO_ITERATOR_HELPER);
    if (!h)
        return V_EXCEPTION;
    if (h->state == STATE_RUNNING)
        return js_throw_error(js, ERR_TYPE, "Generator is already running");
    if (h->state == STATE_DONE)
        return iter_result(js, V_UNDEFINED, true);
    h->state = STATE_DONE;
    js_root(js, &self);
    int r = 0;
    if (is_object(h->inner))
    {
        iter_t inner = {h->inner, h->inner_next, false};
        h->inner = V_UNDEFINED;
        r = iter_close(js, &inner, false);
        if (r < 0)
        {
            close_throwing(js, ((helper_t *)object_of(self))->iterator);
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
    }
    h = (helper_t *)object_of(self);
    iter_t it = {h->iterator, h->next, false};
    r = iter_close(js, &it, false);
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : iter_result(js, V_UNDEFINED, true);
}

NATIVE(wrap_next)
{
    UNUSED;
    helper_t *h = helper_of(js, self, PROTO_WRAP_FOR_VALID_ITERATOR);
    if (!h)
        return V_EXCEPTION;
    return js_call(js, h->next, h->iterator, 0, 0);
}

NATIVE(wrap_return)
{
    UNUSED;
    helper_t *h = helper_of(js, self, PROTO_WRAP_FOR_VALID_ITERATOR);
    if (!h)
        return V_EXCEPTION;
    value_t iterator = h->iterator;
    js_root(js, &iterator);
    value_t method = js_get_method(js, iterator, js->names[A_return]);
    value_t r = method == V_EXCEPTION  ? method
                : is_undefined(method) ? iter_result(js, V_UNDEFINED, true)
                                       : js_call(js, method, iterator, 0, 0);
    js_unroot(js, 1);
    return r;
}

/* map 0, filter 1, take 2, drop 3, flatMap 4 */
NATIVE(iterator_helper)
{
    UNUSED;
    static const char *const names[] = {"map", "filter", "take", "drop", "flatMap"};
    if (!this_object(js, self, names[magic]))
        return V_EXCEPTION;
    value_t f = arg(argc, argv, 0);
    num_t remaining = 0;
    if (magic == HELP_TAKE || magic == HELP_DROP)
    {
        num_t x;
        js_root(js, &self);
        int r = js_to_number(js, f, &x);
        js_unroot(js, 1);
        if (r < 0)
            return close_throwing(js, self);
        if (num_is_nan(x))
        {
            js_throw_error(js, ERR_RANGE, "%v must be positive", f);
            return close_throwing(js, self);
        }
        x = num_trunc(x);
        if (num_less(x, 0))
        {
            js_throw_error(js, ERR_RANGE, "%v must be positive", f);
            return close_throwing(js, self);
        }
        remaining = x;
        f = V_UNDEFINED;
    }
    else if (!js_is_callable(f))
    {
        js_throw_error(js, ERR_TYPE, "%v is not a function", f);
        return close_throwing(js, self);
    }
    js_root(js, &self);
    js_root(js, &f);
    value_t next = js_get(js, self, js->names[A_next]);
    value_t r = next == V_EXCEPTION ? next : helper_new(js, self, next, f, magic, remaining);
    js_unroot(js, 2);
    return r;
}

/* reduce 0, toArray 1, forEach 2, some 3, every 4, find 5 */
NATIVE(iterator_consume)
{
    UNUSED;
    static const char *const names[] = {"reduce", "toArray", "forEach", "some", "every", "find"};
    if (!this_object(js, self, names[magic]))
        return V_EXCEPTION;
    value_t f = arg(argc, argv, 0);
    if (magic != 1 && !js_is_callable(f))
    {
        js_throw_error(js, ERR_TYPE, "%v is not a function", f);
        return close_throwing(js, self);
    }
    js_root(js, &self);
    js_root(js, &f);
    value_t result = V_EXCEPTION, acc = V_UNDEFINED, v = V_UNDEFINED;
    js_root(js, &acc);
    js_root(js, &v);
    value_t next = js_get(js, self, js->names[A_next]);
    js_root(js, &next);
    if (next == V_EXCEPTION)
        goto done;
    uint32_t counter = 0;
    if (magic == 0)
    {
        if (argc >= 2)
            acc = argv[1];
        else
        {
            int s = step(js, self, next, &acc);
            if (s < 0)
                goto done;
            if (!s)
            {
                js_throw_error(js, ERR_TYPE, "Reduce of empty iterator with no initial value");
                goto done;
            }
            counter = 1;
        }
    }
    else if (magic == 1)
    {
        acc = array_new(js, 0);
        if (acc == V_EXCEPTION)
            goto done;
    }
    for (;; ++counter)
    {
        int s = step(js, self, next, &v);
        if (s < 0)
            goto done;
        if (!s)
            break;
        if (magic == 1)
        {
            if (!array_push(js, acc, v))
            {
                js_throw_memory(js);
                goto done;
            }
            continue;
        }
        value_t args[3] = {v, v_number(num_from_uint(counter)), V_UNDEFINED};
        value_t r;
        if (magic == 0)
        {
            args[0] = acc;
            args[1] = v;
            args[2] = v_number(num_from_uint(counter));
            r = js_call(js, f, V_UNDEFINED, 3, args);
        }
        else
            r = js_call(js, f, V_UNDEFINED, 2, args);
        if (r == V_EXCEPTION)
        {
            close_throwing(js, self);
            goto done;
        }
        if (magic == 0)
            acc = r;
        else if ((magic == 3 && js_truthy(r)) || (magic == 4 && !js_truthy(r)) ||
                 (magic == 5 && js_truthy(r)))
        {
            iter_t it = {self, next, false};
            if (iter_close(js, &it, false) < 0)
                goto done;
            result = magic == 3 ? V_TRUE : magic == 4 ? V_FALSE : v;
            goto done;
        }
    }
    result = magic <= 1   ? acc
             : magic == 2 ? V_UNDEFINED
             : magic == 3 ? V_FALSE
             : magic == 4 ? V_TRUE
                          : V_UNDEFINED;
done:
    js_unroot(js, 5);
    return result;
}

NATIVE(iterator_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target) || object_of(js->new_target) == &js->native->object)
        return js_throw_error(js, ERR_TYPE, "Abstract class Iterator not directly constructable");
    object_t *proto = js_proto_from(js, js->new_target, PROTO_ITERATOR);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_OBJECT, sizeof(object_t));
    return o ? v_object(o) : js_throw_memory(js);
}

NATIVE(iterator_from)
{
    UNUSED;
    value_t iterator, next;
    if (flattenable(js, arg(argc, argv, 0), true, &iterator, &next) < 0)
        return V_EXCEPTION;
    js_root(js, &iterator);
    js_root(js, &next);
    value_t ctor = js_get(js, v_object(js->global), atom_new(js, "Iterator"));
    value_t result;
    int has = ctor == V_EXCEPTION ? -1 : ordinary_has_instance(js, ctor, iterator);
    if (has < 0)
        result = V_EXCEPTION;
    else if (has)
        result = iterator;
    else
        result = helper_new(js, iterator, next, V_UNDEFINED, HELP_WRAP, 0);
    js_unroot(js, 2);
    return result;
}

/* The accessors of @@toStringTag 0 and constructor 1 on Iterator.prototype */
NATIVE(iterator_weird_get)
{
    UNUSED;
    if (magic)
        return js_get(js, v_object(js->global), atom_new(js, "Iterator"));
    return str_ascii(js, "Iterator");
}

NATIVE(iterator_weird_set)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE, "Iterator.prototype setter called on non-object");
    if (object_of(self) == js->protos[PROTO_ITERATOR])
        return js_throw_error(js, ERR_TYPE,
                              "Cannot assign to read only property of Iterator.prototype");
    key_t key = magic ? js->names[A_constructor] : js->symbols[SYM_TO_STRING_TAG];
    descriptor_t d;
    int has = obj_get_own_property(js, object_of(self), key, &d);
    if (has < 0)
        return V_EXCEPTION;
    if (!has)
        return js_create_data(js, object_of(self), key, arg(argc, argv, 0)) < 0 ? V_EXCEPTION
                                                                                : V_UNDEFINED;
    return js_set(js, self, key, arg(argc, argv, 0), true) < 0 ? V_EXCEPTION : V_UNDEFINED;
}

void init_iterator(js_t *js)
{
    class_ops[CLASS_ITERATOR_HELPER].mark = helper_mark;
    object_t *proto = js->protos[PROTO_ITERATOR];
    object_t *ctor = make_constructor(js, "Iterator", iterator_constructor, 0, proto, 0);
    if (!ctor)
        return;
    js_method(js, ctor, "from", iterator_from, 1, 0);
    static const char *const helpers[] = {"map", "filter", "take", "drop", "flatMap"};
    for (int i = 0; i < 5; ++i)
        js_method(js, proto, helpers[i], iterator_helper, 1, i);
    static const struct
    {
        const char *name;
        int length;
    } consumers[] = {{"reduce", 1}, {"toArray", 0}, {"forEach", 1},
                     {"some", 1},   {"every", 1},   {"find", 1}};
    for (int i = 0; i < 6; ++i)
        js_method(js, proto, consumers[i].name, iterator_consume, consumers[i].length, i);
    for (int i = 0; i < 2; ++i)
    {
        value_t get = native_new(js, iterator_weird_get,
                                 i ? "get constructor" : "get [Symbol.toStringTag]", 0, i);
        value_t set = native_new(js, iterator_weird_set,
                                 i ? "set constructor" : "set [Symbol.toStringTag]", 1, i);
        if (get == V_EXCEPTION || set == V_EXCEPTION)
            return;
        key_t key = i ? js->names[A_constructor] : js->symbols[SYM_TO_STRING_TAG];
        entry_t *e = prop_find(js, proto, key);
        if (e)
            prop_remove(js, proto, e);
        js_define_accessor(js, proto, key, get, set, PROP_CONFIGURABLE);
    }
    object_t *helper = js->protos[PROTO_ITERATOR_HELPER];
    js_method(js, helper, "next", helper_next, 0, 0);
    js_method(js, helper, "return", helper_return, 0, 0);
    js_define_tag(js, helper, "Iterator Helper");
    object_t *wrap = js->protos[PROTO_WRAP_FOR_VALID_ITERATOR];
    js_method(js, wrap, "next", wrap_next, 0, 0);
    js_method(js, wrap, "return", wrap_return, 0, 0);
}
