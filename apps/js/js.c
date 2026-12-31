#include "js/engine.h"
#include "lib/heap.h"

/* The engine as the embedding program sees it */

static object_t *plain_proto(js_t *js, object_t *proto)
{
    return object_new(js, proto, CLASS_OBJECT, sizeof(object_t));
}

static object_t *wrapper_proto(js_t *js, object_class_t class, value_t value)
{
    object_t *o = object_new(js, js->protos[PROTO_OBJECT], class, sizeof(wrapper_t));
    if (o)
        ((wrapper_t *)o)->value = value;
    return o;
}

static value_t function_prototype_call(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)js, (void)self, (void)argc, (void)argv, (void)magic;
    return V_UNDEFINED;
}

static bool make_protos(js_t *js)
{
    object_t *object = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
    if (!object)
        return false;
    object->flags |= OBJECT_IMMUTABLE_PROTO;
    js->protos[PROTO_OBJECT] = object;
    native_function_t *f =
        (native_function_t *)object_new(js, object, CLASS_NATIVE, sizeof(native_function_t));
    if (!f)
        return false;
    f->call = function_prototype_call;
    f->data = V_UNDEFINED;
    f->object.flags |= OBJECT_CALLABLE;
    js->protos[PROTO_FUNCTION] = &f->object;
    object_t *array = object_new(js, object, CLASS_ARRAY, sizeof(object_t));
    js->protos[PROTO_ARRAY] = array;
    js->protos[PROTO_BOOLEAN] = wrapper_proto(js, CLASS_BOOLEAN, V_FALSE);
    js->protos[PROTO_NUMBER] = wrapper_proto(js, CLASS_NUMBER, v_int(0));
    js->protos[PROTO_STRING] = wrapper_proto(js, CLASS_STRING, js->names[A_empty]);
    /* The rest are plain objects; some inherit from others of the list */
    static const struct
    {
        int proto, parent;
    } parents[] = {
        {PROTO_ERROR, PROTO_OBJECT},
        {PROTO_EVAL_ERROR, PROTO_ERROR},
        {PROTO_RANGE_ERROR, PROTO_ERROR},
        {PROTO_REFERENCE_ERROR, PROTO_ERROR},
        {PROTO_SYNTAX_ERROR, PROTO_ERROR},
        {PROTO_TYPE_ERROR, PROTO_ERROR},
        {PROTO_URI_ERROR, PROTO_ERROR},
        {PROTO_AGGREGATE_ERROR, PROTO_ERROR},
        {PROTO_SYMBOL, PROTO_OBJECT},
        {PROTO_BIGINT, PROTO_OBJECT},
        {PROTO_DATE, PROTO_OBJECT},
        {PROTO_REGEXP, PROTO_OBJECT},
        {PROTO_MAP, PROTO_OBJECT},
        {PROTO_SET, PROTO_OBJECT},
        {PROTO_WEAKMAP, PROTO_OBJECT},
        {PROTO_WEAKSET, PROTO_OBJECT},
        {PROTO_WEAKREF, PROTO_OBJECT},
        {PROTO_FINALIZATION, PROTO_OBJECT},
        {PROTO_PROMISE, PROTO_OBJECT},
        {PROTO_ARRAYBUFFER, PROTO_OBJECT},
        {PROTO_SHAREDARRAYBUFFER, PROTO_OBJECT},
        {PROTO_DATAVIEW, PROTO_OBJECT},
        {PROTO_TYPEDARRAY, PROTO_OBJECT},
        {PROTO_INT8, PROTO_TYPEDARRAY},
        {PROTO_UINT8, PROTO_TYPEDARRAY},
        {PROTO_UINT8C, PROTO_TYPEDARRAY},
        {PROTO_INT16, PROTO_TYPEDARRAY},
        {PROTO_UINT16, PROTO_TYPEDARRAY},
        {PROTO_INT32, PROTO_TYPEDARRAY},
        {PROTO_UINT32, PROTO_TYPEDARRAY},
        {PROTO_FLOAT32, PROTO_TYPEDARRAY},
        {PROTO_FLOAT64, PROTO_TYPEDARRAY},
        {PROTO_BIGINT64, PROTO_TYPEDARRAY},
        {PROTO_BIGUINT64, PROTO_TYPEDARRAY},
        {PROTO_ITERATOR, PROTO_OBJECT},
        {PROTO_ASYNC_ITERATOR, PROTO_OBJECT},
        {PROTO_ARRAY_ITERATOR, PROTO_ITERATOR},
        {PROTO_STRING_ITERATOR, PROTO_ITERATOR},
        {PROTO_MAP_ITERATOR, PROTO_ITERATOR},
        {PROTO_SET_ITERATOR, PROTO_ITERATOR},
        {PROTO_REGEXP_ITERATOR, PROTO_ITERATOR},
        {PROTO_GENERATOR, PROTO_ITERATOR},
        {PROTO_ASYNC_GENERATOR, PROTO_ASYNC_ITERATOR},
        {PROTO_GENERATOR_FUNCTION, PROTO_FUNCTION},
        {PROTO_ASYNC_FUNCTION, PROTO_FUNCTION},
        {PROTO_ASYNC_GENERATOR_FUNCTION, PROTO_FUNCTION},
        {PROTO_ASYNC_FROM_SYNC_ITERATOR, PROTO_ASYNC_ITERATOR},
        {PROTO_ITERATOR_HELPER, PROTO_ITERATOR},
        {PROTO_WRAP_FOR_VALID_ITERATOR, PROTO_ITERATOR},
    };
    for (uint32_t i = 0; i < sizeof(parents) / sizeof(parents[0]); ++i)
        js->protos[parents[i].proto] = plain_proto(js, js->protos[parents[i].parent]);
    for (int i = 0; i < PROTO_COUNT; ++i)
        if (!js->protos[i])
            return false;
    return true;
}

static value_t console_print(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self;
    if (!js->host.print)
        return V_UNDEFINED;
    builder_t b;
    builder_init(js, &b);
    int i = 0;
    if (argc && is_string(argv[0]))
    {
        /* Substitutions of the first string: %s %d %i %f %o %O %c %% */
        string_t *f = str_flat(js, argv[0]);
        if (!f)
        {
            builder_free(&b);
            return js_throw_memory(js);
        }
        i = 1;
        for (uint32_t k = 0; k < f->length; ++k)
        {
            uint32_t c = str_at(f, k);
            uint32_t d = k + 1 < f->length ? str_at(f, k + 1) : 0;
            if (c != '%' || !d)
            {
                builder_unit(&b, (uint16_t)c);
                continue;
            }
            if (d == '%')
            {
                builder_unit(&b, '%');
                ++k;
                continue;
            }
            if (d != 's' && d != 'd' && d != 'i' && d != 'f' && d != 'o' && d != 'O' && d != 'c')
            {
                builder_unit(&b, '%');
                continue;
            }
            ++k;
            if (i >= argc)
            {
                builder_unit(&b, '%');
                builder_unit(&b, (uint16_t)d);
                continue;
            }
            value_t v = argv[i++], s;
            if (d == 'c')
                continue; /* styles: not shown */
            if (d == 'd' || d == 'i' || d == 'f')
            {
                if (is_bigint(v))
                    s = js_inspect(js, v, true);
                else if (is_symbol(v))
                    s = js->names[A_NaN];
                else
                {
                    num_t n;
                    if (js_to_number(js, v, &n) < 0)
                        s = V_EXCEPTION;
                    else
                        s = js_to_string(js, v_number(d == 'i' ? num_trunc(n) : n));
                }
            }
            else
                s = js_inspect(js, v, d == 's' && (is_string(v) || !is_object(v)));
            if (s == V_EXCEPTION)
            {
                builder_free(&b);
                return s;
            }
            builder_string(&b, s);
        }
    }
    for (; i < argc; ++i)
    {
        if (i)
            builder_unit(&b, ' ');
        value_t v = argv[i];
        value_t s = js_inspect(js, v, is_string(v));
        if (s == V_EXCEPTION)
        {
            builder_free(&b);
            return s;
        }
        builder_string(&b, s);
    }
    value_t text = builder_finish(&b);
    if (text == V_EXCEPTION)
        return text;
    uint32_t length;
    char *utf8 = str_utf8(js, text, &length);
    if (!utf8)
        return js_throw_memory(js);
    js->host.print(js->host.data, magic, utf8, length);
    heap_free(utf8);
    if (magic == 3 && js->dev_stacks)
    {
        /* For the developers: where the page printed its error from */
        char where[700];
        uint32_t used = js_stack_places(js, where, sizeof(where));
        if (used)
            js->host.print(js->host.data, 2, where, used);
    }
    return V_UNDEFINED;
}

static void init_console(js_t *js)
{
    object_t *console = plain_proto(js, js->protos[PROTO_OBJECT]);
    if (!console)
        return;
    js_define(js, js->global, js->names[A_console], v_object(console), PROP_HIDDEN);
    js_method(js, console, "log", console_print, 0, 0);
    js_method(js, console, "info", console_print, 0, 1);
    js_method(js, console, "warn", console_print, 0, 2);
    js_method(js, console, "error", console_print, 0, 3);
    js_method(js, console, "debug", console_print, 0, 4);
    js_method(js, console, "trace", console_print, 0, 4);
}

js_t *js_new(const js_host_t *host, uint32_t memory_limit, uint32_t time_limit)
{
    js_t *js = heap_alloc(sizeof(js_t));
    if (!js)
        return 0;
    memset(js, 0, sizeof(js_t));
    if (host)
        js->host = *host;
    js->limit = memory_limit;
    js->next_collection = memory_limit / 4 < (2u << 20) ? memory_limit / 4 : (2u << 20);
    js->time_limit = time_limit;
    /* The engine may use JS_STACK bytes of the C stack below the place it was made at */
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
    js->stack_floor = here > JS_STACK ? here - JS_STACK : 0;
    js->exception = V_UNDEFINED;
    js->new_target = V_UNDEFINED;
    js->registry = js->throw_type_error = js->array_proto_values = js->array_iterator_next =
        V_UNDEFINED;
    js->promise_then = js->eval_function = js->function_has_instance = V_UNDEFINED;
    js->reaction_job = js->thenable_job = js->regexp_cache = V_UNDEFINED;
    js->kept = js->unhandled = js->host_classes = js->host_roots = js->memory_error = V_UNDEFINED;
    js->legacy_input = js->module_loader = js->module_meta = V_UNDEFINED;
    js->steps = 4096;
    for (int i = 0; i < ATOM_COUNT; ++i)
        js->names[i] = V_UNDEFINED;
    for (int i = 0; i < SYM_COUNT; ++i)
        js->symbols[i] = V_UNDEFINED;
    for (int i = 0; i < 256; ++i)
        js->units[i] = V_UNDEFINED;
    if (!machine_init(js))
    {
        js_free(js);
        return 0;
    }
    /* The collector does not run until the machine does, so nothing needs roots here */
#define ATOM(id, text) js->names[id] = atom_new(js, text);
#include "js/atoms.h"
#undef ATOM
    static const char *const symbol_names[] = {
        "Symbol.asyncIterator", "Symbol.hasInstance", "Symbol.isConcatSpreadable",
        "Symbol.iterator",      "Symbol.match",       "Symbol.matchAll",
        "Symbol.replace",       "Symbol.search",      "Symbol.species",
        "Symbol.split",         "Symbol.toPrimitive", "Symbol.toStringTag",
        "Symbol.unscopables"};
    for (int i = 0; i < SYM_COUNT; ++i)
        js->symbols[i] = symbol_new(js, str_ascii(js, symbol_names[i]), false);
    if (!make_protos(js))
    {
        js_free(js);
        return 0;
    }
    object_t *registry = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
    js->global = plain_proto(js, js->protos[PROTO_OBJECT]);
    js->global_lexical = object_new(js, 0, CLASS_OBJECT, sizeof(object_t));
    if (!registry || !js->global || !js->global_lexical)
    {
        js_free(js);
        return 0;
    }
    js->registry = v_object(registry);
    init_arguments_class();
    init_module_classes();
    init_for_in_class();
    init_object(js);
    init_function(js);
    init_error(js);
    init_symbol(js);
    init_global(js);
    init_array(js);
    init_string(js);
    init_number(js);
    init_iterator(js);
    init_json(js);
    init_date(js);
    init_regexp(js);
    init_collections(js);
    init_promise(js);
    init_proxy(js);
    init_typed(js);
    init_generator(js);
    init_console(js);
    js->memory_error = js_make_error(js, ERR_RANGE, str_ascii(js, "Out of memory"));
    if (js->out_of_memory || js->memory_error == V_EXCEPTION)
    {
        js_free(js);
        return 0;
    }
    js->exception = V_UNDEFINED;
    js->throwing = false;
    if (js->host.date_now)
        math_seed((uint64_t)js->host.date_now(js->host.data));
    if (js->host.clock_ms)
        math_seed(js->host.clock_ms(js->host.data));
    return js;
}

void js_free(js_t *js)
{
    if (!js)
        return;
    gc_free_all(js);
    while (js->jobs)
    {
        job_t *next = js->jobs->next;
        heap_free(js->jobs);
        js->jobs = next;
    }
    machine_free(js);
    heap_free(js);
}

uint32_t js_memory(js_t *js)
{
    return js->bytes;
}

static void start_run(js_t *js)
{
    js->started = js->host.clock_ms ? js->host.clock_ms(js->host.data) : 0;
    js->steps = 4096;
    js->terminated = false;
    js->stopped = false;
}

bool js_stopped(js_t *js)
{
    return js->stopped;
}

static void describe_exception(js_t *js, value_t e, char *error, uint32_t capacity);

void js_limit_after_stop(js_t *js, uint32_t ms)
{
    js->limit_after_stop = ms;
}

void js_dev_stacks(js_t *js, bool on)
{
    js->dev_stacks = on;
}

void js_describe(js_t *js, value_t e, char *error, uint32_t capacity)
{
    describe_exception(js, e, error, capacity);
}

/* Writes the text of an exception, with where it came from, into error */
static void describe_exception(js_t *js, value_t e, char *error, uint32_t capacity)
{
    if (!error || !capacity)
        return;
    error[0] = '\0';
    js_root(js, &e);
    value_t text = V_EXCEPTION;
    value_t where = V_UNDEFINED;
    if (is_object(e) && class_of(object_of(e)) == CLASS_ERROR && (js->timed_out || js->dev_stacks) && js->host.print)
    {
        js->timed_out = false;
        /* A script stopped for running too long: where it was is worth more than its line */
        entry_t *stack = prop_find(js, object_of(e), js->names[A_stack]);
        uint32_t length;
        char *utf8 = stack && is_string(stack->value) ? str_utf8(js, stack->value, &length) : 0;
        if (utf8)
        {
            js->host.print(js->host.data, 2, utf8, length);
            heap_free(utf8);
        }
    }
    if (is_object(e) && class_of(object_of(e)) == CLASS_ERROR)
    {
        /* Error objects: their own toString, and the place of their first frame */
        text = js_invoke(js, e, js->names[A_toString], 0, 0);
        entry_t *line = prop_find(js, object_of(e), js->names[A_lineNumber]);
        entry_t *file = prop_find(js, object_of(e), js->names[A_fileName]);
        entry_t *column = prop_find(js, object_of(e), js->names[A_columnNumber]);
        if (line && file && is_string(file->value) && column)
            where = js_format(js, "%v:%v:%v", file->value, line->value, column->value);
        else if (line && file && is_string(file->value))
            where = js_format(js, "%v:%v", file->value, line->value);
        else
        {
            entry_t *stack = prop_find(js, object_of(e), js->names[A_stack]);
            if (stack && is_string(stack->value))
            {
                string_t *s = str_flat(js, stack->value);
                /* The text after the first "at " up to the end of its line, without ( ) */
                uint32_t i = 0, n = s ? s->length : 0;
                while (i + 3 < n &&
                       !(str_at(s, i) == 'a' && str_at(s, i + 1) == 't' && str_at(s, i + 2) == ' '))
                    ++i;
                if (i + 3 < n)
                {
                    i += 3;
                    uint32_t end = i;
                    while (end < n && str_at(s, end) != '\n')
                        ++end;
                    uint32_t open = i;
                    while (open < end && str_at(s, open) != '(')
                        ++open;
                    if (open < end)
                    {
                        i = open + 1;
                        if (end > i && str_at(s, end - 1) == ')')
                            --end;
                    }
                    where = str_slice(js, stack->value, i, end);
                }
            }
        }
    }
    if (text == V_EXCEPTION)
    {
        js_catch(js);
        js->terminated = false;
        text = js_to_string(js, e);
        if (text == V_EXCEPTION)
        {
            js_catch(js);
            text = str_ascii(js, "Uncaught exception");
        }
        else
            text = js_format(js, "Uncaught %v", text);
    }
    /* Long addresses lose their middle, so that the line and column at the end stay */
    if (is_string(where) && str_length(where) > 160)
    {
        uint32_t length = str_length(where);
        value_t head = str_slice(js, where, 0, 80);
        value_t tail = head == V_EXCEPTION ? V_EXCEPTION : str_slice(js, where, length - 70, length);
        where = tail == V_EXCEPTION ? V_UNDEFINED : js_format(js, "%v...%v", head, tail);
        if (where == V_EXCEPTION)
        {
            js_catch(js);
            where = V_UNDEFINED;
        }
    }
    if (text != V_EXCEPTION && is_string(where))
        text = js_format(js, "%v (%v)", text, where);
    if (text == V_EXCEPTION)
    {
        js_catch(js);
        text = str_ascii(js, "Out of memory");
    }
    uint32_t length;
    char *utf8 = text == V_EXCEPTION ? 0 : str_utf8(js, text, &length);
    if (utf8)
    {
        uint32_t n = length < capacity - 1 ? length : capacity - 1;
        memcpy(error, utf8, n);
        error[n] = '\0';
        heap_free(utf8);
    }
    js_unroot(js, 1);
}

static void report(js_t *js, value_t e)
{
    char text[512];
    describe_exception(js, e, text, sizeof(text));
    if (js->host.print)
        js->host.print(js->host.data, 3, text, cstring_length(text));
}

/* The end of a task: its exception described, then the jobs of promises */
static bool end_task(js_t *js, value_t r, value_t *result, char *error, uint32_t error_capacity)
{
    bool ok = r != V_EXCEPTION;
    if (!ok)
    {
        bool terminated = js->terminated;
        value_t e = js_catch(js);
        js->terminated = false;
        describe_exception(js, e, error, error_capacity);
        if (terminated)
            js->terminated = true;
        r = V_UNDEFINED;
    }
    js->kept = V_UNDEFINED;
    js_root(js, &r);
    if (!js->terminated)
        js_run_jobs(js);
    js->terminated = false;
    js_unroot(js, 1);
    if (result)
        *result = r;
    else
        gc_maybe(js);
    return ok;
}

bool js_host_run(js_t *js, const char *source, uint32_t length, const char *name, uint32_t line,
                 value_t *result, char *error, uint32_t error_capacity)
{
    start_run(js);
    compile_t c = {0};
    c.source = source;
    c.length = length;
    c.name = name;
    c.line = line ? line : 1;
    c.eval_scope = V_UNDEFINED;
    value_t code = compile(js, &c);
    value_t r = code;
    if (code != V_EXCEPTION)
    {
        js_root(js, &code);
        value_t fn = closure_new(js, pointer_of(code), 0, 0);
        js_unroot(js, 1);
        r = fn == V_EXCEPTION ? fn : js_call(js, fn, v_object(js->global), 0, 0);
    }
    return end_task(js, r, result, error, error_capacity);
}

bool js_run(js_t *js, const char *source, uint32_t length, const char *name, uint32_t line,
            char *error, uint32_t error_capacity)
{
    return js_host_run(js, source, length, name, line, 0, error, error_capacity);
}

bool js_host_call(js_t *js, value_t f, value_t self, int argc, value_t *argv, value_t *result,
                  char *error, uint32_t error_capacity)
{
    start_run(js);
    value_t r = js_call(js, f, self, argc, argv);
    return end_task(js, r, result, error, error_capacity);
}

uint32_t js_host_keep(js_t *js, value_t v)
{
    if (!is_object(js->host_roots))
    {
        value_t list = array_new(js, 0);
        if (list == V_EXCEPTION)
        {
            js_catch(js);
            return UINT32_MAX;
        }
        js->host_roots = list;
    }
    uint32_t index = (uint32_t)js_length_of(js, js->host_roots);
    if (!array_push(js, js->host_roots, v))
    {
        js_catch(js);
        return UINT32_MAX;
    }
    return index;
}

value_t js_host_kept(js_t *js, uint32_t index)
{
    if (!is_object(js->host_roots) || index == UINT32_MAX)
        return V_UNDEFINED;
    value_t v = js_get_index(js, js->host_roots, index);
    return v == V_EXCEPTION ? (js_catch(js), V_UNDEFINED) : v;
}

void js_run_jobs(js_t *js)
{
    start_run(js);
    while (js->jobs && !js->terminated)
    {
        job_t *j = js->jobs;
        js->jobs = j->next;
        if (!js->jobs)
            js->last_job = 0;
        value_t f = j->function, args[3] = {j->args[0], j->args[1], j->args[2]};
        int argc = j->argc;
        heap_free(j);
        js_root(js, &f);
        js_root(js, &args[0]);
        js_root(js, &args[1]);
        js_root(js, &args[2]);
        value_t r = js_call(js, f, V_UNDEFINED, argc, args);
        js_unroot(js, 4);
        js->kept = V_UNDEFINED;
        if (r == V_EXCEPTION)
        {
            value_t e = js_catch(js);
            bool terminated = js->terminated;
            js->terminated = false;
            report(js, e);
            js->terminated = terminated;
        }
        gc_maybe(js);
    }
    if (js->terminated)
    {
        /* The jobs of a stopped run are dropped */
        while (js->jobs)
        {
            job_t *next = js->jobs->next;
            heap_free(js->jobs);
            js->jobs = next;
        }
        js->last_job = 0;
    }
    promise_report_unhandled(js);
    js->terminated = false;
}

void job_enqueue(js_t *js, value_t function, int argc, value_t *argv)
{
    job_t *j = heap_alloc(sizeof(job_t));
    if (!j)
    {
        js_throw_memory(js);
        return;
    }
    j->next = 0;
    j->function = function;
    j->argc = argc > 3 ? 3 : argc;
    for (int i = 0; i < 3; ++i)
        j->args[i] = i < argc ? argv[i] : V_UNDEFINED;
    if (js->last_job)
        js->last_job->next = j;
    else
        js->jobs = j;
    js->last_job = j;
}
