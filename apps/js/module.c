/* Modules: records made from source text, the linking of their imports to the cells of the
   modules they come from, namespace objects, and evaluation that waits for top-level await.
   The host fetches the module of each request (DOM.JS does that for the browser) and gives
   dynamic import() its loader. */

#include "js/engine.h"
#include "js/parse.h"
#include "lib/heap.h"

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

enum
{
    MODULE_NEW,
    MODULE_LINKING,
    MODULE_LINKED,
    MODULE_EVALUATING,
    MODULE_EVALUATED
};

/* An entry: kind, request, export name, import name, local cell (see compile.c) */
#define ENTRY_SIZE 5

typedef struct
{
    object_t object;
    value_t code;       /* undefined for synthetic modules, such as JSON */
    value_t cells;      /* a box of upvalues: the bindings at its top */
    value_t requests;   /* a box: specifier and type of each */
    value_t entries;    /* a box of entries */
    value_t modules;    /* a box: the module of each request, which the host sets */
    value_t function;   /* the closure of the code, once linked */
    value_t space;      /* the namespace object, once asked for */
    value_t space_cell; /* an upvalue holding it, for export * as ns */
    value_t promise;    /* of the evaluation */
    value_t error;
    value_t url;
    uint32_t cell_count, request_count, entry_count;
    int32_t meta;     /* the cell of import.meta, or -1 */
    uint32_t waiting; /* requests still running after await */
    uint8_t status;
    bool failed;
    bool running; /* evaluating its requests now: a cycle back to it does not wait for it */
} module_t;

typedef struct
{
    object_t object;
    module_t *module;
    value_t exports; /* a box of key and cell pairs sorted by name; undefined until used */
} namespace_t;

static module_t *module_of(value_t v)
{
    if (!is_object(v) || class_of(object_of(v)) != CLASS_MODULE)
        return 0;
    return (module_t *)object_of(v);
}

static value_t *box_values(value_t box)
{
    return ((value_box_t *)pointer_of(box))->values;
}

static upvalue_t *cell_at(module_t *m, int32_t i)
{
    return (upvalue_t *)pointer_of(box_values(m->cells)[i]);
}

static value_t *entry_at(module_t *m, uint32_t i)
{
    return box_values(m->entries) + ENTRY_SIZE * i;
}

static module_t *requested(module_t *m, int32_t request)
{
    if (request < 0 || (uint32_t)request >= m->request_count)
        return 0;
    return module_of(box_values(m->modules)[request]);
}

static upvalue_t *cell_new(js_t *js, value_t v)
{
    upvalue_t *u = gc_alloc(js, CELL_UPVALUE, sizeof(upvalue_t));
    if (!u)
        return 0;
    u->closed = v;
    u->location = &u->closed;
    return u;
}

static promise_t *promise_at(value_t v)
{
    if (!is_object(v) || class_of(object_of(v)) != CLASS_PROMISE)
        return 0;
    return (promise_t *)object_of(v);
}

static module_t *module_alloc(js_t *js, value_t url)
{
    module_t *m = (module_t *)object_new(js, 0, CLASS_MODULE, sizeof(module_t));
    if (!m)
        return 0;
    m->code = m->cells = m->requests = m->entries = m->modules = V_UNDEFINED;
    m->function = m->space = m->space_cell = m->promise = m->error = V_UNDEFINED;
    m->url = url;
    m->meta = -1;
    return m;
}

static void module_mark(js_t *js, object_t *o)
{
    module_t *m = (module_t *)o;
    gc_mark_value(js, m->code);
    gc_mark_value(js, m->cells);
    gc_mark_value(js, m->requests);
    gc_mark_value(js, m->entries);
    gc_mark_value(js, m->modules);
    gc_mark_value(js, m->function);
    gc_mark_value(js, m->space);
    gc_mark_value(js, m->space_cell);
    gc_mark_value(js, m->promise);
    gc_mark_value(js, m->error);
    gc_mark_value(js, m->url);
}

/* A record from what compile gives for module code (see module_description in compile.c) */
static value_t module_from_description(js_t *js, value_t description, value_t url)
{
    value_t *d = box_values(description);
    uint32_t cells = (uint32_t)int_of(d[1]);
    uint32_t requests = (uint32_t)int_of(d[2]);
    uint32_t entries = (uint32_t)int_of(d[3]);
    module_t *m = module_alloc(js, url);
    value_box_t *cell_box = box_new(js, cells ? cells : 1);
    value_box_t *request_box = box_new(js, requests * 2 + 1);
    value_box_t *entry_box = box_new(js, entries * ENTRY_SIZE + 1);
    value_box_t *module_box = box_new(js, requests + 1);
    if (!m || !cell_box || !request_box || !entry_box || !module_box)
        return js_throw_memory(js);
    m->code = d[0];
    m->cells = v_cell(cell_box);
    m->requests = v_cell(request_box);
    m->entries = v_cell(entry_box);
    m->modules = v_cell(module_box);
    m->cell_count = cells;
    m->request_count = requests;
    m->entry_count = entries;
    m->meta = int_of(d[4]);
    for (uint32_t i = 0; i < cells; ++i)
    {
        upvalue_t *u = cell_new(js, int_of(d[5 + i]) ? V_UNINIT : V_UNDEFINED);
        if (!u)
            return js_throw_memory(js);
        cell_box->values[i] = v_cell(u);
    }
    value_t *from = d + 5 + cells;
    for (uint32_t i = 0; i < requests * 2; ++i)
        request_box->values[i] = *from++;
    for (uint32_t i = 0; i < entries * ENTRY_SIZE; ++i)
        entry_box->values[i] = *from++;
    /* export { x } of an imported x exports what it imports */
    for (uint32_t i = 0; i < entries; ++i)
    {
        value_t *e = entry_at(m, i);
        if (int_of(e[0]) != ENTRY_EXPORT)
            continue;
        for (uint32_t j = 0; j < entries; ++j)
        {
            value_t *import = entry_at(m, j);
            if (int_of(import[0]) == ENTRY_IMPORT && import[4] == e[4] && import[3] != V_UNDEFINED)
            {
                e[0] = v_int(ENTRY_INDIRECT);
                e[1] = import[1];
                e[3] = import[3];
                e[4] = v_int(-1);
                break;
            }
        }
    }
    return v_object(&m->object);
}

/* Namespaces */

static value_t namespace_of(js_t *js, module_t *m)
{
    if (is_object(m->space))
        return m->space;
    namespace_t *n = (namespace_t *)object_new(js, 0, CLASS_NAMESPACE, sizeof(namespace_t));
    if (!n)
        return js_throw_memory(js);
    n->module = m;
    n->exports = V_UNDEFINED;
    value_t v = v_object(&n->object);
    js_root(js, &v);
    value_t tag = str_ascii(js, "Module");
    if (tag != V_EXCEPTION)
        js_define(js, &n->object, js->symbols[SYM_TO_STRING_TAG], tag, 0);
    js_unroot(js, 1);
    if (tag == V_EXCEPTION || js->out_of_memory)
        return js_throw_memory(js);
    n->object.flags &= (uint16_t)~OBJECT_EXTENSIBLE;
    m->space = v;
    return v;
}

#define RESOLVE_LIMIT 128
#define AMBIGUOUS ((upvalue_t *)1)

typedef struct
{
    module_t *module[RESOLVE_LIMIT];
    value_t name[RESOLVE_LIMIT];
    uint32_t count;
} resolve_set_t;

/* The cell of the namespace of a module, for export * as ns */
static upvalue_t *space_cell(js_t *js, module_t *m)
{
    if (!is_undefined(m->space_cell))
        return (upvalue_t *)pointer_of(m->space_cell);
    value_t space = namespace_of(js, m);
    if (space == V_EXCEPTION)
        return 0;
    upvalue_t *u = cell_new(js, space);
    if (!u)
        return 0;
    m->space_cell = v_cell(u);
    return u;
}

/* ResolveExport: the cell of an export, 0 when there is none (or out of memory, with
   js->out_of_memory set), AMBIGUOUS when star exports give two */
static upvalue_t *resolve_export(js_t *js, module_t *m, value_t name, resolve_set_t *set)
{
    for (uint32_t i = 0; i < set->count; ++i)
        if (set->module[i] == m && set->name[i] == name)
            return 0; /* a circular import */
    if (set->count == RESOLVE_LIMIT || js_stack_low(js))
        return 0;
    set->module[set->count] = m;
    set->name[set->count++] = name;
    for (uint32_t i = 0; i < m->entry_count; ++i)
    {
        value_t *e = entry_at(m, i);
        int kind = int_of(e[0]);
        if (e[2] != name || (kind != ENTRY_EXPORT && kind != ENTRY_INDIRECT))
            continue;
        if (kind == ENTRY_EXPORT)
            return cell_at(m, int_of(e[4]));
        module_t *target = requested(m, int_of(e[1]));
        if (!target)
            return 0;
        if (e[3] == V_UNDEFINED)
            return space_cell(js, target);
        return resolve_export(js, target, e[3], set);
    }
    if (name == js->names[A_default])
        return 0;
    upvalue_t *found = 0;
    for (uint32_t i = 0; i < m->entry_count; ++i)
    {
        value_t *e = entry_at(m, i);
        if (int_of(e[0]) != ENTRY_STAR)
            continue;
        module_t *target = requested(m, int_of(e[1]));
        if (!target)
            continue;
        upvalue_t *u = resolve_export(js, target, name, set);
        if (u == AMBIGUOUS)
            return u;
        if (u)
        {
            if (found && found != u)
                return AMBIGUOUS;
            found = u;
        }
    }
    return found;
}

static bool list_has(value_t list, value_t name)
{
    object_t *a = object_of(list);
    for (uint32_t i = 0; i < a->length; ++i)
        if (a->elements[i] == name)
            return true;
    return false;
}

/* GetExportedNames into an array */
static bool exported_names(js_t *js, module_t *m, value_t list, bool star, module_t **seen,
                           uint32_t *seen_count)
{
    for (uint32_t i = 0; i < *seen_count; ++i)
        if (seen[i] == m)
            return true;
    if (*seen_count == RESOLVE_LIMIT || js_stack_low(js))
        return true;
    seen[(*seen_count)++] = m;
    for (uint32_t i = 0; i < m->entry_count; ++i)
    {
        value_t *e = entry_at(m, i);
        int kind = int_of(e[0]);
        if (kind != ENTRY_EXPORT && kind != ENTRY_INDIRECT)
            continue;
        if (star && (e[2] == js->names[A_default] || list_has(list, e[2])))
            continue;
        if (!array_push(js, list, e[2]))
            return false;
    }
    for (uint32_t i = 0; i < m->entry_count; ++i)
    {
        value_t *e = entry_at(m, i);
        module_t *target = int_of(e[0]) == ENTRY_STAR ? requested(m, int_of(e[1])) : 0;
        if (target && !exported_names(js, target, list, true, seen, seen_count))
            return false;
    }
    return true;
}

/* The exports of a namespace: key and cell pairs sorted by name */
static int namespace_exports(js_t *js, namespace_t *n)
{
    if (!is_undefined(n->exports))
        return 0;
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION)
        return -1;
    js_root(js, &list);
    module_t **seen = heap_alloc(RESOLVE_LIMIT * sizeof(module_t *));
    resolve_set_t *set = heap_alloc(sizeof(resolve_set_t));
    uint32_t seen_count = 0;
    bool ok = seen && set && exported_names(js, n->module, list, false, seen, &seen_count);
    object_t *names = object_of(list);
    /* Sorted by code units, an insertion sort */
    for (uint32_t i = 1; ok && i < names->length; ++i)
    {
        value_t v = names->elements[i];
        uint32_t j = i;
        while (j && str_compare(js, names->elements[j - 1], v) > 0)
        {
            names->elements[j] = names->elements[j - 1];
            --j;
        }
        names->elements[j] = v;
    }
    value_box_t *box = ok ? box_new(js, names->length * 2 + 1) : 0;
    uint32_t count = 0;
    for (uint32_t i = 0; box && i < names->length; ++i)
    {
        set->count = 0;
        upvalue_t *u = resolve_export(js, n->module, names->elements[i], set);
        if (!u || u == AMBIGUOUS)
            continue;
        key_t key = key_of(js, names->elements[i]);
        if (key == V_EXCEPTION)
        {
            box = 0;
            break;
        }
        box->values[count++] = key;
        box->values[count++] = v_cell(u);
    }
    heap_free(seen);
    heap_free(set);
    js_unroot(js, 1);
    if (!box || js->out_of_memory)
    {
        if (!js->throwing)
            js_throw_memory(js);
        return -1;
    }
    box->count = count;
    n->exports = v_cell(box);
    return 0;
}

/* The cell of an export of a namespace: 1 found, 0 not, -1 thrown */
static int namespace_find(js_t *js, object_t *o, key_t key, upvalue_t **u)
{
    namespace_t *n = (namespace_t *)o;
    if (namespace_exports(js, n) < 0)
        return -1;
    value_box_t *box = (value_box_t *)pointer_of(n->exports);
    for (uint32_t i = 0; i + 1 < box->count; i += 2)
        if (box->values[i] == key)
        {
            *u = (upvalue_t *)pointer_of(box->values[i + 1]);
            return 1;
        }
    return 0;
}

static int uninitialized(js_t *js, key_t key)
{
    js_throw_error(js, ERR_REFERENCE, "Cannot access '%k' before initialization", key);
    return -1;
}

static int ns_get_own(js_t *js, object_t *o, key_t key, descriptor_t *d)
{
    if (is_symbol(key))
        return ordinary_get_own(js, o, key, d);
    upvalue_t *u;
    int found = namespace_find(js, o, key, &u);
    if (found <= 0)
        return found;
    value_t v = *u->location;
    if (v == V_UNINIT)
        return uninitialized(js, key);
    if (d)
    {
        d->value = v;
        d->get = d->set = V_NONE;
        d->writable = 1;
        d->enumerable = 1;
        d->configurable = 0;
    }
    return 1;
}

static int ns_define_own(js_t *js, object_t *o, key_t key, const descriptor_t *d,
                         bool throw_on_fail)
{
    if (is_symbol(key))
        return ordinary_define_own(js, o, key, d, throw_on_fail);
    descriptor_t current;
    int found = ns_get_own(js, o, key, &current);
    if (found < 0)
        return -1;
    if (found && d->configurable != 1 && d->enumerable != 0 && d->get == V_NONE &&
        d->set == V_NONE && d->writable != 0 &&
        (d->value == V_NONE || js_same_value(js, d->value, current.value)))
        return 1;
    if (!throw_on_fail)
        return 0;
    js_throw_error(js, ERR_TYPE, "Cannot redefine property: %k", key);
    return -1;
}

static int ns_has(js_t *js, object_t *o, key_t key)
{
    if (is_symbol(key))
        return ordinary_has(js, o, key);
    upvalue_t *u;
    return namespace_find(js, o, key, &u);
}

static value_t ns_get(js_t *js, object_t *o, key_t key, value_t receiver)
{
    if (is_symbol(key))
        return ordinary_get(js, o, key, receiver);
    upvalue_t *u;
    int found = namespace_find(js, o, key, &u);
    if (found < 0)
        return V_EXCEPTION;
    if (!found)
        return V_UNDEFINED;
    if (*u->location == V_UNINIT)
    {
        uninitialized(js, key);
        return V_EXCEPTION;
    }
    return *u->location;
}

static int ns_set(js_t *js, object_t *o, key_t key, value_t v, value_t receiver, bool strict)
{
    (void)o, (void)v, (void)receiver;
    if (!strict)
        return 0;
    js_throw_error(js, ERR_TYPE,
                   "Cannot assign to read only property '%k' of object '[object Module]'", key);
    return -1;
}

static int ns_remove(js_t *js, object_t *o, key_t key, bool strict)
{
    if (is_symbol(key))
        return ordinary_delete(js, o, key, strict);
    upvalue_t *u;
    int found = namespace_find(js, o, key, &u);
    if (found <= 0)
        return found < 0 ? -1 : 1;
    if (!strict)
        return 0;
    js_throw_error(js, ERR_TYPE, "Cannot delete property '%k' of [object Module]", key);
    return -1;
}

static value_t ns_own_keys(js_t *js, object_t *o)
{
    namespace_t *n = (namespace_t *)o;
    if (namespace_exports(js, n) < 0)
        return V_EXCEPTION;
    value_t rest = ordinary_own_keys(js, o);
    if (rest == V_EXCEPTION)
        return rest;
    js_root(js, &rest);
    value_t keys = array_new(js, 0);
    js_root(js, &keys);
    value_box_t *box = (value_box_t *)pointer_of(n->exports);
    for (uint32_t i = 0; keys != V_EXCEPTION && i + 1 < box->count; i += 2)
    {
        value_t s = key_to_value(js, box->values[i]);
        if (s == V_EXCEPTION || !array_push(js, keys, s))
            keys = s == V_EXCEPTION ? s : js_throw_memory(js);
    }
    for (uint32_t i = 0; keys != V_EXCEPTION && i < object_of(rest)->length; ++i)
        if (!array_push(js, keys, object_of(rest)->elements[i]))
            keys = js_throw_memory(js);
    js_unroot(js, 2);
    return keys;
}

static const exotic_t namespace_exotic = {
    .get_own = ns_get_own,
    .define_own = ns_define_own,
    .has = ns_has,
    .get = ns_get,
    .set = ns_set,
    .remove = ns_remove,
    .own_keys = ns_own_keys,
};

static void namespace_mark(js_t *js, object_t *o)
{
    namespace_t *n = (namespace_t *)o;
    gc_mark_cell(js, (cell_t *)n->module);
    gc_mark_value(js, n->exports);
}

/* Linking */

static value_t request_specifier(module_t *m, int32_t request)
{
    return box_values(m->requests)[2 * request];
}

/* Back to new after a failed link, so that it can be tried again */
static void link_reset(module_t *m)
{
    if (m->status != MODULE_LINKING)
        return;
    m->status = MODULE_NEW;
    for (uint32_t i = 0; i < m->request_count; ++i)
    {
        module_t *d = requested(m, (int32_t)i);
        if (d)
            link_reset(d);
    }
}

static int link_import(js_t *js, module_t *m, value_t *e, resolve_set_t *set)
{
    module_t *target = requested(m, int_of(e[1]));
    set->count = 0;
    upvalue_t *u = resolve_export(js, target, e[3], set);
    if (u && u != AMBIGUOUS)
    {
        if (int_of(e[0]) == ENTRY_IMPORT)
            box_values(m->cells)[int_of(e[4])] = v_cell(u);
        return 0;
    }
    if (js->throwing)
        return -1;
    if (js->out_of_memory)
    {
        js_throw_memory(js);
        return -1;
    }
    value_t specifier = request_specifier(m, int_of(e[1]));
    if (u == AMBIGUOUS)
        js_throw_error(js, ERR_SYNTAX,
                       "The requested module '%v' contains conflicting star exports for name '%v'",
                       specifier, e[3]);
    else
        js_throw_error(js, ERR_SYNTAX,
                       "The requested module '%v' does not provide an export named '%v'", specifier,
                       e[3]);
    return -1;
}

/* The closure of the code, import.meta, and the function declarations */
static int module_instantiate(js_t *js, module_t *m)
{
    code_t *code = (code_t *)pointer_of(m->code);
    upvalue_t **upvalues = 0;
    if (code->capture_count)
    {
        upvalues = gc_block(js, code->capture_count * (uint32_t)sizeof(upvalue_t *));
        if (!upvalues)
        {
            js_throw_memory(js);
            return -1;
        }
        for (uint32_t i = 0; i < code->capture_count; ++i)
            upvalues[i] = cell_at(m, code->captures[i].index);
    }
    value_t f = closure_new(js, code, upvalues, 0);
    if (f == V_EXCEPTION)
    {
        if (upvalues)
            gc_block_free(js, upvalues, code->capture_count * (uint32_t)sizeof(upvalue_t *));
        return -1;
    }
    m->function = f;
    value_t mv = v_object(&m->object);
    js_root(js, &mv);
    if (m->meta >= 0)
    {
        object_t *meta = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
        if (!meta)
        {
            js_unroot(js, 1);
            js_throw_memory(js);
            return -1;
        }
        value_t meta_value = v_object(meta);
        js_root(js, &meta_value);
        js_define(js, meta, atom_new(js, "url"), m->url, PROP_DEFAULT);
        cell_at(m, m->meta)->closed = meta_value;
        if (js_is_callable(js->module_meta))
        {
            value_t args[2] = {meta_value, m->url};
            if (js_call(js, js->module_meta, V_UNDEFINED, 2, args) == V_EXCEPTION)
            {
                js_unroot(js, 2);
                return -1;
            }
        }
        js_unroot(js, 1);
    }
    value_t setup = V_TRUE;
    value_t r = js_call(js, m->function, V_UNDEFINED, 1, &setup);
    js_unroot(js, 1);
    if (r == V_EXCEPTION)
        return -1;
    /* Setting up the functions cannot fail but on memory */
    promise_t *p = promise_at(r);
    if (p && p->state == PROMISE_REJECTED)
    {
        p->handled = true;
        js_throw(js, p->result);
        return -1;
    }
    return 0;
}

static int module_link(js_t *js, module_t *m, resolve_set_t *set)
{
    if (m->status != MODULE_NEW)
        return 0;
    if (js_stack_low(js))
    {
        js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
        return -1;
    }
    m->status = MODULE_LINKING;
    for (uint32_t i = 0; i < m->request_count; ++i)
    {
        module_t *d = requested(m, (int32_t)i);
        if (!d)
        {
            js_throw_error(js, ERR_TYPE, "Cannot find module '%v'",
                           request_specifier(m, (int32_t)i));
            return -1;
        }
        if (module_link(js, d, set) < 0)
            return -1;
    }
    for (uint32_t i = 0; i < m->entry_count; ++i)
    {
        value_t *e = entry_at(m, i);
        int kind = int_of(e[0]);
        if (kind == ENTRY_IMPORT && e[3] == V_UNDEFINED)
        {
            /* import * as ns */
            value_t space = namespace_of(js, requested(m, int_of(e[1])));
            if (space == V_EXCEPTION)
                return -1;
            cell_at(m, int_of(e[4]))->closed = space;
        }
        else if ((kind == ENTRY_IMPORT || kind == ENTRY_INDIRECT) && e[3] != V_UNDEFINED)
        {
            if (link_import(js, m, e, set) < 0)
                return -1;
        }
    }
    if (!is_undefined(m->code) && module_instantiate(js, m) < 0)
        return -1;
    m->status = MODULE_LINKED;
    return 0;
}

/* Evaluation. A module waits for the requests that are still running after await, then runs
   its own code; that may wait too. */

static void module_evaluate(js_t *js, module_t *m);

static void module_fail(js_t *js, module_t *m, value_t error)
{
    m->status = MODULE_EVALUATED;
    m->failed = true;
    m->running = false;
    m->error = error;
    promise_settle(js, m->promise, error, true);
}

static void module_done(js_t *js, module_t *m)
{
    m->status = MODULE_EVALUATED;
    m->running = false;
    promise_settle(js, m->promise, V_UNDEFINED, false);
}

static void module_step(js_t *js, module_t *m);

static void module_run(js_t *js, module_t *m);

/* After a promise the module waited for: magic 0 is the end of a request, 1 a failure,
   2 the end of its own code */
NATIVE(module_continue)
{
    (void)self;
    module_t *m = module_of(native_data(js));
    if (!m || m->status != MODULE_EVALUATING)
        return V_UNDEFINED;
    if (magic == 1)
        module_fail(js, m, arg(argc, argv, 0));
    else if (magic == 0)
    {
        if (m->waiting && !--m->waiting)
            module_run(js, m);
    }
    else
        module_done(js, m);
    return V_UNDEFINED;
}

static bool module_wait(js_t *js, module_t *m, value_t promise, int magic)
{
    value_t mv = v_object(&m->object);
    value_t on_done = V_UNDEFINED, on_fail = V_UNDEFINED;
    js_root(js, &mv);
    js_root(js, &promise);
    js_root(js, &on_done);
    js_root(js, &on_fail);
    on_done = native_new(js, module_continue, "", 1, magic);
    on_fail = on_done == V_EXCEPTION ? V_EXCEPTION : native_new(js, module_continue, "", 1, 1);
    value_t r = V_EXCEPTION;
    if (on_fail != V_EXCEPTION)
    {
        ((native_function_t *)object_of(on_done))->data = mv;
        ((native_function_t *)object_of(on_fail))->data = mv;
        r = promise_then(js, promise, on_done, on_fail);
    }
    js_unroot(js, 4);
    if (r == V_EXCEPTION)
        return false;
    if (promise_at(r))
        promise_at(r)->handled = true;
    return true;
}

/* Its requests first: those that wait after await are waited for, the others run on */
static void module_step(js_t *js, module_t *m)
{
    m->running = true;
    m->waiting = 0;
    for (uint32_t i = 0; i < m->request_count; ++i)
    {
        module_t *d = requested(m, (int32_t)i);
        if (!d)
            continue;
        module_evaluate(js, d);
        if (js->terminated)
            return;
        if (d->status == MODULE_EVALUATED && d->failed)
        {
            module_fail(js, m, d->error);
            return;
        }
        if (d->status == MODULE_EVALUATING && !d->running)
        {
            ++m->waiting;
            if (!module_wait(js, m, d->promise, 0))
            {
                module_fail(js, m, js_catch(js));
                return;
            }
        }
    }
    m->running = false;
    if (!m->waiting)
        module_run(js, m);
}

/* Its own code */
static void module_run(js_t *js, module_t *m)
{
    if (!is_object(m->function))
    {
        module_done(js, m);
        return;
    }
    value_t mv = v_object(&m->object);
    js_root(js, &mv);
    value_t run = V_FALSE;
    value_t r = js_call(js, m->function, V_UNDEFINED, 1, &run);
    js_unroot(js, 1);
    if (r == V_EXCEPTION)
    {
        if (!js->terminated)
            module_fail(js, m, js_catch(js));
        return;
    }
    promise_t *p = promise_at(r);
    if (!p || p->state == PROMISE_FULFILLED)
        module_done(js, m);
    else if (p->state == PROMISE_REJECTED)
    {
        p->handled = true;
        module_fail(js, m, p->result);
    }
    else if (!module_wait(js, m, r, 2))
        module_fail(js, m, js_catch(js));
}

static void module_evaluate(js_t *js, module_t *m)
{
    if (m->status >= MODULE_EVALUATING)
        return;
    m->status = MODULE_EVALUATING;
    m->promise = promise_new(js);
    if (m->promise == V_EXCEPTION)
    {
        m->promise = V_UNDEFINED;
        m->status = MODULE_EVALUATED;
        m->failed = true;
        m->error = js_catch(js);
        return;
    }
    promise_at(m->promise)->handled = true;
    if (js_stack_low(js))
    {
        js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
        module_fail(js, m, js_catch(js));
        return;
    }
    module_step(js, m);
}

/* import(): the loader of the host gives a promise of the namespace */
value_t module_import(js_t *js, value_t specifier, value_t options, value_t referrer)
{
    value_t loader = js->module_loader;
    if (!js_is_callable(loader))
    {
        value_t p = promise_new(js);
        if (p == V_EXCEPTION)
            return p;
        js_root(js, &p);
        value_t error =
            js_make_error(js, ERR_TYPE, str_ascii(js, "Modules are not supported here"));
        js_unroot(js, 1);
        if (error == V_EXCEPTION)
            return error;
        promise_settle(js, p, error, true);
        return p;
    }
    value_t args[3] = {specifier, referrer, options};
    value_t r = js_call(js, loader, V_UNDEFINED, 3, args);
    if (r != V_EXCEPTION || js->terminated)
        return r;
    /* A loader that throws rejects */
    value_t error = js_catch(js);
    js_root(js, &error);
    value_t p = promise_new(js);
    js_unroot(js, 1);
    if (p != V_EXCEPTION)
        promise_settle(js, p, error, true);
    return p;
}

/* Natives for the host's loader */

static module_t *module_arg(js_t *js, int argc, value_t *argv, int i)
{
    module_t *m = module_of(arg(argc, argv, i));
    if (!m)
        js_throw_error(js, ERR_TYPE, "Not a module record");
    return m;
}

/* moduleParse(source, url): a record, or a SyntaxError thrown */
NATIVE(module_parse)
{
    UNUSED;
    value_t source = js_to_string(js, arg(argc, argv, 0));
    if (source == V_EXCEPTION)
        return source;
    js_root(js, &source);
    value_t url = js_to_string(js, arg(argc, argv, 1));
    if (url == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return url;
    }
    js_root(js, &url);
    uint32_t length, name_length;
    char *text = str_utf8(js, source, &length);
    char *name = str_utf8(js, url, &name_length);
    value_t r;
    if (!text || !name)
        r = js_throw_memory(js);
    else
    {
        compile_t c = {0};
        c.source = text;
        c.length = length;
        c.name = name;
        c.line = 1;
        c.strict = true;
        c.module = true;
        r = compile(js, &c);
    }
    heap_free(text);
    heap_free(name);
    if (r != V_EXCEPTION)
    {
        js_root(js, &r);
        r = module_from_description(js, r, url);
        js_unroot(js, 1);
    }
    js_unroot(js, 2);
    return r;
}

/* moduleSynthetic(value, url): a module whose default export is the value, for JSON */
NATIVE(module_synthetic)
{
    UNUSED;
    module_t *m = module_alloc(js, arg(argc, argv, 1));
    value_box_t *cells = box_new(js, 1);
    value_box_t *entries = box_new(js, ENTRY_SIZE);
    value_box_t *empty = box_new(js, 1);
    upvalue_t *u = cell_new(js, arg(argc, argv, 0));
    if (!m || !cells || !entries || !empty || !u)
        return js_throw_memory(js);
    cells->values[0] = v_cell(u);
    entries->values[0] = v_int(ENTRY_EXPORT);
    entries->values[1] = v_int(-1);
    entries->values[2] = js->names[A_default];
    entries->values[3] = V_UNDEFINED;
    entries->values[4] = v_int(0);
    m->cells = v_cell(cells);
    m->entries = v_cell(entries);
    m->requests = m->modules = v_cell(empty);
    m->cell_count = 1;
    m->entry_count = 1;
    return v_object(&m->object);
}

/* moduleRequests(record): [[specifier, type], ...] */
NATIVE(module_requests)
{
    UNUSED;
    module_t *m = module_arg(js, argc, argv, 0);
    if (!m)
        return V_EXCEPTION;
    value_t list = array_new(js, 0);
    if (list == V_EXCEPTION)
        return list;
    js_root(js, &list);
    for (uint32_t i = 0; i < m->request_count && list != V_EXCEPTION; ++i)
    {
        value_t pair = array_new(js, 0);
        if (pair == V_EXCEPTION || !array_push(js, pair, box_values(m->requests)[2 * i]) ||
            !array_push(js, pair, box_values(m->requests)[2 * i + 1]) ||
            !array_push(js, list, pair))
            list = js->throwing ? V_EXCEPTION : js_throw_memory(js);
    }
    js_unroot(js, 1);
    return list;
}

/* moduleSet(record, index, target): the module a request gets */
NATIVE(module_set)
{
    UNUSED;
    module_t *m = module_arg(js, argc, argv, 0);
    if (!m)
        return V_EXCEPTION;
    value_t index = arg(argc, argv, 1);
    module_t *target = module_arg(js, argc, argv, 2);
    if (!target)
        return V_EXCEPTION;
    if (!is_int(index) || int_of(index) < 0 || (uint32_t)int_of(index) >= m->request_count)
        return js_throw_error(js, ERR_RANGE, "No such request");
    box_values(m->modules)[int_of(index)] = v_object(&target->object);
    return V_UNDEFINED;
}

/* moduleLink(record): its graph linked, or a SyntaxError thrown */
NATIVE(module_link_native)
{
    UNUSED;
    module_t *m = module_arg(js, argc, argv, 0);
    if (!m)
        return V_EXCEPTION;
    resolve_set_t *set = heap_alloc(sizeof(resolve_set_t));
    if (!set)
        return js_throw_memory(js);
    value_t mv = v_object(&m->object);
    js_root(js, &mv);
    int r = module_link(js, m, set);
    js_unroot(js, 1);
    heap_free(set);
    if (r < 0)
    {
        link_reset(m);
        return V_EXCEPTION;
    }
    return V_UNDEFINED;
}

/* moduleEvaluate(record): a promise of its evaluation */
NATIVE(module_evaluate_native)
{
    UNUSED;
    module_t *m = module_arg(js, argc, argv, 0);
    if (!m)
        return V_EXCEPTION;
    if (m->status < MODULE_LINKED)
        return js_throw_error(js, ERR_TYPE, "The module is not linked");
    value_t mv = v_object(&m->object);
    js_root(js, &mv);
    module_evaluate(js, m);
    js_unroot(js, 1);
    if (js->terminated)
        return V_EXCEPTION;
    if (is_undefined(m->promise))
        return js_throw(js, m->error);
    return m->promise;
}

/* moduleNamespace(record) */
NATIVE(module_namespace)
{
    UNUSED;
    module_t *m = module_arg(js, argc, argv, 0);
    if (!m)
        return V_EXCEPTION;
    return namespace_of(js, m);
}

/* moduleHooks(loader, meta): loader(specifier, referrer import.meta or undefined, options)
   gives the promise of import(); meta(object, url) fills import.meta */
NATIVE(module_hooks)
{
    UNUSED;
    js->module_loader = arg(argc, argv, 0);
    js->module_meta = arg(argc, argv, 1);
    return V_UNDEFINED;
}

void js_module_natives(js_t *js, object_t *target)
{
    js_method(js, target, "moduleParse", module_parse, 2, 0);
    js_method(js, target, "moduleSynthetic", module_synthetic, 2, 0);
    js_method(js, target, "moduleRequests", module_requests, 1, 0);
    js_method(js, target, "moduleSet", module_set, 3, 0);
    js_method(js, target, "moduleLink", module_link_native, 1, 0);
    js_method(js, target, "moduleEvaluate", module_evaluate_native, 1, 0);
    js_method(js, target, "moduleNamespace", module_namespace, 1, 0);
    js_method(js, target, "moduleHooks", module_hooks, 2, 0);
}

void init_module_classes(void)
{
    class_ops[CLASS_MODULE].mark = module_mark;
    class_ops[CLASS_NAMESPACE].exotic = &namespace_exotic;
    class_ops[CLASS_NAMESPACE].mark = namespace_mark;
}
