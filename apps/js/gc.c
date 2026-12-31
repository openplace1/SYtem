#include "js/engine.h"
#include "lib/heap.h"

/* Mark and sweep. Cells are in one list; marking goes through a stack of gray cells, and the
   ones left white are freed. Collections only start at safe places of the machine, where all
   values are in frames, cells or the roots of natives; allocations between them only count
   bytes, and fail when the limit is reached. */

#define FIRST_COLLECTION (2u << 20)

void *gc_alloc(js_t *js, cell_type_t type, uint32_t size)
{
    if (js->bytes + size > js->limit)
    {
        js->want_collection = true;
        js->out_of_memory = true;
        return 0;
    }
    cell_t *c = heap_alloc(size);
    if (!c)
    {
        js->want_collection = true;
        js->out_of_memory = true;
        return 0;
    }
    memset(c, 0, size);
    c->type = (uint8_t)type;
    c->size = size;
    c->next = js->cells;
    js->cells = c;
    js->bytes += size;
#ifdef JS_GC_STRESS
    js->want_collection = true; /* tests: a collection at each place that may have one */
#endif
    if (js->bytes >= js->next_collection)
        js->want_collection = true;
    return c;
}

void *gc_block(js_t *js, uint32_t size)
{
    if (!size)
        size = 1;
    if (js->bytes + size > js->limit)
    {
        js->want_collection = true;
        js->out_of_memory = true;
        return 0;
    }
    void *b = heap_alloc(size);
    if (!b)
    {
        js->out_of_memory = true;
        return 0;
    }
    js->bytes += size;
    if (js->bytes >= js->next_collection)
        js->want_collection = true;
    return b;
}

void *gc_block_resize(js_t *js, void *block, uint32_t old_size, uint32_t size)
{
    if (size > old_size && js->bytes + (size - old_size) > js->limit)
    {
        js->want_collection = true;
        js->out_of_memory = true;
        return 0;
    }
    void *b = heap_resize(block, size ? size : 1);
    if (!b)
    {
        js->out_of_memory = true;
        return 0;
    }
    js->bytes = js->bytes - old_size + size;
    if (js->bytes >= js->next_collection)
        js->want_collection = true;
    return b;
}

/* Gives back the end of a block, which stays where it is; false when nothing changed */
bool gc_block_shrink(js_t *js, void *block, uint32_t old_size, uint32_t size)
{
    if (!block || size >= old_size)
        return false;
    heap_shrink(block, size);
    js->bytes -= old_size - size;
    return true;
}

void gc_block_free(js_t *js, void *block, uint32_t size)
{
    if (!block)
        return;
    heap_free(block);
    js->bytes -= size ? size : 1;
}

/* Marking */

static void gray_push(js_t *js, cell_t *c)
{
    if (js->gray_count == js->gray_capacity)
    {
        uint32_t capacity = js->gray_capacity ? js->gray_capacity * 2 : 1024;
        cell_t **larger = heap_resize(js->gray, capacity * (uint32_t)sizeof(cell_t *));
        if (!larger)
        {
            /* Without room the cell is scanned at once; deep nesting may overflow */
            js->gray_overflow = true;
            return;
        }
        js->gray = larger;
        js->gray_capacity = capacity;
    }
    js->gray[js->gray_count++] = c;
}

void gc_mark_cell(js_t *js, cell_t *c)
{
    if (!c || c->mark)
        return;
    c->mark = 1;
    /* Cells without references need no scan */
    if (c->type == CELL_STRING || c->type == CELL_BIGINT)
        return;
    gray_push(js, c);
}

void gc_mark_value(js_t *js, value_t v)
{
    if (is_heap(v))
        gc_mark_cell(js, (cell_t *)pointer_of(v));
}

static void mark_values(js_t *js, const value_t *v, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        gc_mark_value(js, v[i]);
}

static void mark_frame(js_t *js, const frame_t *f)
{
    gc_mark_cell(js, (cell_t *)f->function);
    gc_mark_cell(js, (cell_t *)f->code);
    gc_mark_value(js, f->this_value);
    gc_mark_value(js, f->new_target);
    for (upvalue_t *u = f->open; u; u = u->next_open)
        gc_mark_cell(js, (cell_t *)u);
    if (f->slots && f->sp >= f->slots)
        mark_values(js, f->slots, (uint32_t)(f->sp - f->slots));
    if (f->args && f->argc)
        mark_values(js, f->args, f->argc);
    if (f->generator)
        gc_mark_cell(js, (cell_t *)f->generator);
}

static void scan(js_t *js, cell_t *c)
{
    switch ((cell_type_t)c->type)
    {
    case CELL_ROPE:
    {
        rope_t *r = (rope_t *)c;
        gc_mark_value(js, r->left);
        gc_mark_value(js, r->right);
        break;
    }
    case CELL_SYMBOL:
        gc_mark_value(js, ((symbol_t *)c)->description);
        break;
    case CELL_OBJECT:
        object_mark(js, (object_t *)c);
        break;
    case CELL_CODE:
    {
        code_t *code = (code_t *)c;
        mark_values(js, code->constants, code->constant_count);
        gc_mark_value(js, code->name);
        gc_mark_value(js, code->source_name);
        gc_mark_value(js, code->source);
        break;
    }
    case CELL_UPVALUE:
    {
        upvalue_t *u = (upvalue_t *)c;
        gc_mark_value(js, *u->location);
        break;
    }
    case CELL_ACCESSOR:
    {
        accessor_t *a = (accessor_t *)c;
        gc_mark_value(js, a->get);
        gc_mark_value(js, a->set);
        break;
    }
    case CELL_GENERATOR:
    {
        generator_t *g = (generator_t *)c;
        gc_mark_value(js, g->object);
        gc_mark_value(js, g->queue);
        /* While it runs, its frame is in the chain of the machine */
        if (g->state != GEN_DONE && g->state != GEN_EXECUTING)
            mark_frame(js, &g->frame);
        break;
    }
    case CELL_TEMPLATE:
    case CELL_BOX:
    {
        value_box_t *b = (value_box_t *)c;
        mark_values(js, b->values, b->count);
        break;
    }
    default:
        break;
    }
}

static void drain(js_t *js)
{
    for (;;)
    {
        while (js->gray_count)
            scan(js, js->gray[--js->gray_count]);
        if (!js->gray_overflow)
            return;
        /* Cells that found no room on the gray stack: scan every marked cell again */
        js->gray_overflow = false;
        for (cell_t *c = js->cells; c; c = c->next)
            if (c->mark)
            {
                scan(js, c);
                while (js->gray_count)
                    scan(js, js->gray[--js->gray_count]);
            }
    }
}

static void mark_roots(js_t *js)
{
    gc_mark_cell(js, (cell_t *)js->global);
    for (int i = 0; i < PROTO_COUNT; ++i)
        gc_mark_cell(js, (cell_t *)js->protos[i]);
    for (int i = 0; i < CTOR_COUNT; ++i)
        gc_mark_cell(js, (cell_t *)js->ctors[i]);
    for (int i = 0; i < 11; ++i)
        gc_mark_cell(js, (cell_t *)js->typed_ctors[i]);
    mark_values(js, js->names, ATOM_COUNT);
    mark_values(js, js->symbols, SYM_COUNT);
    mark_values(js, js->units, 256);
    gc_mark_value(js, js->registry);
    gc_mark_value(js, js->throw_type_error);
    gc_mark_value(js, js->array_proto_values);
    gc_mark_value(js, js->promise_then);
    gc_mark_value(js, js->array_iterator_next);
    gc_mark_value(js, js->function_has_instance);
    gc_mark_value(js, js->reaction_job);
    gc_mark_value(js, js->regexp_cache);
    gc_mark_value(js, js->thenable_job);
    gc_mark_value(js, js->eval_function);
    gc_mark_value(js, js->exception);
    gc_mark_value(js, js->unhandled);
    gc_mark_value(js, js->kept);
    gc_mark_value(js, js->host_classes);
    gc_mark_value(js, js->host_roots);
    gc_mark_value(js, js->legacy_input);
    gc_mark_value(js, js->module_loader);
    gc_mark_value(js, js->module_meta);
    gc_mark_value(js, js->memory_error);
    gc_mark_value(js, js->new_target);
    gc_mark_cell(js, (cell_t *)js->global_lexical);
    for (const frame_t *f = js->frame; f; f = f->caller)
        mark_frame(js, f);
    for (uint32_t i = 0; i < js->root_count; ++i)
        gc_mark_value(js, *js->roots[i]);
    for (const job_t *j = js->jobs; j; j = j->next)
    {
        gc_mark_value(js, j->function);
        mark_values(js, j->args, (uint32_t)j->argc);
    }
}

/* Weak tables: values whose keys live are marked, again until nothing changes */
static void mark_weak(js_t *js)
{
    bool changed = true;
    while (changed)
    {
        drain(js);
        changed = weak_mark_values(js);
    }
    drain(js);
}

/* The atom table holds its strings weakly: dead atoms leave it before the sweep */
static void sweep_atoms(js_t *js)
{
    uint32_t slots = js->atom_slots;
    string_t **old = js->atoms;
    if (!old)
        return;
    string_t **fresh = heap_alloc(slots * (uint32_t)sizeof(string_t *));
    if (!fresh)
    {
        /* Keep all of them */
        for (uint32_t i = 0; i < slots; ++i)
            if (old[i])
                old[i]->cell.mark = 1;
        return;
    }
    memset(fresh, 0, slots * sizeof(string_t *));
    uint32_t count = 0;
    for (uint32_t i = 0; i < slots; ++i)
    {
        string_t *s = old[i];
        if (!s || !s->cell.mark)
            continue;
        uint32_t at = s->hash & (slots - 1);
        while (fresh[at])
            at = (at + 1) & (slots - 1);
        fresh[at] = s;
        ++count;
    }
    heap_free(old);
    js->atoms = fresh;
    js->atom_count = count;
}

static void finalize(js_t *js, cell_t *c)
{
    switch ((cell_type_t)c->type)
    {
    case CELL_OBJECT:
        object_finalize(js, (object_t *)c);
        break;
    case CELL_CODE:
        code_finalize(js, (code_t *)c);
        break;
    case CELL_GENERATOR:
    {
        generator_t *g = (generator_t *)c;
        gc_block_free(js, g->buffer, g->buffer_count * (uint32_t)sizeof(value_t));
        g->buffer = 0;
        break;
    }
    default:
        break;
    }
}

void gc_collect(js_t *js)
{
    if (js->collecting || js->root_count > ROOT_LIMIT)
        return;
    js->collecting = true;
    js->gray_overflow = false;
    js->weak_containers = 0;
    mark_roots(js);
    mark_weak(js);
    weak_sweep(js);
    sweep_atoms(js);
    cell_t **link = &js->cells;
    while (*link)
    {
        cell_t *c = *link;
        if (c->mark)
        {
            if (c->type == CELL_OBJECT)
                props_trim(js, (object_t *)c);
            c->mark = 0;
            link = &c->next;
            continue;
        }
        *link = c->next;
        finalize(js, c);
        js->bytes -= c->size;
        heap_free(c);
    }
    /* Next time when the heap has grown by half, and at least by 2 MiB */
    uint32_t grow = js->bytes / 2 > FIRST_COLLECTION ? js->bytes / 2 : FIRST_COLLECTION;
    js->next_collection = js->bytes + grow;
    if (js->next_collection > js->limit - js->limit / 8)
        js->next_collection = js->limit - js->limit / 8;
    /* Near the limit still half of what is free: not a collection at every allocation */
    if (js->bytes < js->limit && js->next_collection < js->bytes + (js->limit - js->bytes) / 2)
        js->next_collection = js->bytes + (js->limit - js->bytes) / 2;
    js->want_collection = false;
    js->out_of_memory = false;
    js->collecting = false;
}

void gc_maybe(js_t *js)
{
    if (js->want_collection)
        gc_collect(js);
}

void gc_free_all(js_t *js)
{
    cell_t *c = js->cells;
    while (c)
    {
        cell_t *next = c->next;
        finalize(js, c);
        heap_free(c);
        c = next;
    }
    js->cells = 0;
    heap_free(js->gray);
    heap_free(js->atoms);
    js->gray = 0;
    js->atoms = 0;
}
