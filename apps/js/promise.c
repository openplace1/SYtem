#include "js/engine.h"
#include "lib/heap.h"

/* Promises, their jobs, the methods of generators and async generators, and the async
   iterators over sync ones

   A reaction is a box: the promise of the capability (or undefined), its resolve and reject
   (V_NONE when the promise is a plain one that settles without functions), the two handlers,
   and for await the generator and the kind of await. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

enum
{
    R_PROMISE,
    R_RESOLVE,
    R_REJECT,
    R_FULFILLED,
    R_REJECTED,
    R_GENERATOR,
    R_MODE,
    R_COUNT
};

enum
{
    AWAIT_NONE,
    AWAIT_VALUE,
    AWAIT_RETURN
};

static bool is_promise(value_t v)
{
    return is_object(v) && class_of(object_of(v)) == CLASS_PROMISE;
}

static promise_t *promise_of(value_t v)
{
    return (promise_t *)object_of(v);
}

static void promise_mark(js_t *js, object_t *o)
{
    promise_t *p = (promise_t *)o;
    gc_mark_value(js, p->result);
    gc_mark_value(js, p->reactions);
}

static value_t native_data_new(js_t *js, native_t call, int length, value_t data)
{
    js_root(js, &data);
    value_t f = native_new(js, call, "", length, 0);
    js_unroot(js, 1);
    if (f != V_EXCEPTION)
        ((native_function_t *)object_of(f))->data = data;
    return f;
}

static object_t *promise_object(js_t *js, object_t *proto)
{
    promise_t *p = (promise_t *)object_new(js, proto, CLASS_PROMISE, sizeof(promise_t));
    if (!p)
        return 0;
    p->state = PROMISE_PENDING;
    p->result = V_UNDEFINED;
    p->reactions = V_UNDEFINED;
    return &p->object;
}

value_t promise_new(js_t *js)
{
    object_t *o = promise_object(js, js->protos[PROTO_PROMISE]);
    return o ? v_object(o) : js_throw_memory(js);
}

/* Settling */

static void trigger(js_t *js, value_t promise)
{
    promise_t *p = promise_of(promise);
    value_t reactions = p->reactions;
    p->reactions = V_UNDEFINED;
    if (!is_object(reactions))
        return;
    js_root(js, &reactions);
    js_root(js, &promise);
    object_t *list = object_of(reactions);
    for (uint32_t i = 0; i < list->length; ++i)
    {
        p = promise_of(promise);
        value_t args[3] = {list->elements[i], v_int(p->state), p->result};
        job_enqueue(js, js->reaction_job, 3, args);
    }
    js_unroot(js, 2);
}

static void track_rejection(js_t *js, value_t promise)
{
    promise_t *p = promise_of(promise);
    if (p->handled || p->reported)
        return;
    js_root(js, &promise);
    if (is_undefined(js->unhandled))
        js->unhandled = array_new(js, 0);
    if (js->unhandled != V_EXCEPTION && array_push(js, js->unhandled, promise))
        promise_of(promise)->reported = true;
    if (js->unhandled == V_EXCEPTION)
    {
        js_catch(js);
        js->unhandled = V_UNDEFINED;
    }
    js_unroot(js, 1);
}

void promise_settle(js_t *js, value_t promise, value_t v, bool reject)
{
    promise_t *p = promise_of(promise);
    if (p->state != PROMISE_PENDING)
        return;
    p->state = reject ? PROMISE_REJECTED : PROMISE_FULFILLED;
    p->result = v;
    if (reject)
        track_rejection(js, promise);
    trigger(js, promise);
}

void promise_settle_resolution(js_t *js, value_t promise, value_t v, bool reject)
{
    if (reject)
    {
        promise_settle(js, promise, v, true);
        return;
    }
    if (v == promise)
    {
        js_root(js, &promise);
        js_throw_error(js, ERR_TYPE, "Chaining cycle detected for promise #<Promise>");
        js_unroot(js, 1);
        promise_settle(js, promise, js_catch(js), true);
        return;
    }
    if (!is_object(v))
    {
        promise_settle(js, promise, v, false);
        return;
    }
    js_root(js, &promise);
    js_root(js, &v);
    value_t then = js_get(js, v, js->names[A_then]);
    if (then == V_EXCEPTION)
    {
        if (!js->terminated)
            promise_settle(js, promise, js_catch(js), true);
    }
    else if (!js_is_callable(then))
        promise_settle(js, promise, v, false);
    else
    {
        value_t args[3] = {promise, v, then};
        job_enqueue(js, js->thenable_job, 3, args);
    }
    js_unroot(js, 2);
}

/* The resolving functions share a box: the promise and whether one of them ran */

NATIVE(resolving_function)
{
    UNUSED;
    value_box_t *b = pointer_of(native_data(js));
    if (b->values[1] == V_TRUE)
        return V_UNDEFINED;
    b->values[1] = V_TRUE;
    promise_settle_resolution(js, b->values[0], arg(argc, argv, 0), magic);
    return js->terminated ? V_EXCEPTION : V_UNDEFINED;
}

static int resolving_functions(js_t *js, value_t promise, value_t *resolve, value_t *reject)
{
    js_root(js, &promise);
    value_box_t *b = box_new(js, 2);
    if (!b)
    {
        js_unroot(js, 1);
        return js_throw_memory(js), -1;
    }
    b->values[0] = promise;
    b->values[1] = V_FALSE;
    value_t box = v_cell(b);
    js_root(js, &box);
    *resolve = native_data_new(js, resolving_function, 1, box);
    js_root(js, resolve);
    *reject =
        *resolve == V_EXCEPTION ? V_EXCEPTION : native_data_new(js, resolving_function, 1, box);
    js_unroot(js, 3);
    if (*reject == V_EXCEPTION)
        return -1;
    ((native_function_t *)object_of(*reject))->magic = 1;
    return 0;
}

/* Capabilities */

NATIVE(capability_executor)
{
    UNUSED;
    value_box_t *b = pointer_of(native_data(js));
    if (!is_undefined(b->values[0]) || !is_undefined(b->values[1]))
        return js_throw_error(
            js, ERR_TYPE, "Promise executor has already been invoked with non-undefined arguments");
    b->values[0] = arg(argc, argv, 0);
    b->values[1] = arg(argc, argv, 1);
    return V_UNDEFINED;
}

int new_capability(js_t *js, value_t constructor, capability_t *c)
{
    c->promise = c->resolve = c->reject = V_UNDEFINED;
    if (is_object(constructor) && object_of(constructor) == js->ctors[CTOR_PROMISE])
    {
        c->promise = promise_new(js);
        c->resolve = c->reject = V_NONE;
        return c->promise == V_EXCEPTION ? -1 : 0;
    }
    if (!js_is_constructor(constructor))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", constructor), -1;
    js_root(js, &constructor);
    value_box_t *b = box_new(js, 2);
    value_t box = b ? v_cell(b) : V_UNDEFINED;
    js_root(js, &box);
    value_t executor = b ? native_data_new(js, capability_executor, 2, box) : js_throw_memory(js);
    value_t promise = executor == V_EXCEPTION
                          ? executor
                          : js_construct(js, constructor, 1, &executor, constructor);
    js_unroot(js, 2);
    if (promise == V_EXCEPTION)
        return -1;
    if (!js_is_callable(b->values[0]))
        return js_throw_error(js, ERR_TYPE, "Promise resolve function is not callable"), -1;
    if (!js_is_callable(b->values[1]))
        return js_throw_error(js, ERR_TYPE, "Promise reject function is not callable"), -1;
    c->promise = promise;
    c->resolve = b->values[0];
    c->reject = b->values[1];
    return 0;
}

/* Calls resolve or reject of a capability: -1 when it threw */
static int capability_settle(js_t *js, value_t promise, value_t resolve, value_t reject, value_t v,
                             bool rejected)
{
    value_t f = rejected ? reject : resolve;
    if (f == V_NONE)
    {
        promise_settle_resolution(js, promise, v, rejected);
        return js->terminated ? -1 : 0;
    }
    return js_call(js, f, V_UNDEFINED, 1, &v) == V_EXCEPTION ? -1 : 0;
}

static int settle(js_t *js, capability_t *c, value_t v, bool rejected)
{
    return capability_settle(js, c->promise, c->resolve, c->reject, v, rejected);
}

/* Real functions for a capability of a plain promise */
static int capability_functions(js_t *js, capability_t *c)
{
    if (c->resolve != V_NONE)
        return 0;
    return resolving_functions(js, c->promise, &c->resolve, &c->reject);
}

/* Rejects the capability with the exception: what IfAbruptRejectPromise does */
static value_t reject_abrupt(js_t *js, capability_t *c)
{
    if (js->terminated)
        return V_EXCEPTION;
    value_t e = js_catch(js);
    if (settle(js, c, e, true) < 0)
        return V_EXCEPTION;
    return c->promise;
}

/* Then */

static int perform_then(js_t *js, value_t promise, value_t reaction)
{
    promise_t *p = promise_of(promise);
    p->handled = true;
    if (p->state == PROMISE_PENDING)
    {
        js_root(js, &promise);
        js_root(js, &reaction);
        if (!is_object(p->reactions))
        {
            value_t list = array_new(js, 0);
            if (list == V_EXCEPTION)
            {
                js_unroot(js, 2);
                return -1;
            }
            promise_of(promise)->reactions = list;
        }
        bool ok = array_push(js, promise_of(promise)->reactions, reaction);
        js_unroot(js, 2);
        return ok ? 0 : (js_throw_memory(js), -1);
    }
    value_t args[3] = {reaction, v_int(p->state), p->result};
    job_enqueue(js, js->reaction_job, 3, args);
    return js->throwing ? -1 : 0;
}

static value_box_t *reaction_new(js_t *js, const capability_t *c, value_t on_fulfilled,
                                 value_t on_rejected)
{
    value_box_t *b = box_new(js, R_COUNT);
    if (!b)
        return 0;
    if (c)
    {
        b->values[R_PROMISE] = c->promise;
        b->values[R_RESOLVE] = c->resolve;
        b->values[R_REJECT] = c->reject;
    }
    b->values[R_FULFILLED] = js_is_callable(on_fulfilled) ? on_fulfilled : V_UNDEFINED;
    b->values[R_REJECTED] = js_is_callable(on_rejected) ? on_rejected : V_UNDEFINED;
    b->values[R_MODE] = v_int(AWAIT_NONE);
    return b;
}

static int then_with(js_t *js, value_t promise, value_t on_fulfilled, value_t on_rejected,
                     capability_t *c)
{
    js_root(js, &promise);
    if (c)
    {
        js_root(js, &c->promise);
        js_root(js, &c->resolve);
        js_root(js, &c->reject);
    }
    value_box_t *b = reaction_new(js, c, on_fulfilled, on_rejected);
    int r = b ? perform_then(js, promise, v_cell(b)) : (js_throw_memory(js), -1);
    js_unroot(js, c ? 4 : 1);
    return r;
}

value_t promise_then(js_t *js, value_t promise, value_t on_fulfilled, value_t on_rejected)
{
    js_root(js, &promise);
    js_root(js, &on_fulfilled);
    js_root(js, &on_rejected);
    capability_t c;
    value_t r = V_EXCEPTION;
    if (new_capability(js, v_object(js->ctors[CTOR_PROMISE]), &c) == 0 &&
        then_with(js, promise, on_fulfilled, on_rejected, &c) == 0)
        r = c.promise;
    js_unroot(js, 3);
    return r;
}

static int await_with(js_t *js, value_t promise, generator_t *g, int mode)
{
    if (!is_promise(promise))
        return js_throw_error(js, ERR_TYPE, "await of a value that is not a promise"), -1;
    js_root(js, &promise);
    value_box_t *b = reaction_new(js, 0, V_UNDEFINED, V_UNDEFINED);
    int r = -1;
    if (b)
    {
        b->values[R_GENERATOR] = v_cell(g);
        b->values[R_MODE] = v_int(mode);
        r = perform_then(js, promise, v_cell(b));
    }
    else
        js_throw_memory(js);
    js_unroot(js, 1);
    return r;
}

int promise_await(js_t *js, value_t promise, generator_t *g)
{
    return await_with(js, promise, g, AWAIT_VALUE);
}

int promise_await_return(js_t *js, value_t promise, generator_t *g)
{
    return await_with(js, promise, g, AWAIT_RETURN);
}

value_t promise_resolve(js_t *js, value_t constructor, value_t v)
{
    if (is_promise(v))
    {
        js_root(js, &v);
        js_root(js, &constructor);
        value_t c = js_get(js, v, js->names[A_constructor]);
        js_unroot(js, 2);
        if (c == V_EXCEPTION)
            return c;
        if (js_same_value(js, c, constructor))
            return v;
    }
    js_root(js, &v);
    capability_t cap;
    value_t r = V_EXCEPTION;
    if (new_capability(js, constructor, &cap) == 0)
    {
        js_root(js, &cap.promise);
        if (settle(js, &cap, v, false) == 0)
            r = cap.promise;
        js_unroot(js, 1);
    }
    js_unroot(js, 1);
    return r;
}

/* The jobs */

NATIVE(reaction_job)
{
    UNUSED;
    value_box_t *b = pointer_of(argv[0]);
    bool rejected = int_of(argv[1]) == PROMISE_REJECTED;
    value_t v = argv[2];
    int mode = int_of(b->values[R_MODE]);
    if (mode != AWAIT_NONE)
    {
        generator_t *g = pointer_of(b->values[R_GENERATOR]);
        if (mode == AWAIT_VALUE)
            generator_await_resume(js, g, v, rejected);
        else
            async_gen_return_settled(js, g, v, rejected);
        return js->terminated ? V_EXCEPTION : V_UNDEFINED;
    }
    value_t handler = b->values[rejected ? R_REJECTED : R_FULFILLED];
    value_t result = v;
    if (!is_undefined(handler))
    {
        result = js_call(js, handler, V_UNDEFINED, 1, &v);
        if (result == V_EXCEPTION)
        {
            if (js->terminated)
                return result;
            result = js_catch(js);
            rejected = true;
        }
        else
            rejected = false;
    }
    if (is_undefined(b->values[R_PROMISE]))
        return V_UNDEFINED;
    js_root(js, &result);
    int r = capability_settle(js, b->values[R_PROMISE], b->values[R_RESOLVE], b->values[R_REJECT],
                              result, rejected);
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : V_UNDEFINED;
}

NATIVE(thenable_job)
{
    UNUSED;
    value_t promise = argv[0], thenable = argv[1], then = argv[2];
    value_t fs[2];
    if (resolving_functions(js, promise, &fs[0], &fs[1]) < 0)
        return V_EXCEPTION;
    js_root(js, &fs[0]);
    js_root(js, &fs[1]);
    value_t r = js_call(js, then, thenable, 2, fs);
    if (r == V_EXCEPTION && !js->terminated)
    {
        value_t e = js_catch(js);
        r = js_call(js, fs[1], V_UNDEFINED, 1, &e);
    }
    js_unroot(js, 2);
    return r == V_EXCEPTION ? r : V_UNDEFINED;
}

/* Rejections nobody handled, after the jobs ran */
void promise_report_unhandled(js_t *js)
{
    if (!is_object(js->unhandled))
        return;
    value_t list = js->unhandled;
    js->unhandled = V_UNDEFINED;
    js_root(js, &list);
    for (uint32_t i = 0; i < object_of(list)->length; ++i)
    {
        promise_t *p = promise_of(object_of(list)->elements[i]);
        p->reported = false;
        if (p->handled || !js->host.print)
            continue;
        value_t text = js_inspect(js, p->result, true);
        if (text != V_EXCEPTION)
            text = js_format(js, "Uncaught (in promise) %v", text);
        if (text == V_EXCEPTION)
        {
            js_catch(js);
            continue;
        }
        uint32_t length;
        char *utf8 = str_utf8(js, text, &length);
        if (utf8)
        {
            js->host.print(js->host.data, 3, utf8, length);
            heap_free(utf8);
        }
    }
    js_unroot(js, 1);
}

/* The constructor and its statics */

NATIVE(promise_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return js_throw_error(js, ERR_TYPE, "Promise constructor cannot be invoked without 'new'");
    value_t executor = arg(argc, argv, 0);
    if (!js_is_callable(executor))
        return js_throw_error(js, ERR_TYPE, "Promise resolver %v is not a function", executor);
    object_t *proto = js_proto_from(js, js->new_target, PROTO_PROMISE);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = promise_object(js, proto);
    if (!o)
        return js_throw_memory(js);
    value_t promise = v_object(o);
    js_root(js, &promise);
    value_t fs[2] = {V_UNDEFINED, V_UNDEFINED};
    js_root(js, &fs[0]);
    js_root(js, &fs[1]);
    value_t result = promise;
    if (resolving_functions(js, promise, &fs[0], &fs[1]) < 0)
        result = V_EXCEPTION;
    else if (js_call(js, executor, V_UNDEFINED, 2, fs) == V_EXCEPTION)
    {
        if (js->terminated)
            result = V_EXCEPTION;
        else
        {
            value_t e = js_catch(js);
            if (js_call(js, fs[1], V_UNDEFINED, 1, &e) == V_EXCEPTION)
                result = V_EXCEPTION;
        }
    }
    js_unroot(js, 3);
    return result;
}

NATIVE(promise_static_resolve)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE, "PromiseResolve called on non-object");
    return promise_resolve(js, self, arg(argc, argv, 0));
}

NATIVE(promise_static_reject)
{
    UNUSED;
    capability_t c;
    if (new_capability(js, self, &c) < 0)
        return V_EXCEPTION;
    js_root(js, &c.promise);
    int r = settle(js, &c, arg(argc, argv, 0), true);
    js_unroot(js, 1);
    return r < 0 ? V_EXCEPTION : c.promise;
}

NATIVE(promise_with_resolvers)
{
    UNUSED;
    capability_t c;
    if (new_capability(js, self, &c) < 0)
        return V_EXCEPTION;
    js_root(js, &c.promise);
    js_root(js, &c.resolve);
    js_root(js, &c.reject);
    value_t o = V_EXCEPTION;
    if (capability_functions(js, &c) == 0)
    {
        o = object_plain(js);
        if (o != V_EXCEPTION)
        {
            js_create_data(js, object_of(o), js->names[A_promise], c.promise);
            js_create_data(js, object_of(o), js->names[A_resolve], c.resolve);
            js_create_data(js, object_of(o), js->names[A_reject], c.reject);
        }
    }
    js_unroot(js, 3);
    return o;
}

NATIVE(promise_try)
{
    UNUSED;
    capability_t c;
    if (new_capability(js, self, &c) < 0)
        return V_EXCEPTION;
    js_root(js, &c.promise);
    js_root(js, &c.resolve);
    js_root(js, &c.reject);
    value_t r = js_call(js, arg(argc, argv, 0), V_UNDEFINED, argc > 1 ? argc - 1 : 0, argv + 1);
    value_t result = c.promise;
    if (r == V_EXCEPTION)
        result = reject_abrupt(js, &c);
    else if (settle(js, &c, r, false) < 0)
        result = V_EXCEPTION;
    js_unroot(js, 3);
    return result;
}

/* all 0, allSettled 1, any 2, race 3

   The shared state is a box: the values (or errors), the count of those still waiting, and
   the capability. Each element function has a box of its own: whether it ran, its index and
   the shared state. */

enum
{
    S_VALUES,
    S_REMAINING,
    S_PROMISE,
    S_RESOLVE,
    S_REJECT,
    S_COUNT
};

static int finish_combinator(js_t *js, value_box_t *state, int kind)
{
    value_t values = state->values[S_VALUES];
    if (kind == 2)
    {
        js_root(js, &values);
        value_t message = str_ascii(js, "All promises were rejected");
        value_t e = message == V_EXCEPTION ? message : js_make_error(js, ERR_AGGREGATE, message);
        js_unroot(js, 1);
        if (e == V_EXCEPTION)
            return -1;
        js_root(js, &e);
        js_define(js, object_of(e), js->names[A_errors], values, PROP_HIDDEN);
        js_unroot(js, 1);
        return capability_settle(js, state->values[S_PROMISE], state->values[S_RESOLVE],
                                 state->values[S_REJECT], e, true);
    }
    return capability_settle(js, state->values[S_PROMISE], state->values[S_RESOLVE],
                             state->values[S_REJECT], values, false);
}

/* magic: 0 all's resolve, 1 allSettled's resolve, 2 allSettled's reject, 3 any's reject */
NATIVE(combinator_element)
{
    UNUSED;
    value_box_t *mine = pointer_of(native_data(js));
    value_box_t *called = pointer_of(mine->values[0]);
    if (called->values[0] == V_TRUE)
        return V_UNDEFINED;
    called->values[0] = V_TRUE;
    uint32_t index = (uint32_t)int_of(mine->values[1]);
    value_box_t *state = pointer_of(mine->values[2]);
    value_t v = arg(argc, argv, 0);
    if (magic == 1 || magic == 2)
    {
        js_root(js, &v);
        value_t o = object_plain(js);
        js_unroot(js, 1);
        if (o == V_EXCEPTION)
            return o;
        js_create_data(js, object_of(o), js->names[A_status],
                       magic == 1 ? js->names[A_fulfilled] : js->names[A_rejected]);
        js_create_data(js, object_of(o), magic == 1 ? js->names[A_value] : js->names[A_reason], v);
        v = o;
    }
    object_t *values = object_of(state->values[S_VALUES]);
    if (index < values->length && index < values->element_count)
        values->elements[index] = v;
    int32_t remaining = int_of(state->values[S_REMAINING]) - 1;
    state->values[S_REMAINING] = v_int(remaining);
    if (!remaining)
    {
        value_t sv = v_cell(state);
        js_root(js, &sv);
        int r = finish_combinator(js, state, magic == 3 ? 2 : 0);
        js_unroot(js, 1);
        return r < 0 ? V_EXCEPTION : V_UNDEFINED;
    }
    return V_UNDEFINED;
}

static value_t element_function(js_t *js, value_t called, uint32_t index, value_t state, int magic)
{
    value_box_t *b = box_new(js, 3);
    if (!b)
        return js_throw_memory(js);
    b->values[0] = called;
    b->values[1] = v_int((int32_t)index);
    b->values[2] = state;
    value_t f = native_data_new(js, combinator_element, 1, v_cell(b));
    if (f != V_EXCEPTION)
        ((native_function_t *)object_of(f))->magic = (int16_t)magic;
    return f;
}

NATIVE(promise_combinator)
{
    UNUSED;
    capability_t c;
    if (new_capability(js, self, &c) < 0)
        return V_EXCEPTION;
    value_t resolve = V_UNDEFINED, state = V_UNDEFINED, next_promise = V_UNDEFINED;
    value_t fs[2] = {V_UNDEFINED, V_UNDEFINED};
    iter_t it = {V_UNDEFINED, V_UNDEFINED, true};
    js_root(js, &self);
    js_root(js, &c.promise);
    js_root(js, &c.resolve);
    js_root(js, &c.reject);
    js_root(js, &resolve);
    js_root(js, &state);
    js_root(js, &next_promise);
    js_root(js, &fs[0]);
    js_root(js, &fs[1]);
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    value_t result = c.promise;
    resolve = js_get(js, self, js->names[A_resolve]);
    if (resolve == V_EXCEPTION)
        goto abrupt;
    if (!js_is_callable(resolve))
    {
        js_throw_error(js, ERR_TYPE, "Promise resolve or reject function is not callable");
        goto abrupt;
    }
    if (iter_open(js, arg(argc, argv, 0), &it, false) < 0)
    {
        it.done = true;
        goto abrupt;
    }
    if (magic == 3)
    {
        if (capability_functions(js, &c) < 0)
            goto abrupt;
    }
    else
    {
        value_box_t *s = box_new(js, S_COUNT);
        if (!s)
        {
            js_throw_memory(js);
            goto abrupt;
        }
        state = v_cell(s);
        s->values[S_VALUES] = array_new(js, 0);
        if (s->values[S_VALUES] == V_EXCEPTION)
            goto abrupt;
        s->values[S_REMAINING] = v_int(1);
        /* The element functions and then share one pair of functions */
        if (capability_functions(js, &c) < 0)
            goto abrupt;
        s = pointer_of(state);
        s->values[S_PROMISE] = c.promise;
        s->values[S_RESOLVE] = c.resolve;
        s->values[S_REJECT] = c.reject;
    }
    for (uint32_t index = 0;; ++index)
    {
        value_t v;
        int step = iter_step(js, &it, &v);
        if (step < 0)
        {
            it.done = true;
            goto abrupt;
        }
        if (!step)
            break;
        next_promise = js_call(js, resolve, self, 1, &v);
        if (next_promise == V_EXCEPTION)
            goto abrupt;
        if (magic == 3)
        {
            fs[0] = c.resolve;
            fs[1] = c.reject;
        }
        else
        {
            value_box_t *s = pointer_of(state);
            if (!array_push(js, s->values[S_VALUES], V_UNDEFINED))
            {
                js_throw_memory(js);
                goto abrupt;
            }
            value_box_t *called = box_new(js, 1);
            if (!called)
            {
                js_throw_memory(js);
                goto abrupt;
            }
            called->values[0] = V_FALSE;
            value_t cv = v_cell(called);
            js_root(js, &cv);
            if (magic == 0)
            {
                fs[0] = element_function(js, cv, index, state, 0);
                fs[1] = c.reject;
            }
            else if (magic == 1)
            {
                fs[0] = element_function(js, cv, index, state, 1);
                fs[1] =
                    fs[0] == V_EXCEPTION ? V_EXCEPTION : element_function(js, cv, index, state, 2);
            }
            else
            {
                fs[0] = c.resolve;
                fs[1] = element_function(js, cv, index, state, 3);
            }
            js_unroot(js, 1);
            if (fs[0] == V_EXCEPTION || fs[1] == V_EXCEPTION)
                goto abrupt;
            s = pointer_of(state);
            s->values[S_REMAINING] = v_int(int_of(s->values[S_REMAINING]) + 1);
        }
        if (js_invoke(js, next_promise, js->names[A_then], 2, fs) == V_EXCEPTION)
            goto abrupt;
    }
    if (magic != 3)
    {
        value_box_t *s = pointer_of(state);
        int32_t remaining = int_of(s->values[S_REMAINING]) - 1;
        s->values[S_REMAINING] = v_int(remaining);
        if (!remaining && finish_combinator(js, s, magic) < 0)
            goto abrupt_late;
    }
    goto done;
abrupt:
    if (js->terminated)
    {
        result = V_EXCEPTION;
        goto done;
    }
    if (!it.done && is_object(it.iterator))
        iter_close(js, &it, true);
abrupt_late:
    result = reject_abrupt(js, &c);
done:
    js_unroot(js, 11);
    return result;
}

/* The prototype */

NATIVE(promise_proto_then)
{
    UNUSED;
    if (!is_promise(self))
        return js_throw_error(
            js, ERR_TYPE, "Method Promise.prototype.then called on incompatible receiver %v", self);
    value_t on_fulfilled = arg(argc, argv, 0), on_rejected = arg(argc, argv, 1);
    js_root(js, &self);
    js_root(js, &on_fulfilled);
    js_root(js, &on_rejected);
    value_t result = V_EXCEPTION;
    value_t c = species_constructor(js, self, v_object(js->ctors[CTOR_PROMISE]));
    capability_t cap;
    if (c != V_EXCEPTION && new_capability(js, c, &cap) == 0 &&
        then_with(js, self, on_fulfilled, on_rejected, &cap) == 0)
        result = cap.promise;
    js_unroot(js, 3);
    return result;
}

NATIVE(promise_proto_catch)
{
    UNUSED;
    value_t args[2] = {V_UNDEFINED, arg(argc, argv, 0)};
    return js_invoke(js, self, js->names[A_then], 2, args);
}

/* finally: then-finally 0 and catch-finally 1 have a box of onFinally and the constructor;
   the functions after them return the value 0 or throw it 1 */
NATIVE(finally_value)
{
    UNUSED;
    value_t v = native_data(js);
    if (magic)
        return js_throw(js, v);
    return v;
}

NATIVE(finally_step)
{
    UNUSED;
    value_box_t *b = pointer_of(native_data(js));
    value_t v = arg(argc, argv, 0);
    value_t on_finally = b->values[0], c = b->values[1];
    js_root(js, &v);
    js_root(js, &c);
    value_t result = js_call(js, on_finally, V_UNDEFINED, 0, 0);
    value_t promise = result == V_EXCEPTION ? result : promise_resolve(js, c, result);
    js_root(js, &promise);
    value_t thunk = promise == V_EXCEPTION ? promise : native_data_new(js, finally_value, 0, v);
    if (thunk != V_EXCEPTION)
    {
        ((native_function_t *)object_of(thunk))->magic = (int16_t)magic;
        thunk = js_invoke(js, promise, js->names[A_then], 1, &thunk);
    }
    js_unroot(js, 3);
    return thunk;
}

NATIVE(promise_proto_finally)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "Method Promise.prototype.finally called on a non-object");
    value_t on_finally = arg(argc, argv, 0);
    js_root(js, &self);
    js_root(js, &on_finally);
    value_t c = species_constructor(js, self, v_object(js->ctors[CTOR_PROMISE]));
    value_t fs[2] = {on_finally, on_finally};
    js_root(js, &fs[0]);
    js_root(js, &fs[1]);
    value_t result = V_EXCEPTION;
    if (c == V_EXCEPTION)
        goto done;
    if (js_is_callable(on_finally))
    {
        js_root(js, &c);
        value_box_t *b = box_new(js, 2);
        if (b)
        {
            b->values[0] = on_finally;
            b->values[1] = c;
            value_t bv = v_cell(b);
            js_root(js, &bv);
            fs[0] = native_data_new(js, finally_step, 1, bv);
            fs[1] = fs[0] == V_EXCEPTION ? V_EXCEPTION : native_data_new(js, finally_step, 1, bv);
            if (fs[1] != V_EXCEPTION)
                ((native_function_t *)object_of(fs[1]))->magic = 1;
            js_unroot(js, 1);
        }
        else
            fs[0] = js_throw_memory(js);
        js_unroot(js, 1);
        if (fs[0] == V_EXCEPTION || fs[1] == V_EXCEPTION)
            goto done;
    }
    result = js_invoke(js, self, js->names[A_then], 2, fs);
done:
    js_unroot(js, 4);
    return result;
}

/* Generators */

NATIVE(generator_method)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_GENERATOR)
    {
        static const char *const names[] = {"next", "throw", "return"};
        return js_throw_error(js, ERR_TYPE, "%s method called on incompatible receiver %v",
                              names[magic], self);
    }
    generator_t *g = ((generator_object_t *)object_of(self))->generator;
    return generator_resume(js, g, arg(argc, argv, 0), magic);
}

NATIVE(async_generator_method)
{
    UNUSED;
    return async_gen_enqueue(js, self, arg(argc, argv, 0), magic);
}

/* Async iterators over sync ones */

typedef struct
{
    object_t object;
    value_t iterator, next;
} async_from_sync_t;

static void async_from_sync_mark(js_t *js, object_t *o)
{
    async_from_sync_t *a = (async_from_sync_t *)o;
    gc_mark_value(js, a->iterator);
    gc_mark_value(js, a->next);
}

value_t async_from_sync(js_t *js, value_t iterator, value_t next)
{
    js_root(js, &iterator);
    js_root(js, &next);
    async_from_sync_t *a =
        (async_from_sync_t *)object_new(js, js->protos[PROTO_ASYNC_FROM_SYNC_ITERATOR],
                                        CLASS_ASYNC_FROM_SYNC, sizeof(async_from_sync_t));
    js_unroot(js, 2);
    if (!a)
        return js_throw_memory(js);
    a->iterator = iterator;
    a->next = next;
    return v_object(&a->object);
}

/* unwrap 0 makes the result of the value; close 1 closes the iterator and throws again */
NATIVE(async_from_sync_step)
{
    UNUSED;
    value_box_t *b = pointer_of(native_data(js));
    value_t v = arg(argc, argv, 0);
    if (!magic)
        return iter_result(js, v, b->values[0] == V_TRUE);
    js_root(js, &v);
    iter_t it = {b->values[1], V_UNDEFINED, false};
    js_throw(js, v);
    iter_close(js, &it, true);
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* next 0, throw 1, return 2 */
NATIVE(async_from_sync_method)
{
    UNUSED;
    capability_t c;
    if (new_capability(js, v_object(js->ctors[CTOR_PROMISE]), &c) < 0)
        return V_EXCEPTION;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ASYNC_FROM_SYNC)
        return c.promise;
    async_from_sync_t *a = (async_from_sync_t *)object_of(self);
    value_t iterator = a->iterator, next = a->next, v = arg(argc, argv, 0);
    value_t result = V_UNDEFINED, value = V_UNDEFINED, wrapper = V_UNDEFINED,
            fs[2] = {V_UNDEFINED, V_UNDEFINED};
    js_root(js, &c.promise);
    js_root(js, &iterator);
    js_root(js, &next);
    js_root(js, &v);
    js_root(js, &result);
    js_root(js, &value);
    js_root(js, &wrapper);
    js_root(js, &fs[0]);
    js_root(js, &fs[1]);
    value_t answer = c.promise;
    bool close_on_rejection = magic != RESUME_RETURN;
    if (magic == RESUME_NEXT)
        result = js_call(js, next, iterator, argc ? 1 : 0, &v);
    else
    {
        value_t method = js_get_method(
            js, iterator, magic == RESUME_THROW ? js->names[A_throw] : js->names[A_return]);
        if (method == V_EXCEPTION)
            goto abrupt;
        if (is_undefined(method))
        {
            if (magic == RESUME_RETURN)
            {
                value_t r = iter_result(js, v, true);
                if (r == V_EXCEPTION || settle(js, &c, r, false) < 0)
                    goto abrupt;
                goto done;
            }
            /* No throw: the iterator is closed, and the protocol was broken */
            iter_t it = {iterator, next, false};
            if (iter_close(js, &it, false) < 0)
                goto abrupt;
            js_throw_error(js, ERR_TYPE, "The iterator does not provide a 'throw' method");
            goto abrupt;
        }
        result = js_call(js, method, iterator, argc ? 1 : 0, &v);
    }
    if (result == V_EXCEPTION)
        goto abrupt;
    if (!is_object(result))
    {
        js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", result);
        goto abrupt;
    }
    value_t d = js_get(js, result, js->names[A_done]);
    if (d == V_EXCEPTION)
        goto abrupt;
    bool done = js_truthy(d);
    value = js_get(js, result, js->names[A_value]);
    if (value == V_EXCEPTION)
        goto abrupt;
    wrapper = promise_resolve(js, v_object(js->ctors[CTOR_PROMISE]), value);
    if (wrapper == V_EXCEPTION)
    {
        if (!done && close_on_rejection && !js->terminated)
        {
            iter_t it = {iterator, next, false};
            iter_close(js, &it, true);
        }
        goto abrupt;
    }
    value_box_t *b = box_new(js, 2);
    if (!b)
    {
        js_throw_memory(js);
        goto abrupt;
    }
    b->values[0] = v_bool(done);
    b->values[1] = iterator;
    value_t bv = v_cell(b);
    js_root(js, &bv);
    fs[0] = native_data_new(js, async_from_sync_step, 1, bv);
    if (fs[0] != V_EXCEPTION && !done && close_on_rejection)
    {
        fs[1] = native_data_new(js, async_from_sync_step, 1, bv);
        if (fs[1] != V_EXCEPTION)
            ((native_function_t *)object_of(fs[1]))->magic = 1;
    }
    js_unroot(js, 1);
    if (fs[0] == V_EXCEPTION || fs[1] == V_EXCEPTION)
        goto abrupt;
    if (then_with(js, wrapper, fs[0], fs[1], &c) < 0)
        goto abrupt;
    goto done;
abrupt:
    answer = reject_abrupt(js, &c);
done:
    js_unroot(js, 9);
    return answer;
}

void init_promise(js_t *js)
{
    class_ops[CLASS_PROMISE].mark = promise_mark;
    class_ops[CLASS_ASYNC_FROM_SYNC].mark = async_from_sync_mark;
    js->reaction_job = native_new(js, reaction_job, "", 3, 0);
    js->thenable_job = native_new(js, thenable_job, "", 3, 0);
    object_t *proto = js->protos[PROTO_PROMISE];
    object_t *ctor = make_constructor(js, "Promise", promise_constructor, 1, proto, 0);
    if (!ctor)
        return;
    js->ctors[CTOR_PROMISE] = ctor;
    js_method(js, ctor, "all", promise_combinator, 1, 0);
    js_method(js, ctor, "allSettled", promise_combinator, 1, 1);
    js_method(js, ctor, "any", promise_combinator, 1, 2);
    js_method(js, ctor, "race", promise_combinator, 1, 3);
    js_method(js, ctor, "reject", promise_static_reject, 1, 0);
    js_method(js, ctor, "resolve", promise_static_resolve, 1, 0);
    js_method(js, ctor, "try", promise_try, 1, 0);
    js_method(js, ctor, "withResolvers", promise_with_resolvers, 0, 0);
    js_method(js, ctor, "get @@species", return_this, 0, 0);
    js_method(js, proto, "then", promise_proto_then, 2, 0);
    js_method(js, proto, "catch", promise_proto_catch, 1, 0);
    js_method(js, proto, "finally", promise_proto_finally, 1, 0);
    js_define_tag(js, proto, "Promise");
    js->promise_then = js_get(js, v_object(proto), js->names[A_then]);
}

void init_generator(js_t *js)
{
    object_t *g = js->protos[PROTO_GENERATOR];
    js_method(js, g, "next", generator_method, 1, RESUME_NEXT);
    js_method(js, g, "return", generator_method, 1, RESUME_RETURN);
    js_method(js, g, "throw", generator_method, 1, RESUME_THROW);
    js_define_tag(js, g, "Generator");
    object_t *ag = js->protos[PROTO_ASYNC_GENERATOR];
    js_method(js, ag, "next", async_generator_method, 1, RESUME_NEXT);
    js_method(js, ag, "return", async_generator_method, 1, RESUME_RETURN);
    js_method(js, ag, "throw", async_generator_method, 1, RESUME_THROW);
    js_define_tag(js, ag, "AsyncGenerator");
    js_define_tag(js, js->protos[PROTO_GENERATOR_FUNCTION], "GeneratorFunction");
    js_define_tag(js, js->protos[PROTO_ASYNC_GENERATOR_FUNCTION], "AsyncGeneratorFunction");
    js_define_tag(js, js->protos[PROTO_ASYNC_FUNCTION], "AsyncFunction");
    object_t *a = js->protos[PROTO_ASYNC_FROM_SYNC_ITERATOR];
    js_method(js, a, "next", async_from_sync_method, 1, RESUME_NEXT);
    js_method(js, a, "return", async_from_sync_method, 1, RESUME_RETURN);
    js_method(js, a, "throw", async_from_sync_method, 1, RESUME_THROW);
}
