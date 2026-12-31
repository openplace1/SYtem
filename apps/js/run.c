#include "js/engine.h"
#include "lib/heap.h"

/* The machine runs code with a stack of values and frames. Calls from scripts to scripts
   push a frame and go on in the same loop; natives that call scripts start a loop of their
   own, which ends when its first frame returns. Generators and async functions keep their
   frame in a cell, and every run of theirs is such a loop. */

enum
{
#define OP(name, operands, popped, pushed) OP_##name,
#include "js/opcodes.h"
#undef OP
    OP_COUNT
};

#define FRAME_LIMIT 8000u
#define STACK_VALUES 131072u
#define NATIVE_DEPTH 160u
#define STEPS 4096u

#define SUSPENDED V_NONE /* what a run returns when its generator frame waits */

static value_t execute(js_t *js, frame_t *entry, value_t throw_value);

/* The stack */

bool machine_init(js_t *js)
{
    js->stack = heap_alloc(STACK_VALUES * (uint32_t)sizeof(value_t));
    js->frames = heap_alloc(FRAME_LIMIT * (uint32_t)sizeof(frame_t));
    if (!js->stack || !js->frames)
        return false;
    js->stack_end = js->stack + STACK_VALUES;
    js->stack_top = js->stack;
    js->frame_count = 0;
    js->frame = 0;
    js->open_maps = 0;
    js->stamp_next = 0;
    return true;
}

void machine_free(js_t *js)
{
    if (js->open_maps)
        for (uint32_t i = 0; i < FRAME_LIMIT; ++i)
        {
            heap_free(js->open_maps[i].upvalue);
            heap_free(js->open_maps[i].stamp);
        }
    heap_free(js->open_maps);
    js->open_maps = 0;
    heap_free(js->stack);
    heap_free(js->frames);
    js->stack = 0;
    js->frames = 0;
}

static value_t stack_overflow(js_t *js)
{
    return js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
}

/* Upvalues */

#define MAPPED_SLOTS 48u /* frames with this many slots find their upvalues through a map */

static open_map_t *open_map_of(js_t *js, frame_t *f)
{
    if (f->map)
        return f->map;
    /* Only from the first upvalue of the call on, so that the map holds them all */
    if (f->open)
        return 0;
    uint32_t need = f->code ? f->code->formal_count + f->code->local_count : 0;
    if (need < MAPPED_SLOTS || f->generator || f < js->frames || f >= js->frames + FRAME_LIMIT)
        return 0;
    if (!js->open_maps)
    {
        js->open_maps = heap_alloc(FRAME_LIMIT * (uint32_t)sizeof(open_map_t));
        if (!js->open_maps)
            return 0;
        for (uint32_t i = 0; i < FRAME_LIMIT; ++i)
            js->open_maps[i] = (open_map_t){0, 0, 0};
    }
    open_map_t *m = &js->open_maps[f - js->frames];
    if (m->size < need)
    {
        upvalue_t **upvalues = heap_resize(m->upvalue, need * (uint32_t)sizeof(upvalue_t *));
        if (upvalues)
            m->upvalue = upvalues;
        uint32_t *stamps = upvalues ? heap_resize(m->stamp, need * 4u) : 0;
        if (!stamps)
            return 0;
        m->stamp = stamps;
        for (uint32_t i = m->size; i < need; ++i)
            stamps[i] = 0;
        m->size = need;
    }
    f->map = m;
    return m;
}

static upvalue_t *upvalue_find(js_t *js, frame_t *f, value_t *slot)
{
    open_map_t *m = open_map_of(js, f);
    uint32_t index = (uint32_t)(slot - f->slots);
    if (m)
    {
        /* The list of a mapped frame is in no order */
        if (index < m->size)
        {
            if (m->stamp[index] == f->stamp)
                return m->upvalue[index];
        }
        else
            for (upvalue_t *u = f->open; u; u = u->next_open)
                if (u->location == slot)
                    return u;
        upvalue_t *u = gc_alloc(js, CELL_UPVALUE, sizeof(upvalue_t));
        if (!u)
            return 0;
        u->location = slot;
        u->closed = V_UNDEFINED;
        u->next_open = f->open;
        f->open = u;
        if (index < m->size)
        {
            m->upvalue[index] = u;
            m->stamp[index] = f->stamp;
        }
        return u;
    }
    upvalue_t **link = &f->open;
    while (*link && (*link)->location > slot)
        link = &(*link)->next_open;
    if (*link && (*link)->location == slot)
        return *link;
    upvalue_t *u = gc_alloc(js, CELL_UPVALUE, sizeof(upvalue_t));
    if (!u)
        return 0;
    u->location = slot;
    u->closed = V_UNDEFINED;
    u->next_open = *link;
    *link = u;
    return u;
}

/* Closes the upvalues of slots from the given one up */
static void upvalues_close(frame_t *f, value_t *from)
{
    if (f->map)
    {
        for (upvalue_t **link = &f->open; *link;)
        {
            upvalue_t *u = *link;
            if (u->location < from)
            {
                link = &u->next_open;
                continue;
            }
            uint32_t index = (uint32_t)(u->location - f->slots);
            if (index < f->map->size)
                f->map->stamp[index] = 0;
            u->closed = *u->location;
            u->location = &u->closed;
            *link = u->next_open;
            u->next_open = 0;
        }
        return;
    }
    while (f->open && f->open->location >= from)
    {
        upvalue_t *u = f->open;
        u->closed = *u->location;
        u->location = &u->closed;
        f->open = u->next_open;
        u->next_open = 0;
    }
}

/* Functions */

static object_t *function_proto(js_t *js, code_t *code)
{
    uint32_t f = code->flags;
    if ((f & CODE_GENERATOR) && (f & CODE_ASYNC))
        return js->protos[PROTO_ASYNC_GENERATOR_FUNCTION];
    if (f & CODE_GENERATOR)
        return js->protos[PROTO_GENERATOR_FUNCTION];
    if (f & CODE_ASYNC)
        return js->protos[PROTO_ASYNC_FUNCTION];
    return js->protos[PROTO_FUNCTION];
}

void set_function_length(js_t *js, object_t *f, int64_t length)
{
    js_define(js, f, js->names[A_length], v_number(num_from_int64(length)), PROP_CONFIGURABLE);
}

/* SetFunctionName: symbols become [description] */
void set_function_name(js_t *js, object_t *f, key_t key, const char *prefix)
{
    value_t name = key;
    if (is_symbol(key))
    {
        symbol_t *s = pointer_of(key);
        if (is_undefined(s->description))
            name = js->names[A_empty];
        else
        {
            value_t open = str_ascii(js, "[");
            value_t close = str_ascii(js, "]");
            name = open == V_EXCEPTION || close == V_EXCEPTION
                       ? V_EXCEPTION
                       : str_concat(js, open, s->description);
            name = name == V_EXCEPTION ? name : str_concat(js, name, close);
        }
    }
    else if (key_is_index(key))
        name = key_to_value(js, key);
    if (name == V_EXCEPTION)
        return;
    if (prefix)
    {
        value_t p = str_ascii(js, prefix);
        name = p == V_EXCEPTION ? p : str_concat(js, p, name);
        if (name == V_EXCEPTION)
            return;
    }
    js_define(js, f, js->names[A_name], name, PROP_CONFIGURABLE);
}

value_t closure_new(js_t *js, code_t *code, upvalue_t **upvalues, object_t *home)
{
    function_t *f =
        (function_t *)object_new(js, function_proto(js, code), CLASS_FUNCTION, sizeof(function_t));
    if (!f)
        return js_throw_memory(js);
    f->code = code;
    f->upvalues = upvalues;
    f->home = home;
    f->fields = V_UNDEFINED;
    f->realm_global = V_UNDEFINED;
    object_t *o = &f->object;
    o->flags |= OBJECT_CALLABLE;
    uint32_t flags = code->flags;
    bool ordinary =
        !(flags & (CODE_ARROW | CODE_METHOD | CODE_GENERATOR | CODE_ASYNC | CODE_SCRIPT));
    if (ordinary || (flags & CODE_CONSTRUCTOR))
        o->flags |= OBJECT_CONSTRUCTOR;
    if (flags & CODE_CONSTRUCTOR)
    {
        o->flags |= OBJECT_CLASS_CONSTRUCTOR;
        if (flags & CODE_DERIVED)
            o->flags |= OBJECT_DERIVED;
    }
    /* length, name and prototype come when they are first used (function_materialize):
       most functions of a big page never need them */
    o->flags |= OBJECT_LAZY;
    return v_object(o);
}

void function_materialize(js_t *js, object_t *o)
{
    o->flags &= ~OBJECT_LAZY;
    code_t *code = ((function_t *)o)->code;
    uint32_t flags = code->flags;
    bool ordinary =
        !(flags & (CODE_ARROW | CODE_METHOD | CODE_GENERATOR | CODE_ASYNC | CODE_SCRIPT));
    /* Allocations do not collect, so the function stays where it is */
    set_function_length(js, o, code->param_count);
    js_define(js, o, js->names[A_name], code->name, PROP_CONFIGURABLE);
    if (ordinary || (flags & CODE_GENERATOR))
    {
        /* The prototype: an object with constructor, or one inheriting from the generator
           prototypes */
        object_t *proto_of_proto = js->protos[PROTO_OBJECT];
        if (flags & CODE_GENERATOR)
            proto_of_proto =
                js->protos[(flags & CODE_ASYNC) ? PROTO_ASYNC_GENERATOR : PROTO_GENERATOR];
        object_t *proto = object_new(js, proto_of_proto, CLASS_OBJECT, sizeof(object_t));
        if (!proto)
            return;
        if (!(flags & CODE_GENERATOR))
            js_define(js, proto, js->names[A_constructor], v_object(o), PROP_HIDDEN);
        js_define(js, o, js->names[A_prototype], v_object(proto), PROP_WRITABLE);
    }
}

/* A closure of code in a constant, its upvalues from the running frame */
static value_t make_closure(js_t *js, frame_t *f, code_t *code)
{
    upvalue_t **upvalues = 0;
    if (code->capture_count)
    {
        upvalues = gc_block(js, code->capture_count * (uint32_t)sizeof(upvalue_t *));
        if (!upvalues)
            return js_throw_memory(js);
        for (uint32_t i = 0; i < code->capture_count; ++i)
        {
            capture_t *c = &code->captures[i];
            upvalue_t *u;
            if (c->from_parent_local)
                u = upvalue_find(js, f, &f->slots[c->index]);
            else
                u = f->function->upvalues[c->index];
            if (!u)
            {
                gc_block_free(js, upvalues, code->capture_count * (uint32_t)sizeof(upvalue_t *));
                return js_throw_memory(js);
            }
            upvalues[i] = u;
        }
    }
    function_t *parent = f->function;
    object_t *home = (code->flags & CODE_ARROW) && parent ? parent->home : 0;
    value_t r = closure_new(js, code, upvalues, home);
    if (r == V_EXCEPTION && upvalues)
        gc_block_free(js, upvalues, code->capture_count * (uint32_t)sizeof(upvalue_t *));
    return r;
}

/* Natives */

value_t native_with_name(js_t *js, native_t call, value_t name, int length, int magic)
{
    native_function_t *n = (native_function_t *)object_new(js, js->protos[PROTO_FUNCTION],
                                                           CLASS_NATIVE, sizeof(native_function_t));
    if (!n)
        return js_throw_memory(js);
    n->call = call;
    n->magic = (int16_t)magic;
    n->length = (uint16_t)length;
    n->data = V_UNDEFINED;
    n->object.flags |= OBJECT_CALLABLE;
    js_define(js, &n->object, js->names[A_length], v_int(length), PROP_CONFIGURABLE);
    js_define(js, &n->object, js->names[A_name], name, PROP_CONFIGURABLE);
    return v_object(&n->object);
}

value_t native_new(js_t *js, native_t call, const char *name, int length, int magic)
{
    value_t a = atom_new(js, name);
    if (a == V_EXCEPTION)
        return a;
    return native_with_name(js, call, a, length, magic);
}

/* Frames */

static frame_t *frame_push(js_t *js)
{
    if (js->frame_count >= FRAME_LIMIT)
        return 0;
    return &js->frames[js->frame_count++];
}

/* Sets a frame up for a closure; slots is where its values go. The this value of sloppy
   functions is the global object for null and undefined, and an object for primitives. */
static int frame_setup(js_t *js, frame_t *fr, function_t *fn, value_t self, int argc, value_t *argv,
                       value_t new_target, value_t *slots)
{
    code_t *code = fn->code;
    fr->function = fn;
    fr->code = code;
    fr->pc = code->bytes;
    fr->op_start = code->bytes;
    fr->slots = slots;
    uint32_t formal = code->formal_count, n = (uint32_t)argc < formal ? (uint32_t)argc : formal;
    for (uint32_t i = 0; i < n; ++i)
        slots[i] = argv[i];
    uint32_t total = formal + code->local_count;
    for (uint32_t i = n; i < total; ++i)
        slots[i] = V_UNDEFINED;
    fr->sp = slots + total;
    fr->args = argv;
    fr->argc = (uint32_t)argc;
    fr->pop_on_return = 0;
    fr->new_target = new_target;
    fr->open = 0;
    fr->map = 0;
    fr->stamp = ++js->stamp_next ? js->stamp_next : ++js->stamp_next;
    fr->generator = 0;
    fr->flags = 0;
    if (code->flags & CODE_ARROW)
        self = V_UNDEFINED;
    else if (!(code->flags & CODE_STRICT))
    {
        if (is_nullish(self))
            self = v_object(js->global);
        else if (!is_object(self))
        {
            self = js_to_object(js, self);
            if (self == V_EXCEPTION)
                return -1;
        }
    }
    fr->this_value = self;
    return 0;
}

static void frame_link(js_t *js, frame_t *fr)
{
    fr->caller = js->frame;
    js->frame = fr;
}

/* Generators and async functions */

static value_t generator_start(js_t *js, function_t *fn, value_t self, int argc, value_t *argv,
                               int kind);

value_t run_code(js_t *js, function_t *fn, value_t self, int argc, value_t *argv,
                 value_t new_target)
{
    code_t *code = fn->code;
    if (code->flags & (CODE_GENERATOR | CODE_ASYNC))
        return generator_start(js, fn, self, argc, argv,
                               (code->flags & CODE_GENERATOR)
                                   ? ((code->flags & CODE_ASYNC) ? GENERATOR_ASYNC : GENERATOR_SYNC)
                                   : GENERATOR_ASYNC_FUNCTION);
    if (js->depth >= NATIVE_DEPTH)
        return stack_overflow(js);
    uint32_t need = code->formal_count + code->local_count + code->stack_size;
    if (js->stack_top + need > js->stack_end)
        return stack_overflow(js);
    frame_t *fr = frame_push(js);
    if (!fr)
        return stack_overflow(js);
    value_t *slots = js->stack_top;
    if (frame_setup(js, fr, fn, self, argc, argv, new_target, slots) < 0)
    {
        --js->frame_count;
        return V_EXCEPTION;
    }
    js->stack_top = slots + need;
    fr->flags = FRAME_ENTRY;
    if (!is_undefined(new_target))
        fr->flags |= FRAME_CONSTRUCT;
    if (!is_undefined(new_target) && !(code->flags & CODE_DERIVED))
    {
        /* this of new: an object from the prototype of new.target */
        object_t *proto = js_proto_from(js, new_target, PROTO_OBJECT);
        object_t *o = proto ? object_new(js, proto, CLASS_OBJECT, sizeof(object_t)) : 0;
        if (!o)
        {
            js->stack_top = slots;
            --js->frame_count;
            return proto ? js_throw_memory(js) : V_EXCEPTION;
        }
        fr->this_value = v_object(o);
    }
    else if (!is_undefined(new_target))
        fr->this_value = V_UNINIT;
    frame_link(js, fr);
    ++js->depth;
    value_t r = execute(js, fr, V_NONE);
    --js->depth;
    return r;
}

/* Eval code runs as a function without parameters whose captures come from the frame of its
   caller, with this and new.target of that frame */
static value_t run_eval(js_t *js, function_t *fn, value_t self, value_t new_target)
{
    code_t *code = fn->code;
    if (js->depth >= NATIVE_DEPTH)
        return stack_overflow(js);
    uint32_t need = code->formal_count + code->local_count + code->stack_size;
    if (js->stack_top + need > js->stack_end)
        return stack_overflow(js);
    frame_t *fr = frame_push(js);
    if (!fr)
        return stack_overflow(js);
    value_t *slots = js->stack_top;
    if (frame_setup(js, fr, fn, self, 0, 0, new_target, slots) < 0)
    {
        --js->frame_count;
        return V_EXCEPTION;
    }
    js->stack_top = slots + need;
    fr->flags = FRAME_ENTRY;
    frame_link(js, fr);
    ++js->depth;
    value_t r = execute(js, fr, V_NONE);
    --js->depth;
    return r;
}

static value_t eval_source(js_t *js, value_t source, const char *name, bool strict, bool is_eval,
                           frame_t *caller, value_t scope)
{
    uint32_t length;
    char *text = str_utf8(js, source, &length);
    if (!text)
        return js_throw_memory(js);
    compile_t c = {0};
    c.source = text;
    c.length = length;
    c.name = name;
    c.line = 1;
    c.strict = strict;
    c.eval = is_eval;
    c.eval_frame = caller;
    c.eval_scope = caller ? scope : V_UNDEFINED;
    value_t code = compile(js, &c);
    heap_free(text);
    if (code == V_EXCEPTION)
        return code;
    js_root(js, &code);
    value_t fn;
    if (caller)
    {
        fn = make_closure(js, caller, pointer_of(code));
        if (fn != V_EXCEPTION && caller->function)
            ((function_t *)object_of(fn))->home = caller->function->home;
    }
    else
        fn = closure_new(js, pointer_of(code), 0, 0);
    js_unroot(js, 1);
    if (fn == V_EXCEPTION)
        return fn;
    js_root(js, &fn);
    value_t r;
    if (caller)
        r = run_eval(js, (function_t *)object_of(fn), caller->this_value, caller->new_target);
    else
        r = run_eval(js, (function_t *)object_of(fn), v_object(js->global), V_UNDEFINED);
    js_unroot(js, 1);
    return r;
}

value_t direct_eval(js_t *js, frame_t *caller, value_t x, value_t scope)
{
    if (!is_string(x))
        return x;
    return eval_source(js, x, "eval", (caller->code->flags & CODE_STRICT) != 0, true, caller,
                       scope);
}

/* Global code: scripts of pages and indirect eval */
value_t js_eval_script(js_t *js, value_t source, const char *name, bool is_eval)
{
    return eval_source(js, source, name, false, is_eval, 0, V_UNDEFINED);
}

static generator_t *generator_new(js_t *js, function_t *fn, value_t self, int argc, value_t *argv,
                                  int kind)
{
    code_t *code = fn->code;
    uint32_t need = code->formal_count + code->local_count + code->stack_size;
    uint32_t count = need + (uint32_t)argc;
    generator_t *g = gc_alloc(js, CELL_GENERATOR, sizeof(generator_t));
    if (!g)
        return 0;
    g->kind = (uint8_t)kind;
    g->object = V_UNDEFINED;
    g->queue = V_UNDEFINED;
    g->state = GEN_EXECUTING;
    g->buffer = gc_block(js, count * (uint32_t)sizeof(value_t));
    if (!g->buffer)
        return 0;
    g->buffer_count = count;
    for (uint32_t i = 0; i < count; ++i)
        g->buffer[i] = V_UNDEFINED;
    value_t *args = g->buffer + need;
    for (int i = 0; i < argc; ++i)
        args[i] = argv[i];
    frame_t *fr = &g->frame;
    if (frame_setup(js, fr, fn, self, argc, args, V_UNDEFINED, g->buffer) < 0)
        return 0;
    fr->generator = g;
    fr->flags = FRAME_ENTRY;
    return g;
}

static value_t async_gen_drain(js_t *js, generator_t *g);
static void async_function_finish(js_t *js, generator_t *g, value_t result);

static value_t generator_start(js_t *js, function_t *fn, value_t self, int argc, value_t *argv,
                               int kind)
{
    if (js->depth >= NATIVE_DEPTH)
        return stack_overflow(js);
    value_t fv = v_object(&fn->object);
    js_root(js, &fv);
    generator_t *g = generator_new(js, fn, self, argc, argv, kind);
    js_unroot(js, 1);
    if (!g)
        return js->throwing ? V_EXCEPTION : js_throw_memory(js);
    value_t gv = v_cell(g);
    js_root(js, &gv);
    if (kind == GENERATOR_ASYNC_FUNCTION)
    {
        g->object = promise_new(js);
        if (g->object == V_EXCEPTION)
        {
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
    }
    frame_link(js, &g->frame);
    ++js->depth;
    value_t r = execute(js, &g->frame, V_NONE);
    --js->depth;
    if (kind == GENERATOR_ASYNC_FUNCTION)
    {
        async_function_finish(js, g, r);
        js_unroot(js, 1);
        return js->terminated ? V_EXCEPTION : g->object;
    }
    if (r == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return r;
    }
    /* At INITIAL_YIELD: the generator object, from the prototype of the function */
    value_t proto = js_get(js, fv, js->names[A_prototype]);
    if (proto == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return proto;
    }
    object_t *p =
        is_object(proto)
            ? object_of(proto)
            : js->protos[kind == GENERATOR_ASYNC ? PROTO_ASYNC_GENERATOR : PROTO_GENERATOR];
    generator_object_t *o = (generator_object_t *)object_new(
        js, p, kind == GENERATOR_ASYNC ? CLASS_ASYNC_GENERATOR : CLASS_GENERATOR,
        sizeof(generator_object_t));
    js_unroot(js, 1);
    if (!o)
        return js_throw_memory(js);
    o->generator = g;
    g->object = v_object(&o->object);
    if (kind == GENERATOR_ASYNC)
    {
        g->queue = array_new(js, 0);
        if (g->queue == V_EXCEPTION)
            return V_EXCEPTION;
    }
    return g->object;
}

/* Runs a suspended generator on with a value; for yield the mode is pushed too */
static value_t generator_run(js_t *js, generator_t *g, value_t v, int mode, bool push_mode)
{
    if (js->depth >= NATIVE_DEPTH)
        return stack_overflow(js);
    frame_t *fr = &g->frame;
    value_t throw_value = V_NONE;
    if (push_mode)
    {
        *fr->sp++ = v;
        *fr->sp++ = v_int(mode);
    }
    else if (mode == RESUME_THROW)
        throw_value = v;
    else
        *fr->sp++ = v;
    g->state = GEN_EXECUTING;
    frame_link(js, fr);
    ++js->depth;
    value_t gv = v_cell(g);
    js_root(js, &gv);
    value_t r = execute(js, fr, throw_value);
    js_unroot(js, 1);
    --js->depth;
    return r;
}

/* next, throw and return of generators */
value_t generator_resume(js_t *js, generator_t *g, value_t v, int mode)
{
    switch (g->state)
    {
    case GEN_EXECUTING:
    case GEN_AWAITING:
        return js_throw_error(js, ERR_TYPE, "Generator is already running");
    case GEN_DONE:
        if (mode == RESUME_THROW)
            return js_throw(js, v);
        return iter_result(js, mode == RESUME_RETURN ? v : V_UNDEFINED, true);
    case GEN_START:
        if (mode != RESUME_NEXT)
        {
            g->state = GEN_DONE;
            if (mode == RESUME_THROW)
                return js_throw(js, v);
            return iter_result(js, v, true);
        }
        /* The value of the first next is not seen */
        {
            if (js->depth >= NATIVE_DEPTH)
                return stack_overflow(js);
            g->state = GEN_EXECUTING;
            frame_link(js, &g->frame);
            ++js->depth;
            value_t gv = v_cell(g);
            js_root(js, &gv);
            value_t r = execute(js, &g->frame, V_NONE);
            js_unroot(js, 1);
            --js->depth;
            if (r == V_EXCEPTION)
                return r;
            if (g->raw)
            {
                g->raw = false;
                return r;
            }
            return iter_result(js, r, g->state == GEN_DONE);
        }
    default:
    {
        value_t r = generator_run(js, g, v, mode, true);
        if (r == V_EXCEPTION)
            return r;
        if (g->raw)
        {
            g->raw = false;
            return r;
        }
        return iter_result(js, r, g->state == GEN_DONE);
    }
    }
}

/* Await: the promise settles, and the frame goes on */
void generator_await_resume(js_t *js, generator_t *g, value_t v, bool rejected)
{
    if (g->state != GEN_AWAITING)
        return;
    value_t gv = v_cell(g);
    js_root(js, &gv);
    value_t r = generator_run(js, g, v, rejected ? RESUME_THROW : RESUME_NEXT, false);
    if (g->kind == GENERATOR_ASYNC_FUNCTION)
        async_function_finish(js, g, r);
    else
        async_gen_after_run(js, g, r);
    js_unroot(js, 1);
}

static void async_function_finish(js_t *js, generator_t *g, value_t r)
{
    if (r == SUSPENDED)
        return;
    if (r == V_EXCEPTION)
    {
        if (js->terminated)
            return;
        value_t e = js_catch(js);
        promise_settle_resolution(js, g->object, e, true);
        return;
    }
    promise_settle_resolution(js, g->object, r, false);
}

/* Await inside the frame: suspends it until the promise of the value settles */
static int await_value(js_t *js, generator_t *g, value_t v)
{
    value_t p = promise_resolve(js, v_object(js->ctors[CTOR_PROMISE]), v);
    if (p == V_EXCEPTION)
        return -1;
    if (promise_await(js, p, g) < 0)
        return -1;
    g->state = GEN_AWAITING;
    return 0;
}

/* Async generators: requests are boxes of mode, value and the promise of the answer */

static void async_gen_complete(js_t *js, generator_t *g, value_t v, bool done, bool reject)
{
    object_t *queue = object_of(g->queue);
    if (!queue->length)
        return;
    value_box_t *request = pointer_of(queue->elements[0]);
    /* Take it off the queue */
    memmove(queue->elements, queue->elements + 1, (queue->element_count - 1) * sizeof(value_t));
    --queue->element_count;
    --queue->length;
    value_t promise = request->values[2];
    if (reject)
        promise_settle_resolution(js, promise, v, true);
    else
    {
        value_t result = iter_result(js, v, done);
        if (result != V_EXCEPTION)
            promise_settle_resolution(js, promise, result, false);
    }
}

/* What a run of an async generator ended with */
void async_gen_after_run(js_t *js, generator_t *g, value_t r)
{
    if (r == SUSPENDED)
        return; /* awaiting */
    if (r == V_EXCEPTION)
    {
        if (js->terminated)
            return;
        g->state = GEN_DONE;
        async_gen_complete(js, g, js_catch(js), true, true);
    }
    else if (g->state == GEN_DONE)
        async_gen_complete(js, g, r, true, false);
    else
        async_gen_complete(js, g, r, false, false); /* a yield */
    async_gen_drain(js, g);
}

/* The return of a finished async generator awaits its value */
void async_gen_return_settled(js_t *js, generator_t *g, value_t v, bool rejected)
{
    g->state = GEN_DONE;
    async_gen_complete(js, g, v, true, rejected);
    async_gen_drain(js, g);
}

static value_t async_gen_drain(js_t *js, generator_t *g)
{
    value_t gv = v_cell(g);
    js_root(js, &gv);
    while (is_object(g->queue) && object_of(g->queue)->length)
    {
        if (g->state == GEN_EXECUTING || g->state == GEN_AWAITING ||
            g->state == GEN_AWAITING_RETURN)
            break;
        value_box_t *request = pointer_of(object_of(g->queue)->elements[0]);
        int mode = int_of(request->values[0]);
        value_t v = request->values[1];
        if (g->state == GEN_START && mode != RESUME_NEXT)
            g->state = GEN_DONE;
        if (g->state == GEN_DONE)
        {
            if (mode == RESUME_RETURN)
            {
                g->state = GEN_AWAITING_RETURN;
                value_t p = promise_resolve(js, v_object(js->ctors[CTOR_PROMISE]), v);
                if (p == V_EXCEPTION)
                {
                    g->state = GEN_DONE;
                    async_gen_complete(js, g, js_catch(js), true, true);
                    continue;
                }
                promise_await_return(js, p, g);
                break;
            }
            if (mode == RESUME_THROW)
                async_gen_complete(js, g, v, true, true);
            else
                async_gen_complete(js, g, V_UNDEFINED, true, false);
            continue;
        }
        value_t r;
        if (g->state == GEN_START)
        {
            g->state = GEN_EXECUTING;
            frame_link(js, &g->frame);
            ++js->depth;
            r = execute(js, &g->frame, V_NONE);
            --js->depth;
        }
        else
            r = generator_run(js, g, v, mode, true);
        if (r == SUSPENDED)
            break;
        if (r == V_EXCEPTION)
        {
            if (js->terminated)
                break;
            g->state = GEN_DONE;
            async_gen_complete(js, g, js_catch(js), true, true);
            continue;
        }
        async_gen_complete(js, g, r, g->state == GEN_DONE, false);
    }
    js_unroot(js, 1);
    return V_UNDEFINED;
}

/* next, throw and return of async generators: a promise of the answer */
value_t async_gen_enqueue(js_t *js, value_t self, value_t v, int mode)
{
    value_t promise = promise_new(js);
    if (promise == V_EXCEPTION)
        return promise;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ASYNC_GENERATOR)
    {
        js_root(js, &promise);
        js_throw_error(js, ERR_TYPE, "not an AsyncGenerator");
        js_unroot(js, 1);
        promise_settle_resolution(js, promise, js_catch(js), true);
        return promise;
    }
    generator_t *g = ((generator_object_t *)object_of(self))->generator;
    js_root(js, &promise);
    value_box_t *request = box_new(js, 3);
    if (!request)
    {
        js_unroot(js, 1);
        return js_throw_memory(js);
    }
    request->values[0] = v_int(mode);
    request->values[1] = v;
    request->values[2] = promise;
    if (!array_push(js, g->queue, v_cell(request)))
    {
        js_unroot(js, 1);
        return js_throw_memory(js);
    }
    if (g->state != GEN_EXECUTING && g->state != GEN_AWAITING && g->state != GEN_AWAITING_RETURN)
        async_gen_drain(js, g);
    js_unroot(js, 1);
    return promise;
}

/* Calls */

static value_t call_bound(js_t *js, bound_function_t *b, int argc, value_t *argv,
                          value_t new_target, bool construct)
{
    uint32_t count = b->count + (uint32_t)argc;
    if (count > 65535)
        return js_throw_error(js, ERR_RANGE, "Too many arguments");
    value_t local[16];
    value_t *all = count <= 16 ? local : gc_block(js, count * (uint32_t)sizeof(value_t));
    if (!all)
        return js_throw_memory(js);
    for (uint32_t i = 0; i < b->count; ++i)
        all[i] = b->args[i];
    for (int i = 0; i < argc; ++i)
        all[b->count + (uint32_t)i] = argv[i];
    /* The values are held by the bound function and the caller */
    value_t r;
    if (construct)
    {
        if (new_target == v_object(&b->object))
            new_target = b->target;
        r = js_construct(js, b->target, (int)count, all, new_target);
    }
    else
        r = js_call(js, b->target, b->self, (int)count, all);
    if (all != local)
        gc_block_free(js, all, count * (uint32_t)sizeof(value_t));
    return r;
}

static value_t call_native(js_t *js, native_function_t *n, value_t self, int argc, value_t *argv,
                           value_t new_target)
{
    if (js->depth >= NATIVE_DEPTH)
        return stack_overflow(js);
    ++js->depth;
    value_t saved = js->new_target;
    native_function_t *saved_native = js->native;
    js->new_target = new_target;
    js->native = n;
    value_t fv = v_object(&n->object);
    js_root(js, &fv);
    value_t r = n->call(js, self, argc, argv, n->magic);
    js_unroot(js, 1);
    js->new_target = saved;
    js->native = saved_native;
    --js->depth;
    return r;
}

value_t js_call(js_t *js, value_t f, value_t self, int argc, value_t *argv)
{
    if (!is_object(f) || !(object_of(f)->flags & OBJECT_CALLABLE))
        return js_throw_error(js, ERR_TYPE, "%v is not a function", f);
    if (js_stack_low(js))
        return stack_overflow(js);
    object_t *o = object_of(f);
    switch (class_of(o))
    {
    case CLASS_FUNCTION:
        if (o->flags & OBJECT_CLASS_CONSTRUCTOR)
            return js_throw_error(js, ERR_TYPE,
                                  "Class constructor %v cannot be invoked without 'new'",
                                  ((function_t *)o)->code->name);
        /* A call from native code counts as a step too: forEach, map, sort and replace calling
           a function without loops or calls of its own would never meet the time limit */
        if (!--js->steps && js_check_time(js) < 0)
            return V_EXCEPTION;
        return run_code(js, (function_t *)o, self, argc, argv, V_UNDEFINED);
    case CLASS_NATIVE:
        return call_native(js, (native_function_t *)o, self, argc, argv, V_UNDEFINED);
    case CLASS_BOUND:
        return call_bound(js, (bound_function_t *)o, argc, argv, V_UNDEFINED, false);
    case CLASS_PROXY:
        return proxy_call(js, o, self, argc, argv);
    default:
        if (class_ops[class_of(o)].call)
            return class_ops[class_of(o)].call(js, o, self, argc, argv);
        return js_throw_error(js, ERR_TYPE, "%v is not a function", f);
    }
}

value_t js_construct(js_t *js, value_t f, int argc, value_t *argv, value_t new_target)
{
    if (!js_is_constructor(f))
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", f);
    if (js_stack_low(js))
        return stack_overflow(js);
    object_t *o = object_of(f);
    switch (class_of(o))
    {
    case CLASS_FUNCTION:
        return run_code(js, (function_t *)o, V_UNDEFINED, argc, argv, new_target);
    case CLASS_NATIVE:
        return call_native(js, (native_function_t *)o, V_UNDEFINED, argc, argv, new_target);
    case CLASS_BOUND:
        return call_bound(js, (bound_function_t *)o, argc, argv, new_target, true);
    case CLASS_PROXY:
        return proxy_construct(js, o, argc, argv, new_target);
    default:
        return js_throw_error(js, ERR_TYPE, "%v is not a constructor", f);
    }
}

value_t js_invoke(js_t *js, value_t target, key_t key, int argc, value_t *argv)
{
    js_root(js, &target);
    value_t f = js_get(js, target, key);
    js_unroot(js, 1);
    if (f == V_EXCEPTION)
        return f;
    return js_call(js, f, target, argc, argv);
}

object_t *js_proto_from(js_t *js, value_t new_target, int fallback)
{
    if (is_object(new_target))
    {
        value_t p = js_get(js, new_target, js->names[A_prototype]);
        if (p == V_EXCEPTION)
            return 0;
        if (is_object(p))
            return object_of(p);
    }
    return js->protos[fallback];
}

/* Iterators */

value_t iter_result(js_t *js, value_t value, bool done)
{
    value_t o = object_plain(js);
    if (o == V_EXCEPTION)
        return o;
    object_t *r = object_of(o);
    prop_add(js, r, js->names[A_value], value, PROP_DEFAULT);
    prop_add(js, r, js->names[A_done], v_bool(done), PROP_DEFAULT);
    return js->out_of_memory ? js_throw_memory(js) : o;
}

int iter_open(js_t *js, value_t v, iter_t *it, bool async)
{
    value_t method;
    js_root(js, &v);
    if (async)
    {
        method = js_get_method(js, v, js->symbols[SYM_ASYNC_ITERATOR]);
        if (method == V_UNDEFINED)
        {
            /* An async iterator over a sync one */
            method = js_get_method(js, v, js->symbols[SYM_ITERATOR]);
            if (method == V_EXCEPTION)
                goto failed;
            if (is_undefined(method))
            {
                js_throw_error(js, ERR_TYPE, "%v is not async iterable", v);
                goto failed;
            }
            value_t inner = js_call(js, method, v, 0, 0);
            if (inner == V_EXCEPTION)
                goto failed;
            if (!is_object(inner))
            {
                js_throw_error(js, ERR_TYPE,
                               "Result of the Symbol.iterator method is not an object");
                goto failed;
            }
            js_root(js, &inner);
            value_t next = js_get(js, inner, js->names[A_next]);
            js_unroot(js, 1);
            if (next == V_EXCEPTION)
                goto failed;
            it->iterator = async_from_sync(js, inner, next);
            if (it->iterator == V_EXCEPTION)
                goto failed;
            js_root(js, &it->iterator);
            it->next = js_get(js, it->iterator, js->names[A_next]);
            js_unroot(js, 1);
            it->done = false;
            js_unroot(js, 1);
            return it->next == V_EXCEPTION ? -1 : 0;
        }
    }
    else
        method = js_get_method(js, v, js->symbols[SYM_ITERATOR]);
    if (method == V_EXCEPTION)
        goto failed;
    if (is_undefined(method))
    {
        js_throw_error(js, ERR_TYPE, "%v is not iterable", v);
        goto failed;
    }
    it->iterator = js_call(js, method, v, 0, 0);
    if (it->iterator == V_EXCEPTION)
        goto failed;
    if (!is_object(it->iterator))
    {
        js_throw_error(js, ERR_TYPE, "Result of the Symbol.iterator method is not an object");
        goto failed;
    }
    js_root(js, &it->iterator);
    it->next = js_get(js, it->iterator, js->names[A_next]);
    js_unroot(js, 1);
    it->done = false;
    js_unroot(js, 1);
    return it->next == V_EXCEPTION ? -1 : 0;
failed:
    js_unroot(js, 1);
    return -1;
}

int iter_step(js_t *js, iter_t *it, value_t *value)
{
    if (it->done)
        return 0;
    value_t r = js_call(js, it->next, it->iterator, 0, 0);
    if (r == V_EXCEPTION)
    {
        it->done = true;
        return -1;
    }
    if (!is_object(r))
    {
        it->done = true;
        js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", r);
        return -1;
    }
    js_root(js, &r);
    value_t done = js_get(js, r, js->names[A_done]);
    if (done == V_EXCEPTION)
    {
        js_unroot(js, 1);
        it->done = true;
        return -1;
    }
    if (js_truthy(done))
    {
        js_unroot(js, 1);
        it->done = true;
        return 0;
    }
    *value = js_get(js, r, js->names[A_value]);
    js_unroot(js, 1);
    if (*value == V_EXCEPTION)
    {
        it->done = true;
        return -1;
    }
    return 1;
}

int iter_close(js_t *js, iter_t *it, bool throwing)
{
    if (it->done)
        return 0;
    it->done = true;
    value_t saved = V_UNDEFINED;
    if (throwing)
    {
        saved = js_catch(js);
        js_root(js, &saved);
    }
    value_t method = js_get_method(js, it->iterator, js->names[A_return]);
    value_t r = V_UNDEFINED;
    if (method != V_EXCEPTION && !is_undefined(method))
        r = js_call(js, method, it->iterator, 0, 0);
    if (throwing)
    {
        /* The first exception wins */
        js_unroot(js, 1);
        if (js->terminated)
            return -1;
        js_catch(js);
        js_throw(js, saved);
        return -1;
    }
    if (method == V_EXCEPTION || r == V_EXCEPTION)
        return -1;
    if (!is_undefined(method) && !is_object(r))
    {
        js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", r);
        return -1;
    }
    return 0;
}

value_t iterable_to_array(js_t *js, value_t v)
{
    value_t a = array_new(js, 0);
    if (a == V_EXCEPTION)
        return a;
    js_root(js, &a);
    js_root(js, &v);
    iter_t it;
    if (iter_open(js, v, &it, false) < 0)
    {
        js_unroot(js, 2);
        return V_EXCEPTION;
    }
    js_root(js, &it.iterator);
    js_root(js, &it.next);
    for (;;)
    {
        value_t x;
        int s = iter_step(js, &it, &x);
        if (s < 0)
        {
            a = V_EXCEPTION;
            break;
        }
        if (!s)
            break;
        if (!array_push(js, a, x))
        {
            js_throw_memory(js);
            iter_close(js, &it, true);
            a = V_EXCEPTION;
            break;
        }
    }
    js_unroot(js, 4);
    return a;
}

/* Arguments objects. Mapped ones share their elements with the parameters through upvalues. */

typedef struct
{
    object_t object;
    upvalue_t **map; /* for each index below count, or 0 once unmapped */
    uint32_t count;
} arguments_t;

static bool mapped(object_t *o, key_t key, upvalue_t **u)
{
    if (!key_is_index(key))
        return false;
    arguments_t *a = (arguments_t *)o;
    uint32_t i = key_index(key);
    if (!a->map || i >= a->count || !a->map[i])
        return false;
    *u = a->map[i];
    return true;
}

static void unmap(object_t *o, key_t key)
{
    arguments_t *a = (arguments_t *)o;
    a->map[key_index(key)] = 0;
}

static int arguments_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    int found = ordinary_get_own(js, o, key, d);
    upvalue_t *u;
    if (found > 0 && mapped(o, key, &u))
        d->value = *u->location;
    return found;
}

static int arguments_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                                bool throw_on_fail)
{
    upvalue_t *u;
    bool is_mapped = mapped(o, key, &u);
    descriptor_t changed = *d;
    if (is_mapped && d->value == V_NONE && d->writable == 0 && d->get == V_NONE && d->set == V_NONE)
        changed.value = *u->location;
    int ok = ordinary_define_own(js, o, key, &changed, throw_on_fail);
    if (ok <= 0 || !is_mapped)
        return ok;
    if (d->get != V_NONE || d->set != V_NONE)
        unmap(o, key);
    else
    {
        if (d->value != V_NONE)
            *u->location = d->value;
        if (d->writable == 0)
            unmap(o, key);
    }
    return ok;
}

static value_t arguments_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    upvalue_t *u;
    if (mapped(o, key, &u))
        return *u->location;
    return ordinary_get(js, o, key, receiver);
}

static int arguments_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    upvalue_t *u;
    if (receiver == v_object(o) && mapped(o, key, &u))
    {
        entry_t *e = 0;
        (void)e;
        int ok = ordinary_set(js, o, key, v, receiver, strict);
        if (ok > 0)
            *u->location = v;
        return ok;
    }
    return ordinary_set(js, o, key, v, receiver, strict);
}

static int arguments_delete(js_t *js, object_t *o, key_t key, bool strict)
{
    upvalue_t *u;
    bool is_mapped = mapped(o, key, &u);
    int ok = ordinary_delete(js, o, key, strict);
    if (ok > 0 && is_mapped)
        unmap(o, key);
    return ok;
}

static const exotic_t arguments_exotic = {
    .get_own = arguments_get_own,
    .define_own = arguments_define_own,
    .get = arguments_get,
    .set = arguments_set,
    .remove = arguments_delete,
};

static void arguments_mark(js_t *js, object_t *o)
{
    arguments_t *a = (arguments_t *)o;
    if (a->map)
        for (uint32_t i = 0; i < a->count; ++i)
            gc_mark_cell(js, (cell_t *)a->map[i]);
}

static void arguments_finalize(js_t *js, object_t *o)
{
    arguments_t *a = (arguments_t *)o;
    gc_block_free(js, a->map, a->count * (uint32_t)sizeof(upvalue_t *));
    a->map = 0;
}

static value_t make_arguments(js_t *js, frame_t *f, bool is_mapped)
{
    arguments_t *a = (arguments_t *)object_new(js, js->protos[PROTO_OBJECT], CLASS_ARGUMENTS,
                                               sizeof(arguments_t));
    if (!a)
        return js_throw_memory(js);
    object_t *o = &a->object;
    value_t result = v_object(o);
    js_root(js, &result);
    for (uint32_t i = 0; i < f->argc; ++i)
        js_define(js, o, key_from_index(i), f->args[i], PROP_DEFAULT);
    js_define(js, o, js->names[A_length], v_int((int32_t)f->argc), PROP_HIDDEN);
    js_define(js, o, js->symbols[SYM_ITERATOR], js->array_proto_values, PROP_HIDDEN);
    if (is_mapped)
    {
        js_define(js, o, js->names[A_callee], v_object(&f->function->object), PROP_HIDDEN);
        uint32_t count = f->argc < f->code->formal_count ? f->argc : f->code->formal_count;
        if (count)
        {
            a->map = gc_block(js, count * (uint32_t)sizeof(upvalue_t *));
            if (!a->map)
            {
                js_unroot(js, 1);
                return js_throw_memory(js);
            }
            a->count = count;
            for (uint32_t i = 0; i < count; ++i)
                a->map[i] = 0;
            /* A parameter that repeats maps only its last place */
            for (uint32_t i = 0; i < count; ++i)
                a->map[i] = upvalue_find(js, f, &f->slots[i]);
        }
    }
    else
        js_define_accessor(js, o, js->names[A_callee], js->throw_type_error, js->throw_type_error,
                           0);
    js_unroot(js, 1);
    if (js->out_of_memory)
        return js_throw_memory(js);
    return result;
}

void init_arguments_class(void)
{
    class_ops[CLASS_ARGUMENTS].exotic = &arguments_exotic;
    class_ops[CLASS_ARGUMENTS].mark = arguments_mark;
    class_ops[CLASS_ARGUMENTS].finalize = arguments_finalize;
}

/* for-in: the enumerable string keys of an object and its prototypes, taken at the start and
   skipped later when they are gone */

typedef struct
{
    object_t object;
    value_t target;
    value_t keys; /* an array */
    uint32_t at;
} for_in_t;

static void for_in_mark(js_t *js, object_t *o)
{
    for_in_t *e = (for_in_t *)o;
    gc_mark_value(js, e->target);
    gc_mark_value(js, e->keys);
}

void init_for_in_class(void)
{
    class_ops[CLASS_FOR_IN].mark = for_in_mark;
}

static value_t for_in_start(js_t *js, value_t v)
{
    for_in_t *e = (for_in_t *)object_new(js, 0, CLASS_FOR_IN, sizeof(for_in_t));
    if (!e)
        return js_throw_memory(js);
    e->target = V_UNDEFINED;
    e->keys = V_UNDEFINED;
    value_t result = v_object(&e->object);
    if (is_nullish(v))
        return result;
    js_root(js, &result);
    value_t o = js_to_object(js, v);
    if (o == V_EXCEPTION)
        goto failed;
    e->target = o;
    e->keys = array_new(js, 0);
    if (e->keys == V_EXCEPTION)
        goto failed;
    value_t seen = object_plain(js); /* keys met before: shadowed ones are left out */
    if (seen == V_EXCEPTION)
        goto failed;
    js_root(js, &seen);
    value_t current = o;
    js_root(js, &current);
    while (is_object(current))
    {
        value_t own = obj_own_keys(js, object_of(current));
        if (own == V_EXCEPTION)
            goto failed3;
        js_root(js, &own);
        object_t *list = object_of(own);
        for (uint32_t i = 0; i < list->length; ++i)
        {
            value_t k = list->elements[i];
            if (is_symbol(k))
                continue;
            key_t key = key_of(js, k);
            if (key == V_EXCEPTION)
            {
                js_unroot(js, 1);
                goto failed3;
            }
            if (prop_find(js, object_of(seen), key) ||
                (key_is_index(key) && key_index(key) < object_of(seen)->element_count &&
                 object_of(seen)->elements[key_index(key)] != V_HOLE))
                continue;
            js_define(js, object_of(seen), key, V_TRUE, PROP_DEFAULT);
            descriptor_t d;
            int found = obj_get_own_property(js, object_of(current), key, &d);
            if (found < 0)
            {
                js_unroot(js, 1);
                goto failed3;
            }
            if (found && d.enumerable == 1 && !array_push(js, e->keys, k))
            {
                js_unroot(js, 1);
                js_throw_memory(js);
                goto failed3;
            }
        }
        js_unroot(js, 1);
        value_t proto = obj_get_prototype(js, object_of(current));
        if (proto == V_EXCEPTION)
            goto failed3;
        current = proto;
    }
    js_unroot(js, 3);
    return result;
failed3:
    js_unroot(js, 2);
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* The next key, or V_NONE when done */
static value_t for_in_next(js_t *js, object_t *o)
{
    for_in_t *e = (for_in_t *)o;
    if (!is_object(e->keys))
        return V_NONE;
    object_t *keys = object_of(e->keys);
    while (e->at < keys->length)
    {
        value_t k = keys->elements[e->at++];
        key_t key = key_of(js, k);
        if (key == V_EXCEPTION)
            return key;
        /* Deleted ones are skipped */
        int has = obj_has_property(js, object_of(e->target), key);
        if (has < 0)
            return V_EXCEPTION;
        if (has)
            return k;
    }
    return V_NONE;
}

/* Templates: frozen arrays of the cooked strings with raw as a property */
static int freeze_array(js_t *js, value_t a)
{
    object_t *o = object_of(a);
    o->spare[0] = PROP_ENUMERABLE;
    o->flags &= (uint16_t)~OBJECT_EXTENSIBLE;
    o->flags |= OBJECT_FROZEN_LENGTH;
    (void)js;
    return 0;
}

static value_t template_object(js_t *js, code_t *code, uint32_t index)
{
    value_t c = code->constants[index];
    if (is_object(c))
        return c;
    value_box_t *box = pointer_of(c);
    uint32_t parts = box->count / 2;
    value_t cooked = array_from(js, box->values, parts);
    if (cooked == V_EXCEPTION)
        return cooked;
    js_root(js, &cooked);
    value_t raw = array_from(js, box->values + parts, parts);
    if (raw == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return raw;
    }
    freeze_array(js, raw);
    js_define(js, object_of(cooked), js->names[A_raw], raw, 0);
    freeze_array(js, cooked);
    js_unroot(js, 1);
    code->constants[index] = cooked;
    return cooked;
}

/* Private names and elements */

static value_t private_missing(js_t *js, value_t name, const char *what)
{
    symbol_t *s = pointer_of(name);
    return js_throw_error(
        js, ERR_TYPE, "Cannot %s private member %v from an object whose class did not declare it",
        what, s->description);
}

static value_t get_private(js_t *js, value_t obj, value_t name)
{
    if (!is_object(obj))
        return private_missing(js, name, "read");
    entry_t *e = prop_find(js, object_of(obj), name);
    if (!e)
        return private_missing(js, name, "read");
    if (e->flags & PROP_ACCESSOR)
    {
        accessor_t *a = pointer_of(e->value);
        if (is_undefined(a->get))
            return js_throw_error(js, ERR_TYPE, "'%v' was defined without a getter",
                                  ((symbol_t *)pointer_of(name))->description);
        return js_call(js, a->get, obj, 0, 0);
    }
    return e->value;
}

static int set_private(js_t *js, value_t obj, value_t name, value_t v)
{
    if (!is_object(obj))
        return private_missing(js, name, "write"), -1;
    entry_t *e = prop_find(js, object_of(obj), name);
    if (!e)
        return private_missing(js, name, "write"), -1;
    symbol_t *s = pointer_of(name);
    if (e->flags & PROP_ACCESSOR)
    {
        accessor_t *a = pointer_of(e->value);
        if (is_undefined(a->set))
            return js_throw_error(js, ERR_TYPE, "'%v' was defined without a setter",
                                  s->description),
                   -1;
        return js_call(js, a->set, obj, 1, &v) == V_EXCEPTION ? -1 : 0;
    }
    if (!(e->flags & PROP_WRITABLE))
        return js_throw_error(js, ERR_TYPE, "Private method '%v' is not writable", s->description),
               -1;
    e->value = v;
    return 0;
}

static int define_private(js_t *js, value_t obj, value_t name, value_t v, int kind)
{
    object_t *o = object_of(obj);
    entry_t *e = prop_find(js, o, name);
    symbol_t *s = pointer_of(name);
    if (e && !((kind == 2 || kind == 3) && (e->flags & PROP_ACCESSOR)))
        return js_throw_error(js, ERR_TYPE, "Cannot initialize %v twice on the same object",
                              s->description),
               -1;
    if (kind == 0)
        return prop_add(js, o, name, v, PROP_WRITABLE) ? 0 : (js_throw_memory(js), -1);
    if (kind == 1)
        return prop_add(js, o, name, v, 0) ? 0 : (js_throw_memory(js), -1);
    if (e)
    {
        accessor_t *a = pointer_of(e->value);
        if (kind == 2)
            a->get = v;
        else
            a->set = v;
        return 0;
    }
    js_define_accessor(js, o, name, kind == 2 ? v : V_UNDEFINED, kind == 3 ? v : V_UNDEFINED, 0);
    return js->out_of_memory ? (js_throw_memory(js), -1) : 0;
}

/* Methods of literals and classes */
static int define_method(js_t *js, value_t obj, value_t key, value_t fn, int kind)
{
    object_t *o = object_of(obj);
    object_t *f = object_of(fn);
    if (class_of(f) == CLASS_FUNCTION)
        ((function_t *)f)->home = o;
    set_function_name(js, f, key,
                      (kind & 3) == METHOD_GET   ? "get "
                      : (kind & 3) == METHOD_SET ? "set "
                                                 : 0);
    uint32_t enumerable = (kind & METHOD_ENUMERABLE) ? PROP_ENUMERABLE : 0;
    descriptor_t d;
    descriptor_clear(&d);
    d.enumerable = enumerable != 0;
    d.configurable = 1;
    if ((kind & 3) == METHOD_GET)
        d.get = fn;
    else if ((kind & 3) == METHOD_SET)
        d.set = fn;
    else
    {
        d.value = fn;
        d.writable = 1;
    }
    return obj_define_own_property(js, o, key, &d, true) < 0 ? -1 : 0;
}

/* class: [parent constructor] -> [prototype constructor] */
static int make_class(js_t *js, value_t *sp, bool extends)
{
    value_t parent = sp[-2];
    object_t *ctor = object_of(sp[-1]);
    object_t *proto_parent = js->protos[PROTO_OBJECT];
    object_t *ctor_parent = js->protos[PROTO_FUNCTION];
    if (extends)
    {
        if (parent == V_NULL)
            proto_parent = 0;
        else
        {
            if (!js_is_constructor(parent))
                return js_throw_error(js, ERR_TYPE,
                                      "Class extends value %v is not a constructor or null",
                                      parent),
                       -1;
            if (class_of(object_of(parent)) == CLASS_FUNCTION &&
                (((function_t *)object_of(parent))->code->flags & CODE_GENERATOR))
                return js_throw_error(js, ERR_TYPE,
                                      "Class extends value %v is not a constructor or null",
                                      parent),
                       -1;
            value_t pp = js_get(js, parent, js->names[A_prototype]);
            if (pp == V_EXCEPTION)
                return -1;
            if (pp == V_NULL)
                proto_parent = 0;
            else if (is_object(pp))
                proto_parent = object_of(pp);
            else
                return js_throw_error(
                           js, ERR_TYPE,
                           "Class extends value does not have valid prototype property %v", pp),
                       -1;
            ctor_parent = object_of(parent);
        }
    }
    object_t *proto = object_new(js, proto_parent, CLASS_OBJECT, sizeof(object_t));
    if (!proto)
        return js_throw_memory(js), -1;
    ctor->proto = ctor_parent;
    ((function_t *)ctor)->home = proto;
    /* The constructor of a class gets no ordinary prototype from closure_new */
    js_define(js, ctor, js->names[A_prototype], v_object(proto), 0);
    js_define(js, proto, js->names[A_constructor], sp[-1], PROP_HIDDEN);
    sp[-2] = v_object(proto);
    return js->out_of_memory ? (js_throw_memory(js), -1) : 0;
}

/* Globals */

static value_t global_get(js_t *js, value_t name, bool for_typeof)
{
    entry_t *e = prop_find(js, js->global_lexical, name);
    if (e)
    {
        if (e->value == V_UNINIT)
            return js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization",
                                  name);
        return e->value;
    }
    object_t *g = js->global;
    /* Plain data properties of the global object are the common case */
    entry_t *own = prop_find(js, g, name);
    if (own && !(own->flags & PROP_ACCESSOR) && !class_ops[class_of(g)].exotic)
        return own->value;
    int has = obj_has_property(js, g, name);
    if (has < 0)
        return V_EXCEPTION;
    if (!has)
    {
        if (for_typeof)
            return V_UNDEFINED;
        return js_throw_error(js, ERR_REFERENCE, "%v is not defined", name);
    }
    return obj_get(js, g, name, v_object(g));
}

static int global_set(js_t *js, value_t name, value_t v, bool strict)
{
    entry_t *e = prop_find(js, js->global_lexical, name);
    if (e)
    {
        if (e->value == V_UNINIT)
            return js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization",
                                  name),
                   -1;
        if (!(e->flags & PROP_WRITABLE))
            return js_throw_error(js, ERR_TYPE, "Assignment to constant variable."), -1;
        e->value = v;
        return 0;
    }
    object_t *g = js->global;
    entry_t *own = prop_find(js, g, name);
    if (own && (own->flags & (PROP_ACCESSOR | PROP_WRITABLE)) == PROP_WRITABLE &&
        !class_ops[class_of(g)].exotic)
    {
        own->value = v;
        return 0;
    }
    if (strict)
    {
        int has = obj_has_property(js, g, name);
        if (has < 0)
            return -1;
        if (!has)
            return js_throw_error(js, ERR_REFERENCE, "%v is not defined", name), -1;
    }
    return obj_set(js, g, name, v, v_object(g), strict) < 0 ? -1 : 0;
}

static int check_globals(js_t *js, value_box_t *box)
{
    uint32_t lexical = (uint32_t)int_of(box->values[0]);
    for (uint32_t i = 1; i < box->count; ++i)
    {
        value_t name = box->values[i];
        if (prop_find(js, js->global_lexical, name))
            return js_throw_error(js, ERR_SYNTAX, "Identifier '%v' has already been declared",
                                  name),
                   -1;
        if (i <= lexical)
        {
            entry_t *e = prop_find(js, js->global, name);
            if (e && !(e->flags & PROP_CONFIGURABLE))
                return js_throw_error(js, ERR_SYNTAX, "Identifier '%v' has already been declared",
                                      name),
                       -1;
        }
    }
    return 0;
}

/* Lines of code, for errors */
uint32_t code_line(code_t *code, const uint8_t *pc, uint32_t *column)
{
    uint32_t offset = (uint32_t)(pc - code->bytes), line = code->line;
    *column = code->column;
    uint32_t low = 0, high = code->line_count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (code->lines[3 * middle] <= offset)
            low = middle + 1;
        else
            high = middle;
    }
    if (low)
    {
        line = code->lines[3 * (low - 1) + 1];
        *column = code->lines[3 * (low - 1) + 2];
    }
    return line;
}

/* A sampling profile for the developers of pages: at each look at the clock, the function
   that runs and the one that called it are counted. Their names are copied when first seen,
   as the functions may be gone when the profile is read. */
#define PROFILE_SLOTS 48u

typedef struct
{
    const void *code, *caller;
    uint32_t hits;
    char text[120];
} profile_slot_t;

static profile_slot_t profile[PROFILE_SLOTS];
static uint32_t profile_count, profile_total;
static bool profile_on;

void js_profile(js_t *js, bool on)
{
    (void)js;
    profile_on = on;
    profile_count = profile_total = 0;
}

static uint32_t put_place(js_t *js, char *out, uint32_t room, code_t *code, const uint8_t *pc)
{
    uint32_t used = 0;
    if (!code || room < 2)
        return 0;
    value_t name = is_string(code->name) && str_length(code->name) ? code->name : V_UNDEFINED;
    uint32_t length;
    char *utf8 = is_string(name) ? str_utf8(js, name, &length) : 0;
    if (utf8)
    {
        for (uint32_t i = 0; i < length && used + 1 < room && i < 24; ++i)
            out[used++] = utf8[i];
        heap_free(utf8);
    }
    else
        for (const char *a = "(anonymous)"; *a && used + 1 < room; ++a)
            out[used++] = *a;
    uint32_t column, line = code_line(code, pc, &column);
    char digits[24];
    uint32_t d = 0;
    do
        digits[d++] = (char)('0' + column % 10), column /= 10;
    while (column);
    digits[d++] = ':';
    do
        digits[d++] = (char)('0' + line % 10), line /= 10;
    while (line);
    digits[d++] = '@';
    while (d && used + 1 < room)
        out[used++] = digits[--d];
    out[used] = '\0';
    return used;
}

static void profile_sample(js_t *js)
{
    frame_t *f = js->frame;
    if (!f)
        return;
    ++profile_total;
    const void *caller = f->caller ? (const void *)f->caller->code : 0;
    for (uint32_t i = 0; i < profile_count; ++i)
        if (profile[i].code == f->code && profile[i].caller == caller)
        {
            ++profile[i].hits;
            return;
        }
    if (profile_count == PROFILE_SLOTS)
        return;
    profile_slot_t *slot = &profile[profile_count++];
    slot->code = f->code;
    slot->caller = caller;
    slot->hits = 1;
    uint32_t used = put_place(js, slot->text, sizeof(slot->text), f->code, f->code->bytes);
    if (f->caller && used + 8 < sizeof(slot->text))
    {
        const char *from = " <- ";
        while (*from)
            slot->text[used++] = *from++;
        put_place(js, slot->text + used, sizeof(slot->text) - used, f->caller->code,
                  f->caller->code->bytes);
    }
}

/* The places that took the most samples since js_profile, most first: up to count lines of
   "hits text" */
void js_profile_report(js_t *js, void (*line)(void *data, uint32_t hits, uint32_t total, const char *text),
                       void *data, unsigned count)
{
    (void)js;
    bool shown[PROFILE_SLOTS] = {0};
    for (unsigned k = 0; k < count; ++k)
    {
        int best = -1;
        for (uint32_t i = 0; i < profile_count; ++i)
            if (!shown[i] && (best < 0 || profile[i].hits > profile[best].hits))
                best = (int)i;
        if (best < 0)
            break;
        shown[best] = true;
        line(data, profile[best].hits, profile_total, profile[best].text);
    }
    profile_count = profile_total = 0;
}

/* The places of the running functions, one a line, for the developers of pages */
uint32_t js_stack_places(js_t *js, char *text, uint32_t capacity)
{
    uint32_t used = 0;
    unsigned depth = 0;
    for (frame_t *f = js->frame; f && used + 230 < capacity && depth < 12; f = f->caller, ++depth)
    {
        if (used)
            text[used++] = '\n';
        text[used++] = ' ';
        text[used++] = ' ';
        used += put_place(js, text + used, 120, f->code, f->op_start);
        uint32_t length;
        char *name = is_string(f->code->source_name) ? str_utf8(js, f->code->source_name, &length) : 0;
        if (name)
        {
            text[used++] = ' ';
            uint32_t from = length > 90 ? length - 90 : 0;
            for (uint32_t i = from; i < length && used + 2 < capacity; ++i)
                text[used++] = name[i];
            heap_free(name);
        }
    }
    return used;
}

/* The time limit and interrupts */
int js_check_time(js_t *js)
{
    js->steps = STEPS;
    if (profile_on)
        profile_sample(js);
    bool stop = false;
    if (js->host.interrupted && js->host.interrupted(js->host.data))
        stop = true;
    if (js->time_limit && js->host.clock_ms)
    {
        uint32_t now = js->host.clock_ms(js->host.data);
        if (now - js->started > js->time_limit)
            stop = true;
        /* A run the limit could not stop: where it is, once, for the developers */
        static uint32_t told_for;
        if (now - js->started > js->time_limit + 10000u && told_for != js->started && js->host.print)
        {
            told_for = js->started;
            char text[700];
            uint32_t used = 0;
            const char *head = "Still running after the time limit (terminated=";
            while (*head)
                text[used++] = *head++;
            text[used++] = js->terminated ? '1' : '0';
            text[used++] = ')';
            unsigned depth = 0;
            for (frame_t *f = js->frame; f && used + 130 < sizeof(text) && depth < 12; f = f->caller, ++depth)
            {
                text[used++] = '\n';
                used += put_place(js, text + used, 120, f->code, f->op_start);
            }
            js->host.print(js->host.data, 2, text, used);
        }
    }
    if (!stop)
        return 0;
    /* A page whose script had to be stopped gets less time for the next ones, so it cannot keep
       the window from its user run after run */
    if (js->limit_after_stop && js->time_limit > js->limit_after_stop)
        js->time_limit = js->limit_after_stop;
    js->terminated = true;
    js->timed_out = true;
    js->stopped = true;
    js_throw_error(js, ERR_ERROR, "Script stopped: it ran too long");
    return -1;
}

static value_t debug_name(value_t v)
{
    return v;
}

/* The loop */

#define READ8() (*pc++)
#define READ16() (pc += 2, (uint32_t)pc[-2] | ((uint32_t)pc[-1] << 8))
#define READ32()                                                                                   \
    (pc += 4, (uint32_t)pc[-4] | ((uint32_t)pc[-3] << 8) | ((uint32_t)pc[-2] << 16) |              \
                  ((uint32_t)pc[-1] << 24))
#define CONSTANT() (code->constants[READ32()])
#define THROW_IF(cond)                                                                             \
    do                                                                                             \
    {                                                                                              \
        if (cond)                                                                                  \
            goto exception;                                                                        \
    } while (0)

static value_t execute(js_t *js, frame_t *entry, value_t throw_value)
{
    frame_t *f = entry;
    code_t *code = f->code;
    const uint8_t *pc = f->pc;
    value_t *sp = f->sp;
    value_t *slots = f->slots;
    if (throw_value != V_NONE)
    {
        js_throw(js, throw_value);
        goto exception;
    }
    for (;;)
    {
        f->op_start = pc;
        f->sp = sp;
        uint8_t opcode = *pc++;
        switch (opcode)
        {
        case OP_UNDEFINED:
            *sp++ = V_UNDEFINED;
            break;
        case OP_NULL:
            *sp++ = V_NULL;
            break;
        case OP_TRUE:
            *sp++ = V_TRUE;
            break;
        case OP_FALSE:
            *sp++ = V_FALSE;
            break;
        case OP_INT8:
            *sp++ = v_int((int8_t)READ8());
            break;
        case OP_INT32:
            *sp++ = v_int((int32_t)READ32());
            break;
        case OP_CONST:
            *sp++ = CONSTANT();
            break;
        case OP_UNINIT:
            *sp++ = V_UNINIT;
            break;

        case OP_POP:
            --sp;
            break;
        case OP_DUP:
            sp[0] = sp[-1];
            ++sp;
            break;
        case OP_DUP2:
            sp[0] = sp[-2];
            sp[1] = sp[-1];
            sp += 2;
            break;
        case OP_SWAP:
        {
            value_t t = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = t;
            break;
        }
        case OP_ROT3L:
        {
            value_t a = sp[-3];
            sp[-3] = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = a;
            break;
        }
        case OP_ROT3R:
        {
            value_t c = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = c;
            break;
        }
        case OP_ROT4L:
        {
            value_t a = sp[-4];
            sp[-4] = sp[-3];
            sp[-3] = sp[-2];
            sp[-2] = sp[-1];
            sp[-1] = a;
            break;
        }
        case OP_ROT4R:
        {
            value_t d = sp[-1];
            sp[-1] = sp[-2];
            sp[-2] = sp[-3];
            sp[-3] = sp[-4];
            sp[-4] = d;
            break;
        }
        case OP_NIP:
            sp[-2] = sp[-1];
            --sp;
            break;
        case OP_OVER:
            sp[0] = sp[-2];
            ++sp;
            break;
        case OP_PICK:
        {
            uint32_t n = READ8();
            sp[0] = sp[-1 - (int)n];
            ++sp;
            break;
        }

        case OP_GET_LOCAL:
            *sp++ = slots[READ16()];
            break;
        case OP_SET_LOCAL:
            slots[READ16()] = sp[-1];
            break;
        case OP_PUT_LOCAL:
            slots[READ16()] = *--sp;
            break;
        case OP_GET_LOCAL_CHECK:
        {
            uint32_t i = READ16();
            value_t name = CONSTANT();
            value_t v = slots[i];
            if (v == V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization",
                               name == V_UNDEFINED || name == js->names[A_this] ? js->names[A_this]
                                                                                : name);
                if (name == js->names[A_this])
                {
                    js_catch(js);
                    js_throw_error(js, ERR_REFERENCE,
                                   "Must call super constructor in derived class before accessing "
                                   "'this' or returning from derived constructor");
                }
                goto exception;
            }
            *sp++ = v;
            break;
        }
        case OP_SET_LOCAL_CHECK:
        {
            uint32_t i = READ16();
            value_t name = CONSTANT();
            if (slots[i] == V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization", name);
                goto exception;
            }
            slots[i] = sp[-1];
            break;
        }
        case OP_GET_UPVALUE:
            *sp++ = *f->function->upvalues[READ16()]->location;
            break;
        case OP_SET_UPVALUE:
            *f->function->upvalues[READ16()]->location = sp[-1];
            break;
        case OP_PUT_UPVALUE:
            *f->function->upvalues[READ16()]->location = *--sp;
            break;
        case OP_GET_UPVALUE_CHECK:
        {
            uint32_t i = READ16();
            value_t name = CONSTANT();
            value_t v = *f->function->upvalues[i]->location;
            if (v == V_UNINIT)
            {
                if (name == js->names[A_this])
                    js_throw_error(js, ERR_REFERENCE,
                                   "Must call super constructor in derived class before accessing "
                                   "'this' or returning from derived constructor");
                else
                    js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization",
                                   name);
                goto exception;
            }
            *sp++ = v;
            break;
        }
        case OP_SET_UPVALUE_CHECK:
        {
            uint32_t i = READ16();
            value_t name = CONSTANT();
            value_t *location = f->function->upvalues[i]->location;
            if (*location == V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE, "Cannot access '%v' before initialization", name);
                goto exception;
            }
            *location = sp[-1];
            break;
        }
        case OP_CLOSE:
            upvalues_close(f, slots + READ16());
            break;
        case OP_THROW_CONST:
            (void)CONSTANT();
            js_throw_error(js, ERR_TYPE, "Assignment to constant variable.");
            goto exception;
        case OP_CHECK_UNINIT:
            if (*--sp != V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE, "Super constructor may only be called once");
                goto exception;
            }
            break;
        case OP_GET_GLOBAL:
        {
            value_t v = global_get(js, CONSTANT(), false);
            THROW_IF(v == V_EXCEPTION);
            *sp++ = v;
            break;
        }
        case OP_GET_GLOBAL_TYPEOF:
        {
            value_t v = global_get(js, CONSTANT(), true);
            THROW_IF(v == V_EXCEPTION);
            *sp++ = v;
            break;
        }
        case OP_SET_GLOBAL:
            THROW_IF(global_set(js, CONSTANT(), sp[-1], false) < 0);
            break;
        case OP_SET_GLOBAL_STRICT:
            THROW_IF(global_set(js, CONSTANT(), sp[-1], true) < 0);
            break;
        case OP_DELETE_GLOBAL:
        {
            value_t name = CONSTANT();
            if (prop_find(js, js->global_lexical, name))
            {
                *sp++ = V_FALSE;
                break;
            }
            int r = obj_delete(js, js->global, name, false);
            THROW_IF(r < 0);
            *sp++ = v_bool(r > 0);
            break;
        }
        case OP_DEFINE_VAR:
        {
            value_t name = CONSTANT();
            int has = obj_has_property(js, js->global, name);
            THROW_IF(has < 0);
            if (!has)
            {
                descriptor_t d = {V_UNDEFINED, V_NONE, V_NONE, 1, 1, 0};
                THROW_IF(obj_define_own_property(js, js->global, name, &d, true) < 0);
            }
            break;
        }
        case OP_DEFINE_FUNCTION:
        {
            value_t name = CONSTANT();
            value_t fn = *--sp;
            descriptor_t current;
            int found = obj_get_own_property(js, js->global, name, &current);
            THROW_IF(found < 0);
            descriptor_t d = {fn, V_NONE, V_NONE, 1, 1, 0};
            if (found && current.configurable != 1)
            {
                d.enumerable = d.writable = -1;
                d.configurable = -1;
                if (current.get != V_NONE || current.set != V_NONE || current.writable != 1 ||
                    current.enumerable != 1)
                {
                    js_throw_error(js, ERR_TYPE, "Cannot redefine property: %v", name);
                    goto exception;
                }
            }
            THROW_IF(obj_define_own_property(js, js->global, name, &d, true) < 0);
            break;
        }
        case OP_DEFINE_LEXICAL:
        {
            value_t name = CONSTANT();
            uint32_t constant = READ8();
            if (!prop_add(js, js->global_lexical, name, V_UNINIT,
                          constant ? PROP_CONFIGURABLE : PROP_WRITABLE))
            {
                js_throw_memory(js);
                goto exception;
            }
            break;
        }
        case OP_INIT_LEXICAL:
        {
            value_t name = CONSTANT();
            entry_t *e = prop_find(js, js->global_lexical, name);
            value_t v = *--sp;
            if (e)
            {
                e->value = v;
                if (e->flags & PROP_CONFIGURABLE)
                    e->flags = 0; /* const */
            }
            break;
        }
        case OP_CHECK_GLOBALS:
            THROW_IF(check_globals(js, pointer_of(CONSTANT())) < 0);
            break;

        case OP_WITH_GET:
        case OP_WITH_TYPEOF:
        case OP_WITH_SET:
        case OP_WITH_CALL:
        case OP_WITH_DELETE:
        {
            value_t name = CONSTANT();
            int32_t offset = (int32_t)READ32();
            value_t obj = sp[-1];
            int has = obj_has_property(js, object_of(obj), name);
            THROW_IF(has < 0);
            if (has)
            {
                /* Names in @@unscopables are not found */
                value_t unscopables = js_get(js, obj, js->symbols[SYM_UNSCOPABLES]);
                THROW_IF(unscopables == V_EXCEPTION);
                if (is_object(unscopables))
                {
                    value_t blocked = js_get(js, unscopables, name);
                    THROW_IF(blocked == V_EXCEPTION);
                    if (js_truthy(blocked))
                        has = 0;
                }
            }
            if (!has)
            {
                --sp;
                break;
            }
            if (opcode == OP_WITH_GET || opcode == OP_WITH_TYPEOF)
            {
                value_t v = obj_get(js, object_of(obj), name, obj);
                THROW_IF(v == V_EXCEPTION);
                sp[-1] = v;
            }
            else if (opcode == OP_WITH_SET)
            {
                THROW_IF(obj_set(js, object_of(obj), name, sp[-2], obj, code->flags & CODE_STRICT) <
                         0);
                --sp;
            }
            else if (opcode == OP_WITH_CALL)
            {
                value_t v = obj_get(js, object_of(obj), name, obj);
                THROW_IF(v == V_EXCEPTION);
                sp[-1] = v;
                *sp++ = obj;
            }
            else
            {
                int r = obj_delete(js, object_of(obj), name, false);
                THROW_IF(r < 0);
                sp[-1] = v_bool(r > 0);
            }
            pc += offset;
            break;
        }

        case OP_THIS:
            *sp++ = f->this_value;
            break;
        case OP_CHECK_THIS:
            if (f->this_value == V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE,
                               "Must call super constructor in derived class before accessing "
                               "'this' or returning from derived constructor");
                goto exception;
            }
            *sp++ = f->this_value;
            break;
        case OP_INIT_THIS:
            if (f->this_value != V_UNINIT)
            {
                js_throw_error(js, ERR_REFERENCE, "Super constructor may only be called once");
                goto exception;
            }
            f->this_value = sp[-1];
            break;
        case OP_CALLEE:
            *sp++ = v_object(&f->function->object);
            break;
        case OP_NEW_TARGET:
            *sp++ = f->new_target;
            break;
        case OP_HOME:
            *sp++ = f->function->home ? v_object(f->function->home) : V_UNDEFINED;
            break;
        case OP_ARGUMENTS:
        {
            value_t a = make_arguments(js, f, READ8() != 0);
            THROW_IF(a == V_EXCEPTION);
            *sp++ = a;
            break;
        }
        case OP_REST:
        {
            uint32_t from = READ16();
            value_t a = array_from(js, f->args + (from < f->argc ? from : f->argc),
                                   from < f->argc ? f->argc - from : 0);
            THROW_IF(a == V_EXCEPTION);
            *sp++ = a;
            break;
        }
        case OP_ARG:
        {
            uint32_t i = READ16();
            *sp++ = i < f->argc ? f->args[i] : V_UNDEFINED;
            break;
        }
        case OP_IMPORT_CALL:
        {
            value_t r = module_import(js, sp[-3], sp[-2], sp[-1]);
            THROW_IF(r == V_EXCEPTION);
            sp -= 2;
            sp[-1] = r;
            break;
        }

        case OP_IMPORT_META:
        {
            value_t o = object_plain(js);
            THROW_IF(o == V_EXCEPTION);
            *sp++ = o;
            break;
        }

        case OP_GET_FIELD:
        {
            value_t name = CONSTANT();
            value_t target = sp[-1];
            value_t v;
            if (is_object(target))
            {
                /* Plain data properties of plain objects first */
                object_t *o = object_of(target);
                entry_t *e = class_ops[class_of(o)].exotic ? 0 : prop_find(js, o, name);
                if (e && !(e->flags & PROP_ACCESSOR))
                {
                    sp[-1] = e->value;
                    break;
                }
                v = obj_get(js, o, name, target);
            }
            else
                v = js_get(js, target, name);
            THROW_IF(v == V_EXCEPTION);
            sp[-1] = v;
            break;
        }
        case OP_GET_FIELD_CALL:
        {
            value_t name = CONSTANT();
            value_t target = sp[-1];
            value_t v = js_get(js, target, name);
            THROW_IF(v == V_EXCEPTION);
            sp[-1] = v;
            js->call_slot = &sp[-1];
            js->call_key = name;
            *sp++ = target;
            break;
        }
        case OP_SET_FIELD:
        {
            value_t name = CONSTANT();
            value_t target = sp[-2], v = sp[-1];
            if (is_object(target))
            {
                object_t *o = object_of(target);
                entry_t *e = class_ops[class_of(o)].exotic ? 0 : prop_find(js, o, name);
                if (e && (e->flags & (PROP_ACCESSOR | PROP_WRITABLE)) == PROP_WRITABLE)
                {
                    e->value = v;
                    sp[-2] = v;
                    --sp;
                    break;
                }
            }
            THROW_IF(js_set(js, target, name, v, (code->flags & CODE_STRICT) != 0) < 0);
            sp[-2] = v;
            --sp;
            break;
        }
        case OP_GET_ELEM:
        case OP_GET_ELEM_CALL:
        {
            value_t target = sp[-2], k = sp[-1];
            value_t v;
            if (is_object(target) && is_int(k) && int_of(k) >= 0)
                v = js_get_index(js, target, (uint32_t)int_of(k));
            else if (is_string(target) && is_int(k) && int_of(k) >= 0 &&
                     (uint32_t)int_of(k) < str_length(target))
            {
                /* A unit of a string, the most common reading in loops over text */
                string_t *s = str_flat(js, target);
                v = s ? str_unit(js, str_at(s, (uint32_t)int_of(k))) : js_throw_memory(js);
            }
            else
            {
                if (is_nullish(target))
                {
                    js_throw_error(js, ERR_TYPE, "Cannot read properties of %v (reading '%v')",
                                   target, is_symbol(k) ? k : js_to_string(js, k));
                    goto exception;
                }
                key_t key = js_to_key(js, k);
                THROW_IF(key == V_EXCEPTION);
                sp[-1] = key;
                v = js_get(js, target, key);
            }
            THROW_IF(v == V_EXCEPTION);
            if (opcode == OP_GET_ELEM)
            {
                sp[-2] = v;
                --sp;
            }
            else
            {
                sp[-2] = v;
                sp[-1] = target;
            }
            break;
        }
        case OP_SET_ELEM:
        {
            value_t target = sp[-3], k = sp[-2], v = sp[-1];
            if (is_object(target) && is_int(k) && int_of(k) >= 0)
            {
                object_t *o = object_of(target);
                uint32_t i = (uint32_t)int_of(k);
                if (class_of(o) == CLASS_ARRAY && i < o->element_count &&
                    o->elements[i] != V_HOLE && !o->spare[0])
                {
                    o->elements[i] = v;
                    sp[-3] = v;
                    sp -= 2;
                    break;
                }
                if (class_of(o) == CLASS_ARRAY && i == o->length && i == o->element_count &&
                    !o->spare[0] && !(o->flags & OBJECT_SPARSE) && (o->flags & OBJECT_EXTENSIBLE) &&
                    array_append_plain(js, o))
                {
                    if (array_push(js, target, v))
                    {
                        sp[-3] = v;
                        sp -= 2;
                        break;
                    }
                }
                THROW_IF(
                    js_set(js, target, key_from_index(i), v, (code->flags & CODE_STRICT) != 0) < 0);
            }
            else
            {
                if (is_nullish(target))
                {
                    js_throw_error(js, ERR_TYPE, "Cannot set properties of %v (setting '%v')",
                                   target, is_symbol(k) ? k : js_to_string(js, k));
                    goto exception;
                }
                key_t key = js_to_key(js, k);
                THROW_IF(key == V_EXCEPTION);
                sp[-2] = key;
                THROW_IF(js_set(js, target, key, v, (code->flags & CODE_STRICT) != 0) < 0);
            }
            sp[-3] = v;
            sp -= 2;
            break;
        }
        case OP_GET_SUPER:
        {
            value_t self = sp[-3], home = sp[-2], k = sp[-1];
            if (!is_object(home))
            {
                js_throw_error(js, ERR_SYNTAX, "'super' keyword unexpected here");
                goto exception;
            }
            value_t proto = obj_get_prototype(js, object_of(home));
            THROW_IF(proto == V_EXCEPTION);
            if (!is_object(proto))
            {
                js_throw_error(js, ERR_TYPE, "Cannot read properties of %v", proto);
                goto exception;
            }
            key_t key = js_to_key(js, k);
            THROW_IF(key == V_EXCEPTION);
            value_t v = obj_get(js, object_of(proto), key, self);
            THROW_IF(v == V_EXCEPTION);
            sp[-3] = v;
            sp -= 2;
            break;
        }
        case OP_SET_SUPER:
        {
            value_t self = sp[-4], home = sp[-3], k = sp[-2], v = sp[-1];
            value_t proto = obj_get_prototype(js, object_of(home));
            THROW_IF(proto == V_EXCEPTION);
            if (!is_object(proto))
            {
                js_throw_error(js, ERR_TYPE, "Cannot set properties of %v", proto);
                goto exception;
            }
            key_t key = js_to_key(js, k);
            THROW_IF(key == V_EXCEPTION);
            THROW_IF(obj_set(js, object_of(proto), key, v, self, true) < 0);
            sp[-4] = v;
            sp -= 3;
            break;
        }
        case OP_DELETE:
        {
            value_t target = sp[-2], k = sp[-1];
            if (is_nullish(target))
            {
                js_throw_error(js, ERR_TYPE, "Cannot convert undefined or null to object");
                goto exception;
            }
            key_t key = js_to_key(js, k);
            THROW_IF(key == V_EXCEPTION);
            sp[-1] = key;
            value_t o = js_to_object(js, target);
            THROW_IF(o == V_EXCEPTION);
            int r = obj_delete(js, object_of(o), key, (code->flags & CODE_STRICT) != 0);
            THROW_IF(r < 0);
            sp[-2] = v_bool(r > 0);
            --sp;
            break;
        }
        case OP_TO_KEY:
        case OP_TO_PROPERTY_KEY:
        {
            key_t key = js_to_key(js, sp[-1]);
            THROW_IF(key == V_EXCEPTION);
            sp[-1] = key_is_index(key) ? key_to_value(js, key) : key;
            THROW_IF(sp[-1] == V_EXCEPTION);
            break;
        }
        case OP_GET_PRIVATE:
        {
            value_t v = get_private(js, sp[-2], sp[-1]);
            THROW_IF(v == V_EXCEPTION);
            sp[-2] = v;
            --sp;
            break;
        }
        case OP_SET_PRIVATE:
            THROW_IF(set_private(js, sp[-3], sp[-2], sp[-1]) < 0);
            sp[-3] = sp[-1];
            sp -= 2;
            break;
        case OP_HAS_PRIVATE:
        {
            value_t name = sp[-2], obj = sp[-1];
            if (!is_object(obj))
            {
                js_throw_error(js, ERR_TYPE, "Cannot use 'in' operator to search for '%v' in %v",
                               ((symbol_t *)pointer_of(name))->description, obj);
                goto exception;
            }
            sp[-2] = v_bool(prop_find(js, object_of(obj), name) != 0);
            --sp;
            break;
        }
        case OP_DEFINE_PRIVATE:
        {
            uint32_t kind = READ8();
            THROW_IF(define_private(js, sp[-3], sp[-2], sp[-1], (int)kind) < 0);
            sp -= 2;
            break;
        }
        case OP_PRIVATE_NAME:
        {
            value_t s = symbol_new(js, CONSTANT(), true);
            THROW_IF(s == V_EXCEPTION);
            *sp++ = s;
            break;
        }

        case OP_OBJECT:
        {
            value_t o = object_plain(js);
            THROW_IF(o == V_EXCEPTION);
            *sp++ = o;
            break;
        }
        case OP_ARRAY:
        {
            value_t a = array_new(js, 0);
            THROW_IF(a == V_EXCEPTION);
            *sp++ = a;
            break;
        }
        case OP_DEFINE_FIELD:
        {
            value_t name = CONSTANT();
            object_t *o = object_of(sp[-2]);
            entry_t *e = prop_find(js, o, name);
            if (e && !(e->flags & PROP_ACCESSOR))
            {
                e->value = sp[-1];
                e->flags = PROP_DEFAULT;
            }
            else if (!e)
            {
                if (!prop_add(js, o, name, sp[-1], PROP_DEFAULT))
                {
                    js_throw_memory(js);
                    goto exception;
                }
            }
            else
                THROW_IF(js_create_data(js, o, name, sp[-1]) < 0);
            --sp;
            break;
        }
        case OP_DEFINE_ELEM:
        {
            key_t key = key_of(js, sp[-2]);
            THROW_IF(key == V_EXCEPTION);
            int r = js_create_data(js, object_of(sp[-3]), key, sp[-1]);
            THROW_IF(r < 0);
            if (!r)
            {
                js_throw_error(js, ERR_TYPE, "Cannot define property %k", key);
                goto exception;
            }
            sp -= 2;
            break;
        }
        case OP_DEFINE_METHOD:
        {
            uint32_t kind = READ8();
            key_t key = key_of(js, sp[-2]);
            THROW_IF(key == V_EXCEPTION);
            sp[-2] = key;
            THROW_IF(define_method(js, sp[-3], key, sp[-1], (int)kind) < 0);
            sp -= 2;
            break;
        }
        case OP_SET_PROTO:
        {
            value_t proto = sp[-1];
            if (is_object(proto) || proto == V_NULL)
                obj_set_prototype(js, object_of(sp[-2]), proto);
            --sp;
            break;
        }
        case OP_APPEND:
            if (!array_push(js, sp[-2], sp[-1]))
            {
                js_throw_memory(js);
                goto exception;
            }
            --sp;
            break;
        case OP_APPEND_HOLE:
        {
            object_t *a = object_of(sp[-1]);
            a->length++;
            break;
        }
        case OP_APPEND_SPREAD:
        {
            value_t source = sp[-1];
            object_t *s = is_object(source) ? object_of(source) : 0;
            if (s && array_dense(s) && array_iteration_plain(js, s))
            {
                for (uint32_t i = 0; i < s->length; ++i)
                    if (!array_push(js, sp[-2], s->elements[i]))
                    {
                        js_throw_memory(js);
                        goto exception;
                    }
                --sp;
                break;
            }
            iter_t it;
            THROW_IF(iter_open(js, source, &it, false) < 0);
            sp[-1] = it.iterator;
            *sp++ = it.next;
            f->sp = sp;
            for (;;)
            {
                value_t x;
                int s2 = iter_step(js, &it, &x);
                THROW_IF(s2 < 0);
                if (!s2)
                    break;
                if (!array_push(js, sp[-3], x))
                {
                    js_throw_memory(js);
                    goto exception;
                }
            }
            sp -= 2;
            break;
        }
        case OP_COPY_PROPS:
        {
            uint32_t excluded = READ16();
            value_t *keys = sp - excluded;
            value_t target = keys[-2], source = keys[-1];
            THROW_IF(copy_data_properties(js, target, source, keys, excluded) < 0);
            sp = keys - 1;
            break;
        }
        case OP_CLOSURE:
        {
            code_t *c = pointer_of(CONSTANT());
            value_t fn = make_closure(js, f, c);
            THROW_IF(fn == V_EXCEPTION);
            *sp++ = fn;
            break;
        }
        case OP_SET_NAME_KEY:
        {
            uint32_t kind = READ8();
            key_t key = key_of(js, sp[-2]);
            THROW_IF(key == V_EXCEPTION);
            object_t *fo = object_of(sp[-1]);
            /* Classes with a static name keep it */
            entry_t *own = prop_find(js, fo, js->names[A_name]);
            if (!(own && class_of(fo) == CLASS_FUNCTION &&
                  (((function_t *)fo)->code->flags & CODE_CONSTRUCTOR) &&
                  own->flags != PROP_CONFIGURABLE))
                set_function_name(js, fo, key, kind == 1 ? "get " : kind == 2 ? "set " : 0);
            break;
        }
        case OP_SET_HOME:
        {
            object_t *fo = object_of(sp[-1]);
            if (class_of(fo) == CLASS_FUNCTION)
                ((function_t *)fo)->home = object_of(sp[-2]);
            break;
        }
        case OP_CLASS:
            THROW_IF(make_class(js, sp, READ8() != 0) < 0);
            break;
        case OP_SET_FIELDS:
            ((function_t *)object_of(sp[-2]))->fields = sp[-1];
            --sp;
            break;
        case OP_INIT_FIELDS:
        {
            value_t ctor = sp[-2], self = sp[-1];
            if (is_object(ctor) && class_of(object_of(ctor)) == CLASS_FUNCTION)
            {
                value_t init = ((function_t *)object_of(ctor))->fields;
                if (js_is_callable(init))
                {
                    value_t r = js_call(js, init, self, 0, 0);
                    THROW_IF(r == V_EXCEPTION);
                }
            }
            sp -= 2;
            break;
        }
        case OP_TEMPLATE:
        {
            uint32_t index = READ32();
            value_t t = template_object(js, code, index);
            THROW_IF(t == V_EXCEPTION);
            *sp++ = t;
            break;
        }
        case OP_REGEXP:
        {
            value_t pattern = CONSTANT();
            value_t flags = CONSTANT();
            value_t r = regexp_create(js, pattern, flags);
            THROW_IF(r == V_EXCEPTION);
            *sp++ = r;
            break;
        }

        case OP_ADD:
        {
            value_t a = sp[-2], b = sp[-1], r;
            if (is_int(a) && is_int(b))
            {
                int64_t s = (int64_t)int_of(a) + int_of(b);
                r = s >= INT32_MIN && s <= INT32_MAX ? v_int((int32_t)s) : v_num(num_from_int64(s));
            }
            else
                r = js_add(js, a, b);
            THROW_IF(r == V_EXCEPTION);
            sp[-2] = r;
            --sp;
            break;
        }
        case OP_SUB:
        case OP_MUL:
        case OP_DIV:
        case OP_MOD:
        case OP_POW:
        case OP_AND:
        case OP_OR:
        case OP_XOR:
        case OP_SHL:
        case OP_SAR:
        case OP_SHR:
        {
            value_t r = js_arithmetic(js, ARITH_SUB + (opcode - OP_SUB), sp[-2], sp[-1]);
            THROW_IF(r == V_EXCEPTION);
            sp[-2] = r;
            --sp;
            break;
        }
        case OP_EQ:
        case OP_NE:
        {
            int r = js_loose_equal(js, sp[-2], sp[-1]);
            THROW_IF(r < 0);
            sp[-2] = v_bool((r == 1) == (opcode == OP_EQ));
            --sp;
            break;
        }
        case OP_STRICT_EQ:
            sp[-2] = v_bool(js_strict_equal(js, sp[-2], sp[-1]));
            --sp;
            break;
        case OP_STRICT_NE:
            sp[-2] = v_bool(!js_strict_equal(js, sp[-2], sp[-1]));
            --sp;
            break;
        case OP_LT:
        case OP_GT:
        case OP_LE:
        case OP_GE:
        {
            value_t a = sp[-2], b = sp[-1];
            int r;
            if (is_int(a) && is_int(b))
            {
                int32_t x = int_of(a), y = int_of(b);
                r = opcode == OP_LT   ? x < y
                    : opcode == OP_GT ? x > y
                    : opcode == OP_LE ? x <= y
                                      : x >= y;
            }
            else if (opcode == OP_LT)
            {
                r = js_less(js, a, b, true);
                THROW_IF(r < 0);
                r = r == 1;
            }
            else if (opcode == OP_GT)
            {
                r = js_less(js, b, a, false);
                THROW_IF(r < 0);
                r = r == 1;
            }
            else if (opcode == OP_LE)
            {
                r = js_less(js, b, a, false);
                THROW_IF(r < 0);
                r = r == 0;
            }
            else
            {
                r = js_less(js, a, b, true);
                THROW_IF(r < 0);
                r = r == 0;
            }
            sp[-2] = v_bool(r);
            --sp;
            break;
        }
        case OP_IN:
        {
            value_t k = sp[-2], target = sp[-1];
            if (!is_object(target))
            {
                js_throw_error(js, ERR_TYPE, "Cannot use 'in' operator to search for '%v' in %v",
                               is_symbol(k) ? k : js_to_string(js, k), target);
                goto exception;
            }
            key_t key = js_to_key(js, k);
            THROW_IF(key == V_EXCEPTION);
            sp[-2] = key;
            int r = obj_has_property(js, object_of(target), key);
            THROW_IF(r < 0);
            sp[-2] = v_bool(r > 0);
            --sp;
            break;
        }
        case OP_INSTANCEOF:
        {
            int r = js_instanceof(js, sp[-2], sp[-1]);
            THROW_IF(r < 0);
            sp[-2] = v_bool(r > 0);
            --sp;
            break;
        }
        case OP_NEG:
        {
            value_t v = sp[-1];
            if (is_int(v) && int_of(v) != 0 && int_of(v) != INT32_MIN)
                sp[-1] = v_int(-int_of(v));
            else
            {
                value_t n = js_to_numeric(js, v);
                THROW_IF(n == V_EXCEPTION);
                if (is_bigint(n))
                    n = bigint_negate(js, n);
                else
                    n = v_number(num_negate(num_of(n)));
                THROW_IF(n == V_EXCEPTION);
                sp[-1] = n;
            }
            break;
        }
        case OP_PLUS:
        {
            if (is_number(sp[-1]))
                break;
            num_t x;
            THROW_IF(js_to_number(js, sp[-1], &x) < 0);
            sp[-1] = v_number(x);
            break;
        }
        case OP_NOT:
            sp[-1] = v_bool(!js_truthy(sp[-1]));
            break;
        case OP_BITNOT:
        {
            value_t v = sp[-1];
            if (is_int(v))
            {
                sp[-1] = v_int(~int_of(v));
                break;
            }
            value_t n = js_to_numeric(js, v);
            THROW_IF(n == V_EXCEPTION);
            n = is_bigint(n) ? bigint_not(js, n) : v_int(~num_to_int32(num_of(n)));
            THROW_IF(n == V_EXCEPTION);
            sp[-1] = n;
            break;
        }
        case OP_TYPEOF:
            sp[-1] = js_typeof(js, sp[-1]);
            break;
        case OP_INC:
        case OP_DEC:
        {
            value_t v = sp[-1];
            if (is_int(v) && v != v_int(opcode == OP_INC ? INT32_MAX : INT32_MIN))
                sp[-1] = v_int(int_of(v) + (opcode == OP_INC ? 1 : -1));
            else if (is_bigint(v))
            {
                value_t one = bigint_from_int64(js, 1);
                THROW_IF(one == V_EXCEPTION);
                value_t r = bigint_binary(js, opcode == OP_INC ? ARITH_ADD : ARITH_SUB, v, one);
                THROW_IF(r == V_EXCEPTION);
                sp[-1] = r;
            }
            else
                sp[-1] =
                    v_number(num_add(num_of(v), opcode == OP_INC ? NUM_ONE : (NUM_ONE | NUM_SIGN)));
            break;
        }
        case OP_TO_NUMERIC:
        {
            value_t n = js_to_numeric(js, sp[-1]);
            THROW_IF(n == V_EXCEPTION);
            sp[-1] = n;
            break;
        }
        case OP_TO_STRING:
        {
            value_t s = js_to_string(js, sp[-1]);
            THROW_IF(s == V_EXCEPTION);
            sp[-1] = s;
            break;
        }
        case OP_IS_UNDEFINED:
            sp[-1] = v_bool(sp[-1] == V_UNDEFINED);
            break;
        case OP_REQUIRE_OBJECT:
            if (is_nullish(sp[-1]))
            {
                js_throw_error(js, ERR_TYPE, "Cannot destructure '%v' as it is %v.", sp[-1],
                               sp[-1]);
                goto exception;
            }
            break;

        case OP_JUMP:
        {
            int32_t offset = (int32_t)READ32();
            pc += offset;
            if (offset < 0)
            {
                if (js->want_collection)
                    gc_collect(js);
                if (!--js->steps)
                    THROW_IF(js_check_time(js) < 0);
            }
            break;
        }
        case OP_JUMP_FALSE:
        case OP_JUMP_TRUE:
        {
            int32_t offset = (int32_t)READ32();
            value_t v = *--sp;
            bool t = v == V_TRUE ? true : v == V_FALSE ? false : js_truthy(v);
            if (t == (opcode == OP_JUMP_TRUE))
            {
                pc += offset;
                if (offset < 0)
                {
                    if (js->want_collection)
                    {
                        f->sp = sp;
                        gc_collect(js);
                    }
                    if (!--js->steps)
                        THROW_IF(js_check_time(js) < 0);
                }
            }
            break;
        }
        case OP_JUMP_FALSE_KEEP:
        case OP_JUMP_TRUE_KEEP:
        {
            int32_t offset = (int32_t)READ32();
            bool t = js_truthy(sp[-1]);
            if (t == (opcode == OP_JUMP_TRUE_KEEP))
                pc += offset;
            else
                --sp;
            break;
        }
        case OP_JUMP_NOT_NULLISH_KEEP:
        {
            int32_t offset = (int32_t)READ32();
            if (!is_nullish(sp[-1]))
                pc += offset;
            else
                --sp;
            break;
        }
        case OP_JUMP_NULLISH:
        {
            int32_t offset = (int32_t)READ32();
            if (is_nullish(sp[-1]))
                pc += offset;
            break;
        }

        case OP_CALL:
        case OP_CALL_EVAL:
        case OP_NEW:
        {
            uint32_t argc = READ16();
            value_t scope = opcode == OP_CALL_EVAL ? CONSTANT() : V_UNDEFINED;
            bool construct = opcode == OP_NEW;
            value_t *args = sp - argc;
            value_t fn = construct ? args[-1] : args[-2];
            value_t self = construct ? V_UNDEFINED : args[-1];
            uint32_t operands = argc + (construct ? 1 : 2);
            bool named = !construct && js->call_slot == &args[-2];
            js->call_slot = 0;
            if (named && !(is_object(fn) && (object_of(fn)->flags & OBJECT_CALLABLE)))
            {
                js_throw_error(js, ERR_TYPE, "%k is not a function (it is %v)", js->call_key, fn);
                goto exception;
            }
            if (js->want_collection)
                gc_collect(js);
            if (!--js->steps)
                THROW_IF(js_check_time(js) < 0);
            if (opcode == OP_CALL_EVAL && fn == js->eval_function)
            {
                value_t r = direct_eval(js, f, argc ? args[0] : V_UNDEFINED, scope);
                THROW_IF(r == V_EXCEPTION);
                sp -= operands;
                *sp++ = r;
                break;
            }
            if (is_object(fn) && class_of(object_of(fn)) == CLASS_FUNCTION &&
                !(((function_t *)object_of(fn))->code->flags & (CODE_GENERATOR | CODE_ASYNC)) &&
                (construct ? (object_of(fn)->flags & OBJECT_CONSTRUCTOR) != 0
                           : !(object_of(fn)->flags & OBJECT_CLASS_CONSTRUCTOR)))
            {
                /* A script function: a frame in this loop */
                function_t *callee = (function_t *)object_of(fn);
                code_t *c = callee->code;
                uint32_t need = c->formal_count + c->local_count + c->stack_size;
                if (js->stack_top + need > js->stack_end)
                {
                    stack_overflow(js);
                    goto exception;
                }
                frame_t *fr = frame_push(js);
                if (!fr)
                {
                    stack_overflow(js);
                    goto exception;
                }
                value_t *new_slots = js->stack_top;
                f->pc = pc;
                if (frame_setup(js, fr, callee, self, (int)argc, args, construct ? fn : V_UNDEFINED,
                                new_slots) < 0)
                {
                    --js->frame_count;
                    goto exception;
                }
                js->stack_top = new_slots + need;
                fr->pop_on_return = operands;
                if (construct)
                {
                    fr->flags |= FRAME_CONSTRUCT;
                    if (c->flags & CODE_DERIVED)
                        fr->this_value = V_UNINIT;
                    else
                    {
                        object_t *proto = js_proto_from(js, fn, PROTO_OBJECT);
                        object_t *o =
                            proto ? object_new(js, proto, CLASS_OBJECT, sizeof(object_t)) : 0;
                        if (!o)
                        {
                            js->stack_top = new_slots;
                            --js->frame_count;
                            if (proto)
                                js_throw_memory(js);
                            goto exception;
                        }
                        fr->this_value = v_object(o);
                    }
                }
                frame_link(js, fr);
                f = fr;
                code = c;
                pc = c->bytes;
                sp = fr->sp;
                slots = fr->slots;
                break;
            }
            value_t r = construct ? js_construct(js, fn, (int)argc, args, fn)
                                  : js_call(js, fn, self, (int)argc, args);
            THROW_IF(r == V_EXCEPTION);
            sp -= operands;
            *sp++ = r;
            break;
        }
        case OP_APPLY:
        case OP_NEW_APPLY:
        {
            js->call_slot = 0;
            bool construct = opcode == OP_NEW_APPLY;
            object_t *list = object_of(sp[-1]);
            value_t fn = construct ? sp[-2] : sp[-3];
            value_t self = construct ? V_UNDEFINED : sp[-2];
            value_t r = construct ? js_construct(js, fn, (int)list->length, list->elements, fn)
                                  : js_call(js, fn, self, (int)list->length, list->elements);
            THROW_IF(r == V_EXCEPTION);
            sp -= construct ? 2 : 3;
            *sp++ = r;
            break;
        }
        case OP_SUPER_CALL:
        case OP_SUPER_APPLY:
        {
            uint32_t argc;
            value_t *args;
            value_t *base;
            if (opcode == OP_SUPER_CALL)
            {
                argc = READ16();
                args = sp - argc;
                base = args - 2;
            }
            else
            {
                object_t *list = object_of(sp[-1]);
                argc = list->length;
                args = list->elements;
                base = sp - 3;
            }
            value_t ctor = base[0], new_target = base[1];
            value_t parent = obj_get_prototype(js, object_of(ctor));
            THROW_IF(parent == V_EXCEPTION);
            if (!js_is_constructor(parent))
            {
                js_throw_error(js, ERR_TYPE,
                               "Super constructor %v of anonymous class is not a constructor",
                               parent);
                goto exception;
            }
            value_t r = js_construct(js, parent, (int)argc, args, new_target);
            THROW_IF(r == V_EXCEPTION);
            sp = base;
            *sp++ = r;
            break;
        }
        case OP_RETURN:
        case OP_RETURN_UNDEFINED:
        {
            value_t v = opcode == OP_RETURN ? sp[-1] : V_UNDEFINED;
            upvalues_close(f, slots);
            if ((f->flags & FRAME_CONSTRUCT) && !is_object(v))
            {
                if (f->code->flags & CODE_DERIVED)
                {
                    if (!is_undefined(v))
                    {
                        js_throw_error(js, ERR_TYPE,
                                       "Derived constructors may only return object or undefined");
                        goto exception;
                    }
                    if (f->this_value == V_UNINIT)
                    {
                        js_throw_error(js, ERR_REFERENCE,
                                       "Must call super constructor in derived class before "
                                       "accessing 'this' or returning from derived constructor");
                        goto exception;
                    }
                }
                v = f->this_value;
            }
            if (f->generator)
            {
                f->generator->state = GEN_DONE;
                js->frame = f->caller;
                return v;
            }
            js->stack_top = slots;
            --js->frame_count;
            js->frame = f->caller;
            if (f == entry)
                return v;
            uint32_t pop = f->pop_on_return;
            f = f->caller;
            code = f->code;
            pc = f->pc;
            slots = f->slots;
            sp = f->sp - pop;
            *sp++ = v;
            break;
        }
        case OP_CHECK_RETURN:
        {
            value_t v = sp[-2], self = sp[-1];
            if (!is_object(v))
            {
                if (!is_undefined(v))
                {
                    js_throw_error(js, ERR_TYPE,
                                   "Derived constructors may only return object or undefined");
                    goto exception;
                }
                if (self == V_UNINIT)
                {
                    js_throw_error(js, ERR_REFERENCE,
                                   "Must call super constructor in derived class before accessing "
                                   "'this' or returning from derived constructor");
                    goto exception;
                }
                v = self;
            }
            sp[-2] = v;
            --sp;
            break;
        }
        case OP_THROW:
            js_throw(js, sp[-1]);
            goto exception;
        case OP_THROW_ERROR:
        {
            uint32_t kind = READ8();
            value_t message = CONSTANT();
            value_t e = js_make_error(js, (error_kind_t)kind, message);
            if (e != V_EXCEPTION)
                js_throw(js, e);
            goto exception;
        }
        case OP_FINALLY:
        {
            uint32_t count = READ16();
            const uint8_t *table = pc;
            pc += 4 * count;
            int32_t kind = int_of(sp[-1]);
            value_t v = sp[-2];
            sp -= 2;
            if (kind == 1)
            {
                js_throw(js, v);
                goto exception;
            }
            if (kind >= 2)
            {
                const uint8_t *entry_at = table + 4 * (kind - 2);
                int32_t offset =
                    (int32_t)((uint32_t)entry_at[0] | ((uint32_t)entry_at[1] << 8) |
                              ((uint32_t)entry_at[2] << 16) | ((uint32_t)entry_at[3] << 24));
                *sp++ = v;
                pc += offset;
            }
            break;
        }
        case OP_DEBUGGER:
            break;

        case OP_FOR_IN:
        {
            value_t e = for_in_start(js, sp[-1]);
            THROW_IF(e == V_EXCEPTION);
            sp[-1] = e;
            break;
        }
        case OP_FOR_IN_NEXT:
        {
            int32_t offset = (int32_t)READ32();
            value_t k = for_in_next(js, object_of(sp[-1]));
            THROW_IF(k == V_EXCEPTION);
            if (k == V_NONE)
                pc += offset;
            else
                *sp++ = k;
            break;
        }
        case OP_ITERATOR:
        case OP_ASYNC_ITERATOR:
        {
            iter_t it;
            THROW_IF(iter_open(js, sp[-1], &it, opcode == OP_ASYNC_ITERATOR) < 0);
            sp[-1] = it.iterator;
            *sp++ = it.next;
            break;
        }
        case OP_ITER_STEP:
        case OP_ITER_VALUE:
        {
            int32_t offset = opcode == OP_ITER_STEP ? (int32_t)READ32() : 0;
            iter_t it = {sp[-2], sp[-1], is_undefined(sp[-1])};
            value_t x = V_UNDEFINED;
            int s = iter_step(js, &it, &x);
            if (s < 0)
            {
                sp[-1] = V_UNDEFINED; /* done: not closed */
                goto exception;
            }
            if (!s)
            {
                sp[-1] = V_UNDEFINED;
                if (opcode == OP_ITER_STEP)
                {
                    pc += offset;
                    break;
                }
                *sp++ = V_UNDEFINED;
                break;
            }
            *sp++ = x;
            break;
        }
        case OP_ITER_REST:
        {
            value_t a = array_new(js, 0);
            THROW_IF(a == V_EXCEPTION);
            *sp++ = a;
            f->sp = sp;
            iter_t it = {sp[-3], sp[-2], is_undefined(sp[-2])};
            for (;;)
            {
                value_t x;
                int s = iter_step(js, &it, &x);
                if (s < 0)
                {
                    sp[-2] = V_UNDEFINED;
                    goto exception;
                }
                if (!s)
                    break;
                if (!array_push(js, sp[-1], x))
                {
                    js_throw_memory(js);
                    goto exception;
                }
            }
            sp[-2] = V_UNDEFINED;
            break;
        }
        case OP_ITER_CLOSE:
        {
            iter_t it = {sp[-2], sp[-1], is_undefined(sp[-1])};
            sp -= 2;
            THROW_IF(iter_close(js, &it, false) < 0);
            break;
        }
        case OP_ITER_CLOSE_THROW:
        {
            iter_t it = {sp[-3], sp[-2], is_undefined(sp[-2])};
            value_t e = sp[-1];
            sp -= 3;
            js_throw(js, e);
            iter_close(js, &it, true);
            goto exception;
        }
        case OP_ITER_CALL_NEXT:
        {
            value_t r = js_call(js, sp[-1], sp[-2], 0, 0);
            THROW_IF(r == V_EXCEPTION);
            *sp++ = r;
            break;
        }
        case OP_ITER_RESULT:
        {
            int32_t offset = (int32_t)READ32();
            value_t r = sp[-1];
            if (!is_object(r))
            {
                js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", r);
                goto exception;
            }
            value_t done = js_get(js, r, js->names[A_done]);
            THROW_IF(done == V_EXCEPTION);
            if (js_truthy(done))
            {
                --sp;
                sp[-1] = V_UNDEFINED;
                pc += offset;
                break;
            }
            value_t v = js_get(js, r, js->names[A_value]);
            THROW_IF(v == V_EXCEPTION);
            sp[-1] = v;
            break;
        }
        case OP_ITER_CALL_RETURN:
        {
            value_t iterator = sp[-2];
            bool done = is_undefined(sp[-1]);
            sp -= 2;
            value_t r = V_UNDEFINED;
            if (!done)
            {
                value_t m = js_get_method(js, iterator, js->names[A_return]);
                THROW_IF(m == V_EXCEPTION);
                if (!is_undefined(m))
                {
                    r = js_call(js, m, iterator, 0, 0);
                    THROW_IF(r == V_EXCEPTION);
                }
            }
            *sp++ = r;
            break;
        }
        case OP_CHECK_OBJECT:
            if (!is_object(sp[-1]))
            {
                js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", sp[-1]);
                goto exception;
            }
            break;

        case OP_INITIAL_YIELD:
        {
            generator_t *g = f->generator;
            g->state = GEN_START;
            f->pc = pc;
            f->sp = sp;
            js->frame = f->caller;
            return V_UNDEFINED;
        }
        case OP_YIELD:
        {
            generator_t *g = f->generator;
            value_t v = *--sp;
            g->state = GEN_SUSPENDED_YIELD;
            f->pc = pc;
            f->sp = sp;
            js->frame = f->caller;
            return v;
        }
        case OP_YIELD_STAR:
        {
            int32_t done_offset = (int32_t)READ32();
            (void)READ32();
            generator_t *g = f->generator;
            value_t r = V_UNDEFINED;
            int mode;
            if (g->kind == GENERATOR_ASYNC && g->star_phase == 1)
            {
                /* After the await of the inner result */
                g->star_phase = 0;
                r = *--sp;
                mode = g->star_mode;
                *sp++ = V_UNDEFINED;
                *sp++ = v_int(mode);
                sp[-2] = r;
            }
            else
            {
                value_t iterator = sp[-4], next = sp[-3], received = sp[-2];
                mode = int_of(sp[-1]);
                if (mode == RESUME_NEXT)
                    r = js_call(js, next, iterator, 1, &received);
                else
                {
                    value_t m = js_get_method(js, iterator,
                                              js->names[mode == RESUME_THROW ? A_throw : A_return]);
                    THROW_IF(m == V_EXCEPTION);
                    if (is_undefined(m))
                    {
                        if (mode == RESUME_RETURN)
                        {
                            /* Returns the value from the generator */
                            sp -= 4;
                            *sp++ = received;
                            break; /* the return follows the instruction */
                        }
                        iter_t it = {iterator, next, false};
                        THROW_IF(iter_close(js, &it, false) < 0);
                        js_throw_error(js, ERR_TYPE,
                                       "The iterator does not provide a 'throw' method");
                        goto exception;
                    }
                    r = js_call(js, m, iterator, 1, &received);
                }
                THROW_IF(r == V_EXCEPTION);
                if (g->kind == GENERATOR_ASYNC)
                {
                    /* Await the inner result, then come back here */
                    sp -= 2;
                    g->star_phase = 1;
                    g->star_mode = (uint8_t)mode;
                    THROW_IF(await_value(js, g, r) < 0);
                    f->pc = f->op_start;
                    f->sp = sp;
                    js->frame = f->caller;
                    return SUSPENDED;
                }
                sp[-2] = r;
            }
            if (!is_object(r))
            {
                js_throw_error(js, ERR_TYPE, "Iterator result %v is not an object", r);
                goto exception;
            }
            value_t done = js_get(js, r, js->names[A_done]);
            THROW_IF(done == V_EXCEPTION);
            if (js_truthy(done))
            {
                value_t v = js_get(js, r, js->names[A_value]);
                THROW_IF(v == V_EXCEPTION);
                sp -= 4;
                *sp++ = v;
                if (mode != RESUME_RETURN)
                    pc += done_offset;
                break;
            }
            /* Yield the inner result: as it is from sync generators */
            sp -= 2;
            f->pc = f->op_start;
            f->sp = sp;
            js->frame = f->caller;
            g->state = GEN_SUSPENDED_YIELD;
            if (g->kind == GENERATOR_ASYNC)
            {
                value_t v = js_get(js, r, js->names[A_value]);
                if (v == V_EXCEPTION)
                {
                    js->frame = f;
                    goto exception;
                }
                return v;
            }
            g->raw = true;
            return r;
        }
        case OP_AWAIT:
        {
            generator_t *g = f->generator;
            value_t v = *--sp;
            f->sp = sp;
            THROW_IF(await_value(js, g, v) < 0);
            f->pc = pc;
            js->frame = f->caller;
            return SUSPENDED;
        }
        case OP_RESUME:
        {
            int32_t offset = (int32_t)READ32();
            int mode = int_of(sp[-1]);
            value_t v = sp[-2];
            sp -= 2;
            if (mode == RESUME_THROW)
            {
                js_throw(js, v);
                goto exception;
            }
            *sp++ = v;
            if (mode == RESUME_RETURN)
                pc += offset;
            break;
        }
        case OP_NOP:
            break;
        default:
            js_throw_error(js, ERR_ERROR, "Bad instruction %d", opcode);
            goto exception;
        }
        continue;

    exception:
        /* Handlers of this frame, then of its callers, until the first frame of the run */
        for (;;)
        {
            if (!js->terminated)
            {
                uint32_t offset = (uint32_t)(f->op_start - code->bytes);
                handler_t *h = 0;
                for (uint32_t i = 0; i < code->handler_count; ++i)
                    if (offset >= code->handlers[i].start && offset < code->handlers[i].end)
                    {
                        h = &code->handlers[i];
                        break;
                    }
                if (h)
                {
                    sp = slots + code->formal_count + code->local_count + h->depth;
                    *sp++ = js_catch(js);
                    pc = code->bytes + h->handler;
                    break;
                }
            }
            upvalues_close(f, slots);
            if (f->generator)
            {
                f->generator->state = GEN_DONE;
                js->frame = f->caller;
                return V_EXCEPTION;
            }
            js->stack_top = slots;
            --js->frame_count;
            js->frame = f->caller;
            if (f == entry)
                return V_EXCEPTION;
            f = f->caller;
            code = f->code;
            slots = f->slots;
            pc = f->pc;
        }
    }
}

/* instanceof */
int js_instanceof(js_t *js, value_t v, value_t target)
{
    if (!is_object(target))
        return js_throw_error(js, ERR_TYPE, "Right-hand side of 'instanceof' is not an object"), -1;
    value_t method = js_get_method(js, target, js->symbols[SYM_HAS_INSTANCE]);
    if (method == V_EXCEPTION)
        return -1;
    if (!is_undefined(method) && method != js->function_has_instance)
    {
        value_t r = js_call(js, method, target, 1, &v);
        if (r == V_EXCEPTION)
            return -1;
        return js_truthy(r);
    }
    if (!js_is_callable(target))
        return js_throw_error(js, ERR_TYPE, "Right-hand side of 'instanceof' is not callable"), -1;
    return ordinary_has_instance(js, target, v);
}

int ordinary_has_instance(js_t *js, value_t c, value_t v)
{
    if (!js_is_callable(c))
        return 0;
    object_t *o = object_of(c);
    if (class_of(o) == CLASS_BOUND)
        return js_instanceof(js, v, ((bound_function_t *)o)->target);
    if (!is_object(v))
        return 0;
    value_t proto = js_get(js, c, js->names[A_prototype]);
    if (proto == V_EXCEPTION)
        return -1;
    if (!is_object(proto))
        return js_throw_error(js, ERR_TYPE,
                              "Function has non-object prototype '%v' in instanceof check", proto),
               -1;
    object_t *p = object_of(proto);
    value_t current = v;
    for (uint32_t guard = 0; guard < 100000; ++guard)
    {
        value_t next = obj_get_prototype(js, object_of(current));
        if (next == V_EXCEPTION)
            return -1;
        if (!is_object(next))
            return 0;
        if (object_of(next) == p)
            return 1;
        current = next;
    }
    return 0;
}

/* The stack of an error: its name and message, then where the frames are */
void error_capture_stack(js_t *js, object_t *error)
{
    builder_t b;
    builder_init(js, &b);
    value_t name = V_UNDEFINED, message = V_UNDEFINED;
    for (object_t *o = error; o && name == V_UNDEFINED; o = o->proto)
    {
        entry_t *e = prop_find(js, o, js->names[A_name]);
        if (e && !(e->flags & PROP_ACCESSOR) && is_string(e->value))
            name = e->value;
    }
    entry_t *m = prop_find(js, error, js->names[A_message]);
    if (m && !(m->flags & PROP_ACCESSOR) && is_string(m->value))
        message = m->value;
    builder_string(&b, name == V_UNDEFINED ? js->names[A_Error] : name);
    if (message != V_UNDEFINED && str_length(message))
    {
        builder_ascii(&b, ": ");
        builder_string(&b, message);
    }
    uint32_t count = 0;
    for (frame_t *f = js->frame; f && count < 10; f = f->caller, ++count)
    {
        code_t *code = f->code;
        builder_ascii(&b, "\n    at ");
        bool named = is_string(code->name) && str_length(code->name);
        if (named)
        {
            builder_string(&b, code->name);
            builder_ascii(&b, " (");
        }
        if (is_string(code->source_name) && str_length(code->source_name))
            builder_string(&b, code->source_name);
        else
            builder_ascii(&b, "<anonymous>");
        uint32_t column, line = code_line(code, f->op_start, &column);
        char text[32];
        uint32_t n = 0;
        text[n++] = ':';
        char digits[12];
        uint32_t d = 0, u = line;
        do
            digits[d++] = (char)('0' + u % 10), u /= 10;
        while (u);
        while (d)
            text[n++] = digits[--d];
        text[n++] = ':';
        u = column;
        do
            digits[d++] = (char)('0' + u % 10), u /= 10;
        while (u);
        while (d)
            text[n++] = digits[--d];
        text[n] = '\0';
        builder_ascii(&b, text);
        if (named)
            builder_ascii(&b, ")");
    }
    value_t stack = builder_finish(&b);
    if (stack == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    js_define(js, error, js->names[A_stack], stack, PROP_HIDDEN);
}

/* Where the running script is: for messages of the host */
bool js_where(js_t *js, value_t *name, uint32_t *line)
{
    frame_t *f = js->frame;
    if (!f)
        return false;
    uint32_t column;
    *line = code_line(f->code, f->op_start, &column);
    *name = f->code->source_name;
    (void)debug_name;
    return true;
}
