#include "js/parse.h"
#include "lib/heap.h"

#include <stdarg.h>

/* A recursive descent parser of scripts. It builds the tree with the scopes and bindings of
   each function; names are resolved later by the compiler, when all declarations are known.
   Errors jump back to compile(). An arrow function is tried where its parameters could
   start, and the parser goes back when it is not one. */

#define DEPTH_LIMIT 4000u

struct arena_block
{
    struct arena_block *next;
    uint32_t size; /* with this header */
    uint32_t spare;
};

#define ARENA_BLOCK (64u * 1024u)
#define ARENA_FIRST 1024u /* the first block of a function; most are small */

static arena_chain_t *chain_at(parser_t *p, uint32_t index)
{
    return index ? &p->chains[index - 1u] : &p->arena;
}

/* Allocations go to the chain of the function being parsed or compiled, or of the nearest
   function around it that has one */
static uint32_t chain_index(parser_t *p)
{
    function_info_t *f = p->function;
    while (f && !f->chain)
        f = f->parent;
    return f ? f->chain : 0;
}

/* The end of the newest block of a chain that nothing uses goes back to the heap */
static void chain_trim(arena_chain_t *a)
{
    struct arena_block *b = a->blocks;
    if (!b || !a->free_left)
        return;
    uint32_t used = (uint32_t)(a->free_at - (uint8_t *)b);
    heap_shrink(b, used);
    b->size = used;
    a->free_left = 0;
}

void *arena_alloc(parser_t *p, uint32_t size)
{
    uint32_t index = chain_index(p);
    arena_chain_t *a = chain_at(p, index);
    if (index != p->last_chain)
    {
        /* The chain before waits, maybe for long, as when a function is parsed inside it */
        if (p->last_chain <= p->chain_count)
            chain_trim(chain_at(p, p->last_chain));
        p->last_chain = index;
    }
    size = (size + 7u) & ~7u;
    if (size > a->free_left)
    {
        uint32_t want = size + (uint32_t)sizeof(struct arena_block);
        uint32_t next = a->next_size ? a->next_size : (index ? ARENA_FIRST : ARENA_BLOCK);
        if (want < next)
            want = next;
        a->next_size = next < ARENA_BLOCK ? next * 2u : ARENA_BLOCK;
        struct arena_block *b = heap_alloc(want);
        if (!b)
            parse_error(p, p->token.start, "Out of memory");
        b->next = a->blocks;
        b->size = want;
        a->blocks = b;
        a->free_at = (uint8_t *)(b + 1);
        a->free_left = want - (uint32_t)sizeof(struct arena_block);
    }
    void *r = a->free_at;
    a->free_at += size;
    a->free_left -= size;
    memset(r, 0, size);
    return r;
}

static void chain_free(arena_chain_t *a)
{
    while (a->blocks)
    {
        struct arena_block *next = a->blocks->next;
        heap_free(a->blocks);
        a->blocks = next;
    }
    a->free_at = 0;
    a->free_left = 0;
    a->next_size = 0;
}

void arena_chain_new(parser_t *p, function_info_t *f)
{
    if (p->chain_count == p->chain_capacity)
    {
        uint32_t capacity = p->chain_capacity ? p->chain_capacity * 2u : 64u;
        arena_chain_t *chains = heap_resize(p->chains, capacity * (uint32_t)sizeof(arena_chain_t));
        if (!chains)
            parse_error(p, p->token.start, "Out of memory");
        p->chains = chains;
        p->chain_capacity = capacity;
    }
    memset(&p->chains[p->chain_count], 0, sizeof(arena_chain_t));
    f->chain = ++p->chain_count;
}

void arena_chain_free(parser_t *p, function_info_t *f)
{
    if (f->chain && f->chain <= p->chain_count)
        chain_free(&p->chains[f->chain - 1u]);
}

/* A place in the arena to go back to: in the chain allocations go to, and the chains of
   functions made after it */
typedef struct
{
    uint32_t index;
    struct arena_block *blocks;
    uint8_t *free_at;
    uint32_t chain_count;
} arena_mark_t;

static void arena_mark(parser_t *p, arena_mark_t *m)
{
    m->index = chain_index(p);
    arena_chain_t *a = chain_at(p, m->index);
    m->blocks = a->blocks;
    m->free_at = a->free_at;
    m->chain_count = p->chain_count;
}

/* Gives back what was allocated since a mark, as after a failed try */
static void arena_release(parser_t *p, const arena_mark_t *m)
{
    while (p->chain_count > m->chain_count)
        chain_free(&p->chains[--p->chain_count]);
    arena_chain_t *a = chain_at(p, m->index);
    while (a->blocks != m->blocks)
    {
        struct arena_block *next = a->blocks->next;
        heap_free(a->blocks);
        a->blocks = next;
    }
    /* The block may have lost its end to chain_trim since */
    a->free_at = m->free_at;
    a->free_left = a->blocks ? a->blocks->size - (uint32_t)(m->free_at - (uint8_t *)a->blocks) : 0;
    p->last_chain = m->index;
}

void arena_free(parser_t *p)
{
    heap_free(p->not_arrows);
    p->not_arrows = 0;
    p->not_arrow_capacity = p->not_arrow_count = 0;
    for (uint32_t i = 0; i < p->chain_count; ++i)
        chain_free(&p->chains[i]);
    heap_free(p->chains);
    p->chains = 0;
    p->chain_count = p->chain_capacity = 0;
    chain_free(&p->arena);
    p->last_chain = 0;
}

_Noreturn void parse_error(parser_t *p, uint32_t at, const char *format, ...)
{
    for (int i = 0; i < 2; ++i)
        if (p->held[i])
        {
            builder_free(p->held[i]);
            p->held[i] = 0;
        }
    /* A failed try needs no message. */
    value_t message = V_UNDEFINED;
    if (!p->speculating)
    {
        va_list args;
        va_start(args, format);
        message = js_vformat(p->js, format, args);
        va_end(args);
    }
    p->error = message == V_EXCEPTION ? V_UNDEFINED : message;
    p->error_at = at;
    js_longjmp(&p->jump, 1);
}

node_t *node_new(parser_t *p, node_kind_t kind, uint32_t start)
{
    node_t *n = arena_alloc(p, sizeof(node_t));
    n->kind = (uint8_t)kind;
    n->start = start;
    n->end = start;
    n->value = V_UNDEFINED;
    return n;
}

/* Tokens */

static bool is(parser_t *p, int type)
{
    return p->token.type == type;
}

static bool is_keyword(parser_t *p, int k)
{
    return p->token.type == T_IDENT && p->token.keyword == k && !p->token.escaped;
}

/* A contextual word such as of or async, written without escapes */
static bool is_word(parser_t *p, value_t atom)
{
    return p->token.type == T_IDENT && p->token.value == atom && !p->token.escaped;
}

static void next(parser_t *p)
{
    lex_next(p);
}

static bool eat(parser_t *p, int type)
{
    if (p->token.type != type)
        return false;
    next(p);
    return true;
}

static _Noreturn void unexpected(parser_t *p)
{
    token_t *t = &p->token;
    if (t->type == T_EOF)
        parse_error(p, t->start, "Unexpected end of input");
    if (t->type == T_IDENT)
    {
        if (t->keyword && t->keyword < K_IMPLEMENTS)
            parse_error(p, t->start, "Unexpected token '%v'", t->value);
        parse_error(p, t->start, "Unexpected identifier '%v'", t->value);
    }
    if (t->type == T_STRING)
        parse_error(p, t->start, "Unexpected string");
    if (t->type == T_NUMBER || t->type == T_BIGINT)
        parse_error(p, t->start, "Unexpected number");
    if (t->type == T_TEMPLATE)
        parse_error(p, t->start, "Unexpected template string");
    uint32_t n = t->end - t->start;
    char text[8];
    if (n > 7)
        n = 7;
    memcpy(text, p->source + t->start, n);
    text[n] = '\0';
    parse_error(p, t->start, "Unexpected token '%s'", text);
}

static void expect(parser_t *p, int type)
{
    if (!eat(p, type))
        unexpected(p);
}

/* Automatic semicolon insertion */
static void semicolon(parser_t *p)
{
    if (eat(p, ';'))
        return;
    if (is(p, '}') || is(p, T_EOF) || p->token.newline_before)
        return;
    unexpected(p);
}

static void enter(parser_t *p)
{
    if (++p->depth > DEPTH_LIMIT || js_stack_low(p->js))
        parse_error(p, p->token.start, "Maximum call stack size exceeded");
}

static void leave(parser_t *p)
{
    --p->depth;
}

static bool in_generator(parser_t *p)
{
    return (p->function->flags & FUNCTION_GENERATOR) != 0;
}

static bool in_async(parser_t *p)
{
    return (p->function->flags & FUNCTION_ASYNC) != 0 ||
           (p->module && (p->function->flags & FUNCTION_SCRIPT));
}

/* Identifiers */

static bool strict_reserved(int k)
{
    return k >= K_IMPLEMENTS && k < K_COUNT;
}

/* Whether the current token can be an IdentifierReference or BindingIdentifier here */
static bool identifier_here(parser_t *p)
{
    token_t *t = &p->token;
    if (t->type != T_IDENT)
        return false;
    int k = t->keyword;
    if (k == K_NONE)
        return true;
    if (k == K_YIELD)
        return !in_generator(p) && !p->strict;
    if (k == K_AWAIT)
        return !in_async(p) && !p->module && !p->in_class_field;
    if (strict_reserved(k))
        return !p->strict;
    return false;
}

static void check_binding_name(parser_t *p, value_t name, uint32_t at)
{
    if (p->strict && (name == p->a_eval || name == p->a_arguments))
        parse_error(p, at, "Unexpected eval or arguments in strict mode");
}

/* An identifier reference or binding identifier; its atom */
static value_t identifier(parser_t *p)
{
    token_t *t = &p->token;
    if (t->type != T_IDENT)
        unexpected(p);
    if (!identifier_here(p))
    {
        if (t->keyword == K_YIELD || t->keyword == K_AWAIT || strict_reserved(t->keyword))
            parse_error(p, t->start,
                        t->escaped ? "Keyword must not contain escaped characters"
                                   : "Unexpected reserved word");
        unexpected(p);
    }
    if (t->escaped && t->keyword && t->keyword < K_IMPLEMENTS)
        parse_error(p, t->start, "Keyword must not contain escaped characters");
    value_t name = t->value;
    next(p);
    return name;
}

/* Scopes */

static scope_t *scope_new(parser_t *p, scope_kind_t kind)
{
    scope_t *s = arena_alloc(p, sizeof(scope_t));
    s->parent = p->scope;
    s->function = p->function;
    s->kind = (uint8_t)kind;
    return s;
}

#define SCOPE_INDEX_FROM 16u

static uint32_t name_hash(value_t name)
{
    return ((uint32_t)name ^ (uint32_t)(name >> 32)) * 2654435761u;
}

binding_t *scope_lookup(scope_t *s, value_t name)
{
    binding_t *b = s->index ? s->index[(name_hash(name) >> 8) & s->index_mask] : s->bindings;
    if (s->index)
    {
        for (; b; b = b->same_hash)
            if (b->name == name)
                return b;
        return 0;
    }
    for (; b; b = b->next)
        if (b->name == name)
            return b;
    return 0;
}

static binding_t *scope_find(scope_t *s, value_t name)
{
    return scope_lookup(s, name);
}

/* Builds the index at twice the bindings when they outgrow it; older chains are kept in
   the arena, which frees all at once. */
static void binding_index(parser_t *p, scope_t *s)
{
    uint32_t size = s->index_mask + 1u;
    if (s->binding_count < SCOPE_INDEX_FROM || (s->index && s->binding_count <= size))
        return;
    size = s->index ? size * 2u : 64u;
    s->index = arena_alloc(p, size * (uint32_t)sizeof(binding_t *));
    s->index_mask = size - 1u;
    /* Oldest first, so a chain finds the newest of a name first, as the list does */
    binding_t *order = 0;
    for (binding_t *b = s->bindings; b; b = b->next)
    {
        b->same_hash = order;
        order = b;
    }
    for (binding_t *b = order, *next; b; b = next)
    {
        next = b->same_hash;
        binding_t **slot = &s->index[(name_hash(b->name) >> 8) & s->index_mask];
        b->same_hash = *slot;
        *slot = b;
    }
}

binding_t *binding_add(parser_t *p, scope_t *s, value_t name, binding_kind_t kind)
{
    binding_t *b = arena_alloc(p, sizeof(binding_t));
    b->name = name;
    b->kind = (uint8_t)kind;
    b->slot = -1;
    b->scope = s;
    b->next = s->bindings;
    s->bindings = b;
    ++s->binding_count;
    if (s->index && s->binding_count <= s->index_mask + 1u)
    {
        binding_t **slot = &s->index[(name_hash(name) >> 8) & s->index_mask];
        b->same_hash = *slot;
        *slot = b;
    }
    else
        binding_index(p, s);
    return b;
}

static bool names_have_in(scope_t *s, value_t name)
{
    name_list_t *l = s->var_index ? s->var_index[(name_hash(name) >> 8) & s->var_index_mask] : s->var_names;
    for (; l; l = s->var_index ? l->same_hash : l->next)
        if (l->name == name)
            return true;
    return false;
}

static bool names_have(name_list_t *l, value_t name)
{
    for (; l; l = l->next)
        if (l->name == name)
            return true;
    return false;
}

static void names_add(parser_t *p, scope_t *s, value_t name)
{
    if (names_have_in(s, name))
        return;
    name_list_t *l = arena_alloc(p, sizeof(name_list_t));
    l->name = name;
    l->next = s->var_names;
    s->var_names = l;
    ++s->var_count;
    uint32_t size = s->var_index_mask + 1u;
    if (s->var_index && s->var_count <= size)
    {
        name_list_t **slot = &s->var_index[(name_hash(name) >> 8) & s->var_index_mask];
        l->same_hash = *slot;
        *slot = l;
        return;
    }
    if (s->var_count < SCOPE_INDEX_FROM)
        return;
    size = s->var_index ? size * 2u : 64u;
    s->var_index = arena_alloc(p, size * (uint32_t)sizeof(name_list_t *));
    s->var_index_mask = size - 1u;
    for (name_list_t *each = s->var_names; each; each = each->next)
    {
        name_list_t **slot = &s->var_index[(name_hash(each->name) >> 8) & s->var_index_mask];
        each->same_hash = *slot;
        *slot = each;
    }
}

static _Noreturn void redeclared(parser_t *p, value_t name, uint32_t at)
{
    parse_error(p, at, "Identifier '%v' has already been declared", name);
}

static bool lexical_kind(int kind)
{
    return kind == B_LET || kind == B_CONST || kind == B_CLASS;
}

/* The scope that var declarations of the current place go to */
static scope_t *var_scope(parser_t *p)
{
    return p->function->body_scope;
}

static binding_t *declare_var(parser_t *p, value_t name, uint32_t at, binding_kind_t kind)
{
    scope_t *target = var_scope(p);
    for (scope_t *s = p->scope;; s = s->parent)
    {
        binding_t *b = scope_find(s, name);
        if (b && s != target)
        {
            /* var x in catch (x) is allowed when the parameter is a plain name */
            if (!(s->kind == SCOPE_CATCH && b->kind == B_CATCH && !b->is_static))
                if (lexical_kind(b->kind) || b->kind == B_FUNCTION || b->kind == B_CATCH)
                    redeclared(p, name, at);
        }
        if (s == target)
        {
            if (b && lexical_kind(b->kind))
                redeclared(p, name, at);
            if (s->kind == SCOPE_SCRIPT)
                names_add(p, s, name);
            if (b)
            {
                if (kind == B_FUNCTION && b->kind != B_PARAMETER)
                    b->kind = B_FUNCTION;
                return b;
            }
            /* Functions with other parameters: a var of the same name starts as the parameter */
            return binding_add(p, s, name, kind);
        }
        names_add(p, s, name);
    }
}

static binding_t *declare_lexical(parser_t *p, value_t name, uint32_t at, binding_kind_t kind)
{
    scope_t *s = p->scope;
    if (name == p->js->names[A_let] && (kind == B_LET || kind == B_CONST || kind == B_CLASS))
        parse_error(p, at, "let is disallowed as a lexically bound name");
    binding_t *b = scope_find(s, name);
    if (b)
    {
        /* Sloppy code may declare a function twice in a block */
        if (!(kind == B_FUNCTION && b->kind == B_FUNCTION && !p->strict &&
              s->kind != SCOPE_SCRIPT && s != var_scope(p)))
            redeclared(p, name, at);
        return b;
    }
    if (names_have_in(s, name))
        redeclared(p, name, at);
    /* At the top of a function, lexical names may not repeat parameters */
    if (s->kind == SCOPE_BODY && scope_find(p->function->scope, name))
        redeclared(p, name, at);
    /* The parameter of catch may not be declared again in its block */
    if (s->parent && s->parent->kind == SCOPE_CATCH && s->kind == SCOPE_BLOCK &&
        s->parent->function == s->function && scope_find(s->parent, name) &&
        s->parent->has_captured)
        redeclared(p, name, at);
    return binding_add(p, s, name, kind);
}

/* Patterns and their names */

static void declare_pattern(parser_t *p, node_t *target, binding_kind_t kind);

static void declare_name(parser_t *p, node_t *id, binding_kind_t kind)
{
    check_binding_name(p, id->value, id->start);
    binding_t *b;
    if (kind == B_VAR)
        b = declare_var(p, id->value, id->start, B_VAR);
    else if (kind == B_PARAMETER)
    {
        b = scope_find(p->scope, id->value);
        if (b)
            p->function->flags |= FUNCTION_DUPLICATE_PARAMS;
        else
            b = binding_add(p, p->scope, id->value, B_PARAMETER);
    }
    else if (kind == B_CATCH)
    {
        if (scope_find(p->scope, id->value))
            redeclared(p, id->value, id->start);
        b = binding_add(p, p->scope, id->value, B_CATCH);
    }
    else
        b = declare_lexical(p, id->value, id->start, kind);
    b->ready_at = p->previous.end;
}

static void declare_pattern(parser_t *p, node_t *target, binding_kind_t kind)
{
    switch (target->kind)
    {
    case N_IDENT:
        declare_name(p, target, kind);
        break;
    case N_DEFAULT:
        declare_pattern(p, target->a, kind);
        break;
    case N_REST:
        declare_pattern(p, target->a, kind);
        break;
    case N_ARRAY_PATTERN:
        for (node_t *e = target->a; e; e = e->next)
            if (e->kind != N_HOLE)
                declare_pattern(p, e, kind);
        break;
    case N_OBJECT_PATTERN:
        for (node_t *e = target->a; e; e = e->next)
            declare_pattern(p, e->kind == N_PROPERTY ? e->b : e, kind);
        break;
    default:
        break;
    }
}

/* Saving the place when the parser enters a function */
typedef struct
{
    function_info_t *function;
    scope_t *scope;
    node_t *labels;
    uint32_t loop_depth, switch_depth;
    bool strict, in_class_field, allow_in, in_parameters;
} context_t;

static void context_save(parser_t *p, context_t *c)
{
    c->function = p->function;
    c->scope = p->scope;
    c->labels = p->labels;
    c->loop_depth = p->loop_depth;
    c->switch_depth = p->switch_depth;
    c->strict = p->strict;
    c->in_class_field = p->in_class_field;
    c->allow_in = p->allow_in;
    c->in_parameters = p->in_parameters;
}

static void context_restore(parser_t *p, const context_t *c)
{
    p->function = c->function;
    p->scope = c->scope;
    p->labels = c->labels;
    p->loop_depth = c->loop_depth;
    p->switch_depth = c->switch_depth;
    p->strict = c->strict;
    p->in_class_field = c->in_class_field;
    p->allow_in = c->allow_in;
    p->in_parameters = c->in_parameters;
}

static function_info_t *function_begin(parser_t *p, uint32_t flags, uint32_t start)
{
    function_info_t *f = arena_alloc(p, sizeof(function_info_t));
    f->parent = p->function;
    arena_chain_new(p, f);
    f->flags = flags | (p->strict ? FUNCTION_STRICT : 0) | FUNCTION_SIMPLE;
    f->start = start;
    f->name = p->js->names[A_empty];
    p->function = f;
    p->scope = scope_new(p, SCOPE_FUNCTION);
    f->scope = p->scope;
    f->body_scope = p->scope;
    p->labels = 0;
    p->loop_depth = p->switch_depth = 0;
    p->in_class_field = false;
    p->allow_in = true;
    p->in_parameters = false;
    return f;
}

/* The node of a function is kept by the tree around it, so it goes to the chain of the
   parent: the function's own chain is freed once it is compiled */
static node_t *function_node(parser_t *p, function_info_t *f, uint32_t start)
{
    function_info_t *inner = p->function;
    p->function = f->parent;
    node_t *n = node_new(p, N_FUNCTION, start);
    p->function = inner;
    n->function = f;
    f->node = n;
    return n;
}

/* Forward declarations */
static node_t *parse_assignment(parser_t *p);
static node_t *parse_expression(parser_t *p);
static node_t *parse_statement(parser_t *p);
static node_t *parse_statement_list_item(parser_t *p);
static node_t *parse_unary(parser_t *p);
static node_t *parse_lhs(parser_t *p);
static node_t *parse_binding_target(parser_t *p);
static node_t *parse_class(parser_t *p, bool declaration);
static node_t *parse_function(parser_t *p, bool declaration, bool async, uint32_t start);
static node_t *to_pattern(parser_t *p, node_t *n, bool binding);
static void parse_function_rest(parser_t *p, function_info_t *f, node_t *node);
static void annex_b_functions(parser_t *p, function_info_t *f);

/* Lists */
typedef struct
{
    node_t *first, *last;
} list_t;

static void list_add(list_t *l, node_t *n)
{
    n->next = 0;
    if (l->last)
        l->last->next = n;
    else
        l->first = n;
    l->last = n;
}

/* Property names: identifiers (keywords too), strings, numbers, [computed] and #private */
static node_t *parse_property_name(parser_t *p, bool allow_private)
{
    token_t *t = &p->token;
    node_t *n;
    switch (t->type)
    {
    case T_IDENT:
        n = node_new(p, N_STRING, t->start);
        n->value = t->value;
        next(p);
        break;
    case T_STRING:
        n = node_new(p, N_STRING, t->start);
        n->value = t->value;
        next(p);
        break;
    case T_NUMBER:
        n = node_new(p, N_NUMBER, t->start);
        n->value = t->value;
        next(p);
        break;
    case T_BIGINT:
        n = node_new(p, N_BIGINT, t->start);
        n->value = t->value;
        next(p);
        break;
    case '[':
    {
        next(p);
        bool allow_in = p->allow_in;
        p->allow_in = true;
        n = parse_assignment(p);
        p->allow_in = allow_in;
        expect(p, ']');
        n->flags |= FLAG_COMPUTED;
        break;
    }
    case T_PRIVATE:
        if (!allow_private)
            unexpected(p);
        if (t->value == p->a_constructor_private)
            parse_error(p, t->start, "Classes may not have a private field named '#constructor'");
        n = node_new(p, N_PRIVATE_NAME, t->start);
        n->value = t->value;
        next(p);
        break;
    default:
        unexpected(p);
    }
    n->end = p->previous.end;
    return n;
}

/* The key as an atom when it is known now: for function names and __proto__ */
static value_t static_key(parser_t *p, node_t *key)
{
    if (key->flags & FLAG_COMPUTED)
        return V_UNDEFINED;
    if (key->kind == N_STRING)
        return atom_of(p->js, key->value);
    if (key->kind == N_NUMBER)
    {
        value_t s = str_from_number(p->js, key->value);
        return s == V_EXCEPTION ? V_UNDEFINED : atom_of(p->js, s);
    }
    if (key->kind == N_BIGINT)
    {
        value_t s = bigint_to_string(p->js, key->value, 10);
        return s == V_EXCEPTION ? V_UNDEFINED : atom_of(p->js, s);
    }
    if (key->kind == N_PRIVATE_NAME)
        return key->value;
    return V_UNDEFINED;
}

/* Methods of object literals and classes: from ( on */
static node_t *parse_method(parser_t *p, uint32_t flags, node_t *key, uint32_t start)
{
    context_t c;
    context_save(p, &c);
    function_info_t *f = function_begin(p, flags | FUNCTION_METHOD, start);
    value_t name = static_key(p, key);
    if (name != V_UNDEFINED)
        f->name = name;
    node_t *n = function_node(p, f, start);
    parse_function_rest(p, f, n);
    context_restore(p, &c);
    if ((flags & FUNCTION_GETTER) && f->param_count != 0)
        parse_error(p, start, "Getter must not have any formal parameters.");
    if ((flags & FUNCTION_SETTER) &&
        (f->param_count != 1 || (f->params && f->params->kind == N_REST)))
        parse_error(p, start, "Setter must have exactly one formal parameter.");
    return n;
}

/* Primary expressions */

static node_t *parse_template(parser_t *p, bool tagged)
{
    node_t *n = node_new(p, N_TEMPLATE, p->token.start);
    list_t parts = {0, 0}, expressions = {0, 0};
    for (;;)
    {
        token_t *t = &p->token;
        if (t->type != T_TEMPLATE)
            unexpected(p);
        if (!tagged && t->value == V_UNDEFINED)
            parse_error(p, t->start, "Invalid escape sequence in template");
        node_t *part = node_new(p, N_STRING, t->start);
        part->value = t->value;
        part->value2 = t->raw;
        list_add(&parts, part);
        if (t->template_tail)
        {
            next(p);
            break;
        }
        next(p);
        bool allow_in = p->allow_in;
        p->allow_in = true;
        list_add(&expressions, parse_expression(p));
        p->allow_in = allow_in;
        if (!is(p, '}'))
            unexpected(p);
        lex_template_more(p);
    }
    n->a = parts.first;
    n->b = expressions.first;
    n->end = p->previous.end;
    return n;
}

static node_t *parse_array_literal(parser_t *p)
{
    node_t *n = node_new(p, N_ARRAY, p->token.start);
    list_t l = {0, 0};
    next(p);
    while (!is(p, ']'))
    {
        if (is(p, ','))
        {
            list_add(&l, node_new(p, N_HOLE, p->token.start));
            next(p);
            continue;
        }
        node_t *e;
        if (is(p, T_ELLIPSIS))
        {
            e = node_new(p, N_SPREAD, p->token.start);
            next(p);
            e->a = parse_assignment(p);
            /* A trailing comma after a spread rules out a rest element */
            if (is(p, ','))
                e->flags |= FLAG_TAIL;
        }
        else
            e = parse_assignment(p);
        list_add(&l, e);
        if (!is(p, ']'))
            expect(p, ',');
    }
    next(p);
    n->a = l.first;
    n->end = p->previous.end;
    return n;
}

static node_t *parse_object_literal(parser_t *p)
{
    node_t *n = node_new(p, N_OBJECT, p->token.start);
    list_t l = {0, 0};
    bool has_proto = false;
    next(p);
    while (!is(p, '}'))
    {
        uint32_t start = p->token.start;
        node_t *prop = node_new(p, N_PROPERTY, start);
        if (eat(p, T_ELLIPSIS))
        {
            prop->op = PROP_SPREAD;
            prop->a = parse_assignment(p);
        }
        else
        {
            uint32_t flags = 0;
            int kind = PROP_INIT;
            token_t first = p->token;
            if (is_word(p, p->a_async) || is_word(p, p->a_get) || is_word(p, p->a_set))
            {
                token_t after;
                lex_peek(p, &after);
                bool name_next = after.type == T_IDENT || after.type == T_STRING ||
                                 after.type == T_NUMBER || after.type == T_BIGINT ||
                                 after.type == '[' || after.type == '*' || after.type == T_PRIVATE;
                if (name_next && !(first.value == p->a_async && after.newline_before))
                {
                    next(p);
                    if (first.value == p->a_async)
                    {
                        flags |= FUNCTION_ASYNC;
                        kind = PROP_METHOD;
                        if (eat(p, '*'))
                            flags |= FUNCTION_GENERATOR;
                    }
                    else if (first.value == p->a_get)
                    {
                        if (after.type == '*')
                            unexpected(p);
                        flags |= FUNCTION_GETTER;
                        kind = PROP_GET;
                    }
                    else
                    {
                        if (after.type == '*')
                            unexpected(p);
                        flags |= FUNCTION_SETTER;
                        kind = PROP_SET;
                    }
                }
            }
            else if (eat(p, '*'))
            {
                flags |= FUNCTION_GENERATOR;
                kind = PROP_METHOD;
            }
            token_t name_token = p->token;
            node_t *key = parse_property_name(p, false);
            prop->a = key;
            prop->flags |= key->flags & FLAG_COMPUTED;
            if (kind != PROP_INIT || is(p, '('))
            {
                prop->op = kind == PROP_INIT ? PROP_METHOD : kind;
                prop->b = parse_method(p, flags, key, start);
            }
            else if (eat(p, ':'))
            {
                prop->b = parse_assignment(p);
                if (!(key->flags & FLAG_COMPUTED) && key->kind == N_STRING &&
                    str_is_ascii_word(p->js, key->value, "__proto__"))
                {
                    prop->op = PROP_PROTO;
                    if (has_proto && !p->first_error_position)
                        p->first_error_position = start + 1;
                    has_proto = true;
                }
            }
            else
            {
                /* Shorthand: the key must be an identifier reference */
                if (name_token.type != T_IDENT || (key->flags & FLAG_COMPUTED))
                    unexpected(p);
                token_t saved = p->token;
                p->token = name_token;
                bool ok = identifier_here(p);
                p->token = saved;
                if (!ok ||
                    (name_token.escaped && name_token.keyword && name_token.keyword < K_IMPLEMENTS))
                    parse_error(p, name_token.start, "Unexpected token '%v'", name_token.value);
                node_t *id = node_new(p, N_IDENT, name_token.start);
                id->value = name_token.value;
                id->scope = p->scope;
                id->function = p->function;
                id->end = name_token.end;
                prop->op = PROP_SHORTHAND;
                if (is(p, '='))
                {
                    /* {a = 1} is only valid as a pattern */
                    uint32_t at = p->token.start;
                    next(p);
                    node_t *d = node_new(p, N_DEFAULT, name_token.start);
                    d->a = id;
                    d->b = parse_assignment(p);
                    d->flags |= FLAG_SHORTHAND_INIT;
                    prop->b = d;
                    if (!p->first_error_position)
                        p->first_error_position = at + 1;
                }
                else
                    prop->b = id;
            }
        }
        prop->end = p->previous.end;
        list_add(&l, prop);
        if (!is(p, '}'))
            expect(p, ',');
    }
    next(p);
    n->a = l.first;
    n->end = p->previous.end;
    return n;
}

static node_t *ident_node(parser_t *p, value_t name, uint32_t start)
{
    node_t *n = node_new(p, N_IDENT, start);
    n->value = name;
    n->scope = p->scope;
    n->function = p->function;
    n->end = p->previous.end;
    return n;
}

/* The nearest function that is not an arrow */
static function_info_t *this_function(parser_t *p)
{
    function_info_t *f = p->function;
    while (f && (f->flags & FUNCTION_ARROW))
        f = f->parent;
    return f;
}

static node_t *parse_arrow_body(parser_t *p, function_info_t *f, node_t *n);

/* An arrow function whose parameters may start here: ( or an identifier after async.
   Returns 0, with nothing consumed, when it is not one. */
typedef struct
{
    uint32_t at;
    token_t token, previous;
    uint32_t depth;
    uint32_t first_error_position;
} lexer_state_t;

static void lexer_save(parser_t *p, lexer_state_t *s)
{
    s->at = p->at;
    s->token = p->token;
    s->previous = p->previous;
    s->depth = p->depth;
    s->first_error_position = p->first_error_position;
}

static void lexer_restore(parser_t *p, const lexer_state_t *s)
{
    p->at = s->at;
    p->token = s->token;
    p->previous = s->previous;
    p->depth = s->depth;
    p->first_error_position = s->first_error_position;
}

static void parse_parameters(parser_t *p, function_info_t *f);

static bool known_not_arrow(parser_t *p, uint32_t at)
{
    if (!p->not_arrow_count)
        return false;
    uint32_t mask = p->not_arrow_capacity - 1;
    for (uint32_t i = (at * 2654435761u) & mask; p->not_arrows[i]; i = (i + 1) & mask)
        if (p->not_arrows[i] == at + 1)
            return true;
    return false;
}

static void remember_not_arrow(parser_t *p, uint32_t at)
{
    if ((p->not_arrow_count + 1) * 2 > p->not_arrow_capacity)
    {
        uint32_t *old = p->not_arrows, old_capacity = p->not_arrow_capacity;
        uint32_t capacity = old_capacity ? old_capacity * 2 : 256;
        uint32_t *table = heap_alloc(capacity * (uint32_t)sizeof(uint32_t));
        if (!table)
            return; /* only slower */
        memset(table, 0, capacity * sizeof(uint32_t));
        p->not_arrows = table;
        p->not_arrow_capacity = capacity;
        p->not_arrow_count = 0;
        for (uint32_t i = 0; i < old_capacity; ++i)
            if (old[i])
                remember_not_arrow(p, old[i] - 1);
        heap_free(old);
    }
    uint32_t mask = p->not_arrow_capacity - 1, i = (at * 2654435761u) & mask;
    while (p->not_arrows[i])
        i = (i + 1) & mask;
    p->not_arrows[i] = at + 1;
    ++p->not_arrow_count;
}

static node_t *try_arrow(parser_t *p, bool async, uint32_t start)
{
    uint32_t open = p->token.start;
    if (known_not_arrow(p, open))
        return 0;
    lexer_state_t saved;
    context_t c;
    lexer_save(p, &saved);
    context_save(p, &c);
    js_jump_t outer = p->jump;
    uint32_t speculating = p->speculating++;
    /* What the try allocates is not kept when it fails. */
    arena_mark_t mark;
    arena_mark(p, &mark);
    if (js_setjmp(&p->jump))
    {
        /* Not an arrow function: back to where it started */
        p->jump = outer;
        p->speculating = speculating;
        arena_release(p, &mark);
        lexer_restore(p, &saved);
        context_restore(p, &c);
        p->error = V_UNDEFINED;
        remember_not_arrow(p, open);
        return 0;
    }
    function_info_t *f = function_begin(p, FUNCTION_ARROW | (async ? FUNCTION_ASYNC : 0), start);
    p->first_error_position = 0;
    expect(p, '(');
    parse_parameters(p, f);
    if (!is(p, T_ARROW) || p->token.newline_before)
        parse_error(p, p->token.start, "not an arrow");
    p->jump = outer;
    p->speculating = speculating;
    /* It is one: errors from here on are real */
    p->first_error_position = saved.first_error_position;
    node_t *n = function_node(p, f, start);
    parse_arrow_body(p, f, n);
    context_restore(p, &c);
    return n;
}

static node_t *arrow_with_name(parser_t *p, value_t name, uint32_t name_start, bool async,
                               uint32_t start)
{
    context_t c;
    context_save(p, &c);
    function_info_t *f = function_begin(p, FUNCTION_ARROW | (async ? FUNCTION_ASYNC : 0), start);
    node_t *id = ident_node(p, name, name_start);
    declare_name(p, id, B_PARAMETER);
    f->params = id;
    f->param_count = 1;
    node_t *n = function_node(p, f, start);
    parse_arrow_body(p, f, n);
    context_restore(p, &c);
    return n;
}

static void check_parameters(parser_t *p, function_info_t *f);
static node_t *parse_function_body(parser_t *p, function_info_t *f);

static node_t *parse_arrow_body(parser_t *p, function_info_t *f, node_t *n)
{
    if (!is(p, T_ARROW) || p->token.newline_before)
        unexpected(p);
    next(p);
    if (is(p, '{'))
    {
        f->body = parse_function_body(p, f);
        annex_b_functions(p, f);
    }
    else
    {
        bool allow_in = p->allow_in;
        enter(p);
        f->body = parse_assignment(p);
        leave(p);
        p->allow_in = allow_in;
        f->flags |= FUNCTION_EXPRESSION;
    }
    check_parameters(p, f);
    f->end = p->previous.end;
    n->end = f->end;
    return n;
}

static node_t *parse_primary(parser_t *p)
{
    token_t *t = &p->token;
    uint32_t start = t->start;
    node_t *n;
    switch (t->type)
    {
    case T_NUMBER:
        n = node_new(p, N_NUMBER, start);
        n->value = t->value;
        if (t->octal && p->strict)
            parse_error(p, start, "Octal literals are not allowed in strict mode");
        next(p);
        break;
    case T_BIGINT:
        n = node_new(p, N_BIGINT, start);
        n->value = t->value;
        next(p);
        break;
    case T_STRING:
        n = node_new(p, N_STRING, start);
        n->value = t->value;
        if (t->octal && p->strict)
            parse_error(p, start, "Octal escape sequences are not allowed in strict mode");
        next(p);
        break;
    case T_TEMPLATE:
        return parse_template(p, false);
    case '/':
    case T_ASSIGN_DIV:
        lex_regexp(p);
        n = node_new(p, N_REGEXP, start);
        n->value = t->value;
        n->value2 = t->raw;
        regexp_check(p, n);
        next(p);
        break;
    case '[':
        enter(p);
        n = parse_array_literal(p);
        leave(p);
        return n;
    case '{':
        enter(p);
        n = parse_object_literal(p);
        leave(p);
        return n;
    case '(':
    {
        enter(p);
        node_t *arrow = try_arrow(p, false, start);
        if (arrow)
        {
            leave(p);
            return arrow;
        }
        next(p);
        bool allow_in = p->allow_in;
        p->allow_in = true;
        n = parse_expression(p);
        p->allow_in = allow_in;
        expect(p, ')');
        n->flags |= FLAG_PARENS;
        leave(p);
        return n;
    }
    case T_PRIVATE:
    {
        /* #x in obj */
        n = node_new(p, N_PRIVATE_NAME, start);
        n->value = t->value;
        n->scope = p->scope;
        next(p);
        if (!is_keyword(p, K_IN) || !p->allow_in)
            unexpected(p);
        n->flags |= FLAG_PRIVATE;
        return n;
    }
    case T_IDENT:
        switch (t->keyword && !t->escaped ? t->keyword : K_NONE)
        {
        case K_THIS:
            n = node_new(p, N_THIS, start);
            n->function = p->function;
            n->scope = p->scope;
            next(p);
            break;
        case K_NULL:
            n = node_new(p, N_NULL, start);
            next(p);
            break;
        case K_TRUE:
            n = node_new(p, N_TRUE, start);
            next(p);
            break;
        case K_FALSE:
            n = node_new(p, N_FALSE, start);
            next(p);
            break;
        case K_FUNCTION:
            return parse_function(p, false, false, start);
        case K_CLASS:
            return parse_class(p, false);
        case K_NEW:
        case K_SUPER:
        case K_IMPORT:
            return parse_lhs(p);
        default:
            if (is_word(p, p->a_async))
            {
                token_t after;
                lex_peek(p, &after);
                if (!after.newline_before && after.type == T_IDENT && after.keyword == K_FUNCTION &&
                    !after.escaped)
                {
                    next(p);
                    return parse_function(p, false, true, start);
                }
                if (!after.newline_before && after.type == T_IDENT)
                {
                    /* async x => ... */
                    lexer_state_t saved;
                    lexer_save(p, &saved);
                    next(p);
                    if (identifier_here(p) && p->token.value != p->a_await)
                    {
                        uint32_t name_start = p->token.start;
                        value_t name = identifier(p);
                        if (is(p, T_ARROW) && !p->token.newline_before)
                            return arrow_with_name(p, name, name_start, true, start);
                    }
                    lexer_restore(p, &saved);
                }
                if (!after.newline_before && after.type == '(')
                {
                    lexer_state_t saved;
                    lexer_save(p, &saved);
                    next(p);
                    enter(p);
                    node_t *arrow = try_arrow(p, true, start);
                    leave(p);
                    if (arrow)
                        return arrow;
                    lexer_restore(p, &saved);
                }
            }
            if (t->escaped && t->keyword && t->keyword < K_IMPLEMENTS && t->keyword != K_YIELD &&
                t->keyword != K_AWAIT)
                parse_error(p, start, "Keyword must not contain escaped characters");
            if (t->keyword == K_LET && p->strict)
                parse_error(p, start, "Unexpected strict mode reserved word");
            {
                uint32_t name_start = t->start;
                value_t name = identifier(p);
                if (name == p->a_arguments && p->in_class_field)
                    parse_error(p, name_start,
                                "'arguments' is not allowed in class field initializer or static "
                                "initialization block");
                if (is(p, T_ARROW) && !p->token.newline_before)
                    return arrow_with_name(p, name, name_start, false, start);
                n = ident_node(p, name, name_start);
                return n;
            }
        }
        break;
    default:
        unexpected(p);
    }
    n->end = p->previous.end;
    return n;
}

/* Arguments of calls, from ( */
static node_t *parse_arguments(parser_t *p)
{
    list_t l = {0, 0};
    expect(p, '(');
    bool allow_in = p->allow_in;
    p->allow_in = true;
    while (!is(p, ')'))
    {
        if (is(p, T_ELLIPSIS))
        {
            node_t *s = node_new(p, N_SPREAD, p->token.start);
            next(p);
            s->a = parse_assignment(p);
            list_add(&l, s);
        }
        else
            list_add(&l, parse_assignment(p));
        if (!is(p, ')'))
            expect(p, ',');
    }
    p->allow_in = allow_in;
    next(p);
    return l.first;
}

static void check_super_property(parser_t *p, uint32_t at)
{
    function_info_t *f = this_function(p);
    if (!f || !(f->flags & (FUNCTION_METHOD | FUNCTION_FIELDS | FUNCTION_STATIC_INIT)))
    {
        if (!(f && (f->flags & FUNCTION_EVAL_CODE) && p->input->eval_frame &&
              p->input->eval_frame->function && p->input->eval_frame->function->home))
            parse_error(p, at, "'super' keyword unexpected here");
    }
}

static void check_super_call(parser_t *p, uint32_t at)
{
    function_info_t *f = this_function(p);
    if (!f || !(f->flags & FUNCTION_DERIVED))
    {
        bool from_eval = f && (f->flags & FUNCTION_EVAL_CODE) && p->input->eval_frame &&
                         p->input->eval_frame->code &&
                         (p->input->eval_frame->code->flags & CODE_DERIVED);
        if (!from_eval)
            parse_error(p, at, "'super' keyword unexpected here");
    }
}

/* Member accesses after an object: .name, .#name, [key] and templates; calls when allowed */
static node_t *parse_member_tail(parser_t *p, node_t *n, bool calls, bool *in_chain)
{
    for (;;)
    {
        uint32_t start = n->start;
        if (is(p, '.'))
        {
            next(p);
            if (is(p, T_PRIVATE))
            {
                node_t *m = node_new(p, N_PRIVATE_MEMBER, start);
                m->a = n;
                node_t *name = node_new(p, N_PRIVATE_NAME, p->token.start);
                name->value = p->token.value;
                name->scope = p->scope;
                next(p);
                m->b = name;
                n = m;
            }
            else
            {
                if (!is(p, T_IDENT))
                    unexpected(p);
                node_t *m = node_new(p, N_MEMBER, start);
                m->a = n;
                m->value = p->token.value;
                next(p);
                n = m;
            }
        }
        else if (is(p, '['))
        {
            next(p);
            node_t *m = node_new(p, N_INDEX, start);
            m->a = n;
            bool allow_in = p->allow_in;
            p->allow_in = true;
            m->b = parse_expression(p);
            p->allow_in = allow_in;
            expect(p, ']');
            n = m;
        }
        else if (is(p, T_TEMPLATE))
        {
            if (*in_chain)
                parse_error(p, p->token.start, "Invalid tagged template on optional chain");
            node_t *m = node_new(p, N_TAGGED, start);
            m->a = n;
            m->b = parse_template(p, true);
            n = m;
        }
        else if (is(p, T_OPTIONAL) && calls)
        {
            next(p);
            *in_chain = true;
            node_t *m;
            if (is(p, '('))
            {
                m = node_new(p, N_CALL, start);
                m->a = n;
                m->b = parse_arguments(p);
            }
            else if (is(p, '['))
            {
                next(p);
                m = node_new(p, N_INDEX, start);
                m->a = n;
                bool allow_in = p->allow_in;
                p->allow_in = true;
                m->b = parse_expression(p);
                p->allow_in = allow_in;
                expect(p, ']');
            }
            else if (is(p, T_PRIVATE))
            {
                m = node_new(p, N_PRIVATE_MEMBER, start);
                m->a = n;
                node_t *name = node_new(p, N_PRIVATE_NAME, p->token.start);
                name->value = p->token.value;
                name->scope = p->scope;
                next(p);
                m->b = name;
            }
            else if (is(p, T_TEMPLATE))
                parse_error(p, p->token.start, "Invalid tagged template on optional chain");
            else
            {
                if (!is(p, T_IDENT))
                    unexpected(p);
                m = node_new(p, N_MEMBER, start);
                m->a = n;
                m->value = p->token.value;
                next(p);
            }
            m->flags |= FLAG_OPTIONAL;
            n = m;
        }
        else if (is(p, '(') && calls)
        {
            node_t *m = node_new(p, N_CALL, start);
            m->a = n;
            m->b = parse_arguments(p);
            n = m;
        }
        else
            return n;
        n->end = p->previous.end;
    }
}

static node_t *parse_new(parser_t *p)
{
    uint32_t start = p->token.start;
    next(p);
    if (is(p, '.'))
    {
        next(p);
        if (!is_word(p, p->a_target))
            unexpected(p);
        function_info_t *f = this_function(p);
        if (!f || (f->flags & FUNCTION_SCRIPT))
        {
            bool from_eval = f && (f->flags & FUNCTION_EVAL_CODE) && p->input->eval_frame &&
                             p->input->eval_frame->function;
            if (!from_eval)
                parse_error(p, start, "new.target expression is not allowed here");
        }
        next(p);
        node_t *n = node_new(p, N_NEW_TARGET, start);
        n->function = p->function;
        n->scope = p->scope;
        n->end = p->previous.end;
        return n;
    }
    node_t *callee;
    if (is_keyword(p, K_NEW))
        callee = parse_new(p);
    else if (is_keyword(p, K_IMPORT))
        parse_error(p, p->token.start, "Cannot use new with import");
    else if (is_keyword(p, K_SUPER))
    {
        uint32_t at = p->token.start;
        next(p);
        if (!is(p, '.') && !is(p, '['))
            unexpected(p);
        check_super_property(p, at);
        callee = node_new(p, N_SUPER, at);
        callee->function = p->function;
        callee->scope = p->scope;
    }
    else
        callee = parse_primary(p);
    bool chain = false;
    callee = parse_member_tail(p, callee, false, &chain);
    node_t *n = node_new(p, N_NEW, start);
    n->a = callee;
    if (is(p, '('))
        n->b = parse_arguments(p);
    n->end = p->previous.end;
    return n;
}

/* Left-hand side expressions: members, calls, new, super, import(), optional chains */
static node_t *parse_lhs(parser_t *p)
{
    enter(p);
    uint32_t start = p->token.start;
    node_t *n;
    if (is_keyword(p, K_NEW))
        n = parse_new(p);
    else if (is_keyword(p, K_SUPER))
    {
        next(p);
        n = node_new(p, N_SUPER, start);
        n->function = p->function;
        n->scope = p->scope;
        if (is(p, '('))
        {
            check_super_call(p, start);
            node_t *call = node_new(p, N_CALL, start);
            call->a = n;
            call->b = parse_arguments(p);
            call->end = p->previous.end;
            n = call;
        }
        else if (is(p, '.') || is(p, '['))
            check_super_property(p, start);
        else
            unexpected(p);
    }
    else if (is_keyword(p, K_IMPORT))
    {
        next(p);
        if (is(p, '.'))
        {
            next(p);
            if (!is_word(p, p->a_meta) || !p->module)
                parse_error(p, start, "Cannot use 'import.meta' outside a module");
            next(p);
            n = node_new(p, N_IMPORT_META, start);
        }
        else
        {
            expect(p, '(');
            n = node_new(p, N_IMPORT_CALL, start);
            n->a = parse_assignment(p);
            if (eat(p, ',') && !is(p, ')'))
            {
                n->b = parse_assignment(p);
                eat(p, ',');
            }
            expect(p, ')');
        }
    }
    else
        n = parse_primary(p);
    if (n->kind == N_FUNCTION && (n->function->flags & FUNCTION_ARROW) && !(n->flags & FLAG_PARENS))
    {
        leave(p);
        return n;
    }
    bool chain = false;
    n = parse_member_tail(p, n, true, &chain);
    if (chain)
    {
        node_t *c = node_new(p, N_CHAIN, start);
        c->a = n;
        c->end = n->end;
        n = c;
    }
    leave(p);
    return n;
}

/* An arrow function ends the expression: no calls, members or operators after it */
static bool bare_arrow(node_t *n)
{
    return n->kind == N_FUNCTION && (n->function->flags & FUNCTION_ARROW) &&
           !(n->flags & FLAG_PARENS);
}

static bool simple_target(node_t *n)
{
    return n->kind == N_IDENT || n->kind == N_MEMBER || n->kind == N_INDEX ||
           n->kind == N_PRIVATE_MEMBER;
}

static void check_simple_target(parser_t *p, node_t *n, const char *what)
{
    if (n->kind == N_IDENT)
    {
        if (p->strict && (n->value == p->a_eval || n->value == p->a_arguments))
            parse_error(p, n->start, "Unexpected eval or arguments in strict mode");
        return;
    }
    if (n->kind == N_MEMBER || n->kind == N_INDEX || n->kind == N_PRIVATE_MEMBER)
        return;
    /* f() = 1 throws a ReferenceError when it runs, in sloppy code */
    if (n->kind == N_CALL && !p->strict && !(n->flags & FLAG_OPTIONAL) && n->a->kind != N_SUPER)
        return;
    parse_error(p, n->start, "Invalid %s", what);
}

static node_t *parse_postfix(parser_t *p)
{
    node_t *n = parse_lhs(p);
    if (bare_arrow(n))
        return n;
    if ((is(p, T_INC) || is(p, T_DEC)) && !p->token.newline_before)
    {
        check_simple_target(p, n, "left-hand side expression in postfix operation");
        node_t *u = node_new(p, N_UPDATE, n->start);
        u->op = p->token.type;
        u->a = n;
        next(p);
        u->end = p->previous.end;
        return u;
    }
    return n;
}

static node_t *parse_unary(parser_t *p)
{
    token_t *t = &p->token;
    uint32_t start = t->start;
    int op = 0;
    if (t->type == '!' || t->type == '~' || t->type == '+' || t->type == '-')
        op = t->type;
    else if (is_keyword(p, K_TYPEOF) || is_keyword(p, K_VOID) || is_keyword(p, K_DELETE))
        op = 1000 + t->keyword;
    if (op)
    {
        next(p);
        enter(p);
        node_t *n = node_new(p, N_UNARY, start);
        n->op = op;
        n->a = parse_unary(p);
        leave(p);
        if (op == 1000 + K_DELETE)
        {
            if (p->strict && n->a->kind == N_IDENT && !(n->a->flags & FLAG_PARENS))
                parse_error(p, start, "Delete of an unqualified identifier in strict mode.");
            node_t *target = n->a;
            while (target->kind == N_CHAIN)
                target = target->a;
            if (target->kind == N_PRIVATE_MEMBER)
                parse_error(p, start, "Private fields can not be deleted");
        }
        n->end = p->previous.end;
        if (is(p, T_POW))
            parse_error(p, p->token.start,
                        "Unary operator used immediately before exponentiation expression. "
                        "Parenthesis must be used to disambiguate operator precedence");
        return n;
    }
    if (t->type == T_INC || t->type == T_DEC)
    {
        next(p);
        node_t *n = node_new(p, N_UPDATE, start);
        n->op = t->type == T_INC ? T_INC : T_DEC;
        n->op = p->previous.type;
        n->flags |= FLAG_PREFIX;
        enter(p);
        n->a = parse_unary(p);
        leave(p);
        check_simple_target(p, n->a, "left-hand side expression in prefix operation");
        n->end = p->previous.end;
        return n;
    }
    if (is_keyword(p, K_AWAIT) && (in_async(p) || (p->module && !p->function->parent)))
    {
        if (p->in_parameters)
            parse_error(p, start,
                        "Illegal await-expression in formal parameters of async function");
        if (p->function->flags & FUNCTION_STATIC_INIT)
            unexpected(p);
        next(p);
        node_t *n = node_new(p, N_AWAIT, start);
        enter(p);
        n->a = parse_unary(p);
        leave(p);
        n->end = p->previous.end;
        p->await_seen = true;
        return n;
    }
    return parse_postfix(p);
}

/* Binary operators by precedence */
static int precedence(parser_t *p)
{
    token_t *t = &p->token;
    switch (t->type)
    {
    case T_NULLISH:
        return 1;
    case T_OR:
        return 2;
    case T_AND:
        return 3;
    case '|':
        return 4;
    case '^':
        return 5;
    case '&':
        return 6;
    case T_EQ:
    case T_NE:
    case T_STRICT_EQ:
    case T_STRICT_NE:
        return 7;
    case '<':
    case '>':
    case T_LE:
    case T_GE:
        return 8;
    case T_IDENT:
        if (t->escaped)
            return 0;
        if (t->keyword == K_INSTANCEOF)
            return 8;
        if (t->keyword == K_IN && p->allow_in)
            return 8;
        return 0;
    case T_SHL:
    case T_SAR:
    case T_SHR:
        return 9;
    case '+':
    case '-':
        return 10;
    case '*':
    case '/':
    case '%':
        return 11;
    case T_POW:
        return 12;
    default:
        return 0;
    }
}

static node_t *parse_binary(parser_t *p, int minimum)
{
    enter(p);
    node_t *left;
    if (is(p, T_PRIVATE))
    {
        left = parse_primary(p);
        if (minimum > 8)
            unexpected(p);
    }
    else
        left = parse_unary(p);
    for (;;)
    {
        int prec = precedence(p);
        if (!prec || prec < minimum || bare_arrow(left))
            break;
        token_t op = p->token;
        if (left->kind == N_PRIVATE_NAME && !(op.type == T_IDENT && op.keyword == K_IN))
            unexpected(p);
        next(p);
        node_t *right;
        if (op.type == T_POW)
            right = parse_binary(p, prec); /* right to left */
        else
            right = parse_binary(p, prec + 1);
        node_t *n;
        int kind = op.type;
        if (op.type == T_IDENT)
            kind = op.keyword == K_IN ? 'i' : 'o';
        if (kind == T_AND || kind == T_OR || kind == T_NULLISH)
        {
            /* ?? does not mix with && and || without parentheses */
            node_t *sides[2] = {left, right};
            for (int i = 0; i < 2; ++i)
                if (sides[i]->kind == N_LOGICAL && !(sides[i]->flags & FLAG_PARENS) &&
                    ((kind == T_NULLISH) != (sides[i]->op == T_NULLISH)))
                    unexpected(p);
            n = node_new(p, N_LOGICAL, left->start);
        }
        else if (left->kind == N_PRIVATE_NAME)
            n = node_new(p, N_PRIVATE_IN, left->start);
        else
            n = node_new(p, N_BINARY, left->start);
        n->op = kind;
        n->a = left;
        n->b = right;
        n->end = p->previous.end;
        left = n;
    }
    if (left->kind == N_PRIVATE_NAME)
        unexpected(p);
    leave(p);
    return left;
}

static node_t *parse_conditional(parser_t *p)
{
    node_t *test = parse_binary(p, 1);
    if (!is(p, '?') || bare_arrow(test))
        return test;
    next(p);
    node_t *n = node_new(p, N_CONDITIONAL, test->start);
    n->a = test;
    bool allow_in = p->allow_in;
    p->allow_in = true;
    n->b = parse_assignment(p);
    p->allow_in = allow_in;
    expect(p, ':');
    n->c = parse_assignment(p);
    n->end = p->previous.end;
    return n;
}

static bool assignment_operator(int type)
{
    return type == '=' || (type >= T_ASSIGN_ADD && type <= T_ASSIGN_NULLISH);
}

static node_t *parse_yield(parser_t *p)
{
    uint32_t start = p->token.start;
    if (p->in_parameters)
        parse_error(p, start, "Yield expression not allowed in formal parameter");
    next(p);
    node_t *n = node_new(p, N_YIELD, start);
    if (!p->token.newline_before)
    {
        if (eat(p, '*'))
        {
            n->flags |= FLAG_DELEGATE;
            n->a = parse_assignment(p);
        }
        else if (!is(p, ')') && !is(p, ']') && !is(p, '}') && !is(p, ',') && !is(p, ';') &&
                 !is(p, ':') && !is(p, T_EOF) && !(is_keyword(p, K_IN)) && !is(p, '?'))
            n->a = parse_assignment(p);
    }
    p->yield_seen = true;
    n->end = p->previous.end;
    return n;
}

static node_t *parse_assignment(parser_t *p)
{
    enter(p);
    if (is_keyword(p, K_YIELD) && in_generator(p))
    {
        node_t *y = parse_yield(p);
        leave(p);
        return y;
    }
    uint32_t error_before = p->first_error_position;
    p->first_error_position = 0;
    node_t *left = parse_conditional(p);
    if (left->kind == N_FUNCTION && (left->function->flags & FUNCTION_ARROW))
    {
        /* An arrow function ends the expression; it cannot be the left of anything */
        if (is(p, T_ARROW))
            unexpected(p);
    }
    if (assignment_operator(p->token.type))
    {
        int op = p->token.type;
        if (op == '=' && (left->kind == N_OBJECT || left->kind == N_ARRAY) &&
            !(left->flags & FLAG_PARENS))
        {
            left = to_pattern(p, left, false);
            p->first_error_position = 0;
        }
        else
            check_simple_target(p, left, "left-hand side in assignment");
        if ((op == T_ASSIGN_AND || op == T_ASSIGN_OR || op == T_ASSIGN_NULLISH) &&
            !simple_target(left))
            parse_error(p, left->start, "Invalid left-hand side in assignment");
        next(p);
        node_t *n = node_new(p, N_ASSIGN, left->start);
        n->op = op;
        n->a = left;
        n->b = parse_assignment(p);
        n->end = p->previous.end;
        p->first_error_position = error_before;
        leave(p);
        return n;
    }
    /* A cover grammar error that did not become a pattern */
    if (p->first_error_position && !error_before)
    {
        /* Keep it for an enclosing pattern: ({a = 1}) => ... or [{a = 1}] = ... */
    }
    if (!p->first_error_position)
        p->first_error_position = error_before;
    leave(p);
    return left;
}

/* Checks the cover grammar at the end of an expression that is not a pattern */
static void check_cover(parser_t *p)
{
    if (p->first_error_position)
        parse_error(p, p->first_error_position - 1, "Invalid shorthand property initializer");
}

static node_t *parse_expression(parser_t *p)
{
    node_t *first = parse_assignment(p);
    if (!is(p, ','))
        return first;
    node_t *n = node_new(p, N_SEQUENCE, first->start);
    list_t l = {0, 0};
    list_add(&l, first);
    while (eat(p, ','))
        list_add(&l, parse_assignment(p));
    n->a = l.first;
    n->end = p->previous.end;
    return n;
}

/* An expression that is complete: no cover grammar left over */
static node_t *parse_full_expression(parser_t *p)
{
    p->first_error_position = 0;
    node_t *n = parse_expression(p);
    check_cover(p);
    return n;
}

static node_t *parse_full_assignment(parser_t *p)
{
    uint32_t before = p->first_error_position;
    p->first_error_position = 0;
    node_t *n = parse_assignment(p);
    check_cover(p);
    p->first_error_position = before;
    return n;
}

/* Expressions as patterns: destructuring assignment, and arrow parameters */
static node_t *to_pattern(parser_t *p, node_t *n, bool binding)
{
    switch (n->kind)
    {
    case N_IDENT:
        if (p->strict && (n->value == p->a_eval || n->value == p->a_arguments))
            parse_error(p, n->start, "Unexpected eval or arguments in strict mode");
        return n;
    case N_MEMBER:
    case N_INDEX:
    case N_PRIVATE_MEMBER:
        if (binding || (n->flags & FLAG_OPTIONAL))
            parse_error(p, n->start, "Invalid destructuring assignment target");
        return n;
    case N_ASSIGN:
        if (n->op != '=' || (n->flags & FLAG_PARENS))
            break;
        {
            node_t *d = node_new(p, N_DEFAULT, n->start);
            d->a = to_pattern(p, n->a, binding);
            d->b = n->b;
            d->end = n->end;
            return d;
        }
    case N_DEFAULT:
        return n;
    case N_ARRAY:
    {
        if (n->flags & FLAG_PARENS)
            break;
        node_t *r = node_new(p, N_ARRAY_PATTERN, n->start);
        list_t l = {0, 0};
        for (node_t *e = n->a, *following; e; e = following)
        {
            following = e->next;
            if (e->kind == N_HOLE)
            {
                list_add(&l, e);
                continue;
            }
            if (e->kind == N_SPREAD)
            {
                if (following || (e->flags & FLAG_TAIL))
                    parse_error(p, e->start, "Rest element must be last element");
                if (e->a->kind == N_ASSIGN)
                    parse_error(p, e->start, "Invalid destructuring assignment target");
                node_t *rest = node_new(p, N_REST, e->start);
                rest->a = to_pattern(p, e->a, binding);
                list_add(&l, rest);
                continue;
            }
            list_add(&l, to_pattern(p, e, binding));
        }
        r->a = l.first;
        r->end = n->end;
        return r;
    }
    case N_OBJECT:
    {
        if (n->flags & FLAG_PARENS)
            break;
        node_t *r = node_new(p, N_OBJECT_PATTERN, n->start);
        list_t l = {0, 0};
        for (node_t *e = n->a, *following; e; e = following)
        {
            following = e->next;
            if (e->op == PROP_SPREAD)
            {
                if (following)
                    parse_error(p, e->start, "Rest element must be last element");
                if (e->a->kind != N_IDENT && (binding || !simple_target(e->a)))
                    parse_error(
                        p, e->start,
                        "`...` must be followed by an assignable reference in assignment contexts");
                node_t *rest = node_new(p, N_REST, e->start);
                rest->a = to_pattern(p, e->a, binding);
                list_add(&l, rest);
                continue;
            }
            if (e->op == PROP_METHOD || e->op == PROP_GET || e->op == PROP_SET)
                parse_error(p, e->start, "Invalid destructuring assignment target");
            e->op = PROP_INIT;
            e->b = to_pattern(p, e->b, binding);
            list_add(&l, e);
        }
        r->a = l.first;
        r->end = n->end;
        return r;
    }
    default:
        break;
    }
    parse_error(p, n->start,
                binding ? "Invalid destructuring target"
                        : "Invalid destructuring assignment target");
}

/* Binding patterns of declarations and parameters */

static node_t *parse_binding_element(parser_t *p)
{
    node_t *target = parse_binding_target(p);
    if (is(p, '='))
    {
        next(p);
        node_t *d = node_new(p, N_DEFAULT, target->start);
        d->a = target;
        d->b = parse_full_assignment(p);
        d->end = p->previous.end;
        return d;
    }
    return target;
}

static node_t *parse_binding_target(parser_t *p)
{
    uint32_t start = p->token.start;
    enter(p);
    node_t *n;
    if (is(p, '['))
    {
        next(p);
        n = node_new(p, N_ARRAY_PATTERN, start);
        list_t l = {0, 0};
        while (!is(p, ']'))
        {
            if (is(p, ','))
            {
                list_add(&l, node_new(p, N_HOLE, p->token.start));
                next(p);
                continue;
            }
            if (is(p, T_ELLIPSIS))
            {
                node_t *rest = node_new(p, N_REST, p->token.start);
                next(p);
                rest->a = parse_binding_target(p);
                list_add(&l, rest);
                if (!is(p, ']'))
                    parse_error(p, rest->start, "Rest element must be last element");
                break;
            }
            list_add(&l, parse_binding_element(p));
            if (!is(p, ']'))
                expect(p, ',');
        }
        expect(p, ']');
        n->a = l.first;
    }
    else if (is(p, '{'))
    {
        next(p);
        n = node_new(p, N_OBJECT_PATTERN, start);
        list_t l = {0, 0};
        while (!is(p, '}'))
        {
            if (is(p, T_ELLIPSIS))
            {
                node_t *rest = node_new(p, N_REST, p->token.start);
                next(p);
                uint32_t at = p->token.start;
                rest->a = ident_node(p, identifier(p), at);
                list_add(&l, rest);
                if (!is(p, '}'))
                    parse_error(p, rest->start, "Rest element must be last element");
                break;
            }
            node_t *prop = node_new(p, N_PROPERTY, p->token.start);
            token_t name_token = p->token;
            node_t *key = parse_property_name(p, false);
            prop->a = key;
            prop->flags |= key->flags & FLAG_COMPUTED;
            if (eat(p, ':'))
                prop->b = parse_binding_element(p);
            else
            {
                if (name_token.type != T_IDENT || (key->flags & FLAG_COMPUTED))
                    unexpected(p);
                token_t saved = p->token;
                p->token = name_token;
                bool ok = identifier_here(p);
                p->token = saved;
                if (!ok ||
                    (name_token.escaped && name_token.keyword && name_token.keyword < K_IMPLEMENTS))
                    parse_error(p, name_token.start, "Unexpected token '%v'", name_token.value);
                node_t *id = node_new(p, N_IDENT, name_token.start);
                id->value = name_token.value;
                id->scope = p->scope;
                id->function = p->function;
                id->end = name_token.end;
                if (is(p, '='))
                {
                    next(p);
                    node_t *d = node_new(p, N_DEFAULT, id->start);
                    d->a = id;
                    d->b = parse_full_assignment(p);
                    prop->b = d;
                }
                else
                    prop->b = id;
            }
            prop->end = p->previous.end;
            list_add(&l, prop);
            if (!is(p, '}'))
                expect(p, ',');
        }
        expect(p, '}');
        n->a = l.first;
    }
    else
    {
        value_t name = identifier(p);
        n = ident_node(p, name, start);
    }
    n->end = p->previous.end;
    leave(p);
    return n;
}

static bool pattern_is_identifier(node_t *n)
{
    return n->kind == N_IDENT;
}

/* Parameters, from after ( to after ) */
static void parse_parameters(parser_t *p, function_info_t *f)
{
    list_t l = {0, 0};
    bool in_parameters = p->in_parameters;
    p->in_parameters = true;
    uint32_t count = 0;
    bool counting = true;
    while (!is(p, ')'))
    {
        node_t *e;
        if (is(p, T_ELLIPSIS))
        {
            e = node_new(p, N_REST, p->token.start);
            next(p);
            e->a = parse_binding_target(p);
            if (is(p, '='))
                parse_error(p, p->token.start, "Rest parameter may not have a default initializer");
            f->flags &= ~FUNCTION_SIMPLE;
            list_add(&l, e);
            if (!is(p, ')'))
                parse_error(p, e->start, "Rest parameter must be last formal parameter");
            break;
        }
        e = parse_binding_element(p);
        if (!pattern_is_identifier(e))
        {
            f->flags &= ~FUNCTION_SIMPLE;
            if (e->kind == N_DEFAULT)
                counting = false;
        }
        if (counting)
            ++count;
        list_add(&l, e);
        if (!is(p, ')'))
            expect(p, ',');
    }
    next(p);
    p->in_parameters = in_parameters;
    f->params = l.first;
    f->param_count = count;
    for (node_t *e = f->params; e; e = e->next)
        declare_pattern(p, e, B_PARAMETER);
}

/* Errors of parameters that depend on the body: strictness and duplicates */
static void check_parameters(parser_t *p, function_info_t *f)
{
    bool strict = (f->flags & FUNCTION_STRICT) != 0;
    bool simple = (f->flags & FUNCTION_SIMPLE) != 0;
    if ((f->flags & FUNCTION_DUPLICATE_PARAMS) &&
        (strict || !simple || (f->flags & (FUNCTION_ARROW | FUNCTION_METHOD))))
        parse_error(p, f->start, "Duplicate parameter name not allowed in this context");
    if (strict)
        for (binding_t *b = f->scope->bindings; b; b = b->next)
            if (b->kind == B_PARAMETER && (b->name == p->a_eval || b->name == p->a_arguments))
                parse_error(p, f->start, "Unexpected eval or arguments in strict mode");
    if (strict && !(f->flags & FUNCTION_STRICT_BEFORE))
        for (binding_t *b = f->scope->bindings; b; b = b->next)
        {
            /* Names that only strict code reserves */
            string_t *s = string_of(b->name);
            static const char *const words[] = {"implements", "interface", "let",
                                                "package",    "private",   "protected",
                                                "public",     "static",    "yield"};
            for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); ++i)
                if (str_is_ascii_word(p->js, v_string(s), words[i]))
                    parse_error(p, f->start, "Unexpected strict mode reserved word");
        }
}

/* The body of a function, from { to after }; directives can make it strict */
static node_t *parse_function_body(parser_t *p, function_info_t *f)
{
    expect(p, '{');
    if (!(f->flags & FUNCTION_SIMPLE))
    {
        p->scope = scope_new(p, SCOPE_BODY);
        f->body_scope = p->scope;
    }
    if (f->flags & FUNCTION_STRICT)
        f->flags |= FUNCTION_STRICT_BEFORE;
    list_t l = {0, 0};
    bool prologue = true;
    while (!is(p, '}'))
    {
        if (is(p, T_EOF))
            unexpected(p);
        if (prologue)
        {
            if (is(p, T_STRING))
            {
                token_t t = p->token;
                token_t after;
                lex_peek(p, &after);
                bool alone = after.type == ';' || after.type == '}' || after.newline_before;
                if (alone && after.type != '(' && after.type != '[' && after.type != '.' &&
                    after.type != '+')
                {
                    if (t.end - t.start == 12 && !p->strict &&
                        str_is_ascii_word(p->js, t.value, "use strict") &&
                        (p->source[t.start + 1] != '\\'))
                    {
                        bool plain = true;
                        for (uint32_t i = t.start + 1; i + 1 < t.end; ++i)
                            if (p->source[i] == '\\')
                                plain = false;
                        if (plain)
                        {
                            if (!(f->flags & FUNCTION_SIMPLE))
                                parse_error(p, t.start,
                                            "Illegal 'use strict' directive in function with "
                                            "non-simple parameter list");
                            p->strict = true;
                            f->flags |= FUNCTION_STRICT | FUNCTION_USE_STRICT;
                            /* Directives before it are checked too */
                            for (node_t *d = l.first; d; d = d->next)
                                if (d->flags & FLAG_OCTAL)
                                    parse_error(
                                        p, d->start,
                                        "Octal escape sequences are not allowed in strict mode.");
                        }
                    }
                    node_t *s = parse_statement_list_item(p);
                    s->flags |= FLAG_DIRECTIVE;
                    if (t.octal)
                        s->flags |= FLAG_OCTAL;
                    list_add(&l, s);
                    continue;
                }
            }
            prologue = false;
        }
        list_add(&l, parse_statement_list_item(p));
    }
    next(p);
    f->end = p->previous.end;
    return l.first;
}

/* After the name: parameters and body */
static void parse_function_rest(parser_t *p, function_info_t *f, node_t *node)
{
    expect(p, '(');
    parse_parameters(p, f);
    f->body = parse_function_body(p, f);
    check_parameters(p, f);
    annex_b_functions(p, f);
    if (f->self_binding)
        check_binding_name(p, f->self_binding->name, node->start);
    f->end = p->previous.end;
    node->end = f->end;
}

static node_t *parse_function(parser_t *p, bool declaration, bool async, uint32_t start)
{
    next(p); /* function */
    uint32_t flags = async ? FUNCTION_ASYNC : 0;
    if (eat(p, '*'))
        flags |= FUNCTION_GENERATOR;
    value_t name = V_UNDEFINED;
    uint32_t name_at = p->token.start;
    if (is(p, T_IDENT) && !is(p, '('))
    {
        /* The name of an expression follows the rules of its own body for yield and await;
           a declaration those of the place it is in */
        if (declaration)
            name = identifier(p);
        else
        {
            uint32_t saved_flags = p->function->flags;
            p->function->flags = (p->function->flags & ~(FUNCTION_GENERATOR | FUNCTION_ASYNC)) |
                                 (flags & (FUNCTION_GENERATOR | FUNCTION_ASYNC));
            bool module = p->module;
            if (!(flags & FUNCTION_ASYNC))
                p->module = false;
            name = identifier(p);
            p->module = module;
            p->function->flags = saved_flags;
        }
    }
    else if (declaration && !p->default_export)
        unexpected(p);
    node_t *n = node_new(p, N_FUNCTION, start);
    if (declaration)
    {
        n->flags |= FLAG_DECLARATION;
        if (name != V_UNDEFINED)
        {
            node_t *id = ident_node(p, name, name_at);
            bool top = p->scope == var_scope(p) || p->scope->kind == SCOPE_SCRIPT ||
                       p->scope == p->top_block;
            check_binding_name(p, name, name_at);
            binding_t *b;
            if (top)
                b = declare_var(p, name, name_at, B_FUNCTION);
            else
            {
                if (p->strict || (flags & (FUNCTION_ASYNC | FUNCTION_GENERATOR)))
                    b = declare_lexical(p, name, name_at, B_LET);
                else
                    b = declare_lexical(p, name, name_at, B_FUNCTION);
            }
            b->declaration = n;
            n->a = id;
        }
        else
        {
            /* export default function () {} */
            binding_t *b = declare_var(p, p->a_default_binding, start, B_FUNCTION);
            b->declaration = n;
        }
    }
    context_t c;
    context_save(p, &c);
    function_info_t *f = function_begin(p, flags | (declaration ? FUNCTION_DECLARATION : 0), start);
    if (name != V_UNDEFINED)
        f->name = name;
    else if (declaration)
        f->name = p->js->names[A_default];
    n->function = f;
    f->node = n;
    if (!declaration && name != V_UNDEFINED)
    {
        /* The name of a function expression is in a scope of its own around the function */
        scope_t *outer = scope_new(p, SCOPE_BLOCK);
        outer->parent = f->scope->parent;
        f->scope->parent = outer;
        f->self_binding = binding_add(p, outer, name, B_CALLEE);
        p->scope = f->scope;
    }
    parse_function_rest(p, f, n);
    context_restore(p, &c);
    if (declaration && name != V_UNDEFINED && p->strict == false && (f->flags & FUNCTION_STRICT))
        check_binding_name(p, name, name_at);
    if (declaration && !p->strict && !(flags & (FUNCTION_ASYNC | FUNCTION_GENERATOR)) &&
        p->scope != var_scope(p) && p->scope->kind != SCOPE_SCRIPT && name != V_UNDEFINED)
    {
        /* Annex B: also a var at the top, if nothing there is in the way */
        n->next_function = p->function->annex_b;
        p->function->annex_b = n;
        n->scope = p->scope;
    }
    return n;
}

/* Classes */

static void declare_private(parser_t *p, class_info_t *ci, value_t name, int kind, bool is_static,
                            uint32_t at)
{
    binding_t *b = scope_find(ci->scope, name);
    if (b)
    {
        bool pair = b->is_static == is_static &&
                    ((b->private_kind == 2 && kind == 3) || (b->private_kind == 3 && kind == 2));
        if (!pair)
            parse_error(p, at, "Identifier '%v' has already been declared", name);
        b->private_kind = 4;
        return;
    }
    b = binding_add(p, ci->scope, name, B_PRIVATE);
    b->private_kind = (uint8_t)kind;
    b->is_static = is_static;
    if (kind && !is_static)
        ci->has_private_methods = true;
}

static function_info_t *class_initializer(parser_t *p, class_info_t *ci, uint32_t flags,
                                          uint32_t start)
{
    /* A function around field initializers; its parent is where the class is */
    context_t c;
    context_save(p, &c);
    function_info_t *f = function_begin(p, flags | FUNCTION_METHOD | FUNCTION_STRICT, start);
    f->class_info = ci;
    (void)function_node(p, f, start);
    context_restore(p, &c);
    return f;
}

static node_t *parse_class(parser_t *p, bool declaration)
{
    uint32_t start = p->token.start;
    next(p); /* class */
    bool strict = p->strict;
    p->strict = true;
    node_t *n = node_new(p, N_CLASS, start);
    class_info_t *ci = arena_alloc(p, sizeof(class_info_t));
    n->class_info = ci;
    value_t name = V_UNDEFINED;
    binding_t *outer_binding = 0;
    uint32_t name_at = p->token.start;
    if (is(p, T_IDENT) && !is_keyword(p, K_EXTENDS))
    {
        name = identifier(p);
        check_binding_name(p, name, name_at);
        if (name == p->js->names[A_let])
            parse_error(p, name_at, "let is disallowed as a lexically bound name");
    }
    else if (declaration && !p->default_export)
        unexpected(p);
    if (declaration)
    {
        n->flags |= FLAG_DECLARATION;
        if (name != V_UNDEFINED)
        {
            p->strict = strict;
            outer_binding = declare_lexical(p, name, name_at, B_CLASS);
            p->strict = true;
        }
    }
    scope_t *outer = p->scope;
    p->scope = scope_new(p, SCOPE_CLASS);
    ci->scope = p->scope;
    if (name != V_UNDEFINED)
    {
        ci->name = ident_node(p, name, name_at);
        ci->name_binding = binding_add(p, ci->scope, name, B_CONST);
        ci->name_binding->kind = B_CLASS;
    }
    if (is_keyword(p, K_EXTENDS))
    {
        next(p);
        ci->heritage = parse_lhs(p);
    }
    expect(p, '{');
    /* Private names are declared first: methods may use them before their declarations */
    list_t l = {0, 0};
    while (!is(p, '}'))
    {
        if (eat(p, ';'))
            continue;
        uint32_t element_start = p->token.start;
        node_t *e = node_new(p, N_PROPERTY, element_start);
        bool is_static = false;
        if (is_word(p, p->a_static))
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type != '(' && after.type != '=' && after.type != ';' && after.type != '}')
            {
                next(p);
                is_static = true;
                e->flags |= FLAG_STATIC;
                if (is(p, '{'))
                {
                    /* static { ... }: a function of its own, run with the class as this */
                    function_info_t *f =
                        class_initializer(p, ci, FUNCTION_STATIC_INIT, p->token.start);
                    context_t c;
                    context_save(p, &c);
                    p->function = f;
                    p->scope = f->scope;
                    p->labels = 0;
                    p->loop_depth = p->switch_depth = 0;
                    p->in_class_field = true;
                    next(p);
                    list_t body = {0, 0};
                    while (!is(p, '}'))
                        list_add(&body, parse_statement_list_item(p));
                    next(p);
                    f->body = body.first;
                    annex_b_functions(p, f);
                    f->end = p->previous.end;
                    f->node->end = f->end;
                    context_restore(p, &c);
                    e->op = PROP_STATIC_BLOCK;
                    e->b = f->node;
                    e->end = p->previous.end;
                    list_add(&l, e);
                    continue;
                }
            }
        }
        uint32_t flags = 0;
        int kind = PROP_METHOD;
        bool accessor_or_async = false;
        if (is_word(p, p->a_async) || is_word(p, p->a_get) || is_word(p, p->a_set))
        {
            token_t after;
            lex_peek(p, &after);
            bool name_next = after.type == T_IDENT || after.type == T_STRING ||
                             after.type == T_NUMBER || after.type == T_BIGINT ||
                             after.type == '[' || after.type == '*' || after.type == T_PRIVATE;
            if (name_next && !after.newline_before)
            {
                value_t word = p->token.value;
                next(p);
                accessor_or_async = true;
                if (word == p->a_async)
                {
                    flags |= FUNCTION_ASYNC;
                    if (eat(p, '*'))
                        flags |= FUNCTION_GENERATOR;
                }
                else if (word == p->a_get)
                    flags |= FUNCTION_GETTER, kind = PROP_GET;
                else
                    flags |= FUNCTION_SETTER, kind = PROP_SET;
            }
            else if (name_next && after.newline_before && p->token.value != p->a_async)
            {
                value_t word = p->token.value;
                next(p);
                accessor_or_async = true;
                if (word == p->a_get)
                    flags |= FUNCTION_GETTER, kind = PROP_GET;
                else
                    flags |= FUNCTION_SETTER, kind = PROP_SET;
            }
        }
        if (!accessor_or_async && eat(p, '*'))
            flags |= FUNCTION_GENERATOR;
        token_t key_token = p->token;
        node_t *key = parse_property_name(p, true);
        e->a = key;
        e->flags |= key->flags & FLAG_COMPUTED;
        bool is_private = key->kind == N_PRIVATE_NAME;
        if (is_private)
            e->flags |= FLAG_PRIVATE;
        bool named_constructor = !(key->flags & FLAG_COMPUTED) && key->kind == N_STRING &&
                                 str_is_ascii_word(p->js, key->value, "constructor");
        bool named_prototype = !(key->flags & FLAG_COMPUTED) && key->kind == N_STRING &&
                               str_is_ascii_word(p->js, key->value, "prototype");
        if (is(p, '(') || flags)
        {
            e->op = kind;
            if (named_constructor && !is_static)
            {
                if (flags)
                    parse_error(p, key_token.start, "Class constructor may not be a%s",
                                (flags & FUNCTION_GETTER)   ? " getter"
                                : (flags & FUNCTION_SETTER) ? " setter"
                                : (flags & FUNCTION_ASYNC)  ? "n async method"
                                                            : " generator");
                if (ci->constructor)
                    parse_error(p, key_token.start, "A class may only have one constructor");
                uint32_t cflags = FUNCTION_CONSTRUCTOR | (ci->heritage ? FUNCTION_DERIVED : 0);
                node_t *m = parse_method(p, cflags, key, element_start);
                m->function->class_info = ci;
                m->function->name = name != V_UNDEFINED ? name : p->js->names[A_empty];
                ci->constructor = m;
                continue;
            }
            if (is_static && named_prototype)
                parse_error(p, key_token.start,
                            "Classes may not have a static property named 'prototype'");
            if (is_private)
                declare_private(p, ci, key->value,
                                kind == PROP_GET   ? 2
                                : kind == PROP_SET ? 3
                                                   : 1,
                                is_static, key_token.start);
            e->b = parse_method(p, flags, key, element_start);
        }
        else
        {
            /* A field */
            if (named_constructor ||
                (is_private && str_is_ascii_word(p->js, key->value, "#constructor")))
                parse_error(p, key_token.start, "Classes may not have a field named 'constructor'");
            if (is_static && named_prototype)
                parse_error(p, key_token.start,
                            "Classes may not have a static property named 'prototype'");
            if (is_private)
                declare_private(p, ci, key->value, 0, is_static, key_token.start);
            e->op = PROP_FIELD;
            function_info_t *f;
            if (is_static)
                f = class_initializer(p, ci, FUNCTION_STATIC_INIT, element_start);
            else
            {
                if (!ci->fields)
                    ci->fields = class_initializer(p, ci, FUNCTION_FIELDS, element_start);
                f = ci->fields;
            }
            if (key->flags & FLAG_COMPUTED)
            {
                /* The key is computed with the class; the initializer reads it from a hidden
                   binding of the class scope */
                e->binding = binding_add(p, ci->scope, V_UNDEFINED, B_SPECIAL);
            }
            if (eat(p, '='))
            {
                context_t c;
                context_save(p, &c);
                p->function = f;
                p->scope = f->scope;
                p->in_class_field = true;
                p->labels = 0;
                e->c = parse_full_assignment(p);
                context_restore(p, &c);
            }
            if (is_static)
                e->b = f->node;
            semicolon(p);
        }
        e->end = p->previous.end;
        list_add(&l, e);
    }
    next(p);
    ci->elements = l.first;
    if (ci->name_binding)
        ci->name_binding->ready_at = p->previous.end;
    if (outer_binding)
        outer_binding->ready_at = p->previous.end;
    p->scope = outer;
    p->strict = strict;
    n->end = p->previous.end;
    if (name != V_UNDEFINED)
        n->value = name;
    return n;
}

/* Statements */

static node_t *parse_block(parser_t *p)
{
    node_t *n = node_new(p, N_BLOCK, p->token.start);
    expect(p, '{');
    scope_t *outer = p->scope;
    p->scope = scope_new(p, SCOPE_BLOCK);
    n->scope = p->scope;
    list_t l = {0, 0};
    while (!is(p, '}'))
    {
        if (is(p, T_EOF))
            unexpected(p);
        list_add(&l, parse_statement_list_item(p));
    }
    next(p);
    n->a = l.first;
    p->scope = outer;
    n->end = p->previous.end;
    return n;
}

/* Annex B: sloppy code may give if a plain function declaration as its body, which then
   works as if it were in a block of its own */
static node_t *if_body(parser_t *p)
{
    token_t after;
    if (p->strict || !is_keyword(p, K_FUNCTION))
        return parse_statement(p);
    lex_peek(p, &after);
    if (after.type == '*')
        return parse_statement(p);
    node_t *n = node_new(p, N_BLOCK, p->token.start);
    scope_t *outer = p->scope;
    p->scope = scope_new(p, SCOPE_BLOCK);
    n->scope = p->scope;
    n->a = parse_function(p, true, false, p->token.start);
    p->scope = outer;
    n->end = p->previous.end;
    return n;
}

/* var, let and const declarations; in for heads without the semicolon */
static node_t *parse_declarations(parser_t *p, int kind, bool for_head)
{
    node_t *n = node_new(p, N_VAR, p->token.start);
    n->op = kind;
    next(p); /* var, let or const */
    list_t l = {0, 0};
    binding_kind_t bk = kind == K_VAR ? B_VAR : kind == K_LET ? B_LET : B_CONST;
    for (;;)
    {
        node_t *d = node_new(p, N_DECLARATOR, p->token.start);
        d->a = parse_binding_target(p);
        if (eat(p, '='))
            d->b = parse_full_assignment(p);
        else if (!for_head)
        {
            if (kind == K_CONST)
                parse_error(p, p->token.start, "Missing initializer in const declaration");
            if (d->a->kind != N_IDENT)
                parse_error(p, p->token.start, "Missing initializer in destructuring declaration");
        }
        d->end = p->previous.end;
        list_add(&l, d);
        declare_pattern(p, d->a, bk);
        if (!eat(p, ','))
            break;
    }
    n->a = l.first;
    n->end = p->previous.end;
    return n;
}

/* let is a declaration when a binding follows */
static bool let_declaration(parser_t *p, bool statement_position)
{
    if (!is_word(p, p->js->names[A_let]))
        return false;
    token_t after;
    lex_peek(p, &after);
    if (after.type == '[' || after.type == '{')
        return true;
    if (after.type == T_IDENT)
    {
        if (statement_position && after.newline_before)
            return false;
        if (after.keyword == K_IN || after.keyword == K_INSTANCEOF)
            return false;
        if (after.keyword && after.keyword < K_IMPLEMENTS && after.keyword != K_YIELD &&
            after.keyword != K_AWAIT)
            return after.keyword == K_LET ? true : false;
        return true;
    }
    return false;
}

typedef struct label
{
    struct label *next;
    value_t name;
    bool loop;
} label_t;

static node_t *loop_body(parser_t *p)
{
    ++p->loop_depth;
    node_t *body = parse_statement(p);
    --p->loop_depth;
    return body;
}

static void check_for_declaration_target(parser_t *p, node_t *decl, bool of)
{
    if (decl->a->next)
        parse_error(p, decl->start,
                    "Invalid left-hand side in for-%s loop: Must have a single binding.",
                    of ? "of" : "in");
    if (decl->a->b)
    {
        /* for (var x = 1 in o) is allowed in sloppy code for a plain var */
        if (of || p->strict || decl->op != K_VAR || decl->a->a->kind != N_IDENT)
            parse_error(p, decl->start,
                        "for-%s loop variable declaration may not have an initializer.",
                        of ? "of" : "in");
    }
}

static node_t *parse_for(parser_t *p)
{
    uint32_t start = p->token.start;
    next(p); /* for */
    bool await = false;
    if (is_keyword(p, K_AWAIT))
    {
        if (!in_async(p))
            unexpected(p);
        next(p);
        await = true;
    }
    expect(p, '(');
    scope_t *outer = p->scope;
    p->scope = scope_new(p, SCOPE_BLOCK);
    scope_t *head_scope = p->scope;
    node_t *init = 0;
    bool allow_in = p->allow_in;
    if (is(p, ';'))
        ;
    else
    {
        p->allow_in = false;
        token_t first = p->token;
        if (is_keyword(p, K_VAR) || is_keyword(p, K_CONST) || let_declaration(p, false))
        {
            int kind = is_keyword(p, K_VAR) ? K_VAR : is_keyword(p, K_CONST) ? K_CONST : K_LET;
            init = parse_declarations(p, kind, true);
        }
        else
        {
            p->first_error_position = 0;
            init = parse_expression(p);
            /* for (async of ...) is not allowed; for (let of ...) neither */
            if (init->kind == N_IDENT && first.value == p->a_async && !first.escaped &&
                is_word(p, p->a_of) && !await)
                parse_error(p, first.start,
                            "The left-hand side of a for-of loop may not be 'async'.");
            if (first.type == T_IDENT && first.value == p->js->names[A_let] && !first.escaped &&
                is_word(p, p->a_of))
                parse_error(p, first.start,
                            "The left-hand side of a for-of loop may not be 'let'.");
        }
        p->allow_in = allow_in;
    }
    node_t *n;
    bool of = is_word(p, p->a_of);
    if (init && (is_keyword(p, K_IN) || of))
    {
        if (await && !of)
            unexpected(p);
        n = node_new(p, N_FOR_IN, start);
        n->op = of ? (await ? 'a' : 'o') : K_IN;
        if (init->kind == N_VAR)
            check_for_declaration_target(p, init, of);
        else
        {
            if ((init->kind == N_OBJECT || init->kind == N_ARRAY) && !(init->flags & FLAG_PARENS))
                init = to_pattern(p, init, false);
            else
            {
                check_cover(p);
                check_simple_target(p, init,
                                    of ? "left-hand side in for-of loop"
                                       : "left-hand side in for-in loop");
            }
            p->first_error_position = 0;
        }
        next(p);
        n->a = init;
        n->b = of ? parse_full_assignment(p) : parse_full_expression(p);
        expect(p, ')');
        n->d = loop_body(p);
    }
    else
    {
        if (await)
            unexpected(p);
        if (init && init->kind != N_VAR)
            check_cover(p);
        if (init && init->kind == N_VAR)
            for (node_t *d = init->a; d; d = d->next)
                if (!d->b && (init->op == K_CONST || d->a->kind != N_IDENT))
                    parse_error(p, d->start,
                                init->op == K_CONST
                                    ? "Missing initializer in const declaration"
                                    : "Missing initializer in destructuring declaration");
        expect(p, ';');
        n = node_new(p, N_FOR, start);
        n->a = init;
        if (!is(p, ';'))
            n->b = parse_full_expression(p);
        expect(p, ';');
        if (!is(p, ')'))
            n->c = parse_full_expression(p);
        expect(p, ')');
        n->d = loop_body(p);
    }
    n->scope = head_scope;
    p->scope = outer;
    n->end = p->previous.end;
    return n;
}

static node_t *parse_switch(parser_t *p)
{
    node_t *n = node_new(p, N_SWITCH, p->token.start);
    next(p);
    expect(p, '(');
    n->a = parse_full_expression(p);
    expect(p, ')');
    expect(p, '{');
    scope_t *outer = p->scope;
    p->scope = scope_new(p, SCOPE_BLOCK);
    p->scope->switch_body = true;
    n->scope = p->scope;
    ++p->switch_depth;
    list_t cases = {0, 0};
    bool has_default = false;
    while (!is(p, '}'))
    {
        node_t *c = node_new(p, N_CASE, p->token.start);
        if (is_keyword(p, K_DEFAULT))
        {
            if (has_default)
                parse_error(p, p->token.start, "More than one default clause in switch statement");
            has_default = true;
            next(p);
        }
        else
        {
            if (!is_keyword(p, K_CASE))
                unexpected(p);
            next(p);
            c->a = parse_full_expression(p);
        }
        expect(p, ':');
        list_t body = {0, 0};
        while (!is(p, '}') && !is_keyword(p, K_CASE) && !is_keyword(p, K_DEFAULT))
        {
            if (is(p, T_EOF))
                unexpected(p);
            list_add(&body, parse_statement_list_item(p));
        }
        c->b = body.first;
        c->end = p->previous.end;
        list_add(&cases, c);
    }
    next(p);
    --p->switch_depth;
    n->b = cases.first;
    p->scope = outer;
    n->end = p->previous.end;
    return n;
}

static node_t *parse_try(parser_t *p)
{
    node_t *n = node_new(p, N_TRY, p->token.start);
    next(p);
    n->a = parse_block(p);
    if (is_keyword(p, K_CATCH))
    {
        next(p);
        scope_t *outer = p->scope;
        p->scope = scope_new(p, SCOPE_CATCH);
        n->scope = p->scope;
        if (eat(p, '('))
        {
            n->b = parse_binding_target(p);
            declare_pattern(p, n->b, B_CATCH);
            if (n->b->kind != N_IDENT)
                for (binding_t *b = p->scope->bindings; b; b = b->next)
                    b->is_static = true;   /* marks names from a pattern: var may not repeat them */
            p->scope->has_captured = true; /* used by declare_lexical: a parameter is there */
            expect(p, ')');
        }
        n->c = parse_block(p);
        p->scope->has_captured = false;
        for (binding_t *b = p->scope->bindings; b; b = b->next)
            b->is_static = false;
        p->scope = outer;
    }
    if (is_keyword(p, K_FINALLY))
    {
        next(p);
        n->d = parse_block(p);
    }
    if (!n->c && !n->d)
        parse_error(p, p->token.start, "Missing catch or finally after try");
    n->end = p->previous.end;
    return n;
}

static label_t *label_find(parser_t *p, value_t name)
{
    for (label_t *l = (label_t *)p->labels; l; l = l->next)
        if (l->name == name)
            return l;
    return 0;
}

/* A statement in the position of if and loop bodies: no declarations */
static node_t *parse_statement(parser_t *p)
{
    enter(p);
    token_t *t = &p->token;
    uint32_t start = t->start;
    node_t *n = 0;
    if (t->type == '{')
        n = parse_block(p);
    else if (t->type == ';')
    {
        n = node_new(p, N_EMPTY, start);
        next(p);
    }
    else if (t->type == T_IDENT && !t->escaped && t->keyword)
    {
        switch (t->keyword)
        {
        case K_VAR:
            n = parse_declarations(p, K_VAR, false);
            semicolon(p);
            break;
        case K_IF:
        {
            n = node_new(p, N_IF, start);
            next(p);
            expect(p, '(');
            n->a = parse_full_expression(p);
            expect(p, ')');
            n->b = if_body(p);
            if (is_keyword(p, K_ELSE))
            {
                next(p);
                n->c = if_body(p);
            }
            break;
        }
        case K_FOR:
            n = parse_for(p);
            break;
        case K_WHILE:
            n = node_new(p, N_WHILE, start);
            next(p);
            expect(p, '(');
            n->a = parse_full_expression(p);
            expect(p, ')');
            n->b = loop_body(p);
            break;
        case K_DO:
            n = node_new(p, N_DO, start);
            next(p);
            n->a = loop_body(p);
            if (!is_keyword(p, K_WHILE))
                unexpected(p);
            next(p);
            expect(p, '(');
            n->b = parse_full_expression(p);
            expect(p, ')');
            eat(p, ';'); /* always optional after do-while */
            break;
        case K_CONTINUE:
        case K_BREAK:
        {
            bool is_break = t->keyword == K_BREAK;
            n = node_new(p, is_break ? N_BREAK : N_CONTINUE, start);
            next(p);
            if (is(p, T_IDENT) && !p->token.newline_before &&
                (p->token.keyword == K_NONE || identifier_here(p)))
            {
                value_t name = identifier(p);
                label_t *l = label_find(p, name);
                if (!l)
                    parse_error(p, start, "Undefined label '%v'", name);
                if (!is_break && !l->loop)
                    parse_error(
                        p, start,
                        "Illegal continue statement: '%v' does not denote an iteration statement",
                        name);
                n->value = name;
            }
            else if (is_break ? !p->loop_depth && !p->switch_depth : !p->loop_depth)
                parse_error(p, start,
                            is_break
                                ? "Illegal break statement"
                                : "Illegal continue statement: no surrounding iteration statement");
            semicolon(p);
            break;
        }
        case K_RETURN:
        {
            function_info_t *f = p->function;
            if ((f->flags & (FUNCTION_SCRIPT | FUNCTION_EVAL_CODE | FUNCTION_STATIC_INIT)) &&
                !p->input->function)
                parse_error(p, start, "Illegal return statement");
            n = node_new(p, N_RETURN, start);
            next(p);
            if (!is(p, ';') && !is(p, '}') && !is(p, T_EOF) && !p->token.newline_before)
                n->a = parse_full_expression(p);
            semicolon(p);
            break;
        }
        case K_WITH:
            if (p->strict)
                parse_error(p, start, "Strict mode code may not include a with statement");
            n = node_new(p, N_WITH, start);
            next(p);
            expect(p, '(');
            n->a = parse_full_expression(p);
            expect(p, ')');
            {
                scope_t *outer = p->scope;
                p->scope = scope_new(p, SCOPE_WITH);
                p->scope->with_binding = binding_add(p, p->scope, V_UNDEFINED, B_SPECIAL);
                n->scope = p->scope;
                n->b = parse_statement(p);
                p->scope = outer;
            }
            p->function->flags |= FUNCTION_WITH;
            break;
        case K_SWITCH:
            n = parse_switch(p);
            break;
        case K_THROW:
            n = node_new(p, N_THROW, start);
            next(p);
            if (p->token.newline_before)
                parse_error(p, start, "Illegal newline after throw");
            n->a = parse_full_expression(p);
            semicolon(p);
            break;
        case K_TRY:
            n = parse_try(p);
            break;
        case K_DEBUGGER:
            n = node_new(p, N_DEBUGGER, start);
            next(p);
            semicolon(p);
            break;
        case K_FUNCTION:
            /* Sloppy code allows a plain function as the body of if */
            parse_error(p, start,
                        p->strict
                            ? "In strict mode code, functions can only be declared at top level or "
                              "inside a block."
                            : "In non-strict mode code, functions can only be declared at top "
                              "level, inside a block, or as the body of an if statement.");
        case K_CLASS:
        case K_CONST:
        case K_ENUM:
        case K_IMPORT:
        case K_EXPORT:
            if (t->keyword == K_IMPORT)
            {
                token_t after;
                lex_peek(p, &after);
                if (after.type == '(' || after.type == '.')
                    break;
            }
            unexpected(p);
        default:
            break;
        }
    }
    if (!n && let_declaration(p, true) && is_word(p, p->js->names[A_let]))
    {
        token_t after;
        lex_peek(p, &after);
        if (after.type == '[')
            parse_error(p, start,
                        "Lexical declaration cannot appear in a single-statement context");
    }
    if (!n)
    {
        /* A label, or an expression */
        if (t->type == T_IDENT && identifier_here(p) && !(t->value == p->a_async && 0))
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type == ':')
            {
                value_t name = identifier(p);
                next(p); /* : */
                if (label_find(p, name))
                    parse_error(p, start, "Label '%v' has already been declared", name);
                label_t l;
                l.name = name;
                l.next = (label_t *)p->labels;
                l.loop = is_keyword(p, K_FOR) || is_keyword(p, K_WHILE) || is_keyword(p, K_DO);
                p->labels = (node_t *)&l;
                n = node_new(p, N_LABEL, start);
                n->value = name;
                if (is_keyword(p, K_FUNCTION))
                {
                    if (p->strict)
                        parse_error(p, p->token.start,
                                    "In strict mode code, functions can only be declared at top "
                                    "level or inside a block.");
                    /* Labelled function declarations: sloppy code only */
                    n->a = parse_function(p, true, false, p->token.start);
                    if (n->a->function->flags & (FUNCTION_GENERATOR | FUNCTION_ASYNC))
                        unexpected(p);
                }
                else
                {
                    /* Labels on labels of loops make them loop labels too */
                    if (is(p, T_IDENT) && !is_keyword(p, K_FOR))
                    {
                        token_t a2;
                        lex_peek(p, &a2);
                        if (a2.type == ':')
                            l.loop = true; /* checked again by the inner label */
                    }
                    n->a = parse_statement(p);
                }
                p->labels = (node_t *)l.next;
                n->end = p->previous.end;
                leave(p);
                return n;
            }
        }
        if (is_word(p, p->a_async) && !p->token.escaped)
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type == T_IDENT && after.keyword == K_FUNCTION && !after.newline_before)
                parse_error(
                    p, start,
                    "Async functions can only be declared at the top level or inside a block.");
        }
        n = node_new(p, N_EXPRESSION, start);
        n->a = parse_full_expression(p);
        semicolon(p);
    }
    n->end = p->previous.end;
    leave(p);
    return n;
}

/* Statements and declarations: what blocks and bodies hold */
/* Modules */

static bool module_top(parser_t *p)
{
    return p->module && (p->function->flags & FUNCTION_SCRIPT) && p->scope == p->function->scope;
}

/* A string literal as an atom */
static value_t module_string(parser_t *p)
{
    if (!is(p, T_STRING))
        unexpected(p);
    value_t v = atom_of(p->js, p->token.value);
    if (v == V_EXCEPTION)
        parse_error(p, p->token.start, "Out of memory");
    next(p);
    return v;
}

/* ModuleExportName: an IdentifierName or a string */
static value_t module_export_name(parser_t *p)
{
    if (is(p, T_STRING))
        return module_string(p);
    if (!is(p, T_IDENT))
        unexpected(p);
    value_t v = p->token.value;
    next(p);
    return v;
}

static module_entry_t *entry_add(parser_t *p, int kind, uint32_t at)
{
    module_entry_t *e = arena_alloc(p, sizeof(module_entry_t));
    e->kind = (uint8_t)kind;
    e->request = -1;
    e->export_name = e->import_name = e->local_name = V_UNDEFINED;
    e->at = at;
    *p->entries_end = e;
    p->entries_end = &e->next;
    ++p->entry_count;
    return e;
}

/* from 'specifier' with { type: 'json' }: the index of the request */
static int32_t module_from(parser_t *p, bool need_from)
{
    if (need_from)
    {
        if (!is_word(p, p->a_from))
            unexpected(p);
        next(p);
    }
    value_t specifier = module_string(p);
    value_t type = V_UNDEFINED;
    if (is_keyword(p, K_WITH) || (is_word(p, p->a_assert) && !p->token.newline_before))
    {
        next(p);
        expect(p, '{');
        while (!is(p, '}'))
        {
            value_t key = module_export_name(p);
            expect(p, ':');
            value_t v = module_string(p);
            if (key == p->a_type)
                type = v;
            if (!eat(p, ','))
                break;
        }
        expect(p, '}');
    }
    int32_t index = 0;
    for (module_request_t *r = p->requests; r; r = r->next, ++index)
        if (r->specifier == specifier && r->type == type)
            break;
    if ((uint32_t)index == p->request_count)
    {
        module_request_t *r = arena_alloc(p, sizeof(module_request_t));
        r->specifier = specifier;
        r->type = type;
        *p->requests_end = r;
        p->requests_end = &r->next;
        ++p->request_count;
    }
    /* The entries of this declaration */
    for (module_entry_t *e = p->entries; e; e = e->next)
        if (e->request == -1 && e->kind != ENTRY_EXPORT)
            e->request = index;
    return index;
}

static void import_binding(parser_t *p, value_t local, uint32_t at, value_t imported)
{
    check_binding_name(p, local, at);
    binding_t *b = declare_lexical(p, local, at, B_CONST);
    module_entry_t *e = entry_add(p, ENTRY_IMPORT, at);
    e->local_name = local;
    e->local = b;
    e->import_name = imported;
}

static node_t *parse_import(parser_t *p)
{
    uint32_t start = p->token.start;
    next(p); /* import */
    if (is(p, T_STRING))
    {
        module_from(p, false);
        semicolon(p);
        return node_new(p, N_EMPTY, start);
    }
    bool more = true;
    if (is(p, T_IDENT))
    {
        uint32_t at = p->token.start;
        value_t name = identifier(p);
        import_binding(p, name, at, p->js->names[A_default]);
        more = eat(p, ',');
    }
    if (more)
    {
        if (eat(p, '*'))
        {
            if (!is_word(p, p->a_as))
                unexpected(p);
            next(p);
            uint32_t at = p->token.start;
            value_t name = identifier(p);
            import_binding(p, name, at, V_UNDEFINED);
        }
        else if (eat(p, '{'))
        {
            while (!is(p, '}'))
            {
                lexer_state_t saved;
                lexer_save(p, &saved);
                uint32_t at = p->token.start;
                value_t imported = module_export_name(p);
                value_t local;
                if (is_word(p, p->a_as))
                {
                    next(p);
                    at = p->token.start;
                    local = identifier(p);
                }
                else
                {
                    /* import { x }: x must be a binding identifier itself */
                    lexer_restore(p, &saved);
                    local = imported = identifier(p);
                }
                import_binding(p, local, at, imported);
                if (!eat(p, ','))
                    break;
            }
            expect(p, '}');
        }
        else
            unexpected(p);
    }
    module_from(p, true);
    semicolon(p);
    return node_new(p, N_EMPTY, start);
}

static void export_declared(parser_t *p, value_t name, uint32_t at)
{
    if (names_have(p->exported, name))
        parse_error(p, at, "Duplicate export of '%v'", name);
    name_list_t *l = arena_alloc(p, sizeof(name_list_t));
    l->name = name;
    l->next = p->exported;
    p->exported = l;
}

static void export_local(parser_t *p, value_t name, uint32_t at)
{
    export_declared(p, name, at);
    module_entry_t *e = entry_add(p, ENTRY_EXPORT, at);
    e->export_name = e->local_name = name;
}

static void export_pattern(parser_t *p, node_t *target)
{
    switch (target->kind)
    {
    case N_IDENT:
        export_local(p, target->value, target->start);
        break;
    case N_DEFAULT:
    case N_REST:
        export_pattern(p, target->a);
        break;
    case N_ARRAY_PATTERN:
        for (node_t *e = target->a; e; e = e->next)
            if (e->kind != N_HOLE)
                export_pattern(p, e);
        break;
    case N_OBJECT_PATTERN:
        for (node_t *e = target->a; e; e = e->next)
            export_pattern(p, e->kind == N_PROPERTY ? e->b : e);
        break;
    default:
        break;
    }
}

static bool async_function_next(parser_t *p)
{
    if (!is_word(p, p->a_async))
        return false;
    token_t after;
    lex_peek(p, &after);
    return after.type == T_IDENT && after.keyword == K_FUNCTION && !after.escaped &&
           !after.newline_before;
}

static node_t *parse_export(parser_t *p)
{
    uint32_t start = p->token.start;
    js_t *js = p->js;
    next(p); /* export */
    if (eat(p, '*'))
    {
        if (is_word(p, p->a_as))
        {
            next(p);
            uint32_t at = p->token.start;
            value_t name = module_export_name(p);
            export_declared(p, name, at);
            module_entry_t *e = entry_add(p, ENTRY_INDIRECT, at);
            e->export_name = name;
        }
        else
            entry_add(p, ENTRY_STAR, start);
        module_from(p, true);
        semicolon(p);
        return node_new(p, N_EMPTY, start);
    }
    if (eat(p, '{'))
    {
        module_entry_t **first = p->entries_end;
        while (!is(p, '}'))
        {
            uint32_t at = p->token.start;
            bool not_local = is(p, T_STRING) || !identifier_here(p);
            value_t local = module_export_name(p);
            value_t exported = local;
            if (is_word(p, p->a_as))
            {
                next(p);
                at = p->token.start;
                exported = module_export_name(p);
            }
            export_declared(p, exported, at);
            module_entry_t *e = entry_add(p, ENTRY_EXPORT, at);
            e->export_name = exported;
            e->local_name = local;
            e->not_local = not_local;
            if (!eat(p, ','))
                break;
        }
        expect(p, '}');
        if (is_word(p, p->a_from))
        {
            for (module_entry_t *e = *first; e; e = e->next)
            {
                e->kind = ENTRY_INDIRECT;
                e->import_name = e->local_name;
                e->local_name = V_UNDEFINED;
            }
            module_from(p, true);
        }
        else
            for (module_entry_t *e = *first; e; e = e->next)
                if (e->not_local)
                    parse_error(p, e->at, "Unexpected export of '%v' without from",
                                e->local_name);
        semicolon(p);
        return node_new(p, N_EMPTY, start);
    }
    if (is_keyword(p, K_DEFAULT))
    {
        uint32_t at = p->token.start;
        next(p);
        export_declared(p, js->names[A_default], at);
        module_entry_t *e = entry_add(p, ENTRY_EXPORT, at);
        e->export_name = js->names[A_default];
        bool async = async_function_next(p);
        if (is_keyword(p, K_FUNCTION) || async)
        {
            uint32_t fstart = p->token.start;
            if (async)
                next(p);
            p->default_export = true;
            node_t *n = parse_function(p, true, async, fstart);
            p->default_export = false;
            e->local_name = n->a ? n->a->value : p->a_default_binding;
            return n;
        }
        node_t *n;
        if (is_keyword(p, K_CLASS))
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type == T_IDENT && !(after.keyword == K_EXTENDS && !after.escaped))
            {
                n = parse_class(p, true);
                e->local_name = n->class_info->name->value;
                return n;
            }
            n = node_new(p, N_EXPORT_DEFAULT, at);
            n->a = parse_class(p, false);
        }
        else
        {
            n = node_new(p, N_EXPORT_DEFAULT, at);
            bool allow_in = p->allow_in;
            p->allow_in = true;
            n->a = parse_assignment(p);
            p->allow_in = allow_in;
            semicolon(p);
        }
        n->binding = declare_lexical(p, p->a_default_binding, at, B_CONST);
        n->value = p->a_default_binding;
        e->local_name = p->a_default_binding;
        n->end = p->previous.end;
        return n;
    }
    node_t *n;
    if (is_keyword(p, K_VAR) || is_keyword(p, K_CONST) || let_declaration(p, false))
    {
        int kind = is_keyword(p, K_VAR) ? K_VAR : is_keyword(p, K_CONST) ? K_CONST : K_LET;
        n = parse_declarations(p, kind, false);
        semicolon(p);
        for (node_t *d = n->a; d; d = d->next)
            export_pattern(p, d->a);
        return n;
    }
    if (is_keyword(p, K_FUNCTION) || async_function_next(p))
    {
        n = parse_statement_list_item(p);
        export_local(p, n->a->value, n->a->start);
        return n;
    }
    if (is_keyword(p, K_CLASS))
    {
        n = parse_class(p, true);
        export_local(p, n->class_info->name->value, n->class_info->name->start);
        return n;
    }
    unexpected(p);
}

/* The end of a module: the local names of exports */
static void module_check(parser_t *p, function_info_t *f)
{
    for (module_entry_t *e = p->entries; e; e = e->next)
        if (e->kind == ENTRY_EXPORT)
        {
            e->local = scope_find(f->scope, e->local_name);
            if (!e->local)
                parse_error(p, e->at, "Export '%v' is not defined in module", e->local_name);
        }
}

static node_t *parse_statement_list_item(parser_t *p)
{
    token_t *t = &p->token;
    uint32_t start = t->start;
    if (t->type == T_IDENT && !t->escaped)
    {
        if (t->keyword == K_IMPORT && module_top(p))
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type != '(' && after.type != '.')
                return parse_import(p);
        }
        if (t->keyword == K_EXPORT && module_top(p))
            return parse_export(p);
        if (t->keyword == K_FUNCTION)
            return parse_function(p, true, false, start);
        if (t->keyword == K_CLASS)
            return parse_class(p, true);
        if (t->keyword == K_CONST)
        {
            node_t *n = parse_declarations(p, K_CONST, false);
            semicolon(p);
            return n;
        }
        if (let_declaration(p, false))
        {
            node_t *n = parse_declarations(p, K_LET, false);
            semicolon(p);
            return n;
        }
        if (t->value == p->a_async)
        {
            token_t after;
            lex_peek(p, &after);
            if (after.type == T_IDENT && after.keyword == K_FUNCTION && !after.escaped &&
                !after.newline_before)
            {
                next(p);
                return parse_function(p, true, true, start);
            }
        }
    }
    return parse_statement(p);
}

/* Annex B: functions in blocks become vars of the function too, when no lexical name or
   parameter of the same name is in the way */
static void annex_b_functions(parser_t *p, function_info_t *f)
{
    for (node_t *n = f->annex_b; n; n = n->next_function)
    {
        value_t name = n->a->value;
        bool blocked = false;
        /* Lexical bindings between the block and the top, not counting the block itself */
        for (scope_t *s = n->scope->parent; s && s->function == f; s = s->parent)
        {
            binding_t *b = scope_find(s, name);
            if (b && (lexical_kind(b->kind) ||
                      (b->kind == B_FUNCTION && s != f->body_scope && s->kind != SCOPE_SCRIPT)))
            {
                blocked = true;
                break;
            }
            if (s == f->body_scope)
                break;
        }
        if (blocked)
            continue;
        binding_t *top = scope_find(f->body_scope, name);
        if (top && lexical_kind(top->kind))
            continue;
        if (!top && f->body_scope != f->scope)
            top = scope_find(f->scope, name);
        if (!top)
        {
            if (f->body_scope->kind == SCOPE_SCRIPT)
                names_add(p, f->body_scope, name);
            top = binding_add(p, f->body_scope, name, B_VAR);
        }
        binding_t *inner = scope_find(n->scope, name);
        if (inner)
            inner->annex_b = true;
    }
}

node_t *parse_program(parser_t *p)
{
    js_t *js = p->js;
    p->a_let = js->names[A_let];
    p->a_static = js->names[A_static];
    p->a_yield = js->names[A_yield];
    p->a_await = js->names[A_await];
    p->a_async = js->names[A_async];
    p->a_of = js->names[A_of];
    p->a_get = js->names[A_get];
    p->a_set = js->names[A_set];
    p->a_as = js->names[A_as];
    p->a_from = js->names[A_from];
    p->a_target = js->names[A_target];
    p->a_meta = js->names[A_meta];
    p->a_arguments = js->names[A_arguments];
    p->a_eval = js->names[A_eval];
    p->a_constructor = js->names[A_constructor];
    p->a_prototype = js->names[A_prototype];
    p->a_proto = js->names[A_proto_];
    p->a_constructor_private = atom_new(js, "#constructor");
    p->entries_end = &p->entries;
    p->requests_end = &p->requests;
    if (p->module)
    {
        p->a_default_binding = atom_new(js, "*default*");
        p->a_type = atom_new(js, "type");
        p->a_assert = atom_new(js, "assert");
    }
    p->strict = p->input->strict || p->module;
    p->allow_in = true;
    uint32_t flags = p->input->eval ? FUNCTION_EVAL_CODE : FUNCTION_SCRIPT;
    function_info_t *f = arena_alloc(p, sizeof(function_info_t));
    f->flags = flags | FUNCTION_SIMPLE | (p->strict ? FUNCTION_STRICT : 0);
    f->name = js->names[A_empty];
    p->function = f;
    /* Scripts keep var and functions on the global object and their lexical names in the
       global scope. Sloppy eval of global code does the same with var, but keeps its lexical
       names to itself; other eval code keeps all of them, seeing those of its caller. */
    p->scope = p->eval_outer;
    bool global_eval = p->input->eval && !p->eval_outer && !p->strict;
    p->scope = scope_new(p, (p->input->eval && !global_eval) || p->module ? SCOPE_FUNCTION
                                                                          : SCOPE_SCRIPT);
    f->scope = p->scope;
    f->body_scope = p->scope;
    if (p->module)
    {
        /* Module code runs as an async function, for await at the top */
        f->flags |= FUNCTION_ASYNC;
        p->meta_binding = binding_add(p, p->scope, atom_new(js, "*meta*"), B_CONST);
    }
    if (global_eval)
    {
        p->top_block = scope_new(p, SCOPE_BLOCK);
        p->scope = p->top_block;
    }
    node_t *program = node_new(p, N_SCRIPT, 0);
    program->function = f;
    f->node = program;
    lex_init(p);
    if (p->input->function)
    {
        /* The Function constructor: "(params\n) {\nbody\n}" makes one function expression */
        f->flags |= FUNCTION_SCRIPT;
        uint32_t start = p->token.start;
        context_t c;
        context_save(p, &c);
        uint32_t kind = p->input->function_flags;
        function_info_t *g = function_begin(p, kind, start);
        g->name = js->names[A_anonymous];
        node_t *n = function_node(p, g, start);
        parse_function_rest(p, g, n);
        context_restore(p, &c);
        if (!is(p, T_EOF))
            unexpected(p);
        node_t *e = node_new(p, N_EXPRESSION, start);
        e->a = n;
        program->a = e;
        return program;
    }
    list_t l = {0, 0};
    bool prologue = true;
    while (!is(p, T_EOF))
    {
        if (prologue && is(p, T_STRING))
        {
            token_t t = p->token;
            token_t after;
            lex_peek(p, &after);
            bool alone = after.type == ';' || after.type == '}' || after.type == T_EOF ||
                         after.newline_before;
            if (alone && t.end - t.start == 12 && str_is_ascii_word(js, t.value, "use strict"))
            {
                bool plain = true;
                for (uint32_t i = t.start + 1; i + 1 < t.end; ++i)
                    if (p->source[i] == '\\')
                        plain = false;
                if (plain && !p->strict)
                {
                    p->strict = true;
                    f->flags |= FUNCTION_STRICT | FUNCTION_USE_STRICT;
                    /* Strict eval keeps its var to itself */
                    if (p->top_block)
                        f->body_scope = p->top_block;
                    for (node_t *d = l.first; d; d = d->next)
                        if (d->flags & FLAG_OCTAL)
                            parse_error(p, d->start,
                                        "Octal escape sequences are not allowed in strict mode.");
                }
            }
            if (alone)
            {
                node_t *s = parse_statement_list_item(p);
                s->flags |= FLAG_DIRECTIVE;
                if (t.octal)
                    s->flags |= FLAG_OCTAL;
                list_add(&l, s);
                continue;
            }
        }
        prologue = false;
        list_add(&l, parse_statement_list_item(p));
    }
    program->a = l.first;
    program->end = p->length;
    f->end = p->length;
    if (p->module)
        module_check(p, f);
    /* Strict eval keeps its var to itself */
    annex_b_functions(p, f);
    return program;
}
