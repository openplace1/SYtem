#include "js/engine.h"
#include "js/parse.h"
#include "lib/heap.h"

/* Helpers of the built-ins, and Object, Function, Error, Symbol, Boolean and the global
   functions */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

/* Building */

static key_t method_key(js_t *js, const char *name, const char **display)
{
    *display = name;
    if (name[0] == '@' && name[1] == '@')
    {
        static const char *const symbols[] = {"asyncIterator", "hasInstance", "isConcatSpreadable",
                                              "iterator",      "match",       "matchAll",
                                              "replace",       "search",      "species",
                                              "split",         "toPrimitive", "toStringTag",
                                              "unscopables"};
        for (int i = 0; i < SYM_COUNT; ++i)
        {
            const char *a = symbols[i], *b = name + 2;
            while (*a && *a == *b)
                ++a, ++b;
            if (!*a && !*b)
                return js->symbols[i];
        }
        return V_EXCEPTION;
    }
    return atom_new(js, name);
}

void js_method(js_t *js, object_t *o, const char *name, native_t call, int length, int magic)
{
    const char *prefix = 0;
    bool getter = name[0] == 'g' && name[1] == 'e' && name[2] == 't' && name[3] == ' ';
    bool setter = name[0] == 's' && name[1] == 'e' && name[2] == 't' && name[3] == ' ';
    if (getter || setter)
    {
        prefix = getter ? "get " : "set ";
        name += 4;
    }
    const char *display;
    key_t key = method_key(js, name, &display);
    if (key == V_EXCEPTION)
        return;
    value_t f = native_with_name(js, call, js->names[A_empty], length, magic);
    if (f == V_EXCEPTION)
        return;
    js_root(js, &f);
    set_function_name(js, object_of(f), key, prefix);
    if (getter || setter)
    {
        /* A pair: the other half may be there already */
        entry_t *e = prop_find(js, o, key);
        if (e && (e->flags & PROP_ACCESSOR))
        {
            accessor_t *a = pointer_of(e->value);
            if (getter)
                a->get = f;
            else
                a->set = f;
        }
        else
            js_define_accessor(js, o, key, getter ? f : V_UNDEFINED, setter ? f : V_UNDEFINED,
                               PROP_CONFIGURABLE);
    }
    else
        js_define(js, o, key, f, PROP_HIDDEN);
    js_unroot(js, 1);
}

/* A constructor with its prototype; ctor_proto is the [[Prototype]] of the constructor */
object_t *make_constructor(js_t *js, const char *name, native_t call, int length, object_t *proto,
                           object_t *ctor_proto)
{
    value_t f = native_new(js, call, name, length, 0);
    if (f == V_EXCEPTION)
        return 0;
    object_t *c = object_of(f);
    c->flags |= OBJECT_CONSTRUCTOR;
    if (ctor_proto)
        c->proto = ctor_proto;
    if (proto)
    {
        js_define(js, c, js->names[A_prototype], v_object(proto), 0);
        js_define(js, proto, js->names[A_constructor], f, PROP_HIDDEN);
    }
    value_t key = atom_new(js, name);
    if (key != V_EXCEPTION)
        js_define(js, js->global, key, f, PROP_HIDDEN);
    return c;
}

static void define_value(js_t *js, object_t *o, const char *name, value_t v, uint32_t flags)
{
    value_t key = atom_new(js, name);
    if (key != V_EXCEPTION)
        js_define(js, o, key, v, flags);
}

static void define_tag(js_t *js, object_t *o, const char *tag)
{
    value_t s = str_ascii(js, tag);
    if (s != V_EXCEPTION)
        js_define(js, o, js->symbols[SYM_TO_STRING_TAG], s, PROP_CONFIGURABLE);
}

void js_define_tag(js_t *js, object_t *o, const char *tag)
{
    define_tag(js, o, tag);
}

/* Descriptors */

int to_descriptor(js_t *js, value_t v, descriptor_t *d)
{
    descriptor_clear(d);
    if (!is_object(v))
        return js_throw_error(js, ERR_TYPE, "Property description must be an object: %v", v), -1;
    static const int fields[] = {A_enumerable, A_configurable, A_value, A_writable, A_get, A_set};
    for (int i = 0; i < 6; ++i)
    {
        key_t key = js->names[fields[i]];
        int has = obj_has_property(js, object_of(v), key);
        if (has < 0)
            return -1;
        if (!has)
            continue;
        value_t x = js_get(js, v, key);
        if (x == V_EXCEPTION)
            return -1;
        switch (i)
        {
        case 0:
            d->enumerable = js_truthy(x);
            break;
        case 1:
            d->configurable = js_truthy(x);
            break;
        case 2:
            d->value = x;
            break;
        case 3:
            d->writable = js_truthy(x);
            break;
        default:
            if (!js_is_callable(x) && !is_undefined(x))
                return js_throw_error(js, ERR_TYPE, "%s must be a function: %v",
                                      i == 4 ? "Getter" : "Setter", x),
                       -1;
            if (i == 4)
                d->get = x;
            else
                d->set = x;
            break;
        }
    }
    if ((d->get != V_NONE || d->set != V_NONE) && (d->value != V_NONE || d->writable != -1))
        return js_throw_error(js, ERR_TYPE,
                              "Invalid property descriptor. Cannot both specify accessors and a "
                              "value or writable attribute"),
               -1;
    return 0;
}

value_t from_descriptor(js_t *js, const descriptor_t *d)
{
    value_t o = object_plain(js);
    if (o == V_EXCEPTION)
        return o;
    object_t *r = object_of(o);
    if (d->get != V_NONE || d->set != V_NONE)
    {
        prop_add(js, r, js->names[A_get], d->get == V_NONE ? V_UNDEFINED : d->get, PROP_DEFAULT);
        prop_add(js, r, js->names[A_set], d->set == V_NONE ? V_UNDEFINED : d->set, PROP_DEFAULT);
    }
    else
    {
        prop_add(js, r, js->names[A_value], d->value == V_NONE ? V_UNDEFINED : d->value,
                 PROP_DEFAULT);
        prop_add(js, r, js->names[A_writable], v_bool(d->writable == 1), PROP_DEFAULT);
    }
    prop_add(js, r, js->names[A_enumerable], v_bool(d->enumerable == 1), PROP_DEFAULT);
    prop_add(js, r, js->names[A_configurable], v_bool(d->configurable == 1), PROP_DEFAULT);
    return js->out_of_memory ? js_throw_memory(js) : o;
}

/* Object */

NATIVE(object_constructor)
{
    UNUSED;
    value_t nt = js->new_target;
    if (!is_undefined(nt) && nt != v_object(js->ctors[CTOR_OBJECT]))
    {
        object_t *proto = js_proto_from(js, nt, PROTO_OBJECT);
        if (!proto)
            return V_EXCEPTION;
        object_t *o = object_new(js, proto, CLASS_OBJECT, sizeof(object_t));
        return o ? v_object(o) : js_throw_memory(js);
    }
    value_t v = arg(argc, argv, 0);
    if (is_nullish(v))
        return object_plain(js);
    return js_to_object(js, v);
}

/* Own enumerable string keys, values or entries: magic 0, 1, 2 */
static value_t enumerable_own(js_t *js, value_t o, int kind)
{
    value_t keys = obj_own_keys(js, object_of(o));
    if (keys == V_EXCEPTION)
        return keys;
    js_root(js, &keys);
    js_root(js, &o);
    value_t result = array_new(js, 0);
    js_root(js, &result);
    if (result == V_EXCEPTION)
        goto failed;
    object_t *list = object_of(keys);
    for (uint32_t i = 0; i < list->length; ++i)
    {
        value_t k = list->elements[i];
        if (is_symbol(k))
            continue;
        key_t key = key_of(js, k);
        if (key == V_EXCEPTION)
            goto failed;
        descriptor_t d;
        int found = obj_get_own_property(js, object_of(o), key, &d);
        if (found < 0)
            goto failed;
        if (!found || d.enumerable != 1)
            continue;
        value_t item = k;
        if (kind)
        {
            value_t v = obj_get(js, object_of(o), key, o);
            if (v == V_EXCEPTION)
                goto failed;
            item = v;
            if (kind == 2)
            {
                value_t pair[2] = {k, v};
                item = array_from(js, pair, 2);
                if (item == V_EXCEPTION)
                    goto failed;
            }
        }
        if (!array_push(js, result, item))
        {
            js_throw_memory(js);
            goto failed;
        }
    }
    js_unroot(js, 3);
    return result;
failed:
    js_unroot(js, 3);
    return V_EXCEPTION;
}

NATIVE(object_keys)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    return enumerable_own(js, o, magic);
}

NATIVE(object_assign)
{
    UNUSED;
    value_t target = js_to_object(js, arg(argc, argv, 0));
    if (target == V_EXCEPTION)
        return target;
    js_root(js, &target);
    for (int i = 1; i < argc; ++i)
    {
        if (is_nullish(argv[i]))
            continue;
        value_t from = js_to_object(js, argv[i]);
        if (from == V_EXCEPTION)
            goto failed;
        js_root(js, &from);
        value_t keys = obj_own_keys(js, object_of(from));
        if (keys == V_EXCEPTION)
        {
            js_unroot(js, 1);
            goto failed;
        }
        js_root(js, &keys);
        object_t *list = object_of(keys);
        for (uint32_t k = 0; k < list->length; ++k)
        {
            key_t key = key_of(js, list->elements[k]);
            descriptor_t d;
            int found =
                key == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(from), key, &d);
            if (found < 0)
            {
                js_unroot(js, 2);
                goto failed;
            }
            if (!found || d.enumerable != 1)
                continue;
            value_t v = obj_get(js, object_of(from), key, from);
            if (v == V_EXCEPTION || obj_set(js, object_of(target), key, v, target, true) < 0)
            {
                js_unroot(js, 2);
                goto failed;
            }
        }
        js_unroot(js, 2);
    }
    js_unroot(js, 1);
    return target;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

static int define_properties(js_t *js, value_t o, value_t props)
{
    value_t p = js_to_object(js, props);
    if (p == V_EXCEPTION)
        return -1;
    js_root(js, &p);
    js_root(js, &o);
    value_t keys = obj_own_keys(js, object_of(p));
    if (keys == V_EXCEPTION)
    {
        js_unroot(js, 2);
        return -1;
    }
    js_root(js, &keys);
    object_t *list = object_of(keys);
    /* Descriptors first, then all are defined */
    value_t descriptors = array_new(js, 0);
    js_root(js, &descriptors);
    int r = 0;
    if (descriptors == V_EXCEPTION)
        r = -1;
    for (uint32_t i = 0; i < list->length && !r; ++i)
    {
        key_t key = key_of(js, list->elements[i]);
        descriptor_t d;
        int found = key == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(p), key, &d);
        if (found < 0)
        {
            r = -1;
            break;
        }
        if (!found || d.enumerable != 1)
            continue;
        value_t dv = obj_get(js, object_of(p), key, p);
        if (dv == V_EXCEPTION)
        {
            r = -1;
            break;
        }
        descriptor_t check;
        if (to_descriptor(js, dv, &check) < 0)
        {
            r = -1;
            break;
        }
        value_t pair[2] = {key_is_index(key) ? key_to_value(js, key) : key, dv};
        value_t entry = array_from(js, pair, 2);
        if (entry == V_EXCEPTION || !array_push(js, descriptors, entry))
            r = -1;
    }
    for (uint32_t i = 0; !r && i < object_of(descriptors)->length; ++i)
    {
        object_t *entry = object_of(object_of(descriptors)->elements[i]);
        descriptor_t d;
        key_t key = key_of(js, entry->elements[0]);
        if (key == V_EXCEPTION || to_descriptor(js, entry->elements[1], &d) < 0 ||
            obj_define_own_property(js, object_of(o), key, &d, true) < 0)
            r = -1;
    }
    js_unroot(js, 4);
    return r;
}

NATIVE(object_create)
{
    UNUSED;
    value_t proto = arg(argc, argv, 0);
    if (!is_object(proto) && proto != V_NULL)
        return js_throw_error(js, ERR_TYPE, "Object prototype may only be an Object or null: %v",
                              proto);
    object_t *o =
        object_new(js, proto == V_NULL ? 0 : object_of(proto), CLASS_OBJECT, sizeof(object_t));
    if (!o)
        return js_throw_memory(js);
    value_t result = v_object(o);
    if (!is_undefined(arg(argc, argv, 1)))
    {
        js_root(js, &result);
        int r = define_properties(js, result, argv[1]);
        js_unroot(js, 1);
        if (r < 0)
            return V_EXCEPTION;
    }
    return result;
}

NATIVE(object_define_property)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return js_throw_error(js, ERR_TYPE, "Object.defineProperty called on non-object");
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    descriptor_t d;
    js_root(js, &key);
    int r = to_descriptor(js, arg(argc, argv, 2), &d);
    js_unroot(js, 1);
    if (r < 0 || obj_define_own_property(js, object_of(o), key, &d, true) < 0)
        return V_EXCEPTION;
    return o;
}

NATIVE(object_define_properties)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return js_throw_error(js, ERR_TYPE, "Object.defineProperties called on non-object");
    return define_properties(js, o, arg(argc, argv, 1)) < 0 ? V_EXCEPTION : o;
}

NATIVE(object_get_own_property_descriptor)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    key_t key = js_to_key(js, arg(argc, argv, 1));
    js_unroot(js, 1);
    if (key == V_EXCEPTION)
        return key;
    descriptor_t d;
    int found = obj_get_own_property(js, object_of(o), key, &d);
    if (found < 0)
        return V_EXCEPTION;
    return found ? from_descriptor(js, &d) : V_UNDEFINED;
}

NATIVE(object_get_own_property_descriptors)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    value_t keys = obj_own_keys(js, object_of(o));
    js_root(js, &keys);
    value_t result = keys == V_EXCEPTION ? keys : object_plain(js);
    js_root(js, &result);
    if (result != V_EXCEPTION)
    {
        object_t *list = object_of(keys);
        for (uint32_t i = 0; i < list->length; ++i)
        {
            key_t key = key_of(js, list->elements[i]);
            descriptor_t d;
            int found = key == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(o), key, &d);
            if (found < 0)
            {
                result = V_EXCEPTION;
                break;
            }
            if (!found)
                continue;
            value_t dv = from_descriptor(js, &d);
            if (dv == V_EXCEPTION || js_create_data(js, object_of(result), key, dv) < 0)
            {
                result = V_EXCEPTION;
                break;
            }
        }
    }
    js_unroot(js, 3);
    return result;
}

/* Own keys by kind: magic 0 strings, 1 symbols */
NATIVE(object_get_own_property_names)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    value_t keys = obj_own_keys(js, object_of(o));
    if (keys == V_EXCEPTION)
        return keys;
    object_t *list = object_of(keys);
    uint32_t n = 0;
    for (uint32_t i = 0; i < list->length; ++i)
        if (is_symbol(list->elements[i]) == (magic == 1))
            list->elements[n++] = list->elements[i];
    list->element_count = list->length = n;
    return keys;
}

NATIVE(object_get_prototype_of)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    return obj_get_prototype(js, object_of(o));
}

NATIVE(object_set_prototype_of)
{
    UNUSED;
    value_t o = arg(argc, argv, 0), proto = arg(argc, argv, 1);
    if (is_nullish(o))
        return js_throw_error(js, ERR_TYPE, "Object.setPrototypeOf called on null or undefined");
    if (!is_object(proto) && proto != V_NULL)
        return js_throw_error(js, ERR_TYPE, "Object prototype may only be an Object or null: %v",
                              proto);
    if (!is_object(o))
        return o;
    int r = obj_set_prototype(js, object_of(o), proto);
    if (r < 0)
        return V_EXCEPTION;
    if (!r)
        return js_throw_error(js, ERR_TYPE, "Cannot set the prototype of %v", o);
    return o;
}

NATIVE(object_is)
{
    UNUSED;
    return v_bool(js_same_value(js, arg(argc, argv, 0), arg(argc, argv, 1)));
}

NATIVE(object_is_extensible)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return V_FALSE;
    int r = obj_is_extensible(js, object_of(o));
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(object_prevent_extensions)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return o;
    int r = obj_prevent_extensions(js, object_of(o));
    if (r < 0)
        return V_EXCEPTION;
    if (!r)
        return js_throw_error(js, ERR_TYPE, "Cannot prevent extensions");
    return o;
}

/* SetIntegrityLevel: magic 0 sealed, 1 frozen */
int set_integrity(js_t *js, value_t o, bool frozen)
{
    int r = obj_prevent_extensions(js, object_of(o));
    if (r <= 0)
        return r < 0 ? -1 : (js_throw_error(js, ERR_TYPE, "Cannot prevent extensions"), -1);
    js_root(js, &o);
    value_t keys = obj_own_keys(js, object_of(o));
    if (keys == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return -1;
    }
    js_root(js, &keys);
    object_t *list = object_of(keys);
    int result = 0;
    for (uint32_t i = 0; i < list->length; ++i)
    {
        key_t key = key_of(js, list->elements[i]);
        descriptor_t d;
        descriptor_clear(&d);
        d.configurable = 0;
        if (frozen)
        {
            descriptor_t current;
            int found =
                key == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(o), key, &current);
            if (found < 0)
            {
                result = -1;
                break;
            }
            if (!found)
                continue;
            if (current.get == V_NONE && current.set == V_NONE)
                d.writable = 0;
        }
        if (key == V_EXCEPTION || obj_define_own_property(js, object_of(o), key, &d, true) < 0)
        {
            result = -1;
            break;
        }
    }
    js_unroot(js, 2);
    return result;
}

NATIVE(object_freeze)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return o;
    return set_integrity(js, o, magic == 1) < 0 ? V_EXCEPTION : o;
}

NATIVE(object_is_frozen)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return V_TRUE;
    int e = obj_is_extensible(js, object_of(o));
    if (e < 0)
        return V_EXCEPTION;
    if (e)
        return V_FALSE;
    js_root(js, &o);
    value_t keys = obj_own_keys(js, object_of(o));
    js_root(js, &keys);
    value_t result = keys == V_EXCEPTION ? keys : V_TRUE;
    if (result != V_EXCEPTION)
    {
        object_t *list = object_of(keys);
        for (uint32_t i = 0; i < list->length; ++i)
        {
            key_t key = key_of(js, list->elements[i]);
            descriptor_t d;
            int found = key == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(o), key, &d);
            if (found < 0)
            {
                result = V_EXCEPTION;
                break;
            }
            if (!found)
                continue;
            if (d.configurable == 1 || (magic == 1 && d.writable == 1))
            {
                result = V_FALSE;
                break;
            }
        }
    }
    js_unroot(js, 2);
    return result;
}

NATIVE(object_from_entries)
{
    UNUSED;
    value_t iterable = arg(argc, argv, 0);
    if (is_nullish(iterable))
        return js_throw_error(js, ERR_TYPE, "%v is not iterable", iterable);
    value_t result = object_plain(js);
    if (result == V_EXCEPTION)
        return result;
    js_root(js, &result);
    iter_t it;
    if (iter_open(js, iterable, &it, false) < 0)
    {
        js_unroot(js, 1);
        return V_EXCEPTION;
    }
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    for (;;)
    {
        value_t entry;
        int s = iter_step(js, &it, &entry);
        if (s <= 0)
        {
            if (s < 0)
                result = V_EXCEPTION;
            break;
        }
        if (!is_object(entry))
        {
            js_throw_error(js, ERR_TYPE, "Iterator value %v is not an entry object", entry);
            iter_close(js, &it, true);
            result = V_EXCEPTION;
            break;
        }
        js_root(js, &entry);
        value_t k = js_get_index(js, entry, 0);
        value_t v = k == V_EXCEPTION ? k : js_get_index(js, entry, 1);
        js_unroot(js, 1);
        key_t key = V_EXCEPTION;
        if (v != V_EXCEPTION)
        {
            js_root(js, &v);
            key = js_to_key(js, k);
            js_unroot(js, 1);
        }
        if (key == V_EXCEPTION || js_create_data(js, object_of(result), key, v) < 0)
        {
            iter_close(js, &it, true);
            result = V_EXCEPTION;
            break;
        }
    }
    js_unroot(js, 3);
    return result;
}

NATIVE(object_has_own)
{
    UNUSED;
    value_t o = js_to_object(js, arg(argc, argv, 0));
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    key_t key = js_to_key(js, arg(argc, argv, 1));
    js_unroot(js, 1);
    if (key == V_EXCEPTION)
        return key;
    descriptor_t d;
    int found = obj_get_own_property(js, object_of(o), key, &d);
    return found < 0 ? V_EXCEPTION : v_bool(found);
}

/* Object.groupBy and Map.groupBy: groups as arrays in a list of [key, array] */
value_t group_by(js_t *js, value_t items, value_t callback, bool property_keys)
{
    if (is_nullish(items))
        return js_throw_error(js, ERR_TYPE, "%v is not iterable", items);
    if (!js_is_callable(callback))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", callback);
    value_t groups = array_new(js, 0);
    if (groups == V_EXCEPTION)
        return groups;
    js_root(js, &groups);
    iter_t it;
    if (iter_open(js, items, &it, false) < 0)
    {
        js_unroot(js, 1);
        return V_EXCEPTION;
    }
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    value_t result = groups;
    for (uint32_t k = 0;; ++k)
    {
        value_t v;
        int s = iter_step(js, &it, &v);
        if (s <= 0)
        {
            if (s < 0)
                result = V_EXCEPTION;
            break;
        }
        js_root(js, &v);
        value_t args[2] = {v, v_int((int32_t)k)};
        value_t key = js_call(js, callback, V_UNDEFINED, 2, args);
        if (key != V_EXCEPTION && property_keys)
            key = js_to_key(js, key);
        else if (key != V_EXCEPTION && is_number(key) && num_is_zero(num_of(key)))
            key = v_int(0);
        if (key == V_EXCEPTION)
        {
            js_unroot(js, 1);
            iter_close(js, &it, true);
            result = V_EXCEPTION;
            break;
        }
        object_t *list = object_of(groups);
        value_t group = V_UNDEFINED;
        for (uint32_t i = 0; i < list->length; ++i)
        {
            object_t *pair = object_of(list->elements[i]);
            if (js_same_value_zero(js, pair->elements[0], key))
            {
                group = pair->elements[1];
                break;
            }
        }
        bool ok = true;
        if (group == V_UNDEFINED)
        {
            js_root(js, &key);
            group = array_new(js, 0);
            value_t pair[2] = {key, group};
            value_t entry = group == V_EXCEPTION ? group : array_from(js, pair, 2);
            ok = entry != V_EXCEPTION && array_push(js, groups, entry);
            js_unroot(js, 1);
        }
        ok = ok && array_push(js, group, v);
        js_unroot(js, 1);
        if (!ok)
        {
            js_throw_memory(js);
            result = V_EXCEPTION;
            break;
        }
    }
    js_unroot(js, 3);
    return result;
}

NATIVE(object_group_by)
{
    UNUSED;
    value_t groups = group_by(js, arg(argc, argv, 0), arg(argc, argv, 1), true);
    if (groups == V_EXCEPTION)
        return groups;
    js_root(js, &groups);
    object_t *o = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
    value_t result = o ? v_object(o) : js_throw_memory(js);
    if (o)
    {
        object_t *list = object_of(groups);
        for (uint32_t i = 0; i < list->length; ++i)
        {
            object_t *pair = object_of(list->elements[i]);
            js_create_data(js, o, pair->elements[0], pair->elements[1]);
        }
    }
    js_unroot(js, 1);
    return result;
}

/* Object.prototype */

NATIVE(proto_has_own_property)
{
    UNUSED;
    key_t key = js_to_key(js, arg(argc, argv, 0));
    if (key == V_EXCEPTION)
        return key;
    js_root(js, &key);
    value_t o = js_to_object(js, self);
    js_unroot(js, 1);
    if (o == V_EXCEPTION)
        return o;
    descriptor_t d;
    int found = obj_get_own_property(js, object_of(o), key, &d);
    return found < 0 ? V_EXCEPTION : v_bool(found);
}

NATIVE(proto_is_prototype_of)
{
    UNUSED;
    value_t v = arg(argc, argv, 0);
    if (!is_object(v))
        return V_FALSE;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    for (;;)
    {
        value_t p = obj_get_prototype(js, object_of(v));
        if (p == V_EXCEPTION)
            return p;
        if (!is_object(p))
            return V_FALSE;
        if (p == o)
            return V_TRUE;
        v = p;
    }
}

NATIVE(proto_property_is_enumerable)
{
    UNUSED;
    key_t key = js_to_key(js, arg(argc, argv, 0));
    if (key == V_EXCEPTION)
        return key;
    js_root(js, &key);
    value_t o = js_to_object(js, self);
    js_unroot(js, 1);
    if (o == V_EXCEPTION)
        return o;
    descriptor_t d;
    int found = obj_get_own_property(js, object_of(o), key, &d);
    return found < 0 ? V_EXCEPTION : v_bool(found && d.enumerable == 1);
}

value_t object_to_string(js_t *js, value_t self)
{
    if (self == V_UNDEFINED)
        return str_ascii(js, "[object Undefined]");
    if (self == V_NULL)
        return str_ascii(js, "[object Null]");
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    const char *builtin = "Object";
    bool array;
    if (!js_is_array(js, o, &array))
    {
        js_unroot(js, 1);
        return V_EXCEPTION;
    }
    if (array)
        builtin = "Array";
    else
    {
        switch (class_of(object_of(o)))
        {
        case CLASS_ARGUMENTS:
            builtin = "Arguments";
            break;
        case CLASS_ERROR:
            builtin = "Error";
            break;
        case CLASS_BOOLEAN:
            builtin = "Boolean";
            break;
        case CLASS_NUMBER:
            builtin = "Number";
            break;
        case CLASS_STRING:
            builtin = "String";
            break;
        case CLASS_DATE:
            builtin = "Date";
            break;
        case CLASS_REGEXP:
            builtin = "RegExp";
            break;
        default:
            if (js_is_callable(o))
                builtin = "Function";
            break;
        }
    }
    value_t tag = js_get(js, o, js->symbols[SYM_TO_STRING_TAG]);
    js_unroot(js, 1);
    if (tag == V_EXCEPTION)
        return tag;
    if (is_string(tag))
        return js_format(js, "[object %v]", tag);
    return js_format(js, "[object %s]", builtin);
}

NATIVE(proto_to_string)
{
    UNUSED;
    return object_to_string(js, self);
}

NATIVE(proto_to_locale_string)
{
    UNUSED;
    return js_invoke(js, self, js->names[A_toString], 0, 0);
}

NATIVE(proto_value_of)
{
    UNUSED;
    return js_to_object(js, self);
}

NATIVE(proto_get_proto)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    return obj_get_prototype(js, object_of(o));
}

NATIVE(proto_set_proto)
{
    UNUSED;
    if (is_nullish(self))
        return js_throw_error(js, ERR_TYPE,
                              "Object.prototype.__proto__ called on null or undefined");
    value_t proto = arg(argc, argv, 0);
    if ((!is_object(proto) && proto != V_NULL) || !is_object(self))
        return V_UNDEFINED;
    int r = obj_set_prototype(js, object_of(self), proto);
    if (r < 0)
        return V_EXCEPTION;
    if (!r)
        return js_throw_error(js, ERR_TYPE, "Cyclic __proto__ value");
    return V_UNDEFINED;
}

/* __defineGetter__ and friends: magic 0 getter, 1 setter */
NATIVE(proto_define_accessor)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    value_t f = arg(argc, argv, 1);
    if (!js_is_callable(f))
        return js_throw_error(js, ERR_TYPE,
                              "Object.prototype.__define%sGetter__: Expecting function",
                              magic ? "S" : "G");
    js_root(js, &o);
    key_t key = js_to_key(js, arg(argc, argv, 0));
    js_unroot(js, 1);
    if (key == V_EXCEPTION)
        return key;
    descriptor_t d;
    descriptor_clear(&d);
    if (magic)
        d.set = f;
    else
        d.get = f;
    d.enumerable = d.configurable = 1;
    return obj_define_own_property(js, object_of(o), key, &d, true) < 0 ? V_EXCEPTION : V_UNDEFINED;
}

NATIVE(proto_lookup_accessor)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    key_t key = js_to_key(js, arg(argc, argv, 0));
    js_unroot(js, 1);
    if (key == V_EXCEPTION)
        return key;
    while (is_object(o))
    {
        descriptor_t d;
        int found = obj_get_own_property(js, object_of(o), key, &d);
        if (found < 0)
            return V_EXCEPTION;
        if (found)
        {
            value_t f = magic ? d.set : d.get;
            return f == V_NONE ? V_UNDEFINED : f;
        }
        o = obj_get_prototype(js, object_of(o));
        if (o == V_EXCEPTION)
            return o;
    }
    return V_UNDEFINED;
}

/* Function */

/* new Function(...), and the generator and async ones: magic is the FUNCTION_ kind */
NATIVE(function_constructor)
{
    UNUSED;
    builder_t b;
    builder_init(js, &b);
    builder_unit(&b, '(');
    for (int i = 0; i + 1 < argc; ++i)
    {
        value_t s = js_to_string(js, argv[i]);
        if (s == V_EXCEPTION)
        {
            builder_free(&b);
            return s;
        }
        if (i)
            builder_unit(&b, ',');
        builder_string(&b, s);
    }
    builder_ascii(&b, "\n) {\n");
    if (argc)
    {
        value_t body = js_to_string(js, argv[argc - 1]);
        if (body == V_EXCEPTION)
        {
            builder_free(&b);
            return body;
        }
        builder_string(&b, body);
    }
    builder_ascii(&b, "\n}");
    value_t source = builder_finish(&b);
    if (source == V_EXCEPTION)
        return source;
    uint32_t length;
    char *text = str_utf8(js, source, &length);
    if (!text)
        return js_throw_memory(js);
    compile_t c = {0};
    c.source = text;
    c.length = length;
    c.name = "anonymous";
    c.line = 1;
    c.function = true;
    c.function_flags = (uint32_t)magic;
    value_t code = compile(js, &c);
    heap_free(text);
    if (code == V_EXCEPTION)
        return code;
    js_root(js, &code);
    value_t script = closure_new(js, pointer_of(code), 0, 0);
    js_unroot(js, 1);
    if (script == V_EXCEPTION)
        return script;
    value_t fn = js_call(js, script, v_object(js->global), 0, 0);
    if (fn == V_EXCEPTION)
        return fn;
    /* The prototype of new.target */
    if (!is_undefined(js->new_target) && is_object(fn))
    {
        int proto = magic == FUNCTION_GENERATOR ? PROTO_GENERATOR_FUNCTION
                    : magic == FUNCTION_ASYNC   ? PROTO_ASYNC_FUNCTION
                    : magic                     ? PROTO_ASYNC_GENERATOR_FUNCTION
                                                : PROTO_FUNCTION;
        js_root(js, &fn);
        object_t *p = js_proto_from(js, js->new_target, proto);
        js_unroot(js, 1);
        if (!p)
            return V_EXCEPTION;
        object_of(fn)->proto = p;
    }
    return fn;
}

NATIVE(function_call)
{
    UNUSED;
    if (!js_is_callable(self))
        return js_throw_error(js, ERR_TYPE, "Function.prototype.call called on a non-function");
    return js_call(js, self, arg(argc, argv, 0), argc > 1 ? argc - 1 : 0, argv + 1);
}

/* CreateListFromArrayLike */
value_t array_like_to_list(js_t *js, value_t v, uint32_t *count, value_t **values)
{
    if (!is_object(v))
        return js_throw_error(js, ERR_TYPE, "CreateListFromArrayLike called on non-object");
    object_t *o = object_of(v);
    if (array_dense(o))
    {
        value_t copy = array_from(js, o->elements, o->length);
        if (copy == V_EXCEPTION)
            return copy;
        *count = object_of(copy)->length;
        *values = object_of(copy)->elements;
        return copy;
    }
    js_root(js, &v);
    int64_t n = js_length_of(js, v);
    value_t list = n < 0           ? V_EXCEPTION
                   : n > 65535 * 4 ? js_throw_error(js, ERR_RANGE, "Too many arguments")
                                   : array_new(js, 0);
    js_root(js, &list);
    for (int64_t i = 0; list != V_EXCEPTION && i < n; ++i)
    {
        value_t x = js_get_index(js, v, (uint32_t)i);
        if (x == V_EXCEPTION || !array_push(js, list, x))
        {
            if (x != V_EXCEPTION)
                js_throw_memory(js);
            list = V_EXCEPTION;
        }
    }
    js_unroot(js, 2);
    if (list != V_EXCEPTION)
    {
        *count = object_of(list)->length;
        *values = object_of(list)->elements;
    }
    return list;
}

NATIVE(function_apply)
{
    UNUSED;
    if (!js_is_callable(self))
        return js_throw_error(js, ERR_TYPE,
                              "Function.prototype.apply was called on %v, which is not a function",
                              self);
    value_t list_value = arg(argc, argv, 1);
    if (is_nullish(list_value))
        return js_call(js, self, arg(argc, argv, 0), 0, 0);
    uint32_t count;
    value_t *values;
    value_t list = array_like_to_list(js, list_value, &count, &values);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    value_t r = js_call(js, self, arg(argc, argv, 0), (int)count, object_of(list)->elements);
    js_unroot(js, 1);
    return r;
}

NATIVE(function_bind)
{
    UNUSED;
    if (!js_is_callable(self))
        return js_throw_error(js, ERR_TYPE, "Bind must be called on a function");
    bound_function_t *b = (bound_function_t *)object_new(js, object_of(self)->proto, CLASS_BOUND,
                                                         sizeof(bound_function_t));
    if (!b)
        return js_throw_memory(js);
    value_t proto = obj_get_prototype(js, object_of(self));
    if (proto == V_EXCEPTION)
        return proto;
    b->object.proto = is_object(proto) ? object_of(proto) : 0;
    b->target = self;
    b->self = arg(argc, argv, 0);
    b->count = argc > 1 ? (uint32_t)argc - 1 : 0;
    b->args = 0;
    if (b->count)
    {
        b->args = gc_block(js, b->count * (uint32_t)sizeof(value_t));
        if (!b->args)
        {
            b->count = 0;
            return js_throw_memory(js);
        }
        for (uint32_t i = 0; i < b->count; ++i)
            b->args[i] = argv[i + 1];
    }
    b->object.flags |= OBJECT_CALLABLE | (object_of(self)->flags & OBJECT_CONSTRUCTOR);
    value_t result = v_object(&b->object);
    js_root(js, &result);
    /* length and name */
    num_t length = 0;
    descriptor_t d;
    int has = obj_get_own_property(js, object_of(self), js->names[A_length], &d);
    if (has < 0)
        goto failed;
    if (has)
    {
        value_t l = js_get(js, self, js->names[A_length]);
        if (l == V_EXCEPTION)
            goto failed;
        if (is_number(l))
        {
            num_t x = num_of(l);
            if (!num_is_finite(x))
                length = num_is_negative(x) ? 0 : x;
            else
            {
                x = num_trunc(x);
                x = num_sub(x, num_from_uint(b->count));
                length = num_less(x, 0) ? 0 : x;
                if (length == NUM_SIGN)
                    length = 0;
            }
        }
    }
    js_define(js, &b->object, js->names[A_length], v_number(length), PROP_CONFIGURABLE);
    value_t name = js_get(js, self, js->names[A_name]);
    if (name == V_EXCEPTION)
        goto failed;
    if (!is_string(name))
        name = js->names[A_empty];
    value_t bound = js_format(js, "bound %v", name);
    if (bound == V_EXCEPTION)
        goto failed;
    js_define(js, &b->object, js->names[A_name], bound, PROP_CONFIGURABLE);
    js_unroot(js, 1);
    return result;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(function_to_string)
{
    UNUSED;
    if (!js_is_callable(self))
        return js_throw_error(js, ERR_TYPE,
                              "Function.prototype.toString requires that 'this' be a Function");
    object_t *o = object_of(self);
    if (class_of(o) == CLASS_FUNCTION)
    {
        code_t *c = ((function_t *)o)->code;
        if (c->source != V_UNDEFINED && c->source_end > c->source_start)
        {
            /* The source is a cell of UTF-8 */
            string_t *raw = pointer_of(c->source);
            value_t text = str_new(js, (const char *)raw->u.narrow + c->source_start,
                                   c->source_end - c->source_start);
            if (text == V_EXCEPTION)
                return text;
            if (c->flags & CODE_SCRIPT)
                return text;
            /* The Function constructor: its source starts at the parameters */
            if (raw->length && raw->u.narrow[0] == '(' && c->source_start == 0)
                return js_format(js, "function anonymous%v", text);
            return text;
        }
    }
    value_t name = V_UNDEFINED;
    if (class_of(o) == CLASS_NATIVE)
    {
        entry_t *e = prop_find(js, o, js->names[A_name]);
        if (e && !(e->flags & PROP_ACCESSOR) && is_string(e->value))
            name = e->value;
    }
    return js_format(js, "function %v() { [native code] }",
                     name == V_UNDEFINED ? js->names[A_empty] : name);
}

NATIVE(function_has_instance)
{
    UNUSED;
    int r = ordinary_has_instance(js, self, arg(argc, argv, 0));
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(throw_type_error)
{
    UNUSED;
    return js_throw_error(js, ERR_TYPE,
                          "'caller', 'callee', and 'arguments' properties may not be accessed on "
                          "strict mode functions or the arguments objects for calls to them");
}

/* Error */

static const char *const error_names[] = {"Error",          "EvalError",     "RangeError",
                                          "ReferenceError", "SyntaxError",   "TypeError",
                                          "URIError",       "AggregateError"};
static const int error_protos[] = {PROTO_ERROR,           PROTO_EVAL_ERROR,     PROTO_RANGE_ERROR,
                                   PROTO_REFERENCE_ERROR, PROTO_SYNTAX_ERROR,   PROTO_TYPE_ERROR,
                                   PROTO_URI_ERROR,       PROTO_AGGREGATE_ERROR};

/* new Error(message, options) and friends; magic is the kind */
NATIVE(error_constructor)
{
    UNUSED;
    value_t nt = is_undefined(js->new_target) ? V_UNDEFINED : js->new_target;
    object_t *proto = is_undefined(nt) ? js->protos[error_protos[magic]]
                                       : js_proto_from(js, nt, error_protos[magic]);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_ERROR, sizeof(object_t));
    if (!o)
        return js_throw_memory(js);
    value_t result = v_object(o);
    js_root(js, &result);
    int at = 0;
    value_t errors = V_UNDEFINED;
    if (magic == ERR_AGGREGATE)
        errors = arg(argc, argv, at++);
    value_t message = arg(argc, argv, at), options = arg(argc, argv, at + 1);
    if (!is_undefined(message))
    {
        value_t s = js_to_string(js, message);
        if (s == V_EXCEPTION)
            goto failed;
        js_define(js, o, js->names[A_message], s, PROP_HIDDEN);
    }
    if (is_object(options))
    {
        int has = obj_has_property(js, object_of(options), js->names[A_cause]);
        if (has < 0)
            goto failed;
        if (has)
        {
            value_t cause = js_get(js, options, js->names[A_cause]);
            if (cause == V_EXCEPTION)
                goto failed;
            js_define(js, o, js->names[A_cause], cause, PROP_HIDDEN);
        }
    }
    if (magic == ERR_AGGREGATE)
    {
        value_t list = iterable_to_array(js, errors);
        if (list == V_EXCEPTION)
            goto failed;
        js_define(js, o, js->names[A_errors], list, PROP_HIDDEN);
    }
    error_capture_stack(js, o);
    js_unroot(js, 1);
    return result;
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(error_to_string)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE, "Error.prototype.toString called on non-object");
    value_t name = js_get(js, self, js->names[A_name]);
    if (name == V_EXCEPTION)
        return name;
    name = is_undefined(name) ? js->names[A_Error] : js_to_string(js, name);
    if (name == V_EXCEPTION)
        return name;
    js_root(js, &name);
    value_t message = js_get(js, self, js->names[A_message]);
    if (message != V_EXCEPTION)
        message = is_undefined(message) ? js->names[A_empty] : js_to_string(js, message);
    js_unroot(js, 1);
    if (message == V_EXCEPTION)
        return message;
    if (!str_length(name))
        return message;
    if (!str_length(message))
        return name;
    return js_format(js, "%v: %v", name, message);
}

NATIVE(error_capture_stack_trace)
{
    UNUSED;
    value_t o = arg(argc, argv, 0);
    if (!is_object(o))
        return js_throw_error(js, ERR_TYPE, "Invalid argument");
    error_capture_stack(js, object_of(o));
    return V_UNDEFINED;
}

/* Symbol */

value_t symbol_new(js_t *js, value_t description, bool is_private)
{
    symbol_t *s = gc_alloc(js, CELL_SYMBOL, sizeof(symbol_t));
    if (!s)
        return js_throw_memory(js);
    s->description = description;
    s->cell.bits = is_private ? 1 : 0;
    return MAKE(TAG_SYMBOL, (uintptr_t)s);
}

NATIVE(symbol_constructor)
{
    UNUSED;
    if (!is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Symbol is not a constructor");
    value_t d = arg(argc, argv, 0);
    if (!is_undefined(d))
    {
        d = js_to_string(js, d);
        if (d == V_EXCEPTION)
            return d;
    }
    return symbol_new(js, d, false);
}

static value_t this_symbol(js_t *js, value_t self)
{
    if (is_symbol(self))
        return self;
    if (is_object(self) && class_of(object_of(self)) == CLASS_SYMBOL)
        return ((wrapper_t *)object_of(self))->value;
    return js_throw_error(js, ERR_TYPE, "%v is not a symbol", self);
}

NATIVE(symbol_to_string)
{
    UNUSED;
    value_t s = this_symbol(js, self);
    if (s == V_EXCEPTION)
        return s;
    symbol_t *sym = pointer_of(s);
    return js_format(js, "Symbol(%v)",
                     is_undefined(sym->description) ? js->names[A_empty] : sym->description);
}

NATIVE(symbol_value_of)
{
    UNUSED;
    return this_symbol(js, self);
}

NATIVE(symbol_description)
{
    UNUSED;
    value_t s = this_symbol(js, self);
    if (s == V_EXCEPTION)
        return s;
    return ((symbol_t *)pointer_of(s))->description;
}

NATIVE(symbol_for)
{
    UNUSED;
    value_t key = js_to_string(js, arg(argc, argv, 0));
    if (key == V_EXCEPTION)
        return key;
    key = atom_of(js, key);
    if (key == V_EXCEPTION)
        return key;
    object_t *r = object_of(js->registry);
    entry_t *e = prop_find(js, r, key);
    if (e)
        return e->value;
    js_root(js, &key);
    value_t s = symbol_new(js, key, false);
    js_unroot(js, 1);
    if (s == V_EXCEPTION)
        return s;
    ((symbol_t *)pointer_of(s))->registered = true;
    if (!prop_add(js, r, key, s, PROP_DEFAULT))
        return js_throw_memory(js);
    return s;
}

NATIVE(symbol_key_for)
{
    UNUSED;
    value_t s = arg(argc, argv, 0);
    if (!is_symbol(s))
        return js_throw_error(js, ERR_TYPE, "%v is not a symbol", s);
    symbol_t *sym = pointer_of(s);
    return sym->registered ? sym->description : V_UNDEFINED;
}

/* Boolean */

NATIVE(boolean_constructor)
{
    UNUSED;
    value_t b = v_bool(js_truthy(arg(argc, argv, 0)));
    if (is_undefined(js->new_target))
        return b;
    object_t *proto = js_proto_from(js, js->new_target, PROTO_BOOLEAN);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_BOOLEAN, sizeof(wrapper_t));
    if (!o)
        return js_throw_memory(js);
    ((wrapper_t *)o)->value = b;
    return v_object(o);
}

static value_t this_boolean(js_t *js, value_t self)
{
    if (is_bool(self))
        return self;
    if (is_object(self) && class_of(object_of(self)) == CLASS_BOOLEAN)
        return ((wrapper_t *)object_of(self))->value;
    return js_throw_error(js, ERR_TYPE, "Boolean.prototype method called on incompatible %v", self);
}

NATIVE(boolean_to_string)
{
    UNUSED;
    value_t b = this_boolean(js, self);
    if (b == V_EXCEPTION)
        return b;
    return js->names[b == V_TRUE ? A_true : A_false];
}

NATIVE(boolean_value_of)
{
    UNUSED;
    return this_boolean(js, self);
}

/* Global functions */

NATIVE(global_eval)
{
    UNUSED;
    value_t x = arg(argc, argv, 0);
    if (!is_string(x))
        return x;
    return js_eval_script(js, x, "eval", true);
}

NATIVE(global_is_nan)
{
    UNUSED;
    num_t x;
    if (js_to_number(js, arg(argc, argv, 0), &x) < 0)
        return V_EXCEPTION;
    return v_bool(magic ? num_is_finite(x) : num_is_nan(x));
}

/* parseFloat: the longest prefix that is a number */
NATIVE(global_parse_float)
{
    UNUSED;
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js);
    uint32_t i = 0;
    while (i < f->length && js_white_space(str_at(f, i)))
        ++i;
    char text[400];
    uint32_t n = 0;
    while (i < f->length && n + 1 < sizeof(text))
    {
        uint16_t c = str_at(f, i);
        if (c >= 128)
            break;
        text[n++] = (char)c;
        ++i;
    }
    text[n] = '\0';
    uint32_t start = 0;
    bool negative = false;
    if (n && (text[0] == '+' || text[0] == '-'))
    {
        negative = text[0] == '-';
        start = 1;
    }
    const char *inf = "Infinity";
    uint32_t k = 0;
    while (k < 8 && start + k < n && text[start + k] == inf[k])
        ++k;
    if (k == 8)
        return v_num(negative ? (NUM_SIGN | NUM_INFINITY) : NUM_INFINITY);
    /* Digits, a point, digits, an exponent */
    uint32_t e = start;
    bool digits = false;
    while (e < n && text[e] >= '0' && text[e] <= '9')
        ++e, digits = true;
    if (e < n && text[e] == '.')
    {
        ++e;
        while (e < n && text[e] >= '0' && text[e] <= '9')
            ++e, digits = true;
    }
    if (!digits)
        return v_num(NUM_NAN);
    if (e < n && (text[e] | 0x20) == 'e')
    {
        uint32_t x = e + 1;
        if (x < n && (text[x] == '+' || text[x] == '-'))
            ++x;
        if (x < n && text[x] >= '0' && text[x] <= '9')
        {
            while (x < n && text[x] >= '0' && text[x] <= '9')
                ++x;
            e = x;
        }
    }
    uint32_t used;
    num_t v = num_parse(text + start, e - start, &used);
    return v_number(negative ? num_negate(v) : v);
}

NATIVE(global_parse_int)
{
    UNUSED;
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    int32_t radix;
    int r = js_to_int32(js, arg(argc, argv, 1), &radix);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js);
    uint32_t i = 0;
    while (i < f->length && js_white_space(str_at(f, i)))
        ++i;
    bool negative = false;
    if (i < f->length && (str_at(f, i) == '+' || str_at(f, i) == '-'))
        negative = str_at(f, i++) == '-';
    bool strip = true;
    if (radix)
    {
        if (radix < 2 || radix > 36)
            return v_num(NUM_NAN);
        if (radix != 16)
            strip = false;
    }
    else
        radix = 10;
    if (strip && i + 1 < f->length && str_at(f, i) == '0' && (str_at(f, i + 1) | 0x20) == 'x')
    {
        i += 2;
        radix = 16;
    }
    char text[1100];
    uint32_t n = 0;
    while (i < f->length && n + 1 < sizeof(text))
    {
        uint16_t c = str_at(f, i);
        int d = c >= '0' && c <= '9'                       ? c - '0'
                : ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') ? (c | 0x20) - 'a' + 10
                                                           : 99;
        if (d >= radix)
            break;
        text[n++] = (char)c;
        ++i;
    }
    if (!n)
        return v_num(NUM_NAN);
    uint32_t used;
    num_t v =
        radix == 10 ? num_parse(text, n, &used) : num_parse_radix(text, n, (uint32_t)radix, &used);
    return v_number(negative ? num_negate(v) : v);
}

/* URIs: magic bit 0 component, bit 1 decode */
static bool uri_reserved(uint16_t c)
{
    const char *r = ";/?:@&=+$,#";
    for (; *r; ++r)
        if (c == (uint16_t)*r)
            return true;
    return false;
}

static bool uri_unescaped(uint16_t c)
{
    if (((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9'))
        return true;
    const char *m = "-_.!~*'()";
    for (; *m; ++m)
        if (c == (uint16_t)*m)
            return true;
    return false;
}

static value_t uri_error(js_t *js)
{
    return js_throw_error(js, ERR_URI, "URI malformed");
}

NATIVE(global_uri)
{
    UNUSED;
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js);
    bool component = magic & 1, decode = magic & 2;
    builder_t b;
    builder_init(js, &b);
    static const char hex[] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        if (!decode)
        {
            if (uri_unescaped(c) || (!component && uri_reserved(c)))
            {
                builder_unit(&b, c);
                continue;
            }
            uint32_t cp = c;
            if (c >= 0xDC00 && c <= 0xDFFF)
                return builder_free(&b), uri_error(js);
            if (c >= 0xD800 && c <= 0xDBFF)
            {
                if (i + 1 >= f->length || str_at(f, i + 1) < 0xDC00 || str_at(f, i + 1) > 0xDFFF)
                    return builder_free(&b), uri_error(js);
                cp = 0x10000 + ((c - 0xD800) << 10) + (str_at(f, ++i) - 0xDC00);
            }
            char utf8[4];
            uint32_t n = utf8_encode(cp, utf8);
            for (uint32_t k = 0; k < n; ++k)
            {
                builder_unit(&b, '%');
                builder_unit(&b, (uint8_t)hex[(uint8_t)utf8[k] >> 4]);
                builder_unit(&b, (uint8_t)hex[(uint8_t)utf8[k] & 15]);
            }
            continue;
        }
        if (c != '%')
        {
            builder_unit(&b, c);
            continue;
        }
        uint32_t start = i;
        int h1 = i + 2 < f->length ? (int)str_at(f, i + 1) : -1,
            h2 = i + 2 < f->length ? (int)str_at(f, i + 2) : -1;
        int v1 = h1 >= '0' && h1 <= '9'                       ? h1 - '0'
                 : ((h1 | 0x20) >= 'a' && (h1 | 0x20) <= 'f') ? (h1 | 0x20) - 'a' + 10
                                                              : -1;
        int v2 = h2 >= '0' && h2 <= '9'                       ? h2 - '0'
                 : ((h2 | 0x20) >= 'a' && (h2 | 0x20) <= 'f') ? (h2 | 0x20) - 'a' + 10
                                                              : -1;
        if (v1 < 0 || v2 < 0)
            return builder_free(&b), uri_error(js);
        uint32_t byte = (uint32_t)(v1 * 16 + v2);
        i += 2;
        if (byte < 0x80)
        {
            if (!component && uri_reserved((uint16_t)byte))
                for (uint32_t k = start; k <= i; ++k)
                    builder_unit(&b, str_at(f, k));
            else
                builder_unit(&b, (uint16_t)byte);
            continue;
        }
        uint32_t n = (byte & 0xE0) == 0xC0   ? 2
                     : (byte & 0xF0) == 0xE0 ? 3
                     : (byte & 0xF8) == 0xF0 ? 4
                                             : 0;
        if (!n)
            return builder_free(&b), uri_error(js);
        uint8_t bytes[4] = {(uint8_t)byte};
        for (uint32_t k = 1; k < n; ++k)
        {
            if (i + 3 > f->length - 0 || i + 3 >= f->length + 1 || str_at(f, i + 1) != '%')
                return builder_free(&b), uri_error(js);
            int a = str_at(f, i + 2), z = str_at(f, i + 3);
            int x1 = a >= '0' && a <= '9'                       ? a - '0'
                     : ((a | 0x20) >= 'a' && (a | 0x20) <= 'f') ? (a | 0x20) - 'a' + 10
                                                                : -1;
            int x2 = z >= '0' && z <= '9'                       ? z - '0'
                     : ((z | 0x20) >= 'a' && (z | 0x20) <= 'f') ? (z | 0x20) - 'a' + 10
                                                                : -1;
            if (x1 < 0 || x2 < 0 || ((x1 * 16 + x2) & 0xC0) != 0x80)
                return builder_free(&b), uri_error(js);
            bytes[k] = (uint8_t)(x1 * 16 + x2);
            i += 3;
        }
        uint32_t at = 0;
        uint32_t cp = utf8_decode(bytes, n, &at);
        uint32_t min = n == 2 ? 0x80 : n == 3 ? 0x800 : 0x10000;
        if (at != n || cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return builder_free(&b), uri_error(js);
        builder_code_point(&b, cp);
    }
    return builder_finish(&b);
}

/* escape and unescape of Annex B: magic 0 escape */
NATIVE(global_escape)
{
    UNUSED;
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js);
    builder_t b;
    builder_init(js, &b);
    static const char hex[] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        if (!magic)
        {
            bool plain = ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') ||
                         c == '@' || c == '*' || c == '_' || c == '+' || c == '-' || c == '.' ||
                         c == '/';
            if (plain)
                builder_unit(&b, c);
            else if (c < 256)
            {
                builder_unit(&b, '%');
                builder_unit(&b, (uint8_t)hex[c >> 4]);
                builder_unit(&b, (uint8_t)hex[c & 15]);
            }
            else
            {
                builder_ascii(&b, "%u");
                for (int k = 12; k >= 0; k -= 4)
                    builder_unit(&b, (uint8_t)hex[(c >> k) & 15]);
            }
            continue;
        }
        if (c == '%')
        {
            uint32_t digits = i + 1 < f->length && str_at(f, i + 1) == 'u' ? 4 : 2;
            uint32_t from = i + (digits == 4 ? 2 : 1);
            if (from + digits <= f->length)
            {
                uint32_t v = 0;
                bool ok = true;
                for (uint32_t k = 0; k < digits; ++k)
                {
                    uint16_t h = str_at(f, from + k);
                    int x = h >= '0' && h <= '9'                       ? h - '0'
                            : ((h | 0x20) >= 'a' && (h | 0x20) <= 'f') ? (h | 0x20) - 'a' + 10
                                                                       : -1;
                    if (x < 0)
                        ok = false;
                    v = v * 16 + (uint32_t)(x < 0 ? 0 : x);
                }
                if (ok)
                {
                    builder_unit(&b, (uint16_t)v);
                    i = from + digits - 1;
                    continue;
                }
            }
        }
        builder_unit(&b, c);
    }
    return builder_finish(&b);
}

/* The setup */

void init_object(js_t *js)
{
    object_t *proto = js->protos[PROTO_OBJECT];
    object_t *ctor = make_constructor(js, "Object", object_constructor, 1, proto, 0);
    js->ctors[CTOR_OBJECT] = ctor;
    js_method(js, ctor, "assign", object_assign, 2, 0);
    js_method(js, ctor, "create", object_create, 2, 0);
    js_method(js, ctor, "defineProperty", object_define_property, 3, 0);
    js_method(js, ctor, "defineProperties", object_define_properties, 2, 0);
    js_method(js, ctor, "entries", object_keys, 1, 2);
    js_method(js, ctor, "freeze", object_freeze, 1, 1);
    js_method(js, ctor, "fromEntries", object_from_entries, 1, 0);
    js_method(js, ctor, "getOwnPropertyDescriptor", object_get_own_property_descriptor, 2, 0);
    js_method(js, ctor, "getOwnPropertyDescriptors", object_get_own_property_descriptors, 1, 0);
    js_method(js, ctor, "getOwnPropertyNames", object_get_own_property_names, 1, 0);
    js_method(js, ctor, "getOwnPropertySymbols", object_get_own_property_names, 1, 1);
    js_method(js, ctor, "getPrototypeOf", object_get_prototype_of, 1, 0);
    js_method(js, ctor, "groupBy", object_group_by, 2, 0);
    js_method(js, ctor, "hasOwn", object_has_own, 2, 0);
    js_method(js, ctor, "is", object_is, 2, 0);
    js_method(js, ctor, "isExtensible", object_is_extensible, 1, 0);
    js_method(js, ctor, "isFrozen", object_is_frozen, 1, 1);
    js_method(js, ctor, "isSealed", object_is_frozen, 1, 0);
    js_method(js, ctor, "keys", object_keys, 1, 0);
    js_method(js, ctor, "preventExtensions", object_prevent_extensions, 1, 0);
    js_method(js, ctor, "seal", object_freeze, 1, 0);
    js_method(js, ctor, "setPrototypeOf", object_set_prototype_of, 2, 0);
    js_method(js, ctor, "values", object_keys, 1, 1);

    js_method(js, proto, "hasOwnProperty", proto_has_own_property, 1, 0);
    js_method(js, proto, "isPrototypeOf", proto_is_prototype_of, 1, 0);
    js_method(js, proto, "propertyIsEnumerable", proto_property_is_enumerable, 1, 0);
    js_method(js, proto, "toLocaleString", proto_to_locale_string, 0, 0);
    js_method(js, proto, "toString", proto_to_string, 0, 0);
    js_method(js, proto, "valueOf", proto_value_of, 0, 0);
    js_method(js, proto, "get __proto__", proto_get_proto, 0, 0);
    js_method(js, proto, "set __proto__", proto_set_proto, 1, 0);
    js_method(js, proto, "__defineGetter__", proto_define_accessor, 2, 0);
    js_method(js, proto, "__defineSetter__", proto_define_accessor, 2, 1);
    js_method(js, proto, "__lookupGetter__", proto_lookup_accessor, 1, 0);
    js_method(js, proto, "__lookupSetter__", proto_lookup_accessor, 1, 1);
}

void init_function(js_t *js)
{
    object_t *proto = js->protos[PROTO_FUNCTION];
    object_t *ctor = make_constructor(js, "Function", function_constructor, 1, proto, 0);
    js->ctors[CTOR_FUNCTION] = ctor;
    js_define(js, proto, js->names[A_length], v_int(0), PROP_CONFIGURABLE);
    js_define(js, proto, js->names[A_name], js->names[A_empty], PROP_CONFIGURABLE);
    js_method(js, proto, "apply", function_apply, 2, 0);
    js_method(js, proto, "bind", function_bind, 1, 0);
    js_method(js, proto, "call", function_call, 1, 0);
    js_method(js, proto, "toString", function_to_string, 0, 0);
    value_t has_instance = native_new(js, function_has_instance, "[Symbol.hasInstance]", 1, 0);
    js->function_has_instance = has_instance;
    js_define(js, proto, js->symbols[SYM_HAS_INSTANCE], has_instance, 0);
    value_t thrower = native_new(js, throw_type_error, "", 0, 0);
    js->throw_type_error = thrower;
    if (thrower != V_EXCEPTION)
    {
        object_of(thrower)->flags &= (uint16_t)~OBJECT_EXTENSIBLE;
        js_define(js, object_of(thrower), js->names[A_length], v_int(0), 0);
        js_define(js, object_of(thrower), js->names[A_name], js->names[A_empty], 0);
        js_define_accessor(js, proto, js->names[A_caller], thrower, thrower, PROP_CONFIGURABLE);
        js_define_accessor(js, proto, js->names[A_arguments], thrower, thrower, PROP_CONFIGURABLE);
    }

    /* The constructors of generator and async functions are not globals */
    static const struct
    {
        const char *name;
        int proto, kind;
    } kinds[] = {{"GeneratorFunction", PROTO_GENERATOR_FUNCTION, FUNCTION_GENERATOR},
                 {"AsyncFunction", PROTO_ASYNC_FUNCTION, FUNCTION_ASYNC},
                 {"AsyncGeneratorFunction", PROTO_ASYNC_GENERATOR_FUNCTION,
                  FUNCTION_ASYNC | FUNCTION_GENERATOR}};
    for (int i = 0; i < 3; ++i)
    {
        value_t f = native_new(js, function_constructor, kinds[i].name, 1, kinds[i].kind);
        if (f == V_EXCEPTION)
            continue;
        object_t *c = object_of(f);
        c->flags |= OBJECT_CONSTRUCTOR;
        c->proto = ctor;
        object_t *p = js->protos[kinds[i].proto];
        js_define(js, c, js->names[A_prototype], v_object(p), 0);
        js_define(js, p, js->names[A_constructor], f, PROP_CONFIGURABLE);
        define_tag(js, p, kinds[i].name);
    }
    object_t *gf = js->protos[PROTO_GENERATOR_FUNCTION],
             *agf = js->protos[PROTO_ASYNC_GENERATOR_FUNCTION];
    js_define(js, gf, js->names[A_prototype], v_object(js->protos[PROTO_GENERATOR]),
              PROP_CONFIGURABLE);
    js_define(js, js->protos[PROTO_GENERATOR], js->names[A_constructor], v_object(gf),
              PROP_CONFIGURABLE);
    js_define(js, agf, js->names[A_prototype], v_object(js->protos[PROTO_ASYNC_GENERATOR]),
              PROP_CONFIGURABLE);
    js_define(js, js->protos[PROTO_ASYNC_GENERATOR], js->names[A_constructor], v_object(agf),
              PROP_CONFIGURABLE);
}

void init_error(js_t *js)
{
    object_t *base = 0;
    for (int i = 0; i <= ERR_AGGREGATE; ++i)
    {
        object_t *proto = js->protos[error_protos[i]];
        value_t f =
            native_new(js, error_constructor, error_names[i], i == ERR_AGGREGATE ? 2 : 1, i);
        if (f == V_EXCEPTION)
            return;
        object_t *c = object_of(f);
        c->flags |= OBJECT_CONSTRUCTOR;
        if (base)
            c->proto = base;
        js_define(js, c, js->names[A_prototype], v_object(proto), 0);
        js_define(js, proto, js->names[A_constructor], f, PROP_HIDDEN);
        value_t name = atom_new(js, error_names[i]);
        js_define(js, proto, js->names[A_name], name, PROP_HIDDEN);
        js_define(js, proto, js->names[A_message], js->names[A_empty], PROP_HIDDEN);
        js_define(js, js->global, name, f, PROP_HIDDEN);
        if (!i)
        {
            base = c;
            js_method(js, proto, "toString", error_to_string, 0, 0);
            js_method(js, c, "captureStackTrace", error_capture_stack_trace, 1, 0);
        }
    }
}

void init_symbol(js_t *js)
{
    object_t *proto = js->protos[PROTO_SYMBOL];
    object_t *ctor = make_constructor(js, "Symbol", symbol_constructor, 0, proto, 0);
    static const char *const names[] = {"asyncIterator", "hasInstance", "isConcatSpreadable",
                                        "iterator",      "match",       "matchAll",
                                        "replace",       "search",      "species",
                                        "split",         "toPrimitive", "toStringTag",
                                        "unscopables"};
    for (int i = 0; i < SYM_COUNT; ++i)
        define_value(js, ctor, names[i], js->symbols[i], 0);
    js_method(js, ctor, "for", symbol_for, 1, 0);
    js_method(js, ctor, "keyFor", symbol_key_for, 1, 0);
    js_method(js, proto, "toString", symbol_to_string, 0, 0);
    js_method(js, proto, "valueOf", symbol_value_of, 0, 0);
    js_method(js, proto, "get description", symbol_description, 0, 0);
    value_t to_primitive = native_new(js, symbol_value_of, "[Symbol.toPrimitive]", 1, 0);
    js_define(js, proto, js->symbols[SYM_TO_PRIMITIVE], to_primitive, PROP_CONFIGURABLE);
    define_tag(js, proto, "Symbol");

    object_t *bproto = js->protos[PROTO_BOOLEAN];
    make_constructor(js, "Boolean", boolean_constructor, 1, bproto, 0);
    js_method(js, bproto, "toString", boolean_to_string, 0, 0);
    js_method(js, bproto, "valueOf", boolean_value_of, 0, 0);
}

void init_global(js_t *js)
{
    object_t *g = js->global;
    js_define(js, g, js->names[A_globalThis], v_object(g), PROP_HIDDEN);
    js_define(js, g, js->names[A_undefined], V_UNDEFINED, 0);
    js_define(js, g, js->names[A_NaN], NUM_NAN, 0);
    js_define(js, g, js->names[A_Infinity], NUM_INFINITY, 0);
    js_method(js, g, "eval", global_eval, 1, 0);
    js->eval_function = js_get(js, v_object(g), js->names[A_eval]);
    js_method(js, g, "isNaN", global_is_nan, 1, 0);
    js_method(js, g, "isFinite", global_is_nan, 1, 1);
    js_method(js, g, "parseFloat", global_parse_float, 1, 0);
    js_method(js, g, "parseInt", global_parse_int, 2, 0);
    js_method(js, g, "encodeURI", global_uri, 1, 0);
    js_method(js, g, "encodeURIComponent", global_uri, 1, 1);
    js_method(js, g, "decodeURI", global_uri, 1, 2);
    js_method(js, g, "decodeURIComponent", global_uri, 1, 3);
    js_method(js, g, "escape", global_escape, 1, 0);
    js_method(js, g, "unescape", global_escape, 1, 1);
}
