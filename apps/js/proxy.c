#include "js/engine.h"

/* Proxy and Reflect, and CopyDataProperties

   Each internal method of a proxy asks its handler for a trap, falls back on the target
   without one, and checks what the trap answered against the invariants of the target. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

typedef struct
{
    object_t object;
    value_t target, handler; /* null both once revoked */
} proxy_t;

static void proxy_mark(js_t *js, object_t *o)
{
    proxy_t *p = (proxy_t *)o;
    gc_mark_value(js, p->target);
    gc_mark_value(js, p->handler);
}

/* The trap of the handler: a function, undefined without one, or V_EXCEPTION */
static value_t trap_of(js_t *js, object_t *o, const char *name, value_t *target, value_t *handler)
{
    proxy_t *p = (proxy_t *)o;
    if (js_stack_low(js))
        return js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
    if (!is_object(p->handler))
        return js_throw_error(js, ERR_TYPE, "Cannot perform '%s' on a proxy that has been revoked",
                              name);
    *target = p->target;
    *handler = p->handler;
    value_t key = atom_new(js, name);
    if (key == V_EXCEPTION)
        return key;
    value_t trap = js_get_method(js, *handler, key);
    if (trap == V_EXCEPTION)
        return trap;
    if (!is_undefined(trap) && !js_is_callable(trap))
        return js_throw_error(
            js, ERR_TYPE, "%v returned for property '%s' of object '#<Object>' is not a function",
            trap, name);
    return trap;
}

static value_t key_value(js_t *js, key_t key)
{
    return key_is_index(key) ? key_to_value(js, key) : key;
}

/* Roots for a trap call: target, handler, trap */
typedef struct
{
    value_t target, handler, trap;
} trap_t;

static bool open_trap(js_t *js, object_t *o, const char *name, trap_t *t)
{
    t->target = t->handler = t->trap = V_UNDEFINED;
    js_root(js, &t->target);
    js_root(js, &t->handler);
    js_root(js, &t->trap);
    t->trap = trap_of(js, o, name, &t->target, &t->handler);
    return t->trap != V_EXCEPTION;
}

static void close_trap(js_t *js)
{
    js_unroot(js, 3);
}

/* IsCompatiblePropertyDescriptor */
static bool compatible(js_t *js, bool extensible, const descriptor_t *d, int has_current,
                       const descriptor_t *current)
{
    if (!has_current)
        return extensible;
    if (current->configurable == 1)
        return true;
    if (d->configurable == 1)
        return false;
    if (d->enumerable != -1 && d->enumerable != current->enumerable)
        return false;
    bool d_generic =
        d->value == V_NONE && d->writable == -1 && d->get == V_NONE && d->set == V_NONE;
    if (d_generic)
        return true;
    bool current_accessor = current->get != V_NONE || current->set != V_NONE;
    bool d_accessor = d->get != V_NONE || d->set != V_NONE;
    if (current_accessor != d_accessor)
        return false;
    if (current_accessor)
    {
        if (d->get != V_NONE && !js_same_value(js, d->get, current->get))
            return false;
        if (d->set != V_NONE && !js_same_value(js, d->set, current->set))
            return false;
        return true;
    }
    if (current->writable != 1)
    {
        if (d->writable == 1)
            return false;
        if (d->value != V_NONE && !js_same_value(js, d->value, current->value))
            return false;
    }
    return true;
}

static int falsish(js_t *js, bool strict, const char *trap, key_t key)
{
    if (!strict)
        return 0;
    if (key == V_NONE)
        js_throw_error(js, ERR_TYPE, "'%s' on proxy: trap returned falsish", trap);
    else
        js_throw_error(js, ERR_TYPE, "'%s' on proxy: trap returned falsish for property '%k'", trap,
                       key);
    return -1;
}

static value_t proxy_get_proto(js_t *js, object_t *o)
{
    trap_t t;
    value_t result = V_EXCEPTION;
    if (!open_trap(js, o, "getPrototypeOf", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_get_prototype(js, object_of(t.target));
        goto done;
    }
    value_t proto = js_call(js, t.trap, t.handler, 1, &t.target);
    if (proto == V_EXCEPTION)
        goto done;
    if (!is_object(proto) && proto != V_NULL)
    {
        js_throw_error(js, ERR_TYPE,
                       "'getPrototypeOf' on proxy: trap returned neither object nor null");
        goto done;
    }
    js_root(js, &proto);
    int extensible = obj_is_extensible(js, object_of(t.target));
    value_t target_proto =
        extensible == 0 ? obj_get_prototype(js, object_of(t.target)) : V_UNDEFINED;
    js_unroot(js, 1);
    if (extensible < 0 || target_proto == V_EXCEPTION)
        goto done;
    if (!extensible && !js_same_value(js, proto, target_proto))
    {
        js_throw_error(js, ERR_TYPE,
                       "'getPrototypeOf' on proxy: proxy target is non-extensible but the trap did "
                       "not return its "
                       "actual prototype");
        goto done;
    }
    result = proto;
done:
    close_trap(js);
    return result;
}

static int proxy_set_proto(js_t *js, object_t *o, value_t proto)
{
    trap_t t;
    int result = -1;
    js_root(js, &proto);
    if (!open_trap(js, o, "setPrototypeOf", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_set_prototype(js, object_of(t.target), proto);
        goto done;
    }
    value_t args[2] = {t.target, proto};
    value_t r = js_call(js, t.trap, t.handler, 2, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!js_truthy(r))
    {
        result = 0;
        goto done;
    }
    int extensible = obj_is_extensible(js, object_of(t.target));
    if (extensible < 0)
        goto done;
    if (!extensible)
    {
        value_t target_proto = obj_get_prototype(js, object_of(t.target));
        if (target_proto == V_EXCEPTION)
            goto done;
        if (!js_same_value(js, proto, target_proto))
        {
            js_throw_error(js, ERR_TYPE,
                           "'setPrototypeOf' on proxy: trap returned truish for setting a new "
                           "prototype on the "
                           "non-extensible proxy target");
            goto done;
        }
    }
    result = 1;
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

static int proxy_is_extensible(js_t *js, object_t *o)
{
    trap_t t;
    int result = -1;
    if (!open_trap(js, o, "isExtensible", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_is_extensible(js, object_of(t.target));
        goto done;
    }
    value_t r = js_call(js, t.trap, t.handler, 1, &t.target);
    if (r == V_EXCEPTION)
        goto done;
    int target_result = obj_is_extensible(js, object_of(t.target));
    if (target_result < 0)
        goto done;
    if (js_truthy(r) != (target_result == 1))
    {
        js_throw_error(
            js, ERR_TYPE,
            "'isExtensible' on proxy: trap result does not reflect extensibility of proxy "
            "target (which is '%s')",
            target_result ? "true" : "false");
        goto done;
    }
    result = target_result;
done:
    close_trap(js);
    return result;
}

static int proxy_prevent_extensions(js_t *js, object_t *o)
{
    trap_t t;
    int result = -1;
    if (!open_trap(js, o, "preventExtensions", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_prevent_extensions(js, object_of(t.target));
        goto done;
    }
    value_t r = js_call(js, t.trap, t.handler, 1, &t.target);
    if (r == V_EXCEPTION)
        goto done;
    if (js_truthy(r))
    {
        int extensible = obj_is_extensible(js, object_of(t.target));
        if (extensible < 0)
            goto done;
        if (extensible)
        {
            js_throw_error(
                js, ERR_TYPE,
                "'preventExtensions' on proxy: trap returned truish but the proxy target is "
                "extensible");
            goto done;
        }
        result = 1;
    }
    else
        result = 0;
done:
    close_trap(js);
    return result;
}

static int proxy_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    trap_t t;
    int result = -1;
    js_root(js, &key);
    if (!open_trap(js, o, "getOwnPropertyDescriptor", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_get_own_property(js, object_of(t.target), key, d);
        goto done;
    }
    value_t args[2] = {t.target, key_value(js, key)};
    value_t r = args[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 2, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!is_object(r) && !is_undefined(r))
    {
        js_throw_error(js, ERR_TYPE,
                       "'getOwnPropertyDescriptor' on proxy: trap returned neither object nor "
                       "undefined for property "
                       "'%k'",
                       key);
        goto done;
    }
    js_root(js, &r);
    descriptor_t target_d;
    int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
    js_root(js, &target_d.value);
    js_root(js, &target_d.get);
    js_root(js, &target_d.set);
    int extensible = has < 0 ? -1 : obj_is_extensible(js, object_of(t.target));
    if (has < 0 || extensible < 0)
        goto done2;
    if (is_undefined(r))
    {
        if (has && target_d.configurable != 1)
        {
            js_throw_error(js, ERR_TYPE,
                           "'getOwnPropertyDescriptor' on proxy: trap returned undefined for "
                           "property '%k' which is "
                           "non-configurable in the proxy target",
                           key);
            goto done2;
        }
        if (has && !extensible)
        {
            js_throw_error(js, ERR_TYPE,
                           "'getOwnPropertyDescriptor' on proxy: trap returned undefined for "
                           "property '%k' which "
                           "exists in the non-extensible proxy target",
                           key);
            goto done2;
        }
        descriptor_clear(d);
        result = 0;
        goto done2;
    }
    descriptor_t rd;
    if (to_descriptor(js, r, &rd) < 0)
        goto done2;
    /* CompletePropertyDescriptor */
    if (rd.get != V_NONE || rd.set != V_NONE)
    {
        if (rd.get == V_NONE)
            rd.get = V_UNDEFINED;
        if (rd.set == V_NONE)
            rd.set = V_UNDEFINED;
    }
    else
    {
        if (rd.value == V_NONE)
            rd.value = V_UNDEFINED;
        if (rd.writable == -1)
            rd.writable = 0;
    }
    if (rd.enumerable == -1)
        rd.enumerable = 0;
    if (rd.configurable == -1)
        rd.configurable = 0;
    if (!compatible(js, extensible, &rd, has, &target_d))
    {
        js_throw_error(js, ERR_TYPE,
                       "'getOwnPropertyDescriptor' on proxy: trap returned descriptor for property "
                       "'%k' that is "
                       "incompatible with the existing property in the proxy target",
                       key);
        goto done2;
    }
    if (!rd.configurable)
    {
        if (!has || target_d.configurable == 1)
        {
            js_throw_error(js, ERR_TYPE,
                           "'getOwnPropertyDescriptor' on proxy: trap reported non-configurability "
                           "for property '%k' "
                           "which is either non-existent or configurable in the proxy target",
                           key);
            goto done2;
        }
        if (rd.writable == 0 && target_d.writable == 1)
        {
            js_throw_error(
                js, ERR_TYPE,
                "'getOwnPropertyDescriptor' on proxy: trap reported non-configurable and writable "
                "for "
                "property '%k' which is non-configurable, non-writable in the proxy target",
                key);
            goto done2;
        }
    }
    *d = rd;
    result = 1;
done2:
    js_unroot(js, 4);
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

static int proxy_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                            bool throw_on_fail)
{
    trap_t t;
    int result = -1;
    js_root(js, &key);
    if (!open_trap(js, o, "defineProperty", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_define_own_property(js, object_of(t.target), key, d, throw_on_fail);
        goto done;
    }
    value_t args[3] = {t.target, key_value(js, key), V_UNDEFINED};
    js_root(js, &args[1]);
    args[2] = args[1] == V_EXCEPTION ? V_EXCEPTION : from_descriptor(js, d);
    value_t r = args[2] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 3, args);
    js_unroot(js, 1);
    if (r == V_EXCEPTION)
        goto done;
    if (!js_truthy(r))
    {
        result = falsish(js, throw_on_fail, "defineProperty", key);
        goto done;
    }
    descriptor_t target_d;
    int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
    js_root(js, &target_d.value);
    js_root(js, &target_d.get);
    js_root(js, &target_d.set);
    int extensible = has < 0 ? -1 : obj_is_extensible(js, object_of(t.target));
    if (has < 0 || extensible < 0)
        goto done2;
    bool setting_config_false = d->configurable == 0;
    if (!has)
    {
        if (!extensible)
        {
            js_throw_error(
                js, ERR_TYPE,
                "'defineProperty' on proxy: trap returned truish for adding property '%k'  to the "
                "non-extensible proxy target",
                key);
            goto done2;
        }
        if (setting_config_false)
        {
            js_throw_error(js, ERR_TYPE,
                           "'defineProperty' on proxy: trap returned truish for defining "
                           "non-configurable property "
                           "'%k' which is either non-existent or configurable in the proxy target",
                           key);
            goto done2;
        }
    }
    else
    {
        if (!compatible(js, extensible, d, has, &target_d))
        {
            js_throw_error(
                js, ERR_TYPE,
                "'defineProperty' on proxy: trap returned truish for adding property '%k'  that is "
                "incompatible with the existing property in the proxy target",
                key);
            goto done2;
        }
        if (setting_config_false && target_d.configurable == 1)
        {
            js_throw_error(js, ERR_TYPE,
                           "'defineProperty' on proxy: trap returned truish for defining "
                           "non-configurable property "
                           "'%k' which is either non-existent or configurable in the proxy target",
                           key);
            goto done2;
        }
        bool target_data = target_d.get == V_NONE && target_d.set == V_NONE;
        if (target_data && target_d.configurable == 0 && target_d.writable == 1 && d->writable == 0)
        {
            js_throw_error(js, ERR_TYPE,
                           "'defineProperty' on proxy: trap returned truish for defining "
                           "non-configurable property "
                           "'%k' which cannot be non-writable, unless there exists a corresponding "
                           "non-configurable, "
                           "non-writable own property of the target object.",
                           key);
            goto done2;
        }
    }
    result = 1;
done2:
    js_unroot(js, 3);
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

static int proxy_has(js_t *js, object_t *o, key_t key)
{
    trap_t t;
    int result = -1;
    js_root(js, &key);
    if (!open_trap(js, o, "has", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_has_property(js, object_of(t.target), key);
        goto done;
    }
    value_t args[2] = {t.target, key_value(js, key)};
    value_t r = args[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 2, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!js_truthy(r))
    {
        descriptor_t target_d;
        int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
        if (has < 0)
            goto done;
        if (has)
        {
            if (target_d.configurable != 1)
            {
                js_throw_error(js, ERR_TYPE,
                               "'has' on proxy: trap returned falsish for property '%k' which "
                               "exists in the proxy "
                               "target as non-configurable",
                               key);
                goto done;
            }
            int extensible = obj_is_extensible(js, object_of(t.target));
            if (extensible < 0)
                goto done;
            if (!extensible)
            {
                js_throw_error(js, ERR_TYPE,
                               "'has' on proxy: trap returned falsish for property '%k' but the "
                               "proxy target is not "
                               "extensible",
                               key);
                goto done;
            }
        }
        result = 0;
        goto done;
    }
    result = 1;
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

static value_t proxy_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    trap_t t;
    value_t result = V_EXCEPTION;
    js_root(js, &key);
    js_root(js, &receiver);
    if (!open_trap(js, o, "get", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_get(js, object_of(t.target), key, receiver);
        goto done;
    }
    value_t args[3] = {t.target, key_value(js, key), receiver};
    value_t r = args[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 3, args);
    if (r == V_EXCEPTION)
        goto done;
    js_root(js, &r);
    descriptor_t target_d;
    int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
    js_unroot(js, 1);
    if (has < 0)
        goto done;
    if (has && target_d.configurable == 0)
    {
        bool data = target_d.get == V_NONE && target_d.set == V_NONE;
        if (data && target_d.writable == 0 && !js_same_value(js, r, target_d.value))
        {
            js_throw_error(js, ERR_TYPE,
                           "'get' on proxy: property '%k' is a read-only and non-configurable data "
                           "property on the "
                           "proxy target but the proxy did not return its actual value (expected "
                           "'%v' but got '%v')",
                           key, target_d.value, r);
            goto done;
        }
        if (!data && is_undefined(target_d.get) && !is_undefined(r))
        {
            js_throw_error(js, ERR_TYPE,
                           "'get' on proxy: property '%k' is a non-configurable accessor property "
                           "on the proxy "
                           "target and does not have a getter function, but the trap did not "
                           "return 'undefined' (got "
                           "'%v')",
                           key, r);
            goto done;
        }
    }
    result = r;
done:
    close_trap(js);
    js_unroot(js, 2);
    return result;
}

static int proxy_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    trap_t t;
    int result = -1;
    js_root(js, &key);
    js_root(js, &v);
    js_root(js, &receiver);
    if (!open_trap(js, o, "set", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_set(js, object_of(t.target), key, v, receiver, strict);
        goto done;
    }
    value_t args[4] = {t.target, key_value(js, key), v, receiver};
    value_t r = args[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 4, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!js_truthy(r))
    {
        result = falsish(js, strict, "set", key);
        goto done;
    }
    descriptor_t target_d;
    int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
    if (has < 0)
        goto done;
    if (has && target_d.configurable == 0)
    {
        bool data = target_d.get == V_NONE && target_d.set == V_NONE;
        if (data && target_d.writable == 0 && !js_same_value(js, v, target_d.value))
        {
            js_throw_error(
                js, ERR_TYPE,
                "'set' on proxy: trap returned truish for property '%k' which exists in the proxy "
                "target "
                "as a non-configurable and non-writable data property with a different value",
                key);
            goto done;
        }
        if (!data && is_undefined(target_d.set))
        {
            js_throw_error(
                js, ERR_TYPE,
                "'set' on proxy: trap returned truish for property '%k' which exists in the proxy "
                "target "
                "as a non-configurable and non-writable accessor property without a setter",
                key);
            goto done;
        }
    }
    result = 1;
done:
    close_trap(js);
    js_unroot(js, 3);
    return result;
}

static int proxy_delete(js_t *js, object_t *o, key_t key, bool strict)
{
    trap_t t;
    int result = -1;
    js_root(js, &key);
    if (!open_trap(js, o, "deleteProperty", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_delete(js, object_of(t.target), key, strict);
        goto done;
    }
    value_t args[2] = {t.target, key_value(js, key)};
    value_t r = args[1] == V_EXCEPTION ? V_EXCEPTION : js_call(js, t.trap, t.handler, 2, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!js_truthy(r))
    {
        result = falsish(js, strict, "deleteProperty", key);
        goto done;
    }
    descriptor_t target_d;
    int has = obj_get_own_property(js, object_of(t.target), key, &target_d);
    if (has < 0)
        goto done;
    if (has)
    {
        if (target_d.configurable == 0)
        {
            js_throw_error(
                js, ERR_TYPE,
                "'deleteProperty' on proxy: trap returned truish for property '%k' which is "
                "non-configurable in the proxy target",
                key);
            goto done;
        }
        int extensible = obj_is_extensible(js, object_of(t.target));
        if (extensible < 0)
            goto done;
        if (!extensible)
        {
            js_throw_error(js, ERR_TYPE,
                           "'deleteProperty' on proxy: trap returned truish for property '%k' but "
                           "the proxy target is "
                           "non-extensible",
                           key);
            goto done;
        }
    }
    result = 1;
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

static int index_of_key(js_t *js, object_t *list, value_t k)
{
    for (uint32_t i = 0; i < list->length; ++i)
    {
        value_t e = list->elements[i];
        if (e == k || (is_string(e) && is_string(k) && str_equal(js, e, k)))
            return (int)i;
    }
    return -1;
}

static value_t proxy_own_keys(js_t *js, object_t *o)
{
    trap_t t;
    value_t result = V_EXCEPTION, keys = V_UNDEFINED, target_keys = V_UNDEFINED;
    js_root(js, &keys);
    js_root(js, &target_keys);
    if (!open_trap(js, o, "ownKeys", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = obj_own_keys(js, object_of(t.target));
        goto done;
    }
    value_t r = js_call(js, t.trap, t.handler, 1, &t.target);
    if (r == V_EXCEPTION)
        goto done;
    if (!is_object(r))
    {
        js_throw_error(js, ERR_TYPE, "CreateListFromArrayLike called on non-object");
        goto done;
    }
    js_root(js, &r);
    int64_t n = js_length_of(js, r);
    keys = n < 0 ? V_EXCEPTION : array_new(js, 0);
    for (int64_t i = 0; keys != V_EXCEPTION && i < n; ++i)
    {
        value_t e = js_get_index(js, r, (uint32_t)i);
        if (e == V_EXCEPTION)
        {
            keys = e;
            break;
        }
        if (!is_string(e) && !is_symbol(e))
        {
            js_throw_error(js, ERR_TYPE, "%v is not a valid property name", e);
            keys = V_EXCEPTION;
            break;
        }
        if (index_of_key(js, object_of(keys), e) >= 0)
        {
            js_throw_error(js, ERR_TYPE, "'ownKeys' on proxy: trap returned duplicate entries");
            keys = V_EXCEPTION;
            break;
        }
        if (!array_push(js, keys, e))
        {
            keys = js_throw_memory(js);
            break;
        }
    }
    js_unroot(js, 1);
    if (keys == V_EXCEPTION)
        goto done;
    int extensible = obj_is_extensible(js, object_of(t.target));
    if (extensible < 0)
        goto done;
    target_keys = obj_own_keys(js, object_of(t.target));
    if (target_keys == V_EXCEPTION)
        goto done;
    /* The target's keys as values like the trap gives them */
    object_t *tk = object_of(target_keys);
    for (uint32_t i = 0; i < tk->length; ++i)
        if (key_is_index(tk->elements[i]))
        {
            value_t s = key_to_value(js, tk->elements[i]);
            if (s == V_EXCEPTION)
                goto done;
            object_of(target_keys)->elements[i] = s;
        }
    /* Every non-configurable key of the target is there; for a non-extensible target, exactly its
     * keys */
    uint32_t count = object_of(target_keys)->length;
    uint32_t matched = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        value_t k = object_of(target_keys)->elements[i];
        key_t key = key_of(js, k);
        if (key == V_EXCEPTION)
            goto done;
        descriptor_t d;
        int has = obj_get_own_property(js, object_of(t.target), key, &d);
        if (has < 0)
            goto done;
        bool fixed = has && d.configurable == 0;
        if (!fixed && extensible)
            continue;
        if (index_of_key(js, object_of(keys), k) < 0)
        {
            if (fixed)
                js_throw_error(js, ERR_TYPE,
                               "'ownKeys' on proxy: trap result did not include '%v' which is "
                               "non-configurable",
                               k);
            else
                js_throw_error(js, ERR_TYPE,
                               "'ownKeys' on proxy: trap result did not include '%v' of the "
                               "non-extensible target",
                               k);
            goto done;
        }
        ++matched;
    }
    if (!extensible && matched != object_of(keys)->length)
    {
        js_throw_error(
            js, ERR_TYPE,
            "'ownKeys' on proxy: trap returned extra keys but proxy target is non-extensible");
        goto done;
    }
    result = keys;
done:
    close_trap(js);
    js_unroot(js, 2);
    return result;
}

static const exotic_t proxy_exotic = {
    proxy_get_proto, proxy_set_proto,  proxy_is_extensible, proxy_prevent_extensions,
    proxy_get_own,   proxy_define_own, proxy_has,           proxy_get,
    proxy_set,       proxy_delete,     proxy_own_keys};

value_t proxy_call(js_t *js, object_t *o, value_t self, int argc, value_t *argv)
{
    trap_t t;
    value_t result = V_EXCEPTION;
    js_root(js, &self);
    if (!open_trap(js, o, "apply", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = js_call(js, t.target, self, argc, argv);
        goto done;
    }
    value_t list = array_from(js, argv, (uint32_t)argc);
    if (list == V_EXCEPTION)
        goto done;
    value_t args[3] = {t.target, self, list};
    result = js_call(js, t.trap, t.handler, 3, args);
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

value_t proxy_construct(js_t *js, object_t *o, int argc, value_t *argv, value_t new_target)
{
    trap_t t;
    value_t result = V_EXCEPTION;
    js_root(js, &new_target);
    if (!open_trap(js, o, "construct", &t))
        goto done;
    if (is_undefined(t.trap))
    {
        result = js_construct(js, t.target, argc, argv, new_target);
        goto done;
    }
    value_t list = array_from(js, argv, (uint32_t)argc);
    if (list == V_EXCEPTION)
        goto done;
    value_t args[3] = {t.target, list, new_target};
    value_t r = js_call(js, t.trap, t.handler, 3, args);
    if (r == V_EXCEPTION)
        goto done;
    if (!is_object(r))
    {
        js_throw_error(js, ERR_TYPE, "proxy [[Construct]] must return an object");
        goto done;
    }
    result = r;
done:
    close_trap(js);
    js_unroot(js, 1);
    return result;
}

bool proxy_is_array(js_t *js, object_t *o, bool *out)
{
    proxy_t *p = (proxy_t *)o;
    if (!is_object(p->handler))
    {
        js_throw_error(js, ERR_TYPE, "Cannot perform 'IsArray' on a proxy that has been revoked");
        return false;
    }
    return js_is_array(js, p->target, out);
}

static value_t proxy_create(js_t *js, value_t target, value_t handler)
{
    if (!is_object(target) || !is_object(handler))
        return js_throw_error(js, ERR_TYPE,
                              "Cannot create proxy with a non-object as target or handler");
    js_root(js, &target);
    js_root(js, &handler);
    proxy_t *p = (proxy_t *)object_new(js, 0, CLASS_PROXY, sizeof(proxy_t));
    js_unroot(js, 2);
    if (!p)
        return js_throw_memory(js);
    p->target = target;
    p->handler = handler;
    p->object.flags &= (uint16_t)~OBJECT_EXTENSIBLE;
    p->object.flags |= object_of(target)->flags & (OBJECT_CALLABLE | OBJECT_CONSTRUCTOR);
    return v_object(&p->object);
}

NATIVE(proxy_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Constructor Proxy requires 'new'");
    return proxy_create(js, arg(argc, argv, 0), arg(argc, argv, 1));
}

NATIVE(proxy_revoke)
{
    UNUSED;
    value_box_t *b = pointer_of(native_data(js));
    value_t p = b->values[0];
    if (is_object(p))
    {
        proxy_t *proxy = (proxy_t *)object_of(p);
        proxy->target = V_NULL;
        proxy->handler = V_NULL;
        b->values[0] = V_NULL;
    }
    return V_UNDEFINED;
}

NATIVE(proxy_revocable)
{
    UNUSED;
    value_t p = proxy_create(js, arg(argc, argv, 0), arg(argc, argv, 1));
    if (p == V_EXCEPTION)
        return p;
    js_root(js, &p);
    value_t result = V_EXCEPTION;
    value_box_t *b = box_new(js, 1);
    if (b)
    {
        b->values[0] = p;
        value_t bv = v_cell(b);
        js_root(js, &bv);
        value_t revoke = native_new(js, proxy_revoke, "", 0, 0);
        if (revoke != V_EXCEPTION)
        {
            ((native_function_t *)object_of(revoke))->data = bv;
            js_root(js, &revoke);
            result = object_plain(js);
            if (result != V_EXCEPTION)
            {
                js_create_data(js, object_of(result), js->names[A_proxy], p);
                js_create_data(js, object_of(result), js->names[A_revoke], revoke);
            }
            js_unroot(js, 1);
        }
        js_unroot(js, 1);
    }
    else
        js_throw_memory(js);
    js_unroot(js, 1);
    return result;
}

/* Reflect */

static object_t *target_object(js_t *js, value_t v, const char *method)
{
    if (is_object(v))
        return object_of(v);
    js_throw_error(js, ERR_TYPE, "Reflect.%s called on non-object", method);
    return 0;
}

NATIVE(reflect_apply)
{
    UNUSED;
    value_t f = arg(argc, argv, 0);
    if (!js_is_callable(f))
        return js_throw_error(
            js, ERR_TYPE, "Function.prototype.apply was called on %v, which is not a function", f);
    uint32_t count;
    value_t *values;
    value_t list = array_like_to_list(js, arg(argc, argv, 2), &count, &values);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    value_t r = js_call(js, f, arg(argc, argv, 1), (int)count, object_of(list)->elements);
    js_unroot(js, 1);
    return r;
}

NATIVE(reflect_construct)
{
    UNUSED;
    value_t f = arg(argc, argv, 0);
    if (!js_is_constructor(f))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", f);
    value_t new_target = argc > 2 ? argv[2] : f;
    if (!js_is_constructor(new_target))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", new_target);
    uint32_t count;
    value_t *values;
    value_t list = array_like_to_list(js, arg(argc, argv, 1), &count, &values);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    value_t r = js_construct(js, f, (int)count, object_of(list)->elements, new_target);
    js_unroot(js, 1);
    return r;
}

NATIVE(reflect_define_property)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "defineProperty");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    js_root(js, &key);
    descriptor_t d;
    int r = to_descriptor(js, arg(argc, argv, 2), &d);
    if (r == 0)
    {
        js_root(js, &d.value);
        js_root(js, &d.get);
        js_root(js, &d.set);
        r = obj_define_own_property(js, o, key, &d, false);
        js_unroot(js, 3);
    }
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_delete_property)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "deleteProperty");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    int r = obj_delete(js, o, key, false);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_get)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "get");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    return obj_get(js, o, key, argc > 2 ? argv[2] : argv[0]);
}

NATIVE(reflect_get_own_property_descriptor)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "getOwnPropertyDescriptor");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    descriptor_t d;
    int r = obj_get_own_property(js, o, key, &d);
    if (r < 0)
        return V_EXCEPTION;
    return r ? from_descriptor(js, &d) : V_UNDEFINED;
}

NATIVE(reflect_get_prototype_of)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "getPrototypeOf");
    return o ? obj_get_prototype(js, o) : V_EXCEPTION;
}

NATIVE(reflect_has)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "has");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    int r = obj_has_property(js, o, key);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_is_extensible)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "isExtensible");
    if (!o)
        return V_EXCEPTION;
    int r = obj_is_extensible(js, o);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_own_keys)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "ownKeys");
    if (!o)
        return V_EXCEPTION;
    value_t keys = obj_own_keys(js, o);
    if (keys == V_EXCEPTION)
        return keys;
    object_t *list = object_of(keys);
    for (uint32_t i = 0; i < list->length; ++i)
        if (key_is_index(list->elements[i]))
        {
            js_root(js, &keys);
            value_t s = key_to_value(js, list->elements[i]);
            js_unroot(js, 1);
            if (s == V_EXCEPTION)
                return s;
            list = object_of(keys);
            list->elements[i] = s;
        }
    return keys;
}

NATIVE(reflect_prevent_extensions)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "preventExtensions");
    if (!o)
        return V_EXCEPTION;
    int r = obj_prevent_extensions(js, o);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_set)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "set");
    if (!o)
        return V_EXCEPTION;
    key_t key = js_to_key(js, arg(argc, argv, 1));
    if (key == V_EXCEPTION)
        return key;
    int r = obj_set(js, o, key, arg(argc, argv, 2), argc > 3 ? argv[3] : argv[0], false);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

NATIVE(reflect_set_prototype_of)
{
    UNUSED;
    object_t *o = target_object(js, arg(argc, argv, 0), "setPrototypeOf");
    if (!o)
        return V_EXCEPTION;
    value_t proto = arg(argc, argv, 1);
    if (!is_object(proto) && proto != V_NULL)
        return js_throw_error(js, ERR_TYPE, "Object prototype may only be an Object or null: %v",
                              proto);
    int r = obj_set_prototype(js, o, proto);
    return r < 0 ? V_EXCEPTION : v_bool(r);
}

/* CopyDataProperties */
int copy_data_properties(js_t *js, value_t target, value_t source, const value_t *excluded,
                         uint32_t excluded_count)
{
    if (is_nullish(source))
        return 0;
    value_t from = js_to_object(js, source);
    if (from == V_EXCEPTION)
        return -1;
    js_root(js, &target);
    js_root(js, &from);
    value_t keys = obj_own_keys(js, object_of(from));
    int result = -1;
    if (keys == V_EXCEPTION)
        goto done;
    js_root(js, &keys);
    for (uint32_t i = 0; i < object_of(keys)->length; ++i)
    {
        key_t key = object_of(keys)->elements[i];
        if (!key_is_index(key))
        {
            key = key_of(js, key);
            if (key == V_EXCEPTION)
                goto done2;
        }
        bool skip = false;
        for (uint32_t k = 0; k < excluded_count && !skip; ++k)
            skip = excluded[k] == key ||
                   (is_string(excluded[k]) && is_string(key) && str_equal(js, excluded[k], key));
        if (skip)
            continue;
        descriptor_t d;
        int has = obj_get_own_property(js, object_of(from), key, &d);
        if (has < 0)
            goto done2;
        if (!has || d.enumerable != 1)
            continue;
        value_t v = obj_get(js, object_of(from), key, from);
        if (v == V_EXCEPTION || js_create_data(js, object_of(target), key, v) < 0)
            goto done2;
    }
    result = 0;
done2:
    js_unroot(js, 1);
done:
    js_unroot(js, 2);
    return result;
}

void init_proxy(js_t *js)
{
    class_ops[CLASS_PROXY].exotic = &proxy_exotic;
    class_ops[CLASS_PROXY].mark = proxy_mark;
    object_t *ctor = make_constructor(js, "Proxy", proxy_constructor, 2, 0, 0);
    if (ctor)
        js_method(js, ctor, "revocable", proxy_revocable, 2, 0);
    object_t *reflect = object_new(js, js->protos[PROTO_OBJECT], CLASS_OBJECT, sizeof(object_t));
    if (!reflect)
        return;
    js_define(js, js->global, js->names[A_Reflect], v_object(reflect), PROP_HIDDEN);
    js_method(js, reflect, "apply", reflect_apply, 3, 0);
    js_method(js, reflect, "construct", reflect_construct, 2, 0);
    js_method(js, reflect, "defineProperty", reflect_define_property, 3, 0);
    js_method(js, reflect, "deleteProperty", reflect_delete_property, 2, 0);
    js_method(js, reflect, "get", reflect_get, 2, 0);
    js_method(js, reflect, "getOwnPropertyDescriptor", reflect_get_own_property_descriptor, 2, 0);
    js_method(js, reflect, "getPrototypeOf", reflect_get_prototype_of, 1, 0);
    js_method(js, reflect, "has", reflect_has, 2, 0);
    js_method(js, reflect, "isExtensible", reflect_is_extensible, 1, 0);
    js_method(js, reflect, "ownKeys", reflect_own_keys, 1, 0);
    js_method(js, reflect, "preventExtensions", reflect_prevent_extensions, 1, 0);
    js_method(js, reflect, "set", reflect_set, 3, 0);
    js_method(js, reflect, "setPrototypeOf", reflect_set_prototype_of, 2, 0);
    js_define_tag(js, reflect, "Reflect");
}
