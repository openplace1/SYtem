#include "js/regexp.h"
#include "lib/heap.h"

/* RegExp objects and their methods; regexp.c compiles and runs the patterns */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

#define CACHE_ENTRIES 16 /* each: source, flags, program, names */

static void regexp_mark(js_t *js, object_t *o)
{
    regexp_t *r = (regexp_t *)o;
    gc_mark_value(js, r->source);
    gc_mark_value(js, r->flags);
    gc_mark_value(js, r->program);
    gc_mark_value(js, r->names);
}

static bool is_regexp_object(value_t v)
{
    return is_object(v) && class_of(object_of(v)) == CLASS_REGEXP;
}

/* The program of a pattern, compiled once for each recent source and flags */
static bool compile_cached(js_t *js, value_t source, int flags, value_t *program, value_t *names)
{
    value_box_t *cache = is_heap(js->regexp_cache) ? pointer_of(js->regexp_cache) : 0;
    if (cache)
        for (uint32_t i = 0; i < CACHE_ENTRIES; ++i)
        {
            value_t *e = cache->values + i * 4;
            if (is_string(e[0]) && int_of(e[1]) == flags && str_equal(js, e[0], source))
            {
                *program = e[2];
                *names = e[3];
                return true;
            }
        }
    const char *message;
    js_root(js, &source);
    bool ok = regexp_compile(js, source, flags, program, names, &message);
    js_unroot(js, 1);
    if (!ok)
    {
        if (js->out_of_memory)
            return js_throw_memory(js), false;
        static const char letters[] = "gimsuydv";
        static const int bits[] = {RE_GLOBAL,  RE_IGNORE_CASE, RE_MULTILINE, RE_DOT_ALL,
                                   RE_UNICODE, RE_STICKY,      RE_INDICES,   RE_SETS};
        char text[9];
        uint32_t n = 0;
        for (int i = 0; i < 8; ++i)
            if (flags & bits[i])
                text[n++] = letters[i];
        text[n] = '\0';
        js_throw_error(js, ERR_SYNTAX, "Invalid regular expression: /%v/%s: %s", source, text,
                       message);
        return false;
    }
    if (!cache)
    {
        js_root(js, program);
        js_root(js, names);
        js_root(js, &source);
        cache = box_new(js, CACHE_ENTRIES * 4);
        js_unroot(js, 3);
        if (!cache)
            return true;
        js->regexp_cache = v_cell(cache);
    }
    value_t *e = cache->values + js->regexp_cache_next * 4;
    js->regexp_cache_next = (js->regexp_cache_next + 1) % CACHE_ENTRIES;
    string_t *flat = str_flat(js, source);
    e[0] = flat ? v_string(flat) : V_UNDEFINED;
    e[1] = v_int(flags);
    e[2] = *program;
    e[3] = *names;
    return true;
}

/* The canonical text of the flags */
static value_t flags_text(js_t *js, int flags)
{
    static const char letters[] = "dgimsuvy";
    static const int bits[] = {RE_INDICES, RE_GLOBAL,  RE_IGNORE_CASE, RE_MULTILINE,
                               RE_DOT_ALL, RE_UNICODE, RE_SETS,        RE_STICKY};
    char text[9];
    uint32_t n = 0;
    for (int i = 0; i < 8; ++i)
        if (flags & bits[i])
            text[n++] = letters[i];
    text[n] = '\0';
    return str_ascii(js, text);
}

/* RegExpInitialize on a new or old object */
static value_t initialize(js_t *js, object_t *o, value_t pattern, value_t flags)
{
    value_t ov = v_object(o);
    js_root(js, &ov);
    js_root(js, &pattern);
    js_root(js, &flags);
    value_t result = V_EXCEPTION;
    value_t source = is_undefined(pattern) ? js->names[A_empty] : js_to_string(js, pattern);
    if (source == V_EXCEPTION)
        goto done;
    js_root(js, &source);
    value_t f = is_undefined(flags) ? js->names[A_empty] : js_to_string(js, flags);
    if (f == V_EXCEPTION)
        goto done2;
    int bits = regexp_parse_flags(js, f);
    if (bits < 0)
    {
        js_throw_error(js, ERR_SYNTAX, "Invalid flags supplied to RegExp constructor '%v'", f);
        goto done2;
    }
    value_t program = V_UNDEFINED, names = V_UNDEFINED;
    if (!compile_cached(js, source, bits, &program, &names))
        goto done2;
    js_root(js, &program);
    js_root(js, &names);
    value_t text = flags_text(js, bits);
    js_unroot(js, 2);
    if (text == V_EXCEPTION)
        goto done2;
    regexp_t *r = (regexp_t *)object_of(ov);
    r->source = source;
    r->flags = text;
    r->program = program;
    r->names = names;
    r->bits = (uint32_t)bits;
    r->groups = ((blob_t *)pointer_of(program))->words[1];
    if (js_set(js, ov, js->names[A_lastIndex], v_int(0), true) < 0)
        goto done2;
    result = ov;
done2:
    js_unroot(js, 1);
done:
    js_unroot(js, 3);
    return result;
}

static object_t *regexp_alloc(js_t *js, object_t *proto)
{
    regexp_t *r = (regexp_t *)object_new(js, proto, CLASS_REGEXP, sizeof(regexp_t));
    if (!r)
        return 0;
    r->source = r->flags = js->names[A_empty];
    r->program = r->names = V_UNDEFINED;
    if (!prop_add(js, &r->object, js->names[A_lastIndex], v_int(0), PROP_WRITABLE))
        return 0;
    return &r->object;
}

value_t regexp_create(js_t *js, value_t pattern, value_t flags)
{
    object_t *o = regexp_alloc(js, js->protos[PROTO_REGEXP]);
    if (!o)
        return js_throw_memory(js);
    return initialize(js, o, pattern, flags);
}

/* IsRegExp: 1, 0 or -1 */
static int is_regexp(js_t *js, value_t v)
{
    if (!is_object(v))
        return 0;
    value_t m = js_get(js, v, js->symbols[SYM_MATCH]);
    if (m == V_EXCEPTION)
        return -1;
    if (!is_undefined(m))
        return js_truthy(m);
    return is_regexp_object(v);
}

NATIVE(regexp_constructor)
{
    UNUSED;
    value_t pattern = arg(argc, argv, 0), flags = arg(argc, argv, 1);
    js_root(js, &pattern);
    js_root(js, &flags);
    value_t result = V_EXCEPTION;
    value_t new_target = js->new_target;
    js_root(js, &new_target);
    int pattern_is_regexp = is_regexp(js, pattern);
    if (pattern_is_regexp < 0)
        goto done;
    if (is_undefined(new_target))
    {
        new_target = v_object(js->ctors[CTOR_REGEXP]);
        if (pattern_is_regexp && is_undefined(flags))
        {
            value_t c = js_get(js, pattern, js->names[A_constructor]);
            if (c == V_EXCEPTION)
                goto done;
            if (c == new_target)
            {
                result = pattern;
                goto done;
            }
        }
    }
    if (is_regexp_object(pattern))
    {
        regexp_t *r = (regexp_t *)object_of(pattern);
        if (is_undefined(flags))
            flags = r->flags;
        pattern = r->source;
    }
    else if (pattern_is_regexp)
    {
        value_t source = js_get(js, pattern, js->names[A_source]);
        if (source == V_EXCEPTION)
            goto done;
        if (is_undefined(flags))
        {
            js_root(js, &source);
            flags = js_get(js, pattern, js->names[A_flags]);
            js_unroot(js, 1);
            if (flags == V_EXCEPTION)
                goto done;
        }
        pattern = source;
    }
    {
        object_t *proto = js_proto_from(js, new_target, PROTO_REGEXP);
        if (!proto)
            goto done;
        object_t *o = regexp_alloc(js, proto);
        if (!o)
        {
            js_throw_memory(js);
            goto done;
        }
        result = initialize(js, o, pattern, flags);
    }
done:
    js_unroot(js, 3);
    return result;
}

static uint32_t advance(string_t *s, uint32_t index, bool unicode)
{
    if (!unicode || index + 1 >= s->length)
        return index + 1;
    uint16_t c = str_at(s, index);
    if (c >= 0xD800 && c <= 0xDBFF)
    {
        uint16_t d = str_at(s, index + 1);
        if (d >= 0xDC00 && d <= 0xDFFF)
            return index + 2;
    }
    return index + 1;
}

/* RegExpBuiltinExec */
static value_t builtin_exec(js_t *js, value_t rv, value_t s)
{
    js_root(js, &rv);
    js_root(js, &s);
    value_t result = V_EXCEPTION;
    int32_t local[32];
    int32_t *captures = local;
    value_t a = V_UNDEFINED, groups = V_UNDEFINED, indices = V_UNDEFINED,
            index_groups = V_UNDEFINED;
    js_root(js, &a);
    js_root(js, &groups);
    js_root(js, &indices);
    js_root(js, &index_groups);
    value_t li = js_get(js, rv, js->names[A_lastIndex]);
    uint64_t last_index;
    if (li == V_EXCEPTION || js_to_length(js, li, &last_index) < 0)
        goto done;
    regexp_t *r = (regexp_t *)object_of(rv);
    uint32_t bits = r->bits;
    bool global = bits & RE_GLOBAL, sticky = bits & RE_STICKY;
    if (!global && !sticky)
        last_index = 0;
    uint32_t length = str_length(s);
    uint32_t groups_count = r->groups;
    if (groups_count * 2 > 32)
    {
        captures = heap_alloc(groups_count * 2 * 4u);
        if (!captures)
        {
            captures = local;
            js_throw_memory(js);
            goto done;
        }
    }
    int m = 0;
    if (last_index <= length)
    {
        value_t program = r->program;
        js_root(js, &program);
        m = regexp_match(js, program, s, (uint32_t)last_index, captures);
        js_unroot(js, 1);
        if (m < 0)
            goto done;
    }
    if (m == 0)
    {
        if ((global || sticky) && js_set(js, rv, js->names[A_lastIndex], v_int(0), true) < 0)
            goto done;
        result = V_NULL;
        goto done;
    }
    js->legacy_input = s;
    js->legacy_groups = groups_count < 10 ? groups_count : 10;
    for (uint32_t i = 0; i < 2 * js->legacy_groups; ++i)
        js->legacy[i] = captures[i];
    r = (regexp_t *)object_of(rv);
    if ((global || sticky) &&
        js_set(js, rv, js->names[A_lastIndex], v_number(num_from_int(captures[1])), true) < 0)
        goto done;
    r = (regexp_t *)object_of(rv);
    bool has_indices = r->bits & RE_INDICES;
    value_t names = r->names;
    js_root(js, &names);
    a = array_new(js, 0);
    if (a == V_EXCEPTION)
        goto done2;
    for (uint32_t i = 0; i < groups_count; ++i)
    {
        value_t v = V_UNDEFINED;
        if (captures[2 * i] >= 0)
        {
            v = str_slice(js, s, (uint32_t)captures[2 * i], (uint32_t)captures[2 * i + 1]);
            if (v == V_EXCEPTION)
                goto done2;
        }
        if (!array_push(js, a, v))
        {
            js_throw_memory(js);
            goto done2;
        }
    }
    js_create_data(js, object_of(a), js->names[A_index], v_int(captures[0]));
    js_create_data(js, object_of(a), js->names[A_input], s);
    if (has_indices)
    {
        indices = array_new(js, 0);
        if (indices == V_EXCEPTION)
            goto done2;
        for (uint32_t i = 0; i < groups_count; ++i)
        {
            value_t pair = V_UNDEFINED;
            if (captures[2 * i] >= 0)
            {
                value_t ends[2] = {v_int(captures[2 * i]), v_int(captures[2 * i + 1])};
                pair = array_from(js, ends, 2);
                if (pair == V_EXCEPTION)
                    goto done2;
            }
            if (!array_push(js, indices, pair))
            {
                js_throw_memory(js);
                goto done2;
            }
        }
    }
    if (is_heap(names))
    {
        groups = v_object(object_new(js, 0, CLASS_OBJECT, sizeof(object_t)));
        if (!object_of(groups))
        {
            js_throw_memory(js);
            goto done2;
        }
        if (has_indices)
        {
            index_groups = v_object(object_new(js, 0, CLASS_OBJECT, sizeof(object_t)));
            if (!object_of(index_groups))
            {
                js_throw_memory(js);
                goto done2;
            }
        }
        value_box_t *nb = pointer_of(names);
        for (uint32_t i = 1; i < groups_count; ++i)
        {
            value_t name = nb->values[i];
            if (!is_string(name))
                continue;
            key_t key = key_of(js, name);
            if (key == V_EXCEPTION)
                goto done2;
            /* Duplicate names: the group that took part, or undefined */
            bool matched = captures[2 * i] >= 0;
            entry_t *existing = prop_find(js, object_of(groups), key);
            if (existing && !matched)
                continue;
            value_t v = object_of(a)->elements[i];
            js_create_data(js, object_of(groups), key, v);
            if (has_indices)
                js_create_data(js, object_of(index_groups), key, object_of(indices)->elements[i]);
        }
    }
    js_create_data(js, object_of(a), js->names[A_groups], groups);
    if (has_indices)
    {
        js_create_data(js, object_of(indices), js->names[A_groups], index_groups);
        js_create_data(js, object_of(a), js->names[A_indices], indices);
    }
    if (js->out_of_memory)
    {
        js_throw_memory(js);
        goto done2;
    }
    result = a;
done2:
    js_unroot(js, 1);
done:
    if (captures != local)
        heap_free(captures);
    js_unroot(js, 6);
    return result;
}

/* RegExpExec */
static value_t regexp_exec(js_t *js, value_t r, value_t s)
{
    js_root(js, &r);
    js_root(js, &s);
    value_t exec = js_get(js, r, js->names[A_exec]);
    value_t result;
    if (exec == V_EXCEPTION)
        result = exec;
    else if (js_is_callable(exec))
    {
        result = js_call(js, exec, r, 1, &s);
        if (result != V_EXCEPTION && !is_object(result) && result != V_NULL)
            result = js_throw_error(js, ERR_TYPE, "object null is not a function");
    }
    else if (!is_regexp_object(r))
        result = js_throw_error(js, ERR_TYPE,
                                "RegExp exec method called on incompatible receiver %v", r);
    else
        result = builtin_exec(js, r, s);
    js_unroot(js, 2);
    return result;
}

static regexp_t *this_regexp(js_t *js, value_t self, const char *method)
{
    if (is_regexp_object(self))
        return (regexp_t *)object_of(self);
    js_throw_error(js, ERR_TYPE, "RegExp.prototype.%s called on incompatible receiver %v", method,
                   self);
    return 0;
}

NATIVE(regexp_proto_exec)
{
    UNUSED;
    if (!this_regexp(js, self, "exec"))
        return V_EXCEPTION;
    js_root(js, &self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    value_t r = s == V_EXCEPTION ? s : builtin_exec(js, self, s);
    js_unroot(js, 1);
    return r;
}

NATIVE(regexp_proto_test)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype.test called on incompatible receiver %v", self);
    js_root(js, &self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    value_t r = s == V_EXCEPTION ? s : regexp_exec(js, self, s);
    js_unroot(js, 1);
    return r == V_EXCEPTION ? r : v_bool(r != V_NULL);
}

NATIVE(regexp_proto_to_string)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype.toString called on incompatible receiver %v", self);
    js_root(js, &self);
    value_t source = js_get(js, self, js->names[A_source]);
    if (source != V_EXCEPTION)
        source = js_to_string(js, source);
    js_root(js, &source);
    value_t flags = source == V_EXCEPTION ? source : js_get(js, self, js->names[A_flags]);
    if (flags != V_EXCEPTION)
        flags = js_to_string(js, flags);
    value_t r = flags == V_EXCEPTION ? flags : js_format(js, "/%v/%v", source, flags);
    js_unroot(js, 2);
    return r;
}

NATIVE(regexp_proto_compile)
{
    UNUSED;
    regexp_t *r = this_regexp(js, self, "compile");
    if (!r)
        return V_EXCEPTION;
    value_t pattern = arg(argc, argv, 0), flags = arg(argc, argv, 1);
    if (is_regexp_object(pattern))
    {
        if (!is_undefined(flags))
            return js_throw_error(js, ERR_TYPE,
                                  "Cannot supply flags when constructing one RegExp from another");
        regexp_t *p = (regexp_t *)object_of(pattern);
        pattern = p->source;
        flags = p->flags;
    }
    return initialize(js, &r->object, pattern, flags);
}

/* The getters of flags: magic is the RE_ bit */
NATIVE(regexp_flag)
{
    UNUSED;
    if (is_regexp_object(self))
        return v_bool(((regexp_t *)object_of(self))->bits & (uint32_t)magic);
    if (is_object(self) && object_of(self) == js->protos[PROTO_REGEXP])
        return V_UNDEFINED;
    return js_throw_error(js, ERR_TYPE, "RegExp.prototype flag getter called on non-RegExp %v",
                          self);
}

NATIVE(regexp_flags)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE, "RegExp.prototype.flags getter called on non-object %v",
                              self);
    static const struct
    {
        int atom;
        char letter;
    } order[] = {{A_hasIndices, 'd'}, {A_global, 'g'},  {A_ignoreCase, 'i'},  {A_multiline, 'm'},
                 {A_dotAll, 's'},     {A_unicode, 'u'}, {A_unicodeSets, 'v'}, {A_sticky, 'y'}};
    char text[9];
    uint32_t n = 0;
    js_root(js, &self);
    for (int i = 0; i < 8; ++i)
    {
        value_t v = js_get(js, self, js->names[order[i].atom]);
        if (v == V_EXCEPTION)
        {
            js_unroot(js, 1);
            return v;
        }
        if (js_truthy(v))
            text[n++] = order[i].letter;
    }
    js_unroot(js, 1);
    text[n] = '\0';
    return str_ascii(js, text);
}

NATIVE(regexp_source)
{
    UNUSED;
    if (!is_regexp_object(self))
    {
        if (is_object(self) && object_of(self) == js->protos[PROTO_REGEXP])
            return str_ascii(js, "(?:)");
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype.source getter called on non-RegExp %v", self);
    }
    value_t source = ((regexp_t *)object_of(self))->source;
    string_t *s = str_flat(js, source);
    if (!s)
        return js_throw_memory(js);
    if (!s->length)
        return str_ascii(js, "(?:)");
    /* EscapeRegExpPattern: / outside classes and line terminators */
    builder_t b;
    builder_init(js, &b);
    bool in_class = false;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        uint16_t c = str_at(s, i);
        if (c == '\\' && i + 1 < s->length)
        {
            builder_unit(&b, c);
            builder_unit(&b, str_at(s, ++i));
            continue;
        }
        if (c == '[')
            in_class = true;
        else if (c == ']')
            in_class = false;
        if (c == '/' && !in_class)
            builder_ascii(&b, "\\/");
        else if (c == '\n')
            builder_ascii(&b, "\\n");
        else if (c == '\r')
            builder_ascii(&b, "\\r");
        else if (c == 0x2028)
            builder_ascii(&b, "\\u2028");
        else if (c == 0x2029)
            builder_ascii(&b, "\\u2029");
        else
            builder_unit(&b, c);
    }
    return builder_finish(&b);
}

/* Flags of an object as given by its flags property: whether it has the letter */
static bool has_flag(js_t *js, value_t flags, char letter)
{
    string_t *f = str_flat(js, flags);
    for (uint32_t i = 0; f && i < f->length; ++i)
        if (str_at(f, i) == (uint8_t)letter)
            return true;
    return false;
}

static value_t get_flags(js_t *js, value_t rx)
{
    value_t flags = js_get(js, rx, js->names[A_flags]);
    if (flags == V_EXCEPTION)
        return flags;
    return js_to_string(js, flags);
}

static int set_last_index(js_t *js, value_t rx, uint64_t index)
{
    return js_set(js, rx, js->names[A_lastIndex], v_number(num_from_int64((int64_t)index)), true);
}

/* Moves lastIndex past an empty match */
static int skip_empty(js_t *js, value_t rx, value_t s, bool unicode)
{
    value_t li = js_get(js, rx, js->names[A_lastIndex]);
    uint64_t index;
    if (li == V_EXCEPTION || js_to_length(js, li, &index) < 0)
        return -1;
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js), -1;
    uint64_t next = index >= f->length ? index + 1 : advance(f, (uint32_t)index, unicode);
    return set_last_index(js, rx, next);
}

NATIVE(regexp_symbol_match)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype[Symbol.match] called on non-object %v", self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &self);
    js_root(js, &s);
    value_t result = V_EXCEPTION, a = V_UNDEFINED;
    js_root(js, &a);
    value_t flags = get_flags(js, self);
    if (flags == V_EXCEPTION)
        goto done;
    if (!has_flag(js, flags, 'g'))
    {
        result = regexp_exec(js, self, s);
        goto done;
    }
    bool unicode = has_flag(js, flags, 'u') || has_flag(js, flags, 'v');
    if (set_last_index(js, self, 0) < 0)
        goto done;
    a = array_new(js, 0);
    if (a == V_EXCEPTION)
        goto done;
    for (;;)
    {
        value_t m = regexp_exec(js, self, s);
        if (m == V_EXCEPTION)
            goto done;
        if (m == V_NULL)
        {
            result = object_of(a)->length ? a : V_NULL;
            goto done;
        }
        value_t text = js_get_index(js, m, 0);
        if (text != V_EXCEPTION)
            text = js_to_string(js, text);
        if (text == V_EXCEPTION)
            goto done;
        if (!array_push(js, a, text))
        {
            js_throw_memory(js);
            goto done;
        }
        if (!str_length(text) && skip_empty(js, self, s, unicode) < 0)
            goto done;
    }
done:
    js_unroot(js, 3);
    return result;
}

NATIVE(regexp_symbol_match_all)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype[Symbol.matchAll] called on non-object %v", self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &self);
    js_root(js, &s);
    value_t result = V_EXCEPTION, c = V_UNDEFINED, flags = V_UNDEFINED, matcher = V_UNDEFINED;
    js_root(js, &c);
    js_root(js, &flags);
    js_root(js, &matcher);
    c = species_constructor(js, self, v_object(js->ctors[CTOR_REGEXP]));
    if (c == V_EXCEPTION)
        goto done;
    flags = get_flags(js, self);
    if (flags == V_EXCEPTION)
        goto done;
    {
        value_t args[2] = {self, flags};
        matcher = js_construct(js, c, 2, args, c);
    }
    if (matcher == V_EXCEPTION)
        goto done;
    value_t li = js_get(js, self, js->names[A_lastIndex]);
    uint64_t last_index;
    if (li == V_EXCEPTION || js_to_length(js, li, &last_index) < 0 ||
        set_last_index(js, matcher, last_index) < 0)
        goto done;
    result = builtin_iterator_new(js, PROTO_REGEXP_ITERATOR, matcher, 0);
    if (result != V_EXCEPTION)
    {
        builtin_iterator_t *it = (builtin_iterator_t *)object_of(result);
        it->extra = s;
        it->flags = (uint8_t)((has_flag(js, flags, 'g') ? 1 : 0) |
                              (has_flag(js, flags, 'u') || has_flag(js, flags, 'v') ? 2 : 0));
    }
done:
    js_unroot(js, 5);
    return result;
}

NATIVE(regexp_iterator_next)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ITERATOR ||
        !is_string(((builtin_iterator_t *)object_of(self))->extra))
        return js_throw_error(
            js, ERR_TYPE, "RegExp String Iterator next called on incompatible receiver %v", self);
    builtin_iterator_t *it = (builtin_iterator_t *)object_of(self);
    if (is_undefined(it->target))
        return iter_result(js, V_UNDEFINED, true);
    js_root(js, &self);
    value_t rx = it->target, s = it->extra;
    js_root(js, &rx);
    js_root(js, &s);
    value_t result = V_EXCEPTION;
    value_t m = regexp_exec(js, rx, s);
    if (m == V_EXCEPTION)
        goto done;
    it = (builtin_iterator_t *)object_of(self);
    if (m == V_NULL)
    {
        it->target = V_UNDEFINED;
        result = iter_result(js, V_UNDEFINED, true);
        goto done;
    }
    js_root(js, &m);
    if (it->flags & 1)
    {
        value_t text = js_get_index(js, m, 0);
        if (text != V_EXCEPTION)
            text = js_to_string(js, text);
        if (text == V_EXCEPTION ||
            (!str_length(text) && skip_empty(js, rx, s, (it->flags & 2) != 0) < 0))
        {
            js_unroot(js, 1);
            goto done;
        }
    }
    else
        ((builtin_iterator_t *)object_of(self))->target = V_UNDEFINED;
    result = iter_result(js, m, false);
    js_unroot(js, 1);
done:
    js_unroot(js, 3);
    return result;
}

NATIVE(regexp_symbol_replace)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype[Symbol.replace] called on non-object %v", self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    value_t replace = arg(argc, argv, 1);
    value_t results = V_UNDEFINED, flags = V_UNDEFINED, captures = V_UNDEFINED,
            groups = V_UNDEFINED;
    value_t matched = V_UNDEFINED, piece = V_UNDEFINED;
    js_root(js, &self);
    js_root(js, &s);
    js_root(js, &replace);
    js_root(js, &results);
    js_root(js, &flags);
    js_root(js, &captures);
    js_root(js, &groups);
    js_root(js, &matched);
    js_root(js, &piece);
    value_t result = V_EXCEPTION;
    builder_t b;
    builder_init(js, &b);
    bool functional = js_is_callable(replace);
    if (!functional)
    {
        replace = js_to_string(js, replace);
        if (replace == V_EXCEPTION)
            goto done;
    }
    flags = get_flags(js, self);
    if (flags == V_EXCEPTION)
        goto done;
    bool global = has_flag(js, flags, 'g');
    bool unicode = has_flag(js, flags, 'u') || has_flag(js, flags, 'v');
    if (global && set_last_index(js, self, 0) < 0)
        goto done;
    results = array_new(js, 0);
    if (results == V_EXCEPTION)
        goto done;
    for (;;)
    {
        value_t m = regexp_exec(js, self, s);
        if (m == V_EXCEPTION)
            goto done;
        if (m == V_NULL)
            break;
        if (!array_push(js, results, m))
        {
            js_throw_memory(js);
            goto done;
        }
        if (!global)
            break;
        value_t text = js_get_index(js, m, 0);
        if (text != V_EXCEPTION)
            text = js_to_string(js, text);
        if (text == V_EXCEPTION)
            goto done;
        if (!str_length(text) && skip_empty(js, self, s, unicode) < 0)
            goto done;
    }
    uint32_t length_s = str_length(s), next_position = 0;
    for (uint32_t i = 0; i < object_of(results)->length; ++i)
    {
        value_t m = object_of(results)->elements[i];
        int64_t n = js_length_of(js, m);
        if (n < 0)
            goto done;
        int64_t count = n > 1 ? n - 1 : 0;
        matched = js_get_index(js, m, 0);
        if (matched != V_EXCEPTION)
            matched = js_to_string(js, matched);
        if (matched == V_EXCEPTION)
            goto done;
        value_t pv = js_get(js, m, js->names[A_index]);
        num_t px;
        if (pv == V_EXCEPTION || js_to_integer(js, pv, &px) < 0)
            goto done;
        uint32_t position = num_less(px, 0)                         ? 0
                            : num_less(px, num_from_uint(length_s)) ? (uint32_t)num_to_int64(px)
                                                                    : length_s;
        captures = array_new(js, 0);
        if (captures == V_EXCEPTION)
            goto done;
        for (int64_t k = 1; k <= count; ++k)
        {
            value_t c = js_get_index(js, m, (uint32_t)k);
            if (c != V_EXCEPTION && !is_undefined(c))
                c = js_to_string(js, c);
            if (c == V_EXCEPTION || !array_push(js, captures, c))
            {
                if (c != V_EXCEPTION)
                    js_throw_memory(js);
                goto done;
            }
        }
        groups = js_get(js, m, js->names[A_groups]);
        if (groups == V_EXCEPTION)
            goto done;
        if (functional)
        {
            uint32_t extra = is_undefined(groups) ? 3 : 4;
            uint32_t total = (uint32_t)count + extra;
            value_t list = array_new(js, 0);
            if (list == V_EXCEPTION)
                goto done;
            js_root(js, &list);
            bool ok = array_push(js, list, matched);
            for (uint32_t k = 0; ok && k < (uint32_t)count; ++k)
                ok = array_push(js, list, object_of(captures)->elements[k]);
            ok = ok && array_push(js, list, v_int((int32_t)position)) && array_push(js, list, s);
            if (ok && extra == 4)
                ok = array_push(js, list, groups);
            if (!ok)
            {
                js_unroot(js, 1);
                js_throw_memory(js);
                goto done;
            }
            piece = js_call(js, replace, V_UNDEFINED, (int)total, object_of(list)->elements);
            js_unroot(js, 1);
            if (piece != V_EXCEPTION)
                piece = js_to_string(js, piece);
        }
        else
        {
            if (!is_undefined(groups))
            {
                groups = js_to_object(js, groups);
                if (groups == V_EXCEPTION)
                    goto done;
            }
            piece = get_substitution(js, matched, s, position, captures, groups, replace);
        }
        if (piece == V_EXCEPTION)
            goto done;
        if (position >= next_position)
        {
            string_t *f = str_flat(js, s);
            if (!f)
            {
                js_throw_memory(js);
                goto done;
            }
            builder_units(&b, f, next_position, position);
            builder_string(&b, piece);
            next_position = position + str_length(matched);
        }
    }
    if (next_position < length_s)
    {
        string_t *f = str_flat(js, s);
        if (!f)
        {
            js_throw_memory(js);
            goto done;
        }
        builder_units(&b, f, next_position, length_s);
    }
    result = builder_finish(&b);
    b.units = 0;
done:
    if (result == V_EXCEPTION)
        builder_free(&b);
    js_unroot(js, 9);
    return result;
}

NATIVE(regexp_symbol_search)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype[Symbol.search] called on non-object %v", self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &self);
    js_root(js, &s);
    value_t result = V_EXCEPTION;
    value_t previous = js_get(js, self, js->names[A_lastIndex]);
    js_root(js, &previous);
    if (previous == V_EXCEPTION)
        goto done;
    if (!js_same_value(js, previous, v_int(0)) &&
        js_set(js, self, js->names[A_lastIndex], v_int(0), true) < 0)
        goto done;
    value_t m = regexp_exec(js, self, s);
    if (m == V_EXCEPTION)
        goto done;
    js_root(js, &m);
    value_t current = js_get(js, self, js->names[A_lastIndex]);
    if (current == V_EXCEPTION || (!js_same_value(js, current, previous) &&
                                   js_set(js, self, js->names[A_lastIndex], previous, true) < 0))
    {
        js_unroot(js, 1);
        goto done;
    }
    result = m == V_NULL ? v_int(-1) : js_get(js, m, js->names[A_index]);
    js_unroot(js, 1);
done:
    js_unroot(js, 3);
    return result;
}

NATIVE(regexp_symbol_split)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "RegExp.prototype[Symbol.split] called on non-object %v", self);
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    value_t limit = arg(argc, argv, 1);
    value_t c = V_UNDEFINED, flags = V_UNDEFINED, splitter = V_UNDEFINED, a = V_UNDEFINED;
    js_root(js, &self);
    js_root(js, &s);
    js_root(js, &limit);
    js_root(js, &c);
    js_root(js, &flags);
    js_root(js, &splitter);
    js_root(js, &a);
    value_t result = V_EXCEPTION;
    c = species_constructor(js, self, v_object(js->ctors[CTOR_REGEXP]));
    if (c == V_EXCEPTION)
        goto done;
    flags = get_flags(js, self);
    if (flags == V_EXCEPTION)
        goto done;
    bool unicode = has_flag(js, flags, 'u') || has_flag(js, flags, 'v');
    value_t new_flags =
        has_flag(js, flags, 'y') ? flags : str_concat(js, flags, str_ascii(js, "y"));
    if (new_flags == V_EXCEPTION)
        goto done;
    {
        value_t args[2] = {self, new_flags};
        splitter = js_construct(js, c, 2, args, c);
    }
    if (splitter == V_EXCEPTION)
        goto done;
    a = array_new(js, 0);
    if (a == V_EXCEPTION)
        goto done;
    uint32_t lim = 0xFFFFFFFFu;
    if (!is_undefined(limit) && js_to_uint32(js, limit, &lim) < 0)
        goto done;
    if (!lim)
    {
        result = a;
        goto done;
    }
    uint32_t size = str_length(s);
    if (!size)
    {
        value_t z = regexp_exec(js, splitter, s);
        if (z == V_EXCEPTION)
            goto done;
        if (z == V_NULL && !array_push(js, a, s))
        {
            js_throw_memory(js);
            goto done;
        }
        result = a;
        goto done;
    }
    uint32_t p = 0, q = 0;
    while (q < size)
    {
        if (set_last_index(js, splitter, q) < 0)
            goto done;
        value_t z = regexp_exec(js, splitter, s);
        if (z == V_EXCEPTION)
            goto done;
        string_t *f = str_flat(js, s);
        if (!f)
        {
            js_throw_memory(js);
            goto done;
        }
        if (z == V_NULL)
        {
            q = advance(f, q, unicode);
            continue;
        }
        js_root(js, &z);
        value_t li = js_get(js, splitter, js->names[A_lastIndex]);
        uint64_t e;
        if (li == V_EXCEPTION || js_to_length(js, li, &e) < 0)
        {
            js_unroot(js, 1);
            goto done;
        }
        if (e > size)
            e = size;
        if (e == p)
        {
            js_unroot(js, 1);
            f = str_flat(js, s);
            q = advance(f, q, unicode);
            continue;
        }
        value_t t = str_slice(js, s, p, q);
        if (t == V_EXCEPTION || !array_push(js, a, t))
        {
            js_unroot(js, 1);
            if (t != V_EXCEPTION)
                js_throw_memory(js);
            goto done;
        }
        if (object_of(a)->length == lim)
        {
            js_unroot(js, 1);
            result = a;
            goto done;
        }
        p = (uint32_t)e;
        int64_t n = js_length_of(js, z);
        if (n < 0)
        {
            js_unroot(js, 1);
            goto done;
        }
        for (int64_t i = 1; i < n; ++i)
        {
            value_t cap = js_get_index(js, z, (uint32_t)i);
            if (cap == V_EXCEPTION || !array_push(js, a, cap))
            {
                js_unroot(js, 1);
                if (cap != V_EXCEPTION)
                    js_throw_memory(js);
                goto done;
            }
            if (object_of(a)->length == lim)
            {
                js_unroot(js, 1);
                result = a;
                goto done;
            }
        }
        js_unroot(js, 1);
        q = p;
    }
    {
        value_t t = str_slice(js, s, p, size);
        if (t == V_EXCEPTION || !array_push(js, a, t))
        {
            if (t != V_EXCEPTION)
                js_throw_memory(js);
            goto done;
        }
    }
    result = a;
done:
    js_unroot(js, 7);
    return result;
}

/* RegExp.escape */
NATIVE(regexp_escape)
{
    UNUSED;
    value_t s = arg(argc, argv, 0);
    if (!is_string(s))
        return js_throw_error(js, ERR_TYPE, "RegExp.escape requires a string");
    string_t *f = str_flat(js, s);
    if (!f)
        return js_throw_memory(js);
    static const char hex[] = "0123456789abcdef";
    builder_t b;
    builder_init(js, &b);
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint32_t c = str_at(f, i);
        bool letter_or_digit = (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
        if (i == 0 && letter_or_digit)
        {
            builder_ascii(&b, "\\x");
            builder_unit(&b, (uint8_t)hex[c >> 4]);
            builder_unit(&b, (uint8_t)hex[c & 15]);
            continue;
        }
        const char *syntax = "^$\\.*+?()[]{}|/";
        const char *other = ",-=<>#&!%:;@~'`\"";
        bool is_syntax = false, is_other = false;
        for (const char *p = syntax; *p; ++p)
            is_syntax |= c == (uint8_t)*p;
        for (const char *p = other; *p; ++p)
            is_other |= c == (uint8_t)*p;
        if (is_syntax)
        {
            builder_unit(&b, '\\');
            builder_unit(&b, (uint16_t)c);
        }
        else if (c == '\t')
            builder_ascii(&b, "\\t");
        else if (c == '\n')
            builder_ascii(&b, "\\n");
        else if (c == 11)
            builder_ascii(&b, "\\v");
        else if (c == 12)
            builder_ascii(&b, "\\f");
        else if (c == '\r')
            builder_ascii(&b, "\\r");
        else if (is_other || c == ' ')
        {
            builder_ascii(&b, "\\x");
            builder_unit(&b, (uint8_t)hex[c >> 4]);
            builder_unit(&b, (uint8_t)hex[c & 15]);
        }
        else if (js_white_space((uint16_t)c) || c == 0xFEFF ||
                 ((c >= 0xD800 && c <= 0xDFFF) &&
                  !(c <= 0xDBFF && i + 1 < f->length && str_at(f, i + 1) >= 0xDC00 &&
                    str_at(f, i + 1) <= 0xDFFF)))
        {
            builder_ascii(&b, "\\u");
            for (int k = 12; k >= 0; k -= 4)
                builder_unit(&b, (uint8_t)hex[(c >> k) & 15]);
        }
        else if (c >= 0xD800 && c <= 0xDBFF)
        {
            builder_unit(&b, (uint16_t)c);
            builder_unit(&b, str_at(f, ++i));
        }
        else
            builder_unit(&b, (uint16_t)c);
    }
    return builder_finish(&b);
}

/* RegExp.$1 to $9, input, lastMatch, lastParen, leftContext and rightContext of old pages:
   of the last match in the engine. magic is the group, or 10 and up for the others. */
static value_t regexp_legacy(js_t *js, value_t self, int argc, value_t *argv, int magic)
{
    (void)self, (void)argc, (void)argv;
    value_t s = js->legacy_input;
    if (!is_string(s))
        return str_new(js, "", 0);
    const int32_t *c = js->legacy;
    uint32_t n = js->legacy_groups, length = str_length(s);
    int group = magic < 10 ? magic : magic == 11 ? 0 : magic == 12 ? (int)n - 1 : -1;
    if (magic == 10)
        return s;
    if (magic == 13)
        return str_slice(js, s, 0, (uint32_t)c[0]);
    if (magic == 14)
        return str_slice(js, s, (uint32_t)c[1], length);
    if (group < 0 || (uint32_t)group >= n || c[2 * group] < 0 || (magic == 12 && group == 0))
        return str_new(js, "", 0);
    return str_slice(js, s, (uint32_t)c[2 * group], (uint32_t)c[2 * group + 1]);
}

void init_regexp(js_t *js)
{
    class_ops[CLASS_REGEXP].mark = regexp_mark;
    object_t *proto = js->protos[PROTO_REGEXP];
    object_t *ctor = make_constructor(js, "RegExp", regexp_constructor, 2, proto, 0);
    if (!ctor)
        return;
    js->ctors[CTOR_REGEXP] = ctor;
    js_method(js, ctor, "get @@species", return_this, 0, 0);
    js_method(js, ctor, "escape", regexp_escape, 1, 0);
    static const char *const legacy[] = {"get $1", "get $2", "get $3", "get $4", "get $5",
                                         "get $6", "get $7", "get $8", "get $9"};
    for (int i = 0; i < 9; ++i)
        js_method(js, ctor, legacy[i], regexp_legacy, 0, i + 1);
    js_method(js, ctor, "get input", regexp_legacy, 0, 10);
    js_method(js, ctor, "get $_", regexp_legacy, 0, 10);
    js_method(js, ctor, "get lastMatch", regexp_legacy, 0, 11);
    js_method(js, ctor, "get $&", regexp_legacy, 0, 11);
    js_method(js, ctor, "get lastParen", regexp_legacy, 0, 12);
    js_method(js, ctor, "get $+", regexp_legacy, 0, 12);
    js_method(js, ctor, "get leftContext", regexp_legacy, 0, 13);
    js_method(js, ctor, "get $`", regexp_legacy, 0, 13);
    js_method(js, ctor, "get rightContext", regexp_legacy, 0, 14);
    js_method(js, ctor, "get $'", regexp_legacy, 0, 14);
    js_method(js, proto, "compile", regexp_proto_compile, 2, 0);
    js_method(js, proto, "exec", regexp_proto_exec, 1, 0);
    js_method(js, proto, "test", regexp_proto_test, 1, 0);
    js_method(js, proto, "toString", regexp_proto_to_string, 0, 0);
    js_method(js, proto, "get flags", regexp_flags, 0, 0);
    js_method(js, proto, "get source", regexp_source, 0, 0);
    js_method(js, proto, "get dotAll", regexp_flag, 0, RE_DOT_ALL);
    js_method(js, proto, "get global", regexp_flag, 0, RE_GLOBAL);
    js_method(js, proto, "get hasIndices", regexp_flag, 0, RE_INDICES);
    js_method(js, proto, "get ignoreCase", regexp_flag, 0, RE_IGNORE_CASE);
    js_method(js, proto, "get multiline", regexp_flag, 0, RE_MULTILINE);
    js_method(js, proto, "get sticky", regexp_flag, 0, RE_STICKY);
    js_method(js, proto, "get unicode", regexp_flag, 0, RE_UNICODE);
    js_method(js, proto, "get unicodeSets", regexp_flag, 0, RE_SETS);
    js_method(js, proto, "@@match", regexp_symbol_match, 1, 0);
    js_method(js, proto, "@@matchAll", regexp_symbol_match_all, 1, 0);
    js_method(js, proto, "@@replace", regexp_symbol_replace, 2, 0);
    js_method(js, proto, "@@search", regexp_symbol_search, 1, 0);
    js_method(js, proto, "@@split", regexp_symbol_split, 2, 0);
    object_t *it = js->protos[PROTO_REGEXP_ITERATOR];
    js_method(js, it, "next", regexp_iterator_next, 0, 0);
    js_define_tag(js, it, "RegExp String Iterator");
}
