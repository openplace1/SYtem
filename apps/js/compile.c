#include "js/parse.h"
#include "lib/heap.h"

/* The compiler turns the tree into code for the machine, one function at a time, the inner
   ones while their parent is being compiled. First a pass resolves every name to its binding
   and marks the bindings that inner functions capture; then each function gets its slots and
   its code. */

enum
{
#define OP(name, operands, popped, pushed) OP_##name,
#include "js/opcodes.h"
#undef OP
    OP_COUNT
};

typedef struct
{
    const char *operands;
    int8_t popped, pushed;
} op_info_t;

static const op_info_t op_info[OP_COUNT] = {
#define OP(name, operands, popped, pushed) {operands, popped, pushed},
#include "js/opcodes.h"
#undef OP
};

/* Control: what break, continue and return leave on their way out */
enum
{
    C_LOOP,
    C_SWITCH,
    C_LABEL,    /* a labelled statement that is not a loop */
    C_SCOPE,    /* a block whose captured bindings are closed when it ends */
    C_ITERATOR, /* for-of: the iterator and its next method on the stack */
    C_ASYNC_ITERATOR,
    C_FOR_IN,      /* the enumerator on the stack */
    C_FINALLY,     /* a try with finally: jumps out go through it */
    C_FINALLY_BODY /* inside finally: its value and kind on the stack */
};

typedef struct patch
{
    struct patch *next;
    uint32_t at;
} patch_t;

typedef struct
{
    int what; /* J_BREAK, J_CONTINUE, J_RETURN */
    struct control *target;
} route_t;

enum
{
    J_BREAK,
    J_CONTINUE,
    J_RETURN
};

#define ROUTE_LIMIT 32
#define LABEL_LIMIT 8

typedef struct control
{
    struct control *outer;
    int kind;
    value_t labels[LABEL_LIMIT];
    uint32_t label_count;
    int32_t close_from;
    patch_t *breaks, *continues;
    /* C_FINALLY */
    patch_t *entries;
    route_t routes[ROUTE_LIMIT];
    uint32_t route_count;
} control_t;

typedef struct fc
{
    struct fc *parent;
    parser_t *p;
    js_t *js;
    function_info_t *info;
    uint8_t *bytes;
    uint32_t size, capacity;
    value_t *constants;
    uint32_t constant_count, constant_capacity;
    uint32_t *constant_hash; /* index + 1 by value; slots a power of 2 */
    uint32_t constant_slots;
    capture_t *captures;
    binding_t **captured; /* the binding of each capture */
    uint32_t capture_count, capture_capacity;
    handler_t *handlers;
    uint32_t handler_count, handler_capacity;
    uint32_t *lines; /* pc and source offset pairs */
    uint32_t line_count, line_capacity;
    uint32_t last_position;
    int32_t depth, max_depth;
    uint32_t slot_count; /* locals given out */
    uint32_t formal_count;
    control_t *control;
    int32_t return_slot;
    int32_t completion_slot; /* scripts and eval: the value of the last expression */
    bool strict;
    bool derived;
    bool generator, async;
} fc_t;

static _Noreturn void fail(fc_t *fc, uint32_t at, const char *message)
{
    parse_error(fc->p, at, "%s", message);
}

static void *grow(fc_t *fc, void *block, uint32_t *capacity, uint32_t element, uint32_t needed)
{
    if (needed <= *capacity)
        return block;
    uint32_t c = *capacity ? *capacity : 16;
    while (c < needed)
        c *= 2;
    void *larger = heap_resize(block, c * element);
    if (!larger)
        fail(fc, 0, "Out of memory");
    *capacity = c;
    return larger;
}

/* Emitting */

static void adjust(fc_t *fc, int delta)
{
    fc->depth += delta;
    if (fc->depth > fc->max_depth)
        fc->max_depth = fc->depth;
}

static void byte(fc_t *fc, uint8_t b)
{
    fc->bytes = grow(fc, fc->bytes, &fc->capacity, 1, fc->size + 1);
    fc->bytes[fc->size++] = b;
}

static void u16(fc_t *fc, uint32_t v)
{
    if (v > 0xFFFF)
        fail(fc, fc->last_position, "Too many variables or arguments");
    byte(fc, (uint8_t)v);
    byte(fc, (uint8_t)(v >> 8));
}

static void u32(fc_t *fc, uint32_t v)
{
    byte(fc, (uint8_t)v);
    byte(fc, (uint8_t)(v >> 8));
    byte(fc, (uint8_t)(v >> 16));
    byte(fc, (uint8_t)(v >> 24));
}

static void put32(fc_t *fc, uint32_t at, uint32_t v)
{
    fc->bytes[at] = (uint8_t)v;
    fc->bytes[at + 1] = (uint8_t)(v >> 8);
    fc->bytes[at + 2] = (uint8_t)(v >> 16);
    fc->bytes[at + 3] = (uint8_t)(v >> 24);
}

/* An instruction with a fixed effect on the stack */
static void op(fc_t *fc, int code)
{
    byte(fc, (uint8_t)code);
    const op_info_t *info = &op_info[code];
    if (info->popped >= 0)
        adjust(fc, info->pushed - info->popped);
}

static void op_h(fc_t *fc, int code, uint32_t h)
{
    op(fc, code);
    u16(fc, h);
}

static uint32_t constant(fc_t *fc, value_t v);

static void op_a(fc_t *fc, int code, value_t v)
{
    op(fc, code);
    u32(fc, constant(fc, v));
}

static void op_ha(fc_t *fc, int code, uint32_t h, value_t v)
{
    op(fc, code);
    u16(fc, h);
    u32(fc, constant(fc, v));
}

static void op_b(fc_t *fc, int code, uint32_t b)
{
    op(fc, code);
    byte(fc, (uint8_t)b);
}

/* Jumps forward: the place of the offset, patched later */
static uint32_t jump(fc_t *fc, int code)
{
    op(fc, code);
    uint32_t at = fc->size;
    u32(fc, 0);
    return at;
}

static void land(fc_t *fc, uint32_t at)
{
    put32(fc, at, fc->size - (at + 4));
}

static void jump_to(fc_t *fc, int code, uint32_t target)
{
    op(fc, code);
    u32(fc, (uint32_t)(int32_t)(target - (fc->size + 4)));
}

static void patch_add(fc_t *fc, patch_t **list, uint32_t at)
{
    patch_t *pt = arena_alloc(fc->p, sizeof(patch_t));
    pt->at = at;
    pt->next = *list;
    *list = pt;
}

static void patch_land(fc_t *fc, patch_t *list)
{
    for (; list; list = list->next)
        land(fc, list->at);
}

static void position(fc_t *fc, uint32_t offset)
{
    if (offset == fc->last_position && fc->line_count)
        return;
    fc->last_position = offset;
    if (fc->line_count && fc->lines[2 * fc->line_count - 2] == fc->size)
    {
        fc->lines[2 * fc->line_count - 1] = offset;
        return;
    }
    fc->lines = grow(fc, fc->lines, &fc->line_capacity, 8, fc->line_count + 1);
    fc->lines[2 * fc->line_count] = fc->size;
    fc->lines[2 * fc->line_count + 1] = offset;
    ++fc->line_count;
}

static uint32_t constant(fc_t *fc, value_t v)
{
    if (fc->constant_slots)
    {
        uint32_t h = (uint32_t)(v ^ (v >> 29)) * 0x9E3779B1u, mask = fc->constant_slots - 1;
        for (uint32_t at = h & mask;; at = (at + 1) & mask)
        {
            uint32_t index = fc->constant_hash[at];
            if (!index)
                break;
            if (fc->constants[index - 1] == v)
                return index - 1;
        }
    }
    fc->constants =
        grow(fc, fc->constants, &fc->constant_capacity, sizeof(value_t), fc->constant_count + 1);
    uint32_t index = fc->constant_count++;
    fc->constants[index] = v;
    /* The hash, at twice the count */
    if (fc->constant_count * 2 > fc->constant_slots)
    {
        uint32_t slots = fc->constant_slots ? fc->constant_slots * 2 : 64;
        uint32_t *fresh = heap_alloc(slots * 4u);
        if (!fresh)
            fail(fc, 0, "Out of memory");
        memset(fresh, 0, slots * 4u);
        heap_free(fc->constant_hash);
        fc->constant_hash = fresh;
        fc->constant_slots = slots;
        for (uint32_t i = 0; i < fc->constant_count; ++i)
        {
            value_t c = fc->constants[i];
            uint32_t h = (uint32_t)(c ^ (c >> 29)) * 0x9E3779B1u;
            uint32_t at = h & (slots - 1);
            while (fresh[at])
                at = (at + 1) & (slots - 1);
            fresh[at] = i + 1;
        }
    }
    else
    {
        uint32_t h = (uint32_t)(v ^ (v >> 29)) * 0x9E3779B1u, mask = fc->constant_slots - 1;
        uint32_t at = h & mask;
        while (fc->constant_hash[at])
            at = (at + 1) & mask;
        fc->constant_hash[at] = index + 1;
    }
    return index;
}

/* A constant that is never shared: templates are cached in theirs */
static uint32_t constant_unique(fc_t *fc, value_t v)
{
    fc->constants =
        grow(fc, fc->constants, &fc->constant_capacity, sizeof(value_t), fc->constant_count + 1);
    fc->constants[fc->constant_count] = v;
    return fc->constant_count++;
}

static void handler(fc_t *fc, uint32_t start, uint32_t end, uint32_t target, int32_t depth)
{
    if (start == end)
        return;
    fc->handlers =
        grow(fc, fc->handlers, &fc->handler_capacity, sizeof(handler_t), fc->handler_count + 1);
    fc->handlers[fc->handler_count++] = (handler_t){start, end, target, (uint32_t)depth};
}

static void push_int(fc_t *fc, int32_t i)
{
    if (i >= -128 && i <= 127)
        op_b(fc, OP_INT8, (uint8_t)(int8_t)i);
    else
    {
        op(fc, OP_INT32);
        u32(fc, (uint32_t)i);
    }
}

static void push_value(fc_t *fc, value_t v)
{
    if (is_int(v))
        push_int(fc, int_of(v));
    else
        op_a(fc, OP_CONST, v);
}

static value_t atom(fc_t *fc, const char *text)
{
    value_t a = atom_new(fc->js, text);
    if (a == V_EXCEPTION)
        fail(fc, 0, "Out of memory");
    return a;
}

/* Slots */

static uint32_t slot_new(fc_t *fc)
{
    if (fc->slot_count >= 0xFFF0)
        fail(fc, fc->last_position, "Too many variables");
    return fc->slot_count++;
}

static void binding_slot(fc_t *fc, binding_t *b)
{
    if (b->slot < 0)
        b->slot = (int32_t)slot_new(fc);
}

/* Upvalues: the index of a binding of an outer function in the captures of fc */
static uint32_t capture(fc_t *fc, binding_t *b)
{
    for (uint32_t i = 0; i < fc->capture_count; ++i)
        if (fc->captured[i] == b)
            return i;
    fc_t *parent = fc->parent;
    capture_t c;
    c.constant = b->kind == B_CONST || b->kind == B_CLASS;
    if (b->outer)
    {
        /* Eval code: from the frame of its caller */
        if (parent)
        {
            c.from_parent_local = 0;
            c.index = (uint16_t)capture(parent, b);
        }
        else
        {
            c.from_parent_local = b->outer == 1;
            c.index = (uint16_t)b->slot;
        }
    }
    else if (!parent)
        fail(fc, fc->last_position, "Internal error: a binding without a function");
    else if (b->scope->function == parent->info)
    {
        binding_slot(parent, b);
        c.from_parent_local = 1;
        c.index = (uint16_t)b->slot;
    }
    else
    {
        c.from_parent_local = 0;
        c.index = (uint16_t)capture(parent, b);
    }
    uint32_t n = fc->capture_count;
    uint32_t capacity = fc->capture_capacity;
    fc->captures = grow(fc, fc->captures, &capacity, sizeof(capture_t), n + 1);
    fc->captured = grow(fc, fc->captured, &fc->capture_capacity, sizeof(binding_t *), n + 1);
    fc->captured[n] = b;
    fc->captures[n] = c;
    fc->capture_count = n + 1;
    if (n >= 0xFFFF)
        fail(fc, fc->last_position, "Too many variables");
    return n;
}

/* The resolving pass */

static bool global_scope(scope_t *s)
{
    return s->kind == SCOPE_SCRIPT;
}

static binding_t *find_in(scope_t *s, value_t name)
{
    return scope_lookup(s, name);
}

static function_info_t *non_arrow(function_info_t *f)
{
    while (f && (f->flags & FUNCTION_ARROW))
        f = f->parent;
    return f;
}

static binding_t *special(parser_t *p, function_info_t *f, binding_t **slot)
{
    if (!*slot)
        *slot = binding_add(p, f->scope, V_UNDEFINED, B_SPECIAL);
    return *slot;
}

static void mark_captured(binding_t *b, function_info_t *from)
{
    if (b->scope->function != from)
    {
        b->captured = true;
        b->scope->has_captured = true;
    }
}

/* The bindings a function needs for this, new.target, super and the callee when its arrows
   use them */
static void use_this(parser_t *p, function_info_t *from)
{
    function_info_t *f = non_arrow(from);
    if (!f)
        return;
    f->flags |= FUNCTION_USES_THIS;
    if (f != from)
        mark_captured(special(p, f, &f->this_binding), from);
}

static void use_new_target(parser_t *p, function_info_t *from)
{
    function_info_t *f = non_arrow(from);
    if (!f)
        return;
    f->flags |= FUNCTION_NEW_TARGET;
    if (f != from)
        mark_captured(special(p, f, &f->new_target_binding), from);
}

static void use_home(parser_t *p, function_info_t *from)
{
    function_info_t *f = non_arrow(from);
    if (!f)
        return;
    f->flags |= FUNCTION_SUPER_PROPERTY;
    if (f != from)
        mark_captured(special(p, f, &f->home_binding), from);
}

static void use_callee(parser_t *p, function_info_t *from)
{
    function_info_t *f = non_arrow(from);
    if (!f)
        return;
    if (f != from)
        mark_captured(special(p, f, &f->callee_binding), from);
}

static bool has_arguments(function_info_t *f)
{
    return !(f->flags & (FUNCTION_ARROW | FUNCTION_SCRIPT | FUNCTION_EVAL_CODE | FUNCTION_FIELDS |
                         FUNCTION_STATIC_INIT));
}

/* What a name refers to: a binding, or 0 for a global */
static binding_t *resolve_name(parser_t *p, node_t *id, value_t name, scope_t *from,
                               function_info_t *function)
{
    for (scope_t *s = from; s; s = s->parent)
    {
        binding_t *b = find_in(s, name);
        if (b)
        {
            if (global_scope(s))
                return 0;
            mark_captured(b, function);
            return b;
        }
        /* arguments, at the top of a function that has it */
        if (s->kind == SCOPE_FUNCTION && name == p->a_arguments && has_arguments(s->function) &&
            s == s->function->scope)
        {
            function_info_t *f = s->function;
            if (!f->arguments_binding)
            {
                /* A var or function named arguments in the body hides it */
                binding_t *body = f->body_scope != f->scope ? find_in(f->body_scope, name) : 0;
                if (body)
                    continue;
                f->arguments_binding = binding_add(p, f->scope, name, B_VAR);
                f->flags |= FUNCTION_USES_ARGUMENTS;
            }
            mark_captured(f->arguments_binding, function);
            return f->arguments_binding;
        }
    }
    (void)id;
    return 0;
}

static void resolve(parser_t *p, node_t *n);

static void resolve_list(parser_t *p, node_t *n)
{
    for (; n; n = n->next)
        resolve(p, n);
}

/* Direct eval may use every name it can see */
static void eval_reaches(parser_t *p, node_t *call)
{
    function_info_t *from = call->a->function;
    from->flags |= FUNCTION_EVAL;
    for (scope_t *s = call->a->scope; s; s = s->parent)
    {
        s->has_eval = true;
        if (global_scope(s))
            break;
        for (binding_t *b = s->bindings; b; b = b->next)
            mark_captured(b, from), b->captured = true, s->has_captured = true;
    }
    for (function_info_t *f = from; f; f = f->parent)
    {
        f->flags |= FUNCTION_EVAL;
        if (!(f->flags & FUNCTION_ARROW))
        {
            if (has_arguments(f))
            {
                node_t probe;
                memset(&probe, 0, sizeof(probe));
                resolve_name(p, &probe, p->a_arguments, f->scope, from);
            }
            use_this(p, from);
            use_new_target(p, from);
            if (f->flags & FUNCTION_METHOD)
                use_home(p, from);
            break;
        }
    }
}

static void resolve_function(parser_t *p, function_info_t *f)
{
    resolve_list(p, f->params);
    if (f->flags & FUNCTION_EXPRESSION)
        resolve(p, f->body);
    else
        resolve_list(p, f->body);
}

static void resolve_class(parser_t *p, class_info_t *ci)
{
    if (ci->heritage)
        resolve(p, ci->heritage);
    if (ci->constructor)
        resolve_function(p, ci->constructor->function);
    for (node_t *e = ci->elements; e; e = e->next)
    {
        if (e->a && (e->a->flags & FLAG_COMPUTED))
            resolve(p, e->a);
        if (e->a && e->a->kind == N_PRIVATE_NAME)
        {
            /* Declared here; defined by the class body or by the initializers of fields */
            binding_t *b = find_in(ci->scope, e->a->value);
            e->a->binding = b;
            if (b)
            {
                b->captured = true;
                ci->scope->has_captured = true;
            }
        }
        if (e->op == PROP_FIELD)
        {
            if (e->c)
                resolve(p, e->c);
        }
        else if (e->b)
            resolve(p, e->b);
    }
}

static void resolve(parser_t *p, node_t *n)
{
    if (!n)
        return;
    if (js_stack_low(p->js))
        parse_error(p, n->start, "Maximum call stack size exceeded");
    switch (n->kind)
    {
    case N_IDENT:
        if (n->scope)
            n->binding = resolve_name(p, n, n->value, n->scope, n->function);
        return;
    case N_THIS:
        use_this(p, n->function);
        return;
    case N_NEW_TARGET:
        use_new_target(p, n->function);
        return;
    case N_SUPER:
        use_this(p, n->function);
        use_home(p, n->function);
        return;
    case N_PRIVATE_NAME:
        if (n->scope)
        {
            binding_t *b = 0;
            for (scope_t *s = n->scope; s && !b; s = s->parent)
                if (s->kind == SCOPE_CLASS)
                    b = find_in(s, n->value);
            if (!b)
                parse_error(p, n->start,
                            "Private field '%v' must be declared in an enclosing class", n->value);
            n->binding = b;
            /* Inner functions read the private name through their captures */
            function_info_t *from = 0;
            for (scope_t *s = n->scope; s; s = s->parent)
                if (s->function)
                {
                    from = s->function;
                    break;
                }
            if (from)
                mark_captured(b, from);
        }
        return;
    case N_FUNCTION:
        resolve_function(p, n->function);
        return;
    case N_CLASS:
        resolve_class(p, n->class_info);
        return;
    case N_CALL:
        resolve(p, n->a);
        resolve_list(p, n->b);
        if (n->a->kind == N_SUPER)
        {
            use_callee(p, n->a->function);
            use_new_target(p, n->a->function);
            use_this(p, n->a->function);
        }
        if (n->a->kind == N_IDENT && n->a->value == p->a_eval && !n->a->binding &&
            !(n->flags & FLAG_OPTIONAL))
        {
            n->flags |= FLAG_DIRECT_EVAL;
            eval_reaches(p, n);
        }
        return;
    case N_MEMBER:
        resolve(p, n->a);
        return;
    case N_ARRAY:
    case N_OBJECT:
    case N_SEQUENCE:
    case N_ARRAY_PATTERN:
    case N_OBJECT_PATTERN:
    case N_VAR:
    case N_BLOCK:
    case N_SCRIPT:
        resolve_list(p, n->a);
        return;
    case N_TEMPLATE:
        resolve_list(p, n->b);
        return;
    case N_PROPERTY:
        if (n->a && n->a->kind != N_STRING && n->a->kind != N_NUMBER)
            resolve(p, n->a);
        else if (n->a && (n->a->flags & FLAG_COMPUTED))
            resolve(p, n->a);
        resolve(p, n->b);
        return;
    case N_NEW:
        resolve(p, n->a);
        resolve_list(p, n->b);
        return;
    case N_SWITCH:
        resolve(p, n->a);
        resolve_list(p, n->b);
        return;
    case N_CASE:
        resolve(p, n->a);
        resolve_list(p, n->b);
        return;
    case N_LABEL:
        resolve(p, n->a);
        return;
    default:
        resolve(p, n->a);
        resolve(p, n->b);
        resolve(p, n->c);
        resolve(p, n->d);
        return;
    }
}

/* Compiling */

static void compile_expression(fc_t *fc, node_t *n);
static void compile_statement(fc_t *fc, node_t *n);
static void compile_statements(fc_t *fc, node_t *list);
static void compile_named(fc_t *fc, node_t *n, value_t name);
static uint32_t compile_function(fc_t *parent, function_info_t *f, value_t name);
static void compile_class(fc_t *fc, node_t *n, value_t name);
static void destructure(fc_t *fc, node_t *target, int mode);
static value_t eval_scope(fc_t *fc, node_t *callee);
static void compile_var(fc_t *fc, node_t *n);
static uint32_t temp_new(fc_t *fc);

static scope_t *p_top_block(parser_t *p)
{
    return p->top_block;
}

/* How targets are stored */
enum
{
    STORE_ASSIGN, /* x = v */
    STORE_INIT,   /* let and const: initializes */
    STORE_VAR,    /* var: assigns, through with too */
    STORE_PARAM   /* parameters */
};

static bool is_anonymous_function(node_t *n)
{
    if (n->kind == N_FUNCTION)
        return !(n->function->flags & FUNCTION_METHOD) &&
               (n->function->name == V_UNDEFINED || !str_length(n->function->name)) &&
               !(n->flags & FLAG_DECLARATION);
    if (n->kind == N_CLASS)
        return !n->class_info->name;
    return false;
}

/* Variables */

static bool is_lexical(binding_t *b)
{
    return b->kind == B_LET || b->kind == B_CONST || b->kind == B_CLASS ||
           (b->kind == B_FUNCTION && false);
}

/* Whether a read of the binding at this place needs the check of the dead zone */
static bool needs_check(fc_t *fc, binding_t *b, node_t *at)
{
    if (b->kind == B_SPECIAL && b == fc->info->this_binding)
        return fc->derived;
    bool parameter = b->kind == B_PARAMETER && !(b->scope->function->flags & FUNCTION_SIMPLE);
    if (!is_lexical(b) && !parameter)
        return false;
    if (b->scope->function != fc->info)
        return true;
    if (!at || at->start < b->ready_at)
        return true;
    /* Cases of switch can jump over declarations */
    return b->scope->switch_body;
}

static void load_binding(fc_t *fc, binding_t *b, node_t *at, value_t name)
{
    bool check = needs_check(fc, b, at);
    if (b->scope->function == fc->info)
    {
        binding_slot(fc, b);
        if (check)
            op_ha(fc, OP_GET_LOCAL_CHECK, (uint32_t)b->slot, name);
        else
            op_h(fc, OP_GET_LOCAL, (uint32_t)b->slot);
    }
    else
    {
        uint32_t index = capture(fc, b);
        if (check)
            op_ha(fc, OP_GET_UPVALUE_CHECK, index, name);
        else
            op_h(fc, OP_GET_UPVALUE, index);
    }
}

/* A read without the check of the dead zone, for this before super() */
static void load_binding_raw(fc_t *fc, binding_t *b)
{
    if (b->scope->function == fc->info)
    {
        binding_slot(fc, b);
        op_h(fc, OP_GET_LOCAL, (uint32_t)b->slot);
    }
    else
        op_h(fc, OP_GET_UPVALUE, capture(fc, b));
}

/* Stores the value on the stack, keeping it when keep */
static void store_binding(fc_t *fc, binding_t *b, node_t *at, value_t name, int mode, bool keep)
{
    if (mode != STORE_INIT && mode != STORE_PARAM)
    {
        if (b->kind == B_CONST || b->kind == B_CLASS)
        {
            /* The dead zone comes first */
            if (needs_check(fc, b, at))
            {
                load_binding(fc, b, at, name);
                op(fc, OP_POP);
            }
            op_a(fc, OP_THROW_CONST, name);
            if (!keep)
                op(fc, OP_POP);
            return;
        }
        if (b->kind == B_CALLEE)
        {
            if (fc->strict)
                op_a(fc, OP_THROW_CONST, name);
            if (!keep)
                op(fc, OP_POP);
            return;
        }
    }
    bool check = mode != STORE_INIT && mode != STORE_PARAM && needs_check(fc, b, at);
    if (b->scope->function == fc->info)
    {
        binding_slot(fc, b);
        if (check)
        {
            op_ha(fc, OP_SET_LOCAL_CHECK, (uint32_t)b->slot, name);
            if (!keep)
                op(fc, OP_POP);
        }
        else
            op_h(fc, keep ? OP_SET_LOCAL : OP_PUT_LOCAL, (uint32_t)b->slot);
    }
    else
    {
        uint32_t index = capture(fc, b);
        if (check)
        {
            op_ha(fc, OP_SET_UPVALUE_CHECK, index, name);
            if (!keep)
                op(fc, OP_POP);
        }
        else
            op_h(fc, keep ? OP_SET_UPVALUE : OP_PUT_UPVALUE, index);
    }
}

/* With statements between a reference and its binding: their objects are asked first */
typedef struct
{
    binding_t *withs[16];
    uint32_t count;
} with_chain_t;

static void with_chain(node_t *id, with_chain_t *w)
{
    w->count = 0;
    if (!id->scope)
        return;
    for (scope_t *s = id->scope; s; s = s->parent)
    {
        if (id->binding && s == id->binding->scope)
            break;
        if (s->kind == SCOPE_WITH && w->count < 16)
            w->withs[w->count++] = s->with_binding;
    }
}

/* A with instruction: the atom, then a jump to patch */
static uint32_t with_op(fc_t *fc, int code, value_t name)
{
    op(fc, code);
    u32(fc, constant(fc, name));
    uint32_t at = fc->size;
    u32(fc, 0);
    return at;
}

static void load_name(fc_t *fc, node_t *id, bool for_typeof)
{
    with_chain_t w;
    with_chain(id, &w);
    patch_t *found = 0;
    for (uint32_t i = 0; i < w.count; ++i)
    {
        load_binding(fc, w.withs[i], 0, V_UNDEFINED);
        patch_add(fc, &found, with_op(fc, for_typeof ? OP_WITH_TYPEOF : OP_WITH_GET, id->value));
    }
    if (id->binding)
        load_binding(fc, id->binding, id, id->value);
    else
        op_a(fc, for_typeof ? OP_GET_GLOBAL_TYPEOF : OP_GET_GLOBAL, id->value);
    patch_land(fc, found);
}

/* Stores the value on the stack into a name */
static void store_name(fc_t *fc, node_t *id, int mode, bool keep)
{
    with_chain_t w;
    if (mode == STORE_INIT || mode == STORE_PARAM)
        w.count = 0;
    else
        with_chain(id, &w);
    patch_t *found = 0;
    for (uint32_t i = 0; i < w.count; ++i)
    {
        load_binding(fc, w.withs[i], 0, V_UNDEFINED);
        patch_add(fc, &found, with_op(fc, OP_WITH_SET, id->value));
    }
    bool split = found != 0;
    if (!id->binding && mode == STORE_INIT)
    {
        /* let, const and class of scripts */
        if (keep)
            op(fc, OP_DUP);
        op_a(fc, OP_INIT_LEXICAL, id->value);
    }
    else if (id->binding)
        store_binding(fc, id->binding, id, id->value, mode, keep || split);
    else
    {
        op_a(fc, fc->strict ? OP_SET_GLOBAL_STRICT : OP_SET_GLOBAL, id->value);
        if (!keep && !split)
            op(fc, OP_POP);
    }
    patch_land(fc, found);
    if (split && !keep)
        op(fc, OP_POP);
}

static void load_this(fc_t *fc)
{
    function_info_t *f = non_arrow(fc->info);
    binding_t *b = f ? f->this_binding : 0;
    if (f && f != fc->info && b)
    {
        /* From an arrow: checked in derived constructors */
        bool derived = (f->flags & FUNCTION_DERIVED) != 0;
        uint32_t index = capture(fc, b);
        if (derived)
            op_ha(fc, OP_GET_UPVALUE_CHECK, index, fc->js->names[A_this]);
        else
            op_h(fc, OP_GET_UPVALUE, index);
        return;
    }
    if (f == fc->info && b && b->slot >= 0)
    {
        if (fc->derived)
            op_ha(fc, OP_GET_LOCAL_CHECK, (uint32_t)b->slot, fc->js->names[A_this]);
        else
            op_h(fc, OP_GET_LOCAL, (uint32_t)b->slot);
        return;
    }
    if (f == fc->info && fc->p->eval_this)
    {
        load_binding(fc, fc->p->eval_this, 0, V_UNDEFINED);
        return;
    }
    op(fc, fc->derived ? OP_CHECK_THIS : OP_THIS);
}

/* this without the check, for the return of derived constructors and super() */
static void load_this_raw(fc_t *fc)
{
    function_info_t *f = non_arrow(fc->info);
    binding_t *b = f ? f->this_binding : 0;
    if (b && (f != fc->info || b->slot >= 0))
        load_binding_raw(fc, b);
    else
        op(fc, OP_THIS);
}

static void load_new_target(fc_t *fc)
{
    function_info_t *f = non_arrow(fc->info);
    if (f && f != fc->info && f->new_target_binding)
        load_binding(fc, f->new_target_binding, 0, V_UNDEFINED);
    else
        op(fc, OP_NEW_TARGET);
}

static void load_home(fc_t *fc)
{
    function_info_t *f = non_arrow(fc->info);
    if (f && f != fc->info && f->home_binding)
        load_binding(fc, f->home_binding, 0, V_UNDEFINED);
    else
        op(fc, OP_HOME);
}

static void load_callee(fc_t *fc)
{
    function_info_t *f = non_arrow(fc->info);
    if (f && f != fc->info && f->callee_binding)
        load_binding(fc, f->callee_binding, 0, V_UNDEFINED);
    else
        op(fc, OP_CALLEE);
}

/* Keys of properties */

/* An atom for a key known when compiling, or V_UNDEFINED */
static value_t static_key(fc_t *fc, node_t *key)
{
    if (key->flags & FLAG_COMPUTED)
        return V_UNDEFINED;
    value_t s;
    if (key->kind == N_STRING)
        s = key->value;
    else if (key->kind == N_NUMBER)
        s = str_from_number(fc->js, key->value);
    else if (key->kind == N_BIGINT)
        s = bigint_to_string(fc->js, key->value, 10);
    else
        return V_UNDEFINED;
    if (s == V_EXCEPTION)
        fail(fc, key->start, "Out of memory");
    value_t a = atom_of(fc->js, s);
    if (a == V_EXCEPTION)
        fail(fc, key->start, "Out of memory");
    return a;
}

/* Pushes a key: static keys as strings or ints, computed ones converted */
static void push_key(fc_t *fc, node_t *key)
{
    value_t a = static_key(fc, key);
    if (a != V_UNDEFINED)
    {
        uint32_t index;
        if (str_index(fc->js, a, &index) && index <= 0x7FFFFFFFu)
            push_int(fc, (int32_t)index);
        else
            op_a(fc, OP_CONST, a);
        return;
    }
    compile_expression(fc, key);
    op(fc, OP_TO_PROPERTY_KEY);
}

/* Optional chains */
typedef struct chain
{
    struct chain *outer;
    patch_t *exits;
    int32_t depths[64];
    uint32_t count;
    int32_t base;
} chain_t;

static chain_t *current_chain;

static void chain_exit(fc_t *fc)
{
    chain_t *c = current_chain;
    if (!c || c->count >= 64)
        fail(fc, fc->last_position, "Optional chain too long");
    uint32_t at = jump(fc, OP_JUMP_NULLISH);
    patch_t *pt = arena_alloc(fc->p, sizeof(patch_t));
    pt->at = at;
    pt->next = c->exits;
    c->exits = pt;
    c->depths[c->count++] = fc->depth;
}

static void compile_chain(fc_t *fc, node_t *n, int value_op)
{
    chain_t c;
    memset(&c, 0, sizeof(c));
    c.outer = current_chain;
    c.base = fc->depth;
    current_chain = &c;
    compile_expression(fc, n->a);
    current_chain = c.outer;
    if (!c.exits)
        return;
    patch_t *ends = 0;
    patch_add(fc, &ends, jump(fc, OP_JUMP));
    int32_t after = fc->depth;
    uint32_t i = c.count;
    for (patch_t *pt = c.exits; pt; pt = pt->next)
    {
        --i;
        land(fc, pt->at);
        fc->depth = c.depths[i];
        while (fc->depth > c.base)
            op(fc, OP_POP);
        op(fc, value_op);
        if (pt->next)
            patch_add(fc, &ends, jump(fc, OP_JUMP));
    }
    patch_land(fc, ends);
    fc->depth = after;
}

/* Members */

static bool is_super_member(node_t *n)
{
    return (n->kind == N_MEMBER || n->kind == N_INDEX) && n->a->kind == N_SUPER;
}

static void compile_private_name(fc_t *fc, node_t *name)
{
    binding_t *b = name->binding;
    if (!b)
        fail(fc, name->start, "Undeclared private name");
    load_binding(fc, b, 0, name->value);
}

/* super.x: this home key */
static void super_reference(fc_t *fc, node_t *n)
{
    load_this(fc);
    load_home(fc);
    if (n->kind == N_MEMBER)
        op_a(fc, OP_CONST, n->value);
    else
    {
        compile_expression(fc, n->b);
        op(fc, OP_TO_PROPERTY_KEY);
    }
}

static void compile_object_part(fc_t *fc, node_t *n)
{
    compile_expression(fc, n);
}

static void compile_member(fc_t *fc, node_t *n)
{
    if (is_super_member(n))
    {
        super_reference(fc, n);
        position(fc, n->start);
        op(fc, OP_GET_SUPER);
        return;
    }
    compile_object_part(fc, n->a);
    if (n->flags & FLAG_OPTIONAL)
        chain_exit(fc);
    position(fc, n->start);
    if (n->kind == N_MEMBER)
        op_a(fc, OP_GET_FIELD, n->value);
    else if (n->kind == N_INDEX)
    {
        compile_expression(fc, n->b);
        op(fc, OP_GET_ELEM);
    }
    else
    {
        compile_private_name(fc, n->b);
        op(fc, OP_GET_PRIVATE);
    }
}

/* Arguments: their count, or -1 when they are in an array because of spreads */
static int compile_arguments(fc_t *fc, node_t *args)
{
    bool spread = false;
    int count = 0;
    for (node_t *a = args; a; a = a->next)
    {
        spread = spread || a->kind == N_SPREAD;
        ++count;
    }
    if (!spread)
    {
        for (node_t *a = args; a; a = a->next)
            compile_expression(fc, a);
        return count;
    }
    op(fc, OP_ARRAY);
    for (node_t *a = args; a; a = a->next)
    {
        if (a->kind == N_SPREAD)
        {
            compile_expression(fc, a->a);
            op(fc, OP_APPEND_SPREAD);
        }
        else
        {
            compile_expression(fc, a);
            op(fc, OP_APPEND);
        }
    }
    return -1;
}

static void emit_call(fc_t *fc, int count, node_t *n)
{
    position(fc, n->start);
    if (count < 0)
        op(fc, OP_APPLY);
    else
    {
        op_h(fc, OP_CALL, (uint32_t)count);
        adjust(fc, -(count + 1));
    }
}

static void compile_super_call(fc_t *fc, node_t *n)
{
    load_callee(fc);
    load_new_target(fc);
    int count = compile_arguments(fc, n->b);
    position(fc, n->start);
    if (count < 0)
        op(fc, OP_SUPER_APPLY);
    else
    {
        op_h(fc, OP_SUPER_CALL, (uint32_t)count);
        adjust(fc, -(count + 1));
    }
    /* Binds this, once */
    function_info_t *f = non_arrow(fc->info);
    binding_t *b = f ? f->this_binding : 0;
    if (b && (f != fc->info || b->slot >= 0))
    {
        load_binding_raw(fc, b);
        op(fc, OP_CHECK_UNINIT);
        store_binding(fc, b, 0, V_UNDEFINED, STORE_INIT, true);
        if (f == fc->info)
            op(fc, OP_INIT_THIS);
    }
    else
        op(fc, OP_INIT_THIS);
    /* The fields of the class: constructor this INIT_FIELDS */
    op(fc, OP_DUP);
    load_callee(fc);
    op(fc, OP_SWAP);
    op(fc, OP_INIT_FIELDS);
}

static void compile_call(fc_t *fc, node_t *n)
{
    node_t *callee = n->a;
    if (callee->kind == N_SUPER)
    {
        compile_super_call(fc, n);
        return;
    }
    /* The function and this */
    if (is_super_member(callee))
    {
        super_reference(fc, callee);
        op(fc, OP_GET_SUPER);
        load_this(fc);
    }
    else if (callee->kind == N_MEMBER && !(callee->flags & FLAG_PARENS && 0))
    {
        compile_object_part(fc, callee->a);
        if (callee->flags & FLAG_OPTIONAL)
            chain_exit(fc);
        position(fc, callee->start);
        op_a(fc, OP_GET_FIELD_CALL, callee->value);
    }
    else if (callee->kind == N_INDEX)
    {
        compile_object_part(fc, callee->a);
        if (callee->flags & FLAG_OPTIONAL)
            chain_exit(fc);
        compile_expression(fc, callee->b);
        position(fc, callee->start);
        op(fc, OP_GET_ELEM_CALL);
    }
    else if (callee->kind == N_PRIVATE_MEMBER)
    {
        compile_object_part(fc, callee->a);
        if (callee->flags & FLAG_OPTIONAL)
            chain_exit(fc);
        op(fc, OP_DUP);
        compile_private_name(fc, callee->b);
        op(fc, OP_GET_PRIVATE);
        op(fc, OP_SWAP);
    }
    else if (callee->kind == N_IDENT)
    {
        with_chain_t w;
        with_chain(callee, &w);
        patch_t *found = 0;
        for (uint32_t i = 0; i < w.count; ++i)
        {
            load_binding(fc, w.withs[i], 0, V_UNDEFINED);
            patch_add(fc, &found, with_op(fc, OP_WITH_CALL, callee->value));
        }
        load_name(fc, callee, false);
        op(fc, OP_UNDEFINED);
        patch_land(fc, found);
    }
    else
    {
        compile_expression(fc, callee);
        op(fc, OP_UNDEFINED);
    }
    if (n->flags & FLAG_OPTIONAL)
    {
        /* f?.(): the function is under this */
        op(fc, OP_SWAP);
        chain_exit(fc);
        op(fc, OP_SWAP);
    }
    if (n->flags & FLAG_DIRECT_EVAL)
    {
        int count = compile_arguments(fc, n->b);
        if (count >= 0)
        {
            position(fc, n->start);
            op(fc, OP_CALL_EVAL);
            u16(fc, (uint32_t)count);
            u32(fc, constant(fc, eval_scope(fc, callee)));
            adjust(fc, -(count + 1));
            return;
        }
        emit_call(fc, count, n);
        return;
    }
    emit_call(fc, compile_arguments(fc, n->b), n);
}

static void compile_new(fc_t *fc, node_t *n)
{
    compile_expression(fc, n->a);
    int count = compile_arguments(fc, n->b);
    position(fc, n->start);
    if (count < 0)
        op(fc, OP_NEW_APPLY);
    else
    {
        op_h(fc, OP_NEW, (uint32_t)count);
        adjust(fc, -count);
    }
}

static void compile_tagged(fc_t *fc, node_t *n)
{
    node_t *callee = n->a;
    if (callee->kind == N_MEMBER && !is_super_member(callee))
    {
        compile_expression(fc, callee->a);
        op_a(fc, OP_GET_FIELD_CALL, callee->value);
    }
    else if (callee->kind == N_INDEX && !is_super_member(callee))
    {
        compile_expression(fc, callee->a);
        compile_expression(fc, callee->b);
        op(fc, OP_GET_ELEM_CALL);
    }
    else if (is_super_member(callee))
    {
        super_reference(fc, callee);
        op(fc, OP_GET_SUPER);
        load_this(fc);
    }
    else
    {
        compile_expression(fc, callee);
        op(fc, OP_UNDEFINED);
    }
    /* The strings: a box of cooked and raw strings until the first run makes the array */
    node_t *t = n->b;
    uint32_t parts = 0, count = 1;
    for (node_t *s = t->a; s; s = s->next)
        ++parts;
    value_box_t *box = box_new(fc->js, parts * 2);
    if (!box)
        fail(fc, n->start, "Out of memory");
    uint32_t i = 0;
    for (node_t *s = t->a; s; s = s->next, ++i)
    {
        box->values[i] = s->value;
        box->values[parts + i] = s->value2;
    }
    box->cell.type = CELL_TEMPLATE;
    op(fc, OP_TEMPLATE);
    u32(fc, constant_unique(fc, v_cell(box)));
    for (node_t *e = t->b; e; e = e->next, ++count)
        compile_expression(fc, e);
    position(fc, n->start);
    op_h(fc, OP_CALL, count);
    adjust(fc, -(int)(count + 1));
}

/* Assignments */

static int binary_op(int token)
{
    switch (token)
    {
    case '+':
    case T_ASSIGN_ADD:
        return OP_ADD;
    case '-':
    case T_ASSIGN_SUB:
        return OP_SUB;
    case '*':
    case T_ASSIGN_MUL:
        return OP_MUL;
    case '/':
    case T_ASSIGN_DIV:
        return OP_DIV;
    case '%':
    case T_ASSIGN_MOD:
        return OP_MOD;
    case T_POW:
    case T_ASSIGN_POW:
        return OP_POW;
    case '&':
    case T_ASSIGN_BITAND:
        return OP_AND;
    case '|':
    case T_ASSIGN_BITOR:
        return OP_OR;
    case '^':
    case T_ASSIGN_BITXOR:
        return OP_XOR;
    case T_SHL:
    case T_ASSIGN_SHL:
        return OP_SHL;
    case T_SAR:
    case T_ASSIGN_SAR:
        return OP_SAR;
    case T_SHR:
    case T_ASSIGN_SHR:
        return OP_SHR;
    case T_EQ:
        return OP_EQ;
    case T_NE:
        return OP_NE;
    case T_STRICT_EQ:
        return OP_STRICT_EQ;
    case T_STRICT_NE:
        return OP_STRICT_NE;
    case '<':
        return OP_LT;
    case '>':
        return OP_GT;
    case T_LE:
        return OP_LE;
    case T_GE:
        return OP_GE;
    case 'i':
        return OP_IN;
    case 'o':
        return OP_INSTANCEOF;
    default:
        return OP_NOP;
    }
}

/* The value for a name: anonymous functions and classes get the name */
static void compile_value_for(fc_t *fc, node_t *value, node_t *target)
{
    if (target && target->kind == N_IDENT && is_anonymous_function(value))
        compile_named(fc, value, target->value);
    else
        compile_expression(fc, value);
}

/* Stores the value on top into a target and pops it */
static void store_target(fc_t *fc, node_t *target, int mode)
{
    switch (target->kind)
    {
    case N_IDENT:
        store_name(fc, target, mode, false);
        return;
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
        {
            super_reference(fc, target);
            op(fc, OP_ROT4L);
            op(fc, OP_SET_SUPER);
            op(fc, OP_POP);
            return;
        }
        compile_expression(fc, target->a);
        if (target->kind == N_MEMBER)
        {
            op(fc, OP_SWAP);
            op_a(fc, OP_SET_FIELD, target->value);
        }
        else
        {
            compile_expression(fc, target->b);
            op(fc, OP_ROT3L);
            op(fc, OP_SET_ELEM);
        }
        op(fc, OP_POP);
        return;
    case N_PRIVATE_MEMBER:
        compile_expression(fc, target->a);
        compile_private_name(fc, target->b);
        op(fc, OP_ROT3L);
        op(fc, OP_SET_PRIVATE);
        op(fc, OP_POP);
        return;
    case N_ARRAY_PATTERN:
    case N_OBJECT_PATTERN:
    case N_DEFAULT:
        destructure(fc, target, mode);
        return;
    case N_CALL:
        /* f() = 1 in sloppy code: the call runs, then it throws */
        op(fc, OP_POP);
        compile_expression(fc, target);
        op(fc, OP_POP);
        op(fc, OP_THROW_ERROR);
        byte(fc, ERR_REFERENCE);
        u32(fc, constant(fc, atom(fc, "Invalid left-hand side in assignment")));
        return;
    default:
        fail(fc, target->start, "Invalid assignment target");
    }
}

static uint32_t temp_new(fc_t *fc)
{
    return slot_new(fc);
}

/* Destructuring: the value on top is consumed */
static void destructure(fc_t *fc, node_t *target, int mode)
{
    switch (target->kind)
    {
    case N_DEFAULT:
    {
        op(fc, OP_DUP);
        op(fc, OP_IS_UNDEFINED);
        uint32_t skip = jump(fc, OP_JUMP_FALSE);
        op(fc, OP_POP);
        compile_value_for(fc, target->b, target->a);
        land(fc, skip);
        store_target(fc, target->a, mode);
        return;
    }
    case N_ARRAY_PATTERN:
    {
        position(fc, target->start);
        op(fc, OP_ITERATOR);
        int32_t depth = fc->depth;
        uint32_t start = fc->size;
        for (node_t *e = target->a; e; e = e->next)
        {
            if (e->kind == N_REST)
            {
                op(fc, OP_ITER_REST);
                store_target(fc, e->a, mode);
                continue;
            }
            op(fc, OP_ITER_VALUE);
            if (e->kind == N_HOLE)
                op(fc, OP_POP);
            else
                store_target(fc, e, mode);
        }
        uint32_t end = fc->size;
        op(fc, OP_ITER_CLOSE);
        uint32_t after = jump(fc, OP_JUMP);
        /* Abrupt completions close the iterator */
        uint32_t at = fc->size;
        fc->depth = depth + 1;
        op(fc, OP_ITER_CLOSE_THROW);
        handler(fc, start, end, at, depth);
        land(fc, after);
        fc->depth = depth - 2;
        return;
    }
    case N_OBJECT_PATTERN:
    {
        position(fc, target->start);
        op(fc, OP_REQUIRE_OBJECT);
        /* Keys of a rest pattern are kept in slots */
        uint32_t key_slots[64];
        uint32_t keys = 0;
        bool has_rest = false;
        for (node_t *e = target->a; e; e = e->next)
            has_rest = has_rest || e->kind == N_REST;
        for (node_t *e = target->a; e; e = e->next)
        {
            if (e->kind == N_REST)
            {
                op(fc, OP_OBJECT);
                op(fc, OP_OVER);
                for (uint32_t i = 0; i < keys; ++i)
                    op_h(fc, OP_GET_LOCAL, key_slots[i]);
                op_h(fc, OP_COPY_PROPS, keys);
                adjust(fc, -(int)keys - 1);
                store_target(fc, e->a, mode);
                continue;
            }
            op(fc, OP_DUP);
            value_t a = static_key(fc, e->a);
            node_t *value_target = e->b->kind == N_DEFAULT ? e->b->a : e->b;
            (void)value_target;
            if (a != V_UNDEFINED && !has_rest)
            {
                uint32_t index;
                if (str_index(fc->js, a, &index) && index <= 0x7FFFFFFFu)
                {
                    push_int(fc, (int32_t)index);
                    op(fc, OP_GET_ELEM);
                }
                else
                    op_a(fc, OP_GET_FIELD, a);
            }
            else
            {
                push_key(fc, e->a);
                if (has_rest)
                {
                    if (keys >= 64)
                        fail(fc, e->start, "Too many properties before a rest element");
                    uint32_t s = temp_new(fc);
                    op_h(fc, OP_SET_LOCAL, s);
                    key_slots[keys++] = s;
                }
                op(fc, OP_GET_ELEM);
            }
            store_target(fc, e->b, mode);
        }
        op(fc, OP_POP);
        return;
    }
    default:
        store_target(fc, target, mode);
        return;
    }
}

static void compile_assignment(fc_t *fc, node_t *n)
{
    node_t *target = n->a;
    int kind = n->op;
    if (kind == '=')
    {
        switch (target->kind)
        {
        case N_IDENT:
            compile_value_for(fc, n->b, target);
            position(fc, n->start);
            store_name(fc, target, STORE_ASSIGN, true);
            return;
        case N_ARRAY_PATTERN:
        case N_OBJECT_PATTERN:
            compile_expression(fc, n->b);
            op(fc, OP_DUP);
            destructure(fc, target, STORE_ASSIGN);
            return;
        case N_MEMBER:
        case N_INDEX:
            if (is_super_member(target))
            {
                super_reference(fc, target);
                compile_expression(fc, n->b);
                op(fc, OP_SET_SUPER);
                return;
            }
            compile_expression(fc, target->a);
            if (target->kind == N_MEMBER)
            {
                compile_expression(fc, n->b);
                position(fc, n->start);
                op_a(fc, OP_SET_FIELD, target->value);
            }
            else
            {
                compile_expression(fc, target->b);
                compile_expression(fc, n->b);
                position(fc, n->start);
                op(fc, OP_SET_ELEM);
            }
            return;
        case N_PRIVATE_MEMBER:
            compile_expression(fc, target->a);
            compile_private_name(fc, target->b);
            compile_expression(fc, n->b);
            position(fc, n->start);
            op(fc, OP_SET_PRIVATE);
            return;
        default:
            compile_expression(fc, n->b);
            op(fc, OP_DUP);
            store_target(fc, target, STORE_ASSIGN);
            return;
        }
    }
    bool logical = kind == T_ASSIGN_AND || kind == T_ASSIGN_OR || kind == T_ASSIGN_NULLISH;
    int test = kind == T_ASSIGN_AND  ? OP_JUMP_FALSE_KEEP
               : kind == T_ASSIGN_OR ? OP_JUMP_TRUE_KEEP
                                     : OP_JUMP_NOT_NULLISH_KEEP;
    /* Get the old value, keeping what the store needs */
    int extra; /* values under the old one */
    switch (target->kind)
    {
    case N_IDENT:
        load_name(fc, target, false);
        extra = 0;
        break;
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
        {
            super_reference(fc, target);
            op_b(fc, OP_PICK, 2);
            op_b(fc, OP_PICK, 2);
            op_b(fc, OP_PICK, 2);
            op(fc, OP_GET_SUPER);
            extra = 3;
            break;
        }
        compile_expression(fc, target->a);
        if (target->kind == N_MEMBER)
        {
            op(fc, OP_DUP);
            op_a(fc, OP_GET_FIELD, target->value);
            extra = 1;
        }
        else
        {
            compile_expression(fc, target->b);
            op(fc, OP_TO_PROPERTY_KEY);
            op(fc, OP_DUP2);
            op(fc, OP_GET_ELEM);
            extra = 2;
        }
        break;
    case N_PRIVATE_MEMBER:
        compile_expression(fc, target->a);
        compile_private_name(fc, target->b);
        op(fc, OP_DUP2);
        op(fc, OP_GET_PRIVATE);
        extra = 2;
        break;
    default:
        fail(fc, target->start, "Invalid left-hand side in assignment");
    }
    uint32_t skip = 0;
    int32_t depth_with_old = fc->depth;
    if (logical)
    {
        skip = jump(fc, test);
        compile_value_for(fc, n->b, target);
    }
    else
    {
        compile_expression(fc, n->b);
        position(fc, n->start);
        op(fc, binary_op(kind));
    }
    /* Store */
    switch (target->kind)
    {
    case N_IDENT:
        store_name(fc, target, STORE_ASSIGN, true);
        break;
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
            op(fc, OP_SET_SUPER);
        else if (target->kind == N_MEMBER)
            op_a(fc, OP_SET_FIELD, target->value);
        else
            op(fc, OP_SET_ELEM);
        break;
    default:
        op(fc, OP_SET_PRIVATE);
        break;
    }
    if (logical)
    {
        uint32_t done = jump(fc, OP_JUMP);
        land(fc, skip);
        fc->depth = depth_with_old;
        for (int i = 0; i < extra; ++i)
            op(fc, OP_NIP);
        land(fc, done);
    }
}

static void compile_update(fc_t *fc, node_t *n)
{
    node_t *target = n->a;
    bool prefix = (n->flags & FLAG_PREFIX) != 0;
    int step = n->op == T_INC ? OP_INC : OP_DEC;
    int extra = 0;
    switch (target->kind)
    {
    case N_IDENT:
        load_name(fc, target, false);
        break;
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
        {
            super_reference(fc, target);
            op_b(fc, OP_PICK, 2);
            op_b(fc, OP_PICK, 2);
            op_b(fc, OP_PICK, 2);
            op(fc, OP_GET_SUPER);
            extra = 3;
            break;
        }
        compile_expression(fc, target->a);
        if (target->kind == N_MEMBER)
        {
            op(fc, OP_DUP);
            op_a(fc, OP_GET_FIELD, target->value);
            extra = 1;
        }
        else
        {
            compile_expression(fc, target->b);
            op(fc, OP_TO_PROPERTY_KEY);
            op(fc, OP_DUP2);
            op(fc, OP_GET_ELEM);
            extra = 2;
        }
        break;
    case N_PRIVATE_MEMBER:
        compile_expression(fc, target->a);
        compile_private_name(fc, target->b);
        op(fc, OP_DUP2);
        op(fc, OP_GET_PRIVATE);
        extra = 2;
        break;
    default:
        /* f()++ in sloppy code */
        compile_expression(fc, target);
        op(fc, OP_POP);
        op(fc, OP_THROW_ERROR);
        byte(fc, ERR_REFERENCE);
        u32(fc, constant(fc, atom(fc, "Invalid left-hand side expression in postfix operation")));
        op(fc, OP_UNDEFINED);
        return;
    }
    position(fc, n->start);
    op(fc, OP_TO_NUMERIC);
    uint32_t old_slot = 0;
    if (!prefix)
    {
        /* The old value is the result: keep it in a slot */
        old_slot = temp_new(fc);
        op_h(fc, OP_SET_LOCAL, old_slot);
    }
    op(fc, step);
    switch (target->kind)
    {
    case N_IDENT:
        store_name(fc, target, STORE_ASSIGN, true);
        break;
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
            op(fc, OP_SET_SUPER);
        else if (target->kind == N_MEMBER)
            op_a(fc, OP_SET_FIELD, target->value);
        else
            op(fc, OP_SET_ELEM);
        break;
    default:
        op(fc, OP_SET_PRIVATE);
        break;
    }
    (void)extra;
    if (!prefix)
    {
        op(fc, OP_POP);
        op_h(fc, OP_GET_LOCAL, old_slot);
    }
}

/* Unary operators */

static void compile_delete(fc_t *fc, node_t *n)
{
    node_t *target = n->a;
    while (target->kind == N_CHAIN && (target->flags & FLAG_PARENS) == 0 && 0)
        target = target->a;
    if (target->kind == N_CHAIN)
    {
        /* delete a?.b: true when the chain stops */
        chain_t c;
        memset(&c, 0, sizeof(c));
        c.outer = current_chain;
        c.base = fc->depth;
        current_chain = &c;
        node_t *inner = target->a;
        if (inner->kind == N_MEMBER || inner->kind == N_INDEX)
        {
            compile_expression(fc, inner->a);
            if (inner->flags & FLAG_OPTIONAL)
                chain_exit(fc);
            if (inner->kind == N_MEMBER)
                op_a(fc, OP_CONST, inner->value);
            else
                compile_expression(fc, inner->b);
            position(fc, n->start);
            op(fc, OP_DELETE);
        }
        else
        {
            compile_expression(fc, inner);
            op(fc, OP_POP);
            op(fc, OP_TRUE);
        }
        current_chain = c.outer;
        if (c.exits)
        {
            uint32_t done = jump(fc, OP_JUMP);
            int32_t after = fc->depth;
            uint32_t i = c.count;
            patch_t *ends = 0;
            for (patch_t *pt = c.exits; pt; pt = pt->next)
            {
                --i;
                land(fc, pt->at);
                fc->depth = c.depths[i];
                while (fc->depth > c.base)
                    op(fc, OP_POP);
                op(fc, OP_TRUE);
                patch_add(fc, &ends, jump(fc, OP_JUMP));
            }
            land(fc, done);
            patch_land(fc, ends);
            fc->depth = after;
        }
        return;
    }
    switch (target->kind)
    {
    case N_MEMBER:
    case N_INDEX:
        if (is_super_member(target))
        {
            /* delete super.x throws a ReferenceError, after evaluating the key */
            if (target->kind == N_INDEX)
            {
                compile_expression(fc, target->b);
                op(fc, OP_POP);
            }
            op(fc, OP_THROW_ERROR);
            byte(fc, ERR_REFERENCE);
            u32(fc, constant(fc, atom(fc, "Unsupported reference to 'super'")));
            op(fc, OP_UNDEFINED);
            return;
        }
        compile_expression(fc, target->a);
        if (target->kind == N_MEMBER)
            op_a(fc, OP_CONST, target->value);
        else
            compile_expression(fc, target->b);
        position(fc, n->start);
        op(fc, OP_DELETE);
        return;
    case N_IDENT:
    {
        with_chain_t w;
        with_chain(target, &w);
        patch_t *found = 0;
        for (uint32_t i = 0; i < w.count; ++i)
        {
            load_binding(fc, w.withs[i], 0, V_UNDEFINED);
            patch_add(fc, &found, with_op(fc, OP_WITH_DELETE, target->value));
        }
        if (target->binding)
            op(fc, OP_FALSE);
        else
            op_a(fc, OP_DELETE_GLOBAL, target->value);
        patch_land(fc, found);
        return;
    }
    default:
        compile_expression(fc, target);
        op(fc, OP_POP);
        op(fc, OP_TRUE);
        return;
    }
}

static void compile_unary(fc_t *fc, node_t *n)
{
    switch (n->op)
    {
    case 1000 + K_DELETE:
        compile_delete(fc, n);
        return;
    case 1000 + K_TYPEOF:
        if (n->a->kind == N_IDENT)
            load_name(fc, n->a, true);
        else
            compile_expression(fc, n->a);
        op(fc, OP_TYPEOF);
        return;
    case 1000 + K_VOID:
        compile_expression(fc, n->a);
        op(fc, OP_POP);
        op(fc, OP_UNDEFINED);
        return;
    case '!':
        compile_expression(fc, n->a);
        op(fc, OP_NOT);
        return;
    case '~':
        compile_expression(fc, n->a);
        op(fc, OP_BITNOT);
        return;
    case '+':
        compile_expression(fc, n->a);
        op(fc, OP_PLUS);
        return;
    case '-':
        if (n->a->kind == N_NUMBER)
        {
            value_t v = n->a->value;
            num_t x = num_negate(num_of(v));
            push_value(fc, v_number(x));
            return;
        }
        compile_expression(fc, n->a);
        op(fc, OP_NEG);
        return;
    default:
        fail(fc, n->start, "Unknown operator");
    }
}

/* Literals */

static void compile_object(fc_t *fc, node_t *n)
{
    op(fc, OP_OBJECT);
    for (node_t *e = n->a; e; e = e->next)
    {
        switch (e->op)
        {
        case PROP_SPREAD:
            compile_expression(fc, e->a);
            op_h(fc, OP_COPY_PROPS, 0);
            adjust(fc, -1);
            break;
        case PROP_PROTO:
            compile_expression(fc, e->b);
            op(fc, OP_SET_PROTO);
            break;
        case PROP_METHOD:
        case PROP_GET:
        case PROP_SET:
        {
            push_key(fc, e->a);
            value_t name = static_key(fc, e->a);
            uint32_t index = compile_function(fc, e->b->function,
                                              name == V_UNDEFINED ? fc->js->names[A_empty] : name);
            op(fc, OP_CLOSURE);
            u32(fc, index);
            int kind = e->op == PROP_GET ? METHOD_GET : e->op == PROP_SET ? METHOD_SET : 0;
            op_b(fc, OP_DEFINE_METHOD, (uint32_t)(kind | METHOD_ENUMERABLE));
            break;
        }
        case PROP_SHORTHAND:
            if (e->b->kind == N_DEFAULT)
                fail(fc, e->start, "Invalid shorthand property initializer");
            /* fall through */
        default:
        {
            value_t a = static_key(fc, e->a);
            uint32_t index;
            if (a != V_UNDEFINED && !str_index(fc->js, a, &index))
            {
                if (is_anonymous_function(e->b))
                    compile_named(fc, e->b, a);
                else
                    compile_expression(fc, e->b);
                op_a(fc, OP_DEFINE_FIELD, a);
            }
            else
            {
                push_key(fc, e->a);
                if (is_anonymous_function(e->b) && a == V_UNDEFINED)
                {
                    compile_expression(fc, e->b);
                    op_b(fc, OP_SET_NAME_KEY, 0);
                }
                else if (is_anonymous_function(e->b))
                    compile_named(fc, e->b, a);
                else
                    compile_expression(fc, e->b);
                op(fc, OP_DEFINE_ELEM);
            }
            break;
        }
        }
    }
}

static void compile_array(fc_t *fc, node_t *n)
{
    op(fc, OP_ARRAY);
    for (node_t *e = n->a; e; e = e->next)
    {
        if (e->kind == N_HOLE)
            op(fc, OP_APPEND_HOLE);
        else if (e->kind == N_SPREAD)
        {
            compile_expression(fc, e->a);
            op(fc, OP_APPEND_SPREAD);
        }
        else
        {
            compile_expression(fc, e);
            op(fc, OP_APPEND);
        }
    }
}

static void compile_template(fc_t *fc, node_t *n)
{
    node_t *part = n->a;
    op_a(fc, OP_CONST, part->value);
    for (node_t *e = n->b; e; e = e->next)
    {
        compile_expression(fc, e);
        op(fc, OP_TO_STRING);
        op(fc, OP_ADD);
        part = part->next;
        if (part && str_length(part->value))
        {
            op_a(fc, OP_CONST, part->value);
            op(fc, OP_ADD);
        }
    }
}

/* Generators */

static void emit_return_value(fc_t *fc);

static void compile_yield(fc_t *fc, node_t *n)
{
    if (n->flags & FLAG_DELEGATE)
    {
        compile_expression(fc, n->a);
        position(fc, n->start);
        op(fc, fc->async ? OP_ASYNC_ITERATOR : OP_ITERATOR);
        op(fc, OP_UNDEFINED);
        push_int(fc, RESUME_NEXT);
        /* The first jump goes on when the delegation is done; a return of the inner
           iterator falls through to the return */
        op(fc, OP_YIELD_STAR);
        uint32_t done = fc->size;
        u32(fc, 0);
        u32(fc, 0);
        uint32_t end = fc->size;
        int32_t depth = fc->depth;
        if (fc->async)
            op(fc, OP_AWAIT);
        emit_return_value(fc);
        fc->depth = depth;
        put32(fc, done, fc->size - end);
        return;
    }
    if (n->a)
        compile_expression(fc, n->a);
    else
        op(fc, OP_UNDEFINED);
    if (fc->async)
        op(fc, OP_AWAIT);
    position(fc, n->start);
    op(fc, OP_YIELD);
    uint32_t returning = jump(fc, OP_RESUME);
    uint32_t past = jump(fc, OP_JUMP);
    land(fc, returning);
    if (fc->async)
        op(fc, OP_AWAIT);
    emit_return_value(fc);
    adjust(fc, 1);
    land(fc, past);
}

/* Expressions */

static void compile_named(fc_t *fc, node_t *n, value_t name)
{
    if (n->kind == N_FUNCTION)
    {
        uint32_t index = compile_function(fc, n->function, name);
        op(fc, OP_CLOSURE);
        u32(fc, index);
        return;
    }
    if (n->kind == N_CLASS)
    {
        compile_class(fc, n, name);
        return;
    }
    compile_expression(fc, n);
}

static void compile_expression(fc_t *fc, node_t *n)
{
    if (js_stack_low(fc->js))
        fail(fc, n->start, "Maximum call stack size exceeded");
    switch (n->kind)
    {
    case N_NUMBER:
        push_value(fc, n->value);
        return;
    case N_STRING:
        op_a(fc, OP_CONST, n->value);
        return;
    case N_BIGINT:
        op_a(fc, OP_CONST, n->value);
        return;
    case N_TEMPLATE:
        compile_template(fc, n);
        return;
    case N_TAGGED:
        compile_tagged(fc, n);
        return;
    case N_REGEXP:
        op(fc, OP_REGEXP);
        u32(fc, constant(fc, n->value));
        u32(fc, constant(fc, n->value2));
        return;
    case N_IDENT:
        load_name(fc, n, false);
        return;
    case N_THIS:
        load_this(fc);
        return;
    case N_NULL:
        op(fc, OP_NULL);
        return;
    case N_TRUE:
        op(fc, OP_TRUE);
        return;
    case N_FALSE:
        op(fc, OP_FALSE);
        return;
    case N_ARRAY:
        compile_array(fc, n);
        return;
    case N_OBJECT:
        compile_object(fc, n);
        return;
    case N_FUNCTION:
    {
        uint32_t index = compile_function(fc, n->function, n->function->name);
        op(fc, OP_CLOSURE);
        u32(fc, index);
        return;
    }
    case N_CLASS:
        compile_class(fc, n,
                      n->class_info->name ? n->class_info->name->value : fc->js->names[A_empty]);
        return;
    case N_MEMBER:
    case N_INDEX:
    case N_PRIVATE_MEMBER:
        compile_member(fc, n);
        return;
    case N_CALL:
        compile_call(fc, n);
        return;
    case N_NEW:
        compile_new(fc, n);
        return;
    case N_CHAIN:
        compile_chain(fc, n, OP_UNDEFINED);
        return;
    case N_UNARY:
        compile_unary(fc, n);
        return;
    case N_UPDATE:
        compile_update(fc, n);
        return;
    case N_BINARY:
        compile_expression(fc, n->a);
        compile_expression(fc, n->b);
        position(fc, n->start);
        op(fc, binary_op(n->op));
        return;
    case N_PRIVATE_IN:
        compile_private_name(fc, n->a);
        compile_expression(fc, n->b);
        op(fc, OP_HAS_PRIVATE);
        return;
    case N_LOGICAL:
    {
        compile_expression(fc, n->a);
        int test = n->op == T_AND  ? OP_JUMP_FALSE_KEEP
                   : n->op == T_OR ? OP_JUMP_TRUE_KEEP
                                   : OP_JUMP_NOT_NULLISH_KEEP;
        uint32_t skip = jump(fc, test);
        compile_expression(fc, n->b);
        land(fc, skip);
        return;
    }
    case N_CONDITIONAL:
    {
        compile_expression(fc, n->a);
        uint32_t other = jump(fc, OP_JUMP_FALSE);
        compile_expression(fc, n->b);
        uint32_t done = jump(fc, OP_JUMP);
        land(fc, other);
        adjust(fc, -1);
        compile_expression(fc, n->c);
        land(fc, done);
        return;
    }
    case N_ASSIGN:
        compile_assignment(fc, n);
        return;
    case N_SEQUENCE:
        for (node_t *e = n->a; e; e = e->next)
        {
            compile_expression(fc, e);
            if (e->next)
                op(fc, OP_POP);
        }
        return;
    case N_YIELD:
        compile_yield(fc, n);
        return;
    case N_AWAIT:
        compile_expression(fc, n->a);
        position(fc, n->start);
        op(fc, OP_AWAIT);
        return;
    case N_NEW_TARGET:
        load_new_target(fc);
        return;
    case N_IMPORT_META:
        if (fc->p->meta_binding)
            load_binding(fc, fc->p->meta_binding, 0, fc->p->meta_binding->name);
        else
            op(fc, OP_IMPORT_META);
        return;
    case N_IMPORT_CALL:
        /* The loader gets the import.meta of a module, or undefined from scripts */
        compile_expression(fc, n->a);
        if (n->b)
            compile_expression(fc, n->b);
        else
            op(fc, OP_UNDEFINED);
        if (fc->p->meta_binding)
            load_binding(fc, fc->p->meta_binding, 0, fc->p->meta_binding->name);
        else
            op(fc, OP_UNDEFINED);
        op(fc, OP_IMPORT_CALL);
        return;
    case N_SUPER:
        fail(fc, n->start, "'super' keyword unexpected here");
    case N_SPREAD:
    case N_HOLE:
    default:
        fail(fc, n->start, "Unexpected expression");
    }
}

/* Scopes */

/* Gives the bindings of a scope their slots; lexical ones start uninitialised and functions
   are created at once */
static void enter_scope(fc_t *fc, scope_t *s)
{
    if (global_scope(s))
        return;
    for (binding_t *b = s->bindings; b; b = b->next)
    {
        if (b->kind == B_PARAMETER && b->slot >= 0)
            continue;
        binding_slot(fc, b);
        if (is_lexical(b))
        {
            op(fc, OP_UNINIT);
            op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
        }
    }
    for (binding_t *b = s->bindings; b; b = b->next)
        if ((b->kind == B_FUNCTION || (b->declaration && b->kind == B_LET)) && b->declaration &&
            b->declaration->kind == N_FUNCTION)
        {
            node_t *d = b->declaration;
            uint32_t index = compile_function(fc, d->function, d->function->name);
            op(fc, OP_CLOSURE);
            u32(fc, index);
            op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
        }
}

static uint32_t first_slot(scope_t *s)
{
    uint32_t first = 0xFFFFFFFFu;
    for (binding_t *b = s->bindings; b; b = b->next)
        if (b->slot >= 0 && (uint32_t)b->slot < first)
            first = (uint32_t)b->slot;
    return first;
}

static void control_push(fc_t *fc, control_t *c, int kind)
{
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->outer = fc->control;
    fc->control = c;
}

static void control_pop(fc_t *fc, control_t *c)
{
    fc->control = c->outer;
}

/* A block scope with captured bindings is closed when it is left */
static bool scope_closes(scope_t *s)
{
    return s && s->has_captured && first_slot(s) != 0xFFFFFFFFu;
}

static void leave_scope(fc_t *fc, scope_t *s)
{
    if (scope_closes(s))
        op_h(fc, OP_CLOSE, first_slot(s));
}

/* Jumps out of controls: break, continue and return */
static uint32_t route(control_t *f, int what, control_t *target)
{
    for (uint32_t i = 0; i < f->route_count; ++i)
        if (f->routes[i].what == what && f->routes[i].target == target)
            return i;
    if (f->route_count >= ROUTE_LIMIT)
        return 0xFFFFFFFFu;
    f->routes[f->route_count] = (route_t){what, target};
    return f->route_count++;
}

static void final_return(fc_t *fc)
{
    if (fc->derived)
    {
        load_this_raw(fc);
        op(fc, OP_CHECK_RETURN);
    }
    op(fc, OP_RETURN);
}

static void jump_out(fc_t *fc, control_t *target, int what)
{
    int32_t depth = fc->depth;
    for (control_t *c = fc->control; c != target; c = c->outer)
    {
        if (!c)
            break;
        switch (c->kind)
        {
        case C_SCOPE:
            if (what != J_RETURN)
                op_h(fc, OP_CLOSE, (uint32_t)c->close_from);
            break;
        case C_ITERATOR:
            op(fc, OP_ITER_CLOSE);
            break;
        case C_ASYNC_ITERATOR:
            op(fc, OP_ITER_CALL_RETURN);
            op(fc, OP_AWAIT);
            op(fc, OP_POP);
            break;
        case C_FOR_IN:
            op(fc, OP_POP);
            break;
        case C_FINALLY_BODY:
            op(fc, OP_POP);
            op(fc, OP_POP);
            break;
        case C_FINALLY:
        {
            uint32_t n = route(c, what, target);
            if (n == 0xFFFFFFFFu)
                fail(fc, fc->last_position, "Too many jumps out of try");
            if (what == J_RETURN)
                op_h(fc, OP_GET_LOCAL, (uint32_t)fc->return_slot);
            else
                op(fc, OP_UNDEFINED);
            push_int(fc, (int32_t)(n + 2));
            patch_add(fc, &c->entries, jump(fc, OP_JUMP));
            fc->depth = depth;
            return;
        }
        default:
            break;
        }
    }
    if (what == J_RETURN)
    {
        op_h(fc, OP_GET_LOCAL, (uint32_t)fc->return_slot);
        final_return(fc);
    }
    else if (target)
        patch_add(fc, what == J_BREAK ? &target->breaks : &target->continues, jump(fc, OP_JUMP));
    fc->depth = depth;
}

static bool return_needs_unwinding(fc_t *fc)
{
    for (control_t *c = fc->control; c; c = c->outer)
        if (c->kind == C_ITERATOR || c->kind == C_ASYNC_ITERATOR || c->kind == C_FINALLY)
            return true;
    return false;
}

/* Returns the value on top of the stack */
static void emit_return_value(fc_t *fc)
{
    if (!return_needs_unwinding(fc))
    {
        final_return(fc);
        return;
    }
    if (fc->return_slot < 0)
        fc->return_slot = (int32_t)slot_new(fc);
    op_h(fc, OP_PUT_LOCAL, (uint32_t)fc->return_slot);
    jump_out(fc, 0, J_RETURN);
}

static control_t *find_target(fc_t *fc, value_t label, bool is_continue, uint32_t at)
{
    for (control_t *c = fc->control; c; c = c->outer)
    {
        if (label != V_UNDEFINED)
        {
            for (uint32_t i = 0; i < c->label_count; ++i)
                if (c->labels[i] == label)
                {
                    if (is_continue && c->kind != C_LOOP)
                        fail(fc, at, "Illegal continue statement");
                    return c;
                }
            continue;
        }
        if (c->kind == C_LOOP || (!is_continue && c->kind == C_SWITCH))
            return c;
    }
    fail(fc, at, is_continue ? "Illegal continue statement" : "Illegal break statement");
}

/* Statements */

static void compile_var(fc_t *fc, node_t *n)
{
    int mode = n->op == K_VAR ? STORE_VAR : STORE_INIT;
    for (node_t *d = n->a; d; d = d->next)
    {
        position(fc, d->start);
        if (!d->b)
        {
            if (n->op == K_VAR)
                continue;
            /* let x; is undefined from here on */
            op(fc, OP_UNDEFINED);
        }
        else
            compile_value_for(fc, d->b, d->a);
        if (d->a->kind == N_IDENT)
            store_name(fc, d->a, mode, false);
        else
            destructure(fc, d->a, mode);
    }
}

static void compile_block(fc_t *fc, node_t *n)
{
    enter_scope(fc, n->scope);
    control_t c;
    bool closes = scope_closes(n->scope);
    if (closes)
    {
        control_push(fc, &c, C_SCOPE);
        c.close_from = (int32_t)first_slot(n->scope);
    }
    compile_statements(fc, n->a);
    if (closes)
        control_pop(fc, &c);
    leave_scope(fc, n->scope);
}

/* The labels of a loop, from the labelled statements around it */
static value_t pending_labels[LABEL_LIMIT];
static uint32_t pending_label_count;

static void take_labels(control_t *c)
{
    for (uint32_t i = 0; i < pending_label_count; ++i)
        c->labels[i] = pending_labels[i];
    c->label_count = pending_label_count;
    pending_label_count = 0;
}

static void loop_back(fc_t *fc, uint32_t top)
{
    jump_to(fc, OP_JUMP, top);
}

static void compile_while(fc_t *fc, node_t *n)
{
    control_t loop;
    control_push(fc, &loop, C_LOOP);
    take_labels(&loop);
    uint32_t top = fc->size;
    position(fc, n->a->start);
    compile_expression(fc, n->a);
    uint32_t exit = jump(fc, OP_JUMP_FALSE);
    compile_statement(fc, n->b);
    patch_land(fc, loop.continues);
    loop_back(fc, top);
    land(fc, exit);
    patch_land(fc, loop.breaks);
    control_pop(fc, &loop);
}

static void compile_do(fc_t *fc, node_t *n)
{
    control_t loop;
    control_push(fc, &loop, C_LOOP);
    take_labels(&loop);
    uint32_t top = fc->size;
    compile_statement(fc, n->a);
    patch_land(fc, loop.continues);
    position(fc, n->b->start);
    compile_expression(fc, n->b);
    jump_to(fc, OP_JUMP_TRUE, top);
    patch_land(fc, loop.breaks);
    control_pop(fc, &loop);
}

static void compile_for(fc_t *fc, node_t *n)
{
    scope_t *head = n->scope;
    enter_scope(fc, head);
    bool closes = scope_closes(head);
    uint32_t from = closes ? first_slot(head) : 0;
    control_t scope_control;
    if (closes)
    {
        control_push(fc, &scope_control, C_SCOPE);
        scope_control.close_from = (int32_t)from;
    }
    if (n->a)
    {
        if (n->a->kind == N_VAR)
            compile_var(fc, n->a);
        else
        {
            compile_expression(fc, n->a);
            op(fc, OP_POP);
        }
    }
    /* Each iteration gets its own copies of let bindings: closing the upvalues leaves the
       ones of the iteration that ends with its closures */
    if (closes)
        op_h(fc, OP_CLOSE, from);
    control_t loop;
    control_push(fc, &loop, C_LOOP);
    take_labels(&loop);
    uint32_t top = fc->size;
    uint32_t exit = 0;
    bool has_test = n->b != 0;
    if (has_test)
    {
        position(fc, n->b->start);
        compile_expression(fc, n->b);
        exit = jump(fc, OP_JUMP_FALSE);
    }
    compile_statement(fc, n->d);
    patch_land(fc, loop.continues);
    if (closes)
        op_h(fc, OP_CLOSE, from);
    if (n->c)
    {
        position(fc, n->c->start);
        compile_expression(fc, n->c);
        op(fc, OP_POP);
    }
    loop_back(fc, top);
    if (has_test)
        land(fc, exit);
    patch_land(fc, loop.breaks);
    control_pop(fc, &loop);
    if (closes)
        control_pop(fc, &scope_control);
    leave_scope(fc, head);
}

/* The left side of for-in and for-of gets the value on top */
static void for_target(fc_t *fc, node_t *left)
{
    if (left->kind == N_VAR)
    {
        node_t *d = left->a;
        int mode = left->op == K_VAR ? STORE_VAR : STORE_INIT;
        if (d->a->kind == N_IDENT)
            store_name(fc, d->a, mode, false);
        else
            destructure(fc, d->a, mode);
        return;
    }
    store_target(fc, left, STORE_ASSIGN);
}

static void uninit_scope(fc_t *fc, scope_t *s)
{
    for (binding_t *b = s->bindings; b; b = b->next)
        if (is_lexical(b) && b->slot >= 0)
        {
            op(fc, OP_UNINIT);
            op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
        }
}

static void compile_for_in(fc_t *fc, node_t *n)
{
    scope_t *head = n->scope;
    /* The bindings are in their dead zone while the object is computed */
    enter_scope(fc, head);
    bool closes = scope_closes(head);
    uint32_t from = closes ? first_slot(head) : 0;
    node_t *left = n->a;
    /* for (var x = 1 in o) of sloppy code */
    if (left->kind == N_VAR && left->a->b)
    {
        compile_value_for(fc, left->a->b, left->a->a);
        store_name(fc, left->a->a, STORE_VAR, false);
    }
    position(fc, n->b->start);
    compile_expression(fc, n->b);
    int kind = n->op;
    control_t record, loop;
    if (kind == K_IN)
    {
        op(fc, OP_FOR_IN);
        control_push(fc, &record, C_FOR_IN);
    }
    else
    {
        op(fc, kind == 'a' ? OP_ASYNC_ITERATOR : OP_ITERATOR);
        control_push(fc, &record, kind == 'a' ? C_ASYNC_ITERATOR : C_ITERATOR);
    }
    int32_t depth = fc->depth;
    control_push(fc, &loop, C_LOOP);
    take_labels(&loop);
    uint32_t top = fc->size;
    uint32_t exit;
    if (kind == K_IN)
        exit = jump(fc, OP_FOR_IN_NEXT);
    else if (kind == 'o')
        exit = jump(fc, OP_ITER_STEP);
    else
    {
        op(fc, OP_ITER_CALL_NEXT);
        op(fc, OP_AWAIT);
        exit = jump(fc, OP_ITER_RESULT);
    }
    uint32_t body_start = fc->size;
    uninit_scope(fc, head);
    control_t scope_control;
    if (closes)
    {
        control_push(fc, &scope_control, C_SCOPE);
        scope_control.close_from = (int32_t)from;
    }
    position(fc, left->start);
    for_target(fc, left);
    compile_statement(fc, n->d);
    if (closes)
        control_pop(fc, &scope_control);
    uint32_t body_end = fc->size;
    patch_land(fc, loop.continues);
    if (closes)
        op_h(fc, OP_CLOSE, from);
    loop_back(fc, top);
    if (kind != K_IN)
    {
        /* Errors in the body close the iterator */
        uint32_t at = fc->size;
        fc->depth = depth + 1;
        op(fc, OP_ITER_CLOSE_THROW);
        handler(fc, body_start, body_end, at, depth);
    }
    /* Done: the iterator or enumerator is left */
    land(fc, exit);
    fc->depth = depth;
    if (kind == K_IN)
        op(fc, OP_POP);
    else
    {
        op(fc, OP_POP);
        op(fc, OP_POP);
    }
    if (loop.breaks)
    {
        /* break closes the iterator */
        uint32_t past = jump(fc, OP_JUMP);
        patch_land(fc, loop.breaks);
        fc->depth = depth;
        if (kind == K_IN)
            op(fc, OP_POP);
        else if (kind == 'o')
            op(fc, OP_ITER_CLOSE);
        else
        {
            op(fc, OP_ITER_CALL_RETURN);
            op(fc, OP_AWAIT);
            op(fc, OP_POP);
        }
        land(fc, past);
    }
    control_pop(fc, &loop);
    control_pop(fc, &record);
    leave_scope(fc, head);
}

static void compile_switch(fc_t *fc, node_t *n)
{
    position(fc, n->a->start);
    compile_expression(fc, n->a);
    uint32_t value = temp_new(fc);
    op_h(fc, OP_PUT_LOCAL, value);
    enter_scope(fc, n->scope);
    bool closes = scope_closes(n->scope);
    control_t scope_control, sw;
    if (closes)
    {
        control_push(fc, &scope_control, C_SCOPE);
        scope_control.close_from = (int32_t)first_slot(n->scope);
    }
    control_push(fc, &sw, C_SWITCH);
    take_labels(&sw);
    uint32_t count = 0;
    for (node_t *c = n->b; c; c = c->next)
        ++count;
    uint32_t *entries = arena_alloc(fc->p, (count + 1) * 4u);
    uint32_t i = 0;
    node_t *default_case = 0;
    uint32_t default_index = 0;
    for (node_t *c = n->b; c; c = c->next, ++i)
    {
        if (!c->a)
        {
            default_case = c;
            default_index = i;
            continue;
        }
        op_h(fc, OP_GET_LOCAL, value);
        compile_expression(fc, c->a);
        op(fc, OP_STRICT_EQ);
        entries[i] = jump(fc, OP_JUMP_TRUE);
    }
    uint32_t otherwise = jump(fc, OP_JUMP);
    i = 0;
    for (node_t *c = n->b; c; c = c->next, ++i)
    {
        if (c == default_case)
            land(fc, otherwise);
        else
            land(fc, entries[i]);
        compile_statements(fc, c->b);
    }
    (void)default_index;
    if (!default_case)
        land(fc, otherwise);
    patch_land(fc, sw.breaks);
    control_pop(fc, &sw);
    if (closes)
        control_pop(fc, &scope_control);
    leave_scope(fc, n->scope);
}

static void compile_try(fc_t *fc, node_t *n)
{
    int32_t depth = fc->depth;
    control_t finally;
    bool has_finally = n->d != 0;
    if (has_finally)
        control_push(fc, &finally, C_FINALLY);
    uint32_t start = fc->size;
    compile_block(fc, n->a);
    uint32_t end = fc->size;
    uint32_t catch_end = end;
    if (n->c)
    {
        uint32_t past = jump(fc, OP_JUMP);
        uint32_t at = fc->size;
        fc->depth = depth + 1;
        scope_t *s = n->scope;
        enter_scope(fc, s);
        bool closes = scope_closes(s);
        control_t scope_control;
        if (closes)
        {
            control_push(fc, &scope_control, C_SCOPE);
            scope_control.close_from = (int32_t)first_slot(s);
        }
        if (n->b)
        {
            if (n->b->kind == N_IDENT)
                store_name(fc, n->b, STORE_INIT, false);
            else
                destructure(fc, n->b, STORE_INIT);
        }
        else
            op(fc, OP_POP);
        compile_block(fc, n->c);
        if (closes)
            control_pop(fc, &scope_control);
        leave_scope(fc, s);
        handler(fc, start, end, at, depth);
        catch_end = fc->size;
        land(fc, past);
    }
    if (!has_finally)
        return;
    control_pop(fc, &finally);
    /* Normal completion */
    op(fc, OP_UNDEFINED);
    push_int(fc, 0);
    uint32_t body = jump(fc, OP_JUMP);
    /* Exceptions */
    uint32_t at = fc->size;
    fc->depth = depth + 1;
    push_int(fc, 1);
    handler(fc, start, catch_end, at, depth);
    land(fc, body);
    patch_land(fc, finally.entries);
    fc->depth = depth + 2;
    control_t finally_body;
    control_push(fc, &finally_body, C_FINALLY_BODY);
    compile_block(fc, n->d);
    control_pop(fc, &finally_body);
    op(fc, OP_FINALLY);
    u16(fc, finally.route_count);
    uint32_t table = fc->size;
    for (uint32_t i = 0; i < finally.route_count; ++i)
        u32(fc, 0);
    uint32_t past = jump(fc, OP_JUMP);
    uint32_t table_end = table + 4 * finally.route_count;
    for (uint32_t i = 0; i < finally.route_count; ++i)
    {
        /* Each jump out goes on from here, with the value of the route */
        put32(fc, table + 4 * i, fc->size - table_end);
        fc->depth = depth + 1;
        route_t *r = &finally.routes[i];
        if (r->what == J_RETURN)
        {
            op_h(fc, OP_PUT_LOCAL, (uint32_t)fc->return_slot);
            jump_out(fc, 0, J_RETURN);
        }
        else
        {
            op(fc, OP_POP);
            jump_out(fc, r->target, r->what);
        }
    }
    land(fc, past);
    fc->depth = depth;
}

static void compile_label(fc_t *fc, node_t *n)
{
    value_t labels[LABEL_LIMIT];
    uint32_t count = 0;
    while (n->kind == N_LABEL)
    {
        if (count < LABEL_LIMIT)
            labels[count++] = n->value;
        n = n->a;
    }
    int k = n->kind;
    if (k == N_FOR || k == N_FOR_IN || k == N_WHILE || k == N_DO)
    {
        for (uint32_t i = 0; i < count; ++i)
            pending_labels[i] = labels[i];
        pending_label_count = count;
        compile_statement(fc, n);
        return;
    }
    control_t c;
    control_push(fc, &c, C_LABEL);
    for (uint32_t i = 0; i < count; ++i)
        c.labels[i] = labels[i];
    c.label_count = count;
    compile_statement(fc, n);
    patch_land(fc, c.breaks);
    control_pop(fc, &c);
}

/* Annex B: a function declaration in a block also sets the var of the same name */
static void annex_b_store(fc_t *fc, node_t *n)
{
    node_t *id = n->a;
    binding_t *inner = 0;
    for (binding_t *b = n->scope ? n->scope->bindings : 0; b; b = b->next)
        if (b->name == id->value)
            inner = b;
    if (!inner || !inner->annex_b)
        return;
    load_binding(fc, inner, 0, id->value);
    function_info_t *f = fc->info;
    binding_t *outer = 0;
    for (binding_t *b = f->body_scope->bindings; b; b = b->next)
        if (b->name == id->value && b != inner)
            outer = b;
    if (outer && !global_scope(outer->scope))
        store_binding(fc, outer, 0, id->value, STORE_INIT, false);
    else
    {
        op_a(fc, OP_SET_GLOBAL, id->value);
        op(fc, OP_POP);
    }
}

static void compile_statement(fc_t *fc, node_t *n)
{
    if (js_stack_low(fc->js))
        fail(fc, n->start, "Maximum call stack size exceeded");
    if (n->kind != N_BLOCK && n->kind != N_LABEL)
        position(fc, n->start);
    switch (n->kind)
    {
    case N_EXPRESSION:
        compile_expression(fc, n->a);
        if (fc->completion_slot >= 0)
            op_h(fc, OP_PUT_LOCAL, (uint32_t)fc->completion_slot);
        else
            op(fc, OP_POP);
        return;
    case N_VAR:
        compile_var(fc, n);
        return;
    case N_FUNCTION:
        if (n->scope)
            annex_b_store(fc, n);
        return;
    case N_CLASS:
        compile_class(fc, n,
                      n->class_info->name ? n->class_info->name->value : fc->js->names[A_empty]);
        if (n->class_info->name)
        {
            /* The declaration outside the class */
            node_t id = *n->class_info->name;
            id.scope = n->class_info->scope->parent;
            id.function = fc->info;
            id.binding = resolve_name(fc->p, &id, id.value, id.scope, fc->info);
            store_name(fc, &id, STORE_INIT, false);
        }
        else
            op(fc, OP_POP);
        return;
    case N_BLOCK:
        compile_block(fc, n);
        return;
    case N_EXPORT_DEFAULT:
        if (is_anonymous_function(n->a))
            compile_named(fc, n->a, fc->js->names[A_default]);
        else
            compile_expression(fc, n->a);
        store_binding(fc, n->binding, n, n->value, STORE_INIT, false);
        return;
    case N_EMPTY:
    case N_DEBUGGER:
        if (n->kind == N_DEBUGGER)
            op(fc, OP_DEBUGGER);
        return;
    case N_IF:
    {
        compile_expression(fc, n->a);
        uint32_t other = jump(fc, OP_JUMP_FALSE);
        compile_statement(fc, n->b);
        if (n->c)
        {
            uint32_t done = jump(fc, OP_JUMP);
            land(fc, other);
            compile_statement(fc, n->c);
            land(fc, done);
        }
        else
            land(fc, other);
        return;
    }
    case N_FOR:
        compile_for(fc, n);
        return;
    case N_FOR_IN:
        compile_for_in(fc, n);
        return;
    case N_WHILE:
        compile_while(fc, n);
        return;
    case N_DO:
        compile_do(fc, n);
        return;
    case N_CONTINUE:
    case N_BREAK:
    {
        bool is_continue = n->kind == N_CONTINUE;
        control_t *target = find_target(fc, n->value, is_continue, n->start);
        jump_out(fc, target, is_continue ? J_CONTINUE : J_BREAK);
        return;
    }
    case N_RETURN:
        if (n->a)
            compile_expression(fc, n->a);
        else
            op(fc, OP_UNDEFINED);
        if (fc->async && fc->generator)
            op(fc, OP_AWAIT);
        emit_return_value(fc);
        return;
    case N_WITH:
    {
        compile_expression(fc, n->a);
        op(fc, OP_REQUIRE_OBJECT);
        binding_t *b = n->scope->with_binding;
        binding_slot(fc, b);
        op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
        bool closes = n->scope->has_captured;
        compile_statement(fc, n->b);
        if (closes)
            op_h(fc, OP_CLOSE, (uint32_t)b->slot);
        return;
    }
    case N_SWITCH:
        compile_switch(fc, n);
        return;
    case N_LABEL:
        compile_label(fc, n);
        return;
    case N_THROW:
        compile_expression(fc, n->a);
        position(fc, n->start);
        op(fc, OP_THROW);
        return;
    case N_TRY:
        compile_try(fc, n);
        return;
    default:
        fail(fc, n->start, "Unexpected statement");
    }
}

static void compile_statements(fc_t *fc, node_t *list)
{
    for (; list; list = list->next)
        compile_statement(fc, list);
}

/* Code objects */

static void free_compiler(fc_t *fc)
{
    heap_free(fc->bytes);
    heap_free(fc->constants);
    heap_free(fc->constant_hash);
    heap_free(fc->captures);
    heap_free(fc->captured);
    heap_free(fc->handlers);
    heap_free(fc->lines);
    fc->bytes = 0;
    fc->constants = 0;
    fc->constant_hash = 0;
    fc->captures = 0;
    fc->captured = 0;
    fc->handlers = 0;
    fc->lines = 0;
}

static void *copy_block(fc_t *fc, const void *data, uint32_t size)
{
    if (!size)
        return 0;
    void *b = gc_block(fc->js, size);
    if (!b)
        fail(fc, 0, "Out of memory");
    memcpy(b, data, size);
    return b;
}

static value_t source_cell; /* of the compile running */

static code_t *finish(fc_t *fc, value_t name)
{
    js_t *js = fc->js;
    code_t *code = gc_alloc(js, CELL_CODE, sizeof(code_t));
    if (!code)
        fail(fc, 0, "Out of memory");
    function_info_t *f = fc->info;
    uint32_t flags = 0;
    if (fc->strict)
        flags |= CODE_STRICT;
    if (f->flags & FUNCTION_ARROW)
        flags |= CODE_ARROW;
    if (f->flags & FUNCTION_GENERATOR)
        flags |= CODE_GENERATOR;
    if (f->flags & FUNCTION_ASYNC)
        flags |= CODE_ASYNC;
    if (f->flags & (FUNCTION_METHOD | FUNCTION_FIELDS | FUNCTION_STATIC_INIT))
        flags |= CODE_METHOD;
    if (f->flags & FUNCTION_CONSTRUCTOR)
        flags |= CODE_CONSTRUCTOR;
    if (f->flags & FUNCTION_DERIVED)
        flags |= CODE_DERIVED;
    if (f->flags & FUNCTION_SIMPLE)
        flags |= CODE_SIMPLE_PARAMS;
    if (f->flags & FUNCTION_GETTER)
        flags |= CODE_GETTER;
    if (f->flags & FUNCTION_SETTER)
        flags |= CODE_SETTER;
    if (f->flags & FUNCTION_FIELDS)
        flags |= CODE_FIELDS;
    if (f->flags & (FUNCTION_SCRIPT | FUNCTION_EVAL_CODE))
        flags |= CODE_SCRIPT;
    code->flags = flags;
    code->bytes = copy_block(fc, fc->bytes, fc->size);
    code->size = fc->size;
    code->constants = copy_block(fc, fc->constants, fc->constant_count * (uint32_t)sizeof(value_t));
    code->constant_count = fc->constant_count;
    code->captures = copy_block(fc, fc->captures, fc->capture_count * (uint32_t)sizeof(capture_t));
    code->capture_count = (uint16_t)fc->capture_count;
    code->handlers = copy_block(fc, fc->handlers, fc->handler_count * (uint32_t)sizeof(handler_t));
    code->handler_count = fc->handler_count;
    /* Offsets become lines and columns: pc, line, column */
    code->lines = gc_block(js, fc->line_count * 12u);
    if (fc->line_count && !code->lines)
        fail(fc, 0, "Out of memory");
    for (uint32_t i = 0; i < fc->line_count; ++i)
    {
        uint32_t column;
        code->lines[3 * i] = fc->lines[2 * i];
        code->lines[3 * i + 1] = lex_line(fc->p, fc->lines[2 * i + 1], &column);
        code->lines[3 * i + 2] = column;
    }
    code->line_count = fc->line_count;
    code->param_count = (uint16_t)f->param_count;
    code->formal_count = (uint16_t)fc->formal_count;
    code->local_count = (uint16_t)(fc->slot_count - fc->formal_count);
    code->stack_size = (uint16_t)(fc->max_depth + 4);
    code->name = name == V_UNDEFINED ? js->names[A_empty] : name;
    code->source = source_cell;
    code->source_name = fc->p->source_name;
    code->source_start = f->start;
    code->source_end = f->end;
    code->line = lex_line(fc->p, f->start, &code->column);
    return code;
}

void code_finalize(js_t *js, code_t *c)
{
    gc_block_free(js, c->bytes, c->size);
    gc_block_free(js, c->constants, c->constant_count * (uint32_t)sizeof(value_t));
    gc_block_free(js, c->captures, c->capture_count * (uint32_t)sizeof(capture_t));
    gc_block_free(js, c->handlers, c->handler_count * (uint32_t)sizeof(handler_t));
    gc_block_free(js, c->lines, c->line_count * 12u);
    c->bytes = 0;
    c->constants = 0;
    c->captures = 0;
    c->handlers = 0;
    c->lines = 0;
    c->constant_count = c->capture_count = 0;
    c->handler_count = c->line_count = 0;
}

static void fc_init(fc_t *fc, fc_t *parent, parser_t *p, function_info_t *f)
{
    memset(fc, 0, sizeof(*fc));
    fc->parent = parent;
    fc->p = p;
    fc->js = p->js;
    fc->info = f;
    fc->strict = (f->flags & FUNCTION_STRICT) != 0;
    fc->derived = (f->flags & FUNCTION_DERIVED) != 0;
    fc->generator = (f->flags & FUNCTION_GENERATOR) != 0;
    fc->async = (f->flags & FUNCTION_ASYNC) != 0;
    fc->return_slot = -1;
    fc->completion_slot = -1;
    fc->last_position = f->start;
    p->active = fc;
}

static void init_special(fc_t *fc, binding_t *b, int source)
{
    if (!b)
        return;
    binding_slot(fc, b);
    if (source == OP_THIS && fc->derived)
        op(fc, OP_UNINIT);
    else
        op(fc, source);
    op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
}

static void compile_fields_body(fc_t *fc, class_info_t *ci, node_t *only);

/* Compiles a function into a constant of its parent: the index of that constant */
static uint32_t compile_function(fc_t *parent, function_info_t *f, value_t name)
{
    fc_t fc;
    chain_t *saved_chain = current_chain;
    uint32_t saved_labels = pending_label_count;
    current_chain = 0;
    pending_label_count = 0;
    /* What compiling it allocates goes to the function's chain, freed with its tree after */
    parser_t *p = parent->p;
    function_info_t *saved_function = p->function;
    p->function = f;
    fc_init(&fc, parent, parent->p, f);
    bool simple = (f->flags & FUNCTION_SIMPLE) != 0;
    if (simple)
    {
        uint32_t i = 0;
        for (node_t *e = f->params; e; e = e->next, ++i)
        {
            binding_t *b = find_in(f->scope, e->value);
            if (b)
                b->slot = (int32_t)i;
        }
        fc.formal_count = i;
        fc.slot_count = i;
    }
    /* The name of a function expression, this and friends */
    if (f->self_binding)
    {
        binding_slot(&fc, f->self_binding);
        op(&fc, OP_CALLEE);
        op_h(&fc, OP_PUT_LOCAL, (uint32_t)f->self_binding->slot);
    }
    init_special(&fc, f->this_binding, OP_THIS);
    init_special(&fc, f->new_target_binding, OP_NEW_TARGET);
    init_special(&fc, f->home_binding, OP_HOME);
    init_special(&fc, f->callee_binding, OP_CALLEE);
    if (f->arguments_binding)
    {
        binding_slot(&fc, f->arguments_binding);
        op_b(&fc, OP_ARGUMENTS, !fc.strict && simple);
        op_h(&fc, OP_PUT_LOCAL, (uint32_t)f->arguments_binding->slot);
    }
    if (f->flags & FUNCTION_DEFAULT_CONSTRUCTOR)
    {
        if (fc.derived)
        {
            op(&fc, OP_CALLEE);
            op(&fc, OP_NEW_TARGET);
            op_h(&fc, OP_REST, 0);
            op(&fc, OP_SUPER_APPLY);
            op(&fc, OP_INIT_THIS);
            op(&fc, OP_CALLEE);
            op(&fc, OP_SWAP);
            op(&fc, OP_INIT_FIELDS);
            op(&fc, OP_THIS);
            op(&fc, OP_RETURN);
        }
        else
        {
            op(&fc, OP_CALLEE);
            op(&fc, OP_THIS);
            op(&fc, OP_INIT_FIELDS);
            op(&fc, OP_RETURN_UNDEFINED);
        }
    }
    else if (f->flags & FUNCTION_FIELDS)
    {
        compile_fields_body(&fc, f->class_info, 0);
        op(&fc, OP_RETURN_UNDEFINED);
    }
    else if ((f->flags & FUNCTION_STATIC_INIT) && f->node->a)
    {
        /* One static field */
        compile_fields_body(&fc, f->class_info, f->node->a);
        op(&fc, OP_RETURN_UNDEFINED);
    }
    else
    {
        /* Parameters: non-simple ones are lexical and come from the arguments */
        for (binding_t *b = f->scope->bindings; b; b = b->next)
            if (b->kind == B_PARAMETER && !simple)
            {
                binding_slot(&fc, b);
                op(&fc, OP_UNINIT);
                op_h(&fc, OP_PUT_LOCAL, (uint32_t)b->slot);
            }
        enter_scope(&fc, f->scope);
        if (!simple)
        {
            uint32_t i = 0;
            for (node_t *e = f->params; e; e = e->next, ++i)
            {
                position(&fc, e->start);
                if (e->kind == N_REST)
                {
                    op_h(&fc, OP_REST, i);
                    store_target(&fc, e->a, STORE_PARAM);
                }
                else
                {
                    op_h(&fc, OP_ARG, i);
                    store_target(&fc, e, STORE_PARAM);
                }
            }
        }
        if (f->body_scope != f->scope)
        {
            enter_scope(&fc, f->body_scope);
            /* var x of a parameter x starts with its value */
            for (binding_t *b = f->body_scope->bindings; b; b = b->next)
                if (b->kind == B_VAR || b->kind == B_FUNCTION)
                {
                    binding_t *param = find_in(f->scope, b->name);
                    if (param && b->kind == B_VAR)
                    {
                        load_binding(&fc, param, 0, b->name);
                        op_h(&fc, OP_PUT_LOCAL, (uint32_t)b->slot);
                    }
                }
        }
        if ((f->flags & FUNCTION_CONSTRUCTOR) && !fc.derived)
        {
            op(&fc, OP_CALLEE);
            op(&fc, OP_THIS);
            op(&fc, OP_INIT_FIELDS);
        }
        if (fc.generator)
            op(&fc, OP_INITIAL_YIELD);
        if (f->flags & FUNCTION_EXPRESSION)
        {
            compile_expression(&fc, f->body);
            op(&fc, OP_RETURN);
        }
        else
        {
            compile_statements(&fc, f->body);
            if (fc.derived)
            {
                op(&fc, OP_UNDEFINED);
                final_return(&fc);
            }
            else
                op(&fc, OP_RETURN_UNDEFINED);
        }
    }
    code_t *code = finish(&fc, name);
    free_compiler(&fc);
    parent->p->active = parent;
    current_chain = saved_chain;
    pending_label_count = saved_labels;
    p->function = saved_function;
    arena_chain_free(p, f);
    return constant(parent, v_cell(code));
}

/* Classes */

static function_info_t *new_class_function(fc_t *fc, class_info_t *ci, uint32_t flags,
                                           uint32_t start)
{
    parser_t *p = fc->p;
    function_info_t *f = arena_alloc(p, sizeof(function_info_t));
    f->parent = fc->info;
    f->flags = flags | FUNCTION_METHOD | FUNCTION_STRICT | FUNCTION_SIMPLE;
    f->start = start;
    f->end = start;
    f->name = fc->js->names[A_empty];
    f->class_info = ci;
    scope_t *s = arena_alloc(p, sizeof(scope_t));
    s->parent = ci->scope;
    s->function = f;
    s->kind = SCOPE_FUNCTION;
    f->scope = s;
    f->body_scope = s;
    node_t *n = node_new(p, N_FUNCTION, start);
    n->function = f;
    f->node = n;
    return f;
}

static int private_kind(node_t *e)
{
    return e->op == PROP_GET ? 2 : e->op == PROP_SET ? 3 : e->op == PROP_FIELD ? 0 : 1;
}

/* Fields onto this: all instance ones, or the one static field */
static void compile_fields_body(fc_t *fc, class_info_t *ci, node_t *only)
{
    if (!only)
        for (node_t *e = ci->elements; e; e = e->next)
            if ((e->flags & FLAG_PRIVATE) && !(e->flags & FLAG_STATIC) && e->op != PROP_FIELD)
            {
                op(fc, OP_THIS);
                compile_private_name(fc, e->a);
                load_binding(fc, e->binding, 0, V_UNDEFINED);
                op_b(fc, OP_DEFINE_PRIVATE, (uint32_t)private_kind(e));
                op(fc, OP_POP);
            }
    for (node_t *e = only ? only : ci->elements; e; e = only ? 0 : e->next)
    {
        if (e->op != PROP_FIELD || ((e->flags & FLAG_STATIC) != 0) != (only != 0))
            continue;
        position(fc, e->start);
        op(fc, OP_THIS);
        value_t name = V_UNDEFINED;
        if (e->flags & FLAG_PRIVATE)
        {
            compile_private_name(fc, e->a);
            name = e->a->value;
        }
        else if (e->flags & FLAG_COMPUTED)
            load_binding(fc, e->binding, 0, V_UNDEFINED);
        else
        {
            name = static_key(fc, e->a);
            push_key(fc, e->a);
        }
        if (!e->c)
            op(fc, OP_UNDEFINED);
        else if (is_anonymous_function(e->c))
        {
            if (name != V_UNDEFINED)
                compile_named(fc, e->c, name);
            else
            {
                compile_expression(fc, e->c);
                op_b(fc, OP_SET_NAME_KEY, 0);
            }
        }
        else
            compile_expression(fc, e->c);
        if (e->flags & FLAG_PRIVATE)
            op_b(fc, OP_DEFINE_PRIVATE, 0);
        else
            op(fc, OP_DEFINE_ELEM);
        op(fc, OP_POP);
    }
}

static value_t prefixed(fc_t *fc, const char *prefix, value_t name)
{
    value_t p = str_ascii(fc->js, prefix);
    value_t s = p == V_EXCEPTION ? p : str_concat(fc->js, p, name);
    s = s == V_EXCEPTION ? s : atom_of(fc->js, s);
    if (s == V_EXCEPTION)
        fail(fc, 0, "Out of memory");
    return s;
}

static void compile_class(fc_t *fc, node_t *n, value_t name)
{
    class_info_t *ci = n->class_info;
    parser_t *p = fc->p;
    position(fc, n->start);
    /* Hidden bindings for private methods of instances, read by the field initializer */
    for (node_t *e = ci->elements; e; e = e->next)
        if ((e->flags & FLAG_PRIVATE) && !(e->flags & FLAG_STATIC) && e->op != PROP_FIELD &&
            !e->binding)
            e->binding = binding_add(p, ci->scope, V_UNDEFINED, B_SPECIAL);
    if (ci->has_private_methods && !ci->fields)
        ci->fields = new_class_function(fc, ci, FUNCTION_FIELDS, n->start);
    enter_scope(fc, ci->scope);
    for (binding_t *b = ci->scope->bindings; b; b = b->next)
        if (b->kind == B_PRIVATE)
        {
            op_a(fc, OP_PRIVATE_NAME, b->name);
            op_h(fc, OP_PUT_LOCAL, (uint32_t)b->slot);
        }
    if (ci->heritage)
        compile_expression(fc, ci->heritage);
    else
        op(fc, OP_UNDEFINED);
    function_info_t *constructor;
    if (ci->constructor)
        constructor = ci->constructor->function;
    else
    {
        constructor = new_class_function(fc, ci,
                                         FUNCTION_CONSTRUCTOR | FUNCTION_DEFAULT_CONSTRUCTOR |
                                             (ci->heritage ? FUNCTION_DERIVED : 0),
                                         n->start);
        constructor->start = n->start;
        constructor->end = n->end;
    }
    constructor->class_info = ci;
    uint32_t index = compile_function(fc, constructor, name);
    op(fc, OP_CLOSURE);
    u32(fc, index);
    position(fc, n->start);
    op_b(fc, OP_CLASS, ci->heritage != 0);
    /* [prototype constructor] */
    for (node_t *e = ci->elements; e; e = e->next)
    {
        bool is_static = (e->flags & FLAG_STATIC) != 0;
        if (e->op == PROP_FIELD)
        {
            if (e->flags & FLAG_COMPUTED)
            {
                push_key(fc, e->a);
                store_binding(fc, e->binding, 0, V_UNDEFINED, STORE_INIT, false);
            }
            continue;
        }
        if (e->op == PROP_STATIC_BLOCK)
            continue;
        int kind = e->op == PROP_GET ? METHOD_GET : e->op == PROP_SET ? METHOD_SET : 0;
        if (e->flags & FLAG_PRIVATE)
        {
            value_t method_name = e->a->value;
            if (kind == METHOD_GET)
                method_name = prefixed(fc, "get ", method_name);
            else if (kind == METHOD_SET)
                method_name = prefixed(fc, "set ", method_name);
            uint32_t m = compile_function(fc, e->b->function, method_name);
            if (is_static)
            {
                op(fc, OP_DUP);
                compile_private_name(fc, e->a);
                op_b(fc, OP_PICK, 1);
                op(fc, OP_CLOSURE);
                u32(fc, m);
                op(fc, OP_SET_HOME);
                op(fc, OP_NIP);
                op_b(fc, OP_DEFINE_PRIVATE, (uint32_t)private_kind(e));
                op(fc, OP_POP);
            }
            else
            {
                op(fc, OP_OVER);
                op(fc, OP_CLOSURE);
                u32(fc, m);
                op(fc, OP_SET_HOME);
                op(fc, OP_NIP);
                store_binding(fc, e->binding, 0, V_UNDEFINED, STORE_INIT, false);
            }
            continue;
        }
        op(fc, is_static ? OP_DUP : OP_OVER);
        push_key(fc, e->a);
        value_t key = static_key(fc, e->a);
        uint32_t m =
            compile_function(fc, e->b->function, key == V_UNDEFINED ? fc->js->names[A_empty] : key);
        op(fc, OP_CLOSURE);
        u32(fc, m);
        op_b(fc, OP_DEFINE_METHOD, (uint32_t)kind);
        op(fc, OP_POP);
    }
    if (ci->fields)
    {
        op(fc, OP_OVER);
        uint32_t f = compile_function(fc, ci->fields, fc->js->names[A_empty]);
        op(fc, OP_CLOSURE);
        u32(fc, f);
        op(fc, OP_SET_HOME);
        op(fc, OP_NIP);
        op(fc, OP_SET_FIELDS);
    }
    if (ci->name_binding)
    {
        op(fc, OP_DUP);
        store_binding(fc, ci->name_binding, 0, ci->name_binding->name, STORE_INIT, false);
    }
    /* Static fields and blocks, in order, with the class as this */
    for (node_t *e = ci->elements; e; e = e->next)
    {
        if (!(e->flags & FLAG_STATIC) || (e->op != PROP_FIELD && e->op != PROP_STATIC_BLOCK))
            continue;
        function_info_t *f = e->b->function;
        if (e->op == PROP_FIELD)
            f->node->a = e;
        op(fc, OP_DUP);
        op(fc, OP_DUP);
        uint32_t s = compile_function(fc, f, fc->js->names[A_empty]);
        op(fc, OP_CLOSURE);
        u32(fc, s);
        op(fc, OP_SET_HOME);
        op(fc, OP_NIP);
        op(fc, OP_SWAP);
        position(fc, e->start);
        op_h(fc, OP_CALL, 0);
        adjust(fc, -1);
        op(fc, OP_POP);
    }
    op(fc, OP_NIP);
    leave_scope(fc, ci->scope);
}

/* Direct eval: the names it can see and where they are */
static value_t eval_scope(fc_t *fc, node_t *callee)
{
    uint32_t count = 0;
    for (scope_t *s = callee->scope; s && !global_scope(s); s = s->parent)
        for (binding_t *b = s->bindings; b; b = b->next)
            ++count;
    value_box_t *box = box_new(fc->js, count * 2 + 3);
    if (!box)
        fail(fc, callee->start, "Out of memory");
    uint32_t n = 0;
    for (scope_t *s = callee->scope; s && !global_scope(s); s = s->parent)
        for (binding_t *b = s->bindings; b; b = b->next)
        {
            if (b->name == V_UNDEFINED || b->kind == B_PRIVATE || b->kind == B_SPECIAL)
                continue;
            bool seen = false;
            for (uint32_t i = 0; i < n && !seen; ++i)
                seen = box->values[2 * i] == b->name;
            if (seen)
                continue;
            uint32_t where;
            if (b->scope->function == fc->info)
            {
                binding_slot(fc, b);
                where = (1u << 16) | (uint32_t)b->slot;
            }
            else
                where = (2u << 16) | capture(fc, b);
            if (b->kind == B_CONST || b->kind == B_CLASS)
                where |= 1u << 20;
            else if (b->kind == B_LET)
                where |= 2u << 20;
            else if (b->kind == B_CALLEE)
                where |= 3u << 20;
            box->values[2 * n] = b->name;
            box->values[2 * n + 1] = v_int((int32_t)where);
            ++n;
        }
    /* Arrows have no this of their own: eval code in them sees the one around */
    function_info_t *f = non_arrow(callee->function);
    if (f && f != fc->info && f->this_binding)
    {
        box->values[2 * n] = fc->js->names[A_this];
        box->values[2 * n + 1] = v_int((int32_t)((2u << 16) | capture(fc, f->this_binding)));
        ++n;
    }
    box->values[2 * n] = V_NONE;
    box->count = 2 * n + 1;
    return v_cell(box);
}

/* Scripts */

static void compile_script(fc_t *fc, node_t *program)
{
    function_info_t *f = program->function;
    scope_t *top = f->scope;
    js_t *js = fc->js;
    fc->completion_slot = (int32_t)slot_new(fc);
    op(fc, OP_UNDEFINED);
    op_h(fc, OP_PUT_LOCAL, (uint32_t)fc->completion_slot);
    /* this of arrows and eval code inside */
    if (f->this_binding && fc->p->eval_this)
    {
        binding_slot(fc, f->this_binding);
        load_binding(fc, fc->p->eval_this, 0, V_UNDEFINED);
        op_h(fc, OP_PUT_LOCAL, (uint32_t)f->this_binding->slot);
    }
    else
        init_special(fc, f->this_binding, OP_THIS);
    if (global_scope(top))
    {
        /* The checks of declarations against the global ones */
        uint32_t count = 0;
        for (binding_t *b = top->bindings; b; b = b->next)
            ++count;
        value_box_t *box = box_new(js, count + 1);
        if (!box)
            fail(fc, 0, "Out of memory");
        uint32_t n = 0;
        for (binding_t *b = top->bindings; b; b = b->next)
            if (is_lexical(b))
                box->values[1 + n++] = b->name;
        box->values[0] = v_int((int32_t)n);
        for (binding_t *b = top->bindings; b; b = b->next)
            if (!is_lexical(b) && b->name != V_UNDEFINED)
                box->values[1 + n++] = b->name;
        box->count = n + 1;
        if (n)
            op_a(fc, OP_CHECK_GLOBALS, v_cell(box));
        for (binding_t *b = top->bindings; b; b = b->next)
        {
            if (is_lexical(b))
                op(fc, OP_DEFINE_LEXICAL), u32(fc, constant(fc, b->name)),
                    byte(fc, b->kind != B_LET);
            else if (b->kind == B_VAR || (b->kind == B_FUNCTION && !b->declaration))
                op_a(fc, OP_DEFINE_VAR, b->name);
        }
        for (binding_t *b = top->bindings; b; b = b->next)
            if (b->kind == B_FUNCTION && b->declaration)
            {
                node_t *d = b->declaration;
                uint32_t index = compile_function(fc, d->function, d->function->name);
                op(fc, OP_CLOSURE);
                u32(fc, index);
                op_a(fc, OP_DEFINE_FUNCTION, b->name);
            }
    }
    else
        enter_scope(fc, top);
    if (p_top_block(fc->p))
        enter_scope(fc, p_top_block(fc->p));
    compile_statements(fc, program->a);
    op_h(fc, OP_GET_LOCAL, (uint32_t)fc->completion_slot);
    op(fc, OP_RETURN);
}

/* Modules. Their bindings at the top are cells that importers share: upvalues of the function
   of the module, which the linker makes. Called with true, the function only sets up its
   function declarations; with false, it runs the module. */
static void module_cells(parser_t *p, function_info_t *f)
{
    function_info_t *cells = arena_alloc(p, sizeof(function_info_t));
    cells->flags = FUNCTION_SIMPLE;
    cells->name = p->js->names[A_empty];
    scope_t *s = arena_alloc(p, sizeof(scope_t));
    s->function = cells;
    s->kind = SCOPE_FUNCTION;
    cells->scope = cells->body_scope = s;
    int32_t n = 0;
    for (binding_t *b = f->scope->bindings; b; b = b->next)
    {
        b->scope = s;
        b->outer = 2;
        b->slot = n++;
        b->ready_at = 0;
    }
}

static void compile_module(fc_t *fc, node_t *program)
{
    function_info_t *f = program->function;
    init_special(fc, f->this_binding, OP_THIS);
    op_h(fc, OP_ARG, 0);
    uint32_t run = jump(fc, OP_JUMP_FALSE);
    for (binding_t *b = f->scope->bindings; b; b = b->next)
        if (b->kind == B_FUNCTION && b->declaration && b->outer)
        {
            node_t *d = b->declaration;
            uint32_t index = compile_function(fc, d->function, d->function->name);
            op(fc, OP_CLOSURE);
            u32(fc, index);
            store_binding(fc, b, 0, b->name, STORE_INIT, false);
        }
    op(fc, OP_RETURN_UNDEFINED);
    land(fc, run);
    compile_statements(fc, program->a);
    op(fc, OP_RETURN_UNDEFINED);
}

/* What the linker needs: a box of
   code, cell count, request count, entry count, the cell of import.meta,
   for each cell 1 when it starts in its dead zone,
   for each request its specifier and type,
   for each entry its kind, request, export name, import name and local cell (-1 for none) */
static value_t module_description(parser_t *p, function_info_t *f, code_t *code)
{
    uint32_t cells = 0;
    for (binding_t *b = f->scope->bindings; b; b = b->next)
        if (b->outer)
            ++cells;
    uint32_t count = 5 + cells + 2 * p->request_count + 5 * p->entry_count;
    value_box_t *box = box_new(p->js, count);
    if (!box)
        return V_EXCEPTION;
    value_t *v = box->values;
    v[0] = v_cell(code);
    v[1] = v_int((int32_t)cells);
    v[2] = v_int((int32_t)p->request_count);
    v[3] = v_int((int32_t)p->entry_count);
    v[4] = v_int(p->meta_binding->slot);
    for (binding_t *b = f->scope->bindings; b; b = b->next)
        if (b->outer)
            v[5 + b->slot] = v_int(is_lexical(b) ? 1 : 0);
    uint32_t at = 5 + cells;
    for (module_request_t *r = p->requests; r; r = r->next)
    {
        v[at++] = r->specifier;
        v[at++] = r->type;
    }
    for (module_entry_t *e = p->entries; e; e = e->next)
    {
        v[at++] = v_int(e->kind);
        v[at++] = v_int(e->request);
        v[at++] = e->export_name;
        v[at++] = e->import_name;
        v[at++] = v_int(e->local ? e->local->slot : -1);
    }
    box->count = count;
    return v_cell(box);
}

/* The scope of the caller of eval, from the box CALL_EVAL keeps */
static scope_t *eval_outer(parser_t *p, value_t box_value)
{
    value_box_t *box = pointer_of(box_value);
    function_info_t *f = arena_alloc(p, sizeof(function_info_t));
    f->flags = FUNCTION_SIMPLE;
    f->name = p->js->names[A_empty];
    scope_t *s = arena_alloc(p, sizeof(scope_t));
    s->function = f;
    s->kind = SCOPE_FUNCTION;
    f->scope = s;
    f->body_scope = s;
    for (uint32_t i = 0; i + 1 < box->count; i += 2)
    {
        uint32_t where = (uint32_t)int_of(box->values[i + 1]);
        uint32_t kind = (where >> 20) & 3;
        bool is_this = box->values[i] == p->js->names[A_this];
        binding_t *b = binding_add(p, s, is_this ? V_UNDEFINED : box->values[i],
                                   is_this     ? B_SPECIAL
                                   : kind == 1 ? B_CONST
                                   : kind == 2 ? B_LET
                                   : kind == 3 ? B_CALLEE
                                               : B_VAR);
        if (is_this)
            p->eval_this = b;
        b->slot = (int32_t)(where & 0xFFFF);
        b->outer = (uint8_t)((where >> 16) & 15);
        b->ready_at = 0;
    }
    return s;
}

static void free_active(parser_t *p)
{
    for (fc_t *fc = p->active; fc; fc = fc->parent)
        free_compiler(fc);
    p->active = 0;
}

static value_t compile_source(js_t *js, const compile_t *c);

/* Compiling ends by itself, however big the source: its time is not counted against the time
   limit of the script */
value_t compile(js_t *js, const compile_t *c)
{
    uint32_t start = js->host.clock_ms ? js->host.clock_ms(js->host.data) : 0;
    value_t code = compile_source(js, c);
    if (js->host.clock_ms)
        js->started += js->host.clock_ms(js->host.data) - start;
    return code;
}

static value_t compile_source(js_t *js, const compile_t *c)
{
    parser_t p;
    memset(&p, 0, sizeof(p));
    p.js = js;
    p.input = c;
    p.source = (const uint8_t *)c->source;
    p.length = c->length;
    p.module = c->module;
    p.error = V_UNDEFINED;
    current_chain = 0;
    pending_label_count = 0;
    p.source_name = c->name ? str_new(js, c->name, cstring_length(c->name)) : js->names[A_empty];
    /* The source, for Function.prototype.toString and the lines of errors */
    string_t *raw =
        gc_alloc(js, CELL_STRING, (uint32_t)offsetof(string_t, u) + (c->length ? c->length : 1));
    if (!raw || p.source_name == V_EXCEPTION)
        return js_throw_memory(js);
    raw->length = c->length;
    memcpy(raw->u.narrow, c->source, c->length);
    source_cell = v_cell(raw);
    if (js_setjmp(&p.jump))
    {
        free_active(&p);
        uint32_t column;
        uint32_t line = lex_line(&p, p.error_at, &column);
        heap_free(p.line_starts);
        arena_free(&p);
        source_cell = V_UNDEFINED;
        if (js->out_of_memory)
            return js_throw_memory(js);
        value_t message = p.error == V_UNDEFINED ? js->names[A_empty] : p.error;
        value_t error = js_make_error(js, ERR_SYNTAX, message);
        if (error != V_EXCEPTION)
        {
            js_define(js, object_of(error), js->names[A_fileName], p.source_name, PROP_HIDDEN);
            js_define(js, object_of(error), js->names[A_lineNumber], v_int((int32_t)line),
                      PROP_HIDDEN);
            js_define(js, object_of(error), js->names[A_columnNumber], v_int((int32_t)column),
                      PROP_HIDDEN);
        }
        return js_throw(js, error);
    }
    if (c->eval && c->eval_scope != V_UNDEFINED && c->eval_scope != 0)
        p.eval_outer = eval_outer(&p, c->eval_scope);
    node_t *program = parse_program(&p);
    if (p.module)
        module_cells(&p, program->function);
    resolve_list(&p, program->a);
    fc_t fc;
    fc_init(&fc, 0, &p, program->function);
    if (p.module)
        compile_module(&fc, program);
    else
        compile_script(&fc, program);
    code_t *code = finish(&fc, js->names[A_empty]);
    free_compiler(&fc);
    value_t result = v_cell(code);
    if (p.module)
        result = module_description(&p, program->function, code);
    p.active = 0;
    heap_free(p.line_starts);
    arena_free(&p);
    source_cell = V_UNDEFINED;
    if (result == V_EXCEPTION)
        return js_throw_memory(js);
    return result;
}
