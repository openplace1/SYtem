#include "js/engine.h"
#include "js/regexp.h"

/* The text of values for console, in the format of util.inspect of Node: depth 2, lines
   of 80 columns, the three innermost levels on one line when they fit and long arrays of
   short items in columns. The parts of an object are strings in a rooted array while it
   is put together. */

#define BREAK_LENGTH 80u
#define MAX_DEPTH 2u
#define MAX_ITEMS 100u
#define COMPACT 3u

typedef struct
{
    js_t *js;
    value_t seen;     /* the objects being shown, outermost first */
    value_t circular; /* the objects that refer to themselves: <ref *n> is n - 1 here */
    uint32_t indentation;
    uint32_t current_depth;
    bool failed;
} inspect_t;

typedef enum
{
    EXTRAS_OBJECT,
    EXTRAS_ARRAY
} extras_t;

static value_t format_value(inspect_t *x, value_t v, uint32_t depth);

static value_t finish(inspect_t *x, builder_t *b)
{
    value_t s = builder_finish(b);
    if (s == V_EXCEPTION)
    {
        js_catch(x->js);
        x->failed = true;
        return x->js->names[A_empty];
    }
    return s;
}

static void push(inspect_t *x, value_t list, value_t s)
{
    if (!array_push(x->js, list, s))
        x->failed = true;
}

static uint32_t list_length(value_t list)
{
    return object_of(list)->length;
}

static value_t list_at(value_t list, uint32_t i)
{
    return object_of(list)->elements[i];
}

static bool has_unit(js_t *js, value_t s, uint16_t unit)
{
    string_t *f = str_flat(js, s);
    for (uint32_t i = 0; f && i < f->length; ++i)
        if (str_at(f, i) == unit)
            return true;
    return false;
}

/* Strings in quotes: ' unless the text has it, then " or ` */
static void quote_string(builder_t *b, value_t s)
{
    string_t *f = str_flat(b->js, s);
    if (!f)
    {
        b->failed = true;
        return;
    }
    bool single = false, dbl = false, back = false;
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        single |= c == '\'';
        dbl |= c == '"';
        back |= c == '`' || (c == '$' && i + 1 < f->length && str_at(f, i + 1) == '{');
    }
    uint16_t quote = !single ? '\'' : !dbl ? '"' : !back ? '`' : '\'';
    builder_unit(b, quote);
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        static const char hex[] = "0123456789ABCDEF";
        if (c == quote || c == '\\')
        {
            builder_unit(b, '\\');
            builder_unit(b, c);
        }
        else if (c == '\n')
            builder_ascii(b, "\\n");
        else if (c == '\t')
            builder_ascii(b, "\\t");
        else if (c == '\r')
            builder_ascii(b, "\\r");
        else if (c == '\b')
            builder_ascii(b, "\\b");
        else if (c == '\f')
            builder_ascii(b, "\\f");
        else if (c == '\v')
            builder_ascii(b, "\\v");
        else if (c < 0x20 || c == 0x7F)
        {
            builder_ascii(b, "\\x");
            builder_unit(b, (uint16_t)hex[c >> 4]);
            builder_unit(b, (uint16_t)hex[c & 15]);
        }
        else if (c >= 0xD800 && c <= 0xDFFF &&
                 !(c < 0xDC00 && i + 1 < f->length && str_at(f, i + 1) >= 0xDC00 &&
                   str_at(f, i + 1) <= 0xDFFF) &&
                 !(c >= 0xDC00 && i && str_at(f, i - 1) >= 0xD800 && str_at(f, i - 1) < 0xDC00))
        {
            /* Lone surrogates */
            static const char lower[] = "0123456789abcdef";
            builder_ascii(b, "\\u");
            for (int k = 12; k >= 0; k -= 4)
                builder_unit(b, (uint16_t)lower[(c >> k) & 15]);
        }
        else
            builder_unit(b, c);
    }
    builder_unit(b, quote);
}

static bool plain_key(js_t *js, value_t k)
{
    string_t *s = str_flat(js, k);
    if (!s || !s->length)
        return false;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        uint16_t c = str_at(s, i);
        if (!(c == '_' || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (i && c >= '0' && c <= '9')))
            return false;
    }
    return true;
}

static void symbol_text(builder_t *b, value_t v)
{
    symbol_t *s = pointer_of(v);
    builder_ascii(b, "Symbol(");
    if (is_string(s->description))
        builder_string(b, s->description);
    builder_unit(b, ')');
}

static value_t format_primitive(inspect_t *x, value_t v)
{
    js_t *js = x->js;
    builder_t b;
    builder_init(js, &b);
    if (is_string(v))
        quote_string(&b, v);
    else if (is_number(v))
    {
        if (v == NUM_SIGN)
            builder_ascii(&b, "-0");
        else
            builder_string(&b, str_from_number(js, v));
    }
    else if (is_bigint(v))
    {
        builder_string(&b, bigint_to_string(js, v, 10));
        builder_unit(&b, 'n');
    }
    else if (is_symbol(v))
        symbol_text(&b, v);
    else
        builder_string(&b, js_to_string(js, v));
    return finish(x, &b);
}

/* The name of the constructor: from the constructor property on the chain of prototypes,
   null for objects without a prototype, or undefined when none has a name */
static value_t constructor_name(js_t *js, object_t *o)
{
    if (!o->proto && class_of(o) != CLASS_PROXY)
        return V_NULL;
    for (object_t *p = o; p; p = p->proto)
    {
        if (class_of(p) == CLASS_PROXY)
            break;
        entry_t *c = prop_find(js, p, js->names[A_constructor]);
        if (!c || (c->flags & PROP_ACCESSOR) || !is_object(c->value))
            continue;
        entry_t *n = prop_find(js, object_of(c->value), js->names[A_name]);
        if (n && !(n->flags & PROP_ACCESSOR) && is_string(n->value) && str_length(n->value))
            return n->value;
    }
    return V_UNDEFINED;
}

static value_t string_tag(js_t *js, object_t *o)
{
    for (object_t *p = o; p; p = p->proto)
    {
        if (class_of(p) == CLASS_PROXY)
            return V_UNDEFINED;
        entry_t *t = prop_find(js, p, js->symbols[SYM_TO_STRING_TAG]);
        if (t && p == o && (t->flags & PROP_ENUMERABLE))
            return V_UNDEFINED; /* shown with the other keys */
        if (t)
            return !(t->flags & PROP_ACCESSOR) && is_string(t->value) && str_length(t->value)
                       ? t->value
                       : V_UNDEFINED;
    }
    return V_UNDEFINED;
}

/* "Name(size) [tag] ", "[fallback: null prototype] " and the like */
static void prefix(builder_t *b, value_t name, value_t tag, const char *fallback, int32_t size)
{
    js_t *js = b->js;
    if (name == V_NULL)
    {
        builder_unit(b, '[');
        builder_ascii(b, fallback);
        if (size >= 0)
            builder_string(b, js_format(js, "(%d)", (int)size));
        builder_ascii(b, ": null prototype] ");
        if (is_string(tag) && !str_is_ascii_word(js, tag, fallback))
        {
            builder_unit(b, '[');
            builder_string(b, tag);
            builder_ascii(b, "] ");
        }
        return;
    }
    if (is_string(name))
        builder_string(b, name);
    else
        builder_ascii(b, fallback);
    if (size >= 0)
        builder_string(b, js_format(js, "(%d)", (int)size));
    builder_unit(b, ' ');
    if (is_string(tag) && !(is_string(name) && str_equal(js, name, tag)))
    {
        builder_unit(b, '[');
        builder_string(b, tag);
        builder_ascii(b, "] ");
    }
}

/* One property: "key: value", or only the value for items of arrays */
static void format_property(inspect_t *x, value_t list, object_t *o, value_t k, uint32_t depth,
                            extras_t type)
{
    js_t *js = x->js;
    key_t key = key_of(js, k);
    if (key == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    descriptor_t d;
    int found = obj_get_own_property(js, o, key, &d);
    if (found < 0)
    {
        js_catch(js);
        return;
    }
    if (!found)
        return;
    value_t text;
    bool accessor = d.get != V_NONE || d.set != V_NONE;
    if (!accessor)
    {
        x->indentation += 2;
        text = format_value(x, d.value, depth);
        x->indentation -= 2;
    }
    else
    {
        bool get = is_object(d.get), set = is_object(d.set);
        text = js_format(js, "%s",
                         get && set ? "[Getter/Setter]"
                         : get      ? "[Getter]"
                         : set      ? "[Setter]"
                                    : "undefined");
    }
    if (text == V_EXCEPTION)
    {
        js_catch(js);
        x->failed = true;
        return;
    }
    if (type == EXTRAS_ARRAY)
    {
        push(x, list, text);
        return;
    }
    js_root(js, &text);
    builder_t b;
    builder_init(js, &b);
    if (is_symbol(k))
        symbol_text(&b, k);
    else if (plain_key(js, k))
        builder_string(&b, k);
    else
        quote_string(&b, k);
    builder_ascii(&b, ": ");
    builder_string(&b, text);
    push(x, list, finish(x, &b));
    js_unroot(js, 1);
}

/* The own enumerable keys that are shown after the items */
static void format_keys(inspect_t *x, value_t list, value_t v, uint32_t depth, bool skip_indices,
                        extras_t type)
{
    js_t *js = x->js;
    value_t keys = obj_own_keys(js, object_of(v));
    if (keys == V_EXCEPTION)
    {
        js_catch(js);
        return;
    }
    js_root(js, &keys);
    for (uint32_t i = 0; i < list_length(keys) && !x->failed; ++i)
    {
        value_t k = list_at(keys, i);
        key_t key = key_of(js, k);
        if (key == V_EXCEPTION)
        {
            js_catch(js);
            break;
        }
        if (skip_indices && key_is_index(key))
            continue;
        descriptor_t d;
        int found = obj_get_own_property(js, object_of(v), key, &d);
        if (found < 0)
            js_catch(js);
        if (found <= 0 || d.enumerable != 1)
            continue;
        format_property(x, list, object_of(v), k, depth,
                        type == EXTRAS_ARRAY ? EXTRAS_OBJECT : type);
    }
    js_unroot(js, 1);
}

static bool below_break_length(inspect_t *x, value_t output, uint32_t start, value_t base)
{
    uint32_t total = list_length(output) + start;
    if (total + list_length(output) > BREAK_LENGTH)
        return false;
    for (uint32_t i = 0; i < list_length(output); ++i)
    {
        total += str_length(list_at(output, i));
        if (total > BREAK_LENGTH)
            return false;
    }
    return !is_string(base) || !has_unit(x->js, base, '\n');
}

static void spaces(builder_t *b, uint32_t n)
{
    while (n--)
        builder_unit(b, ' ');
}

/* Items of a long array in columns, numbers to the right; the arithmetic of Node in doubles */
static value_t group_array_elements(inspect_t *x, value_t output, bool numbers)
{
    js_t *js = x->js;
    uint32_t count = list_length(output), data = count;
    if (count > MAX_ITEMS)
        --data; /* without "... more items" */
    uint32_t total = 0, max = 0;
    for (uint32_t i = 0; i < data; ++i)
    {
        uint32_t len = str_length(list_at(output, i));
        total += len + 2;
        if (max < len)
            max = len;
    }
    uint32_t actual = max + 2;
    if (!(actual * 3 + x->indentation < BREAK_LENGTH && (total > 5 * actual || max <= 6)))
        return output;
    /* averageBias = sqrt(actualMax - totalLength / entries), biasedMax = max(actualMax - 3 -
     * averageBias, 1) */
    num_t bias = num_sqrt(
        num_sub(num_from_uint(actual), num_div(num_from_uint(total), num_from_uint(count))));
    num_t biased = num_sub(num_sub(num_from_uint(actual), num_from_uint(3)), bias);
    if (num_less(biased, NUM_ONE))
        biased = NUM_ONE;
    num_t square = num_div(
        num_sqrt(num_mul(num_mul(0x4004000000000000ULL /* 2.5 */, biased), num_from_uint(data))),
        biased);
    uint32_t columns = num_to_uint32(num_round(square));
    uint32_t limit = (BREAK_LENGTH - x->indentation) / actual;
    if (columns > limit)
        columns = limit;
    if (columns > COMPACT * 4)
        columns = COMPACT * 4;
    if (columns > 15)
        columns = 15;
    if (columns <= 1)
        return output;
    uint32_t widths[15];
    for (uint32_t i = 0; i < columns; ++i)
    {
        uint32_t w = 0;
        for (uint32_t j = i; j < data; j += columns)
            if (str_length(list_at(output, j)) > w)
                w = str_length(list_at(output, j));
        widths[i] = w + 2;
    }
    value_t grouped = array_new(js, 0);
    if (grouped == V_EXCEPTION)
    {
        js_catch(js);
        x->failed = true;
        return output;
    }
    js_root(js, &grouped);
    for (uint32_t i = 0; i < data; i += columns)
    {
        uint32_t end = i + columns < data ? i + columns : data;
        builder_t b;
        builder_init(js, &b);
        for (uint32_t j = i; j < end; ++j)
        {
            value_t s = list_at(output, j);
            uint32_t len = str_length(s) + (j + 1 < end ? 2 : 0);
            uint32_t width = widths[j - i] - (j + 1 < end ? 0 : 2);
            if (numbers)
                spaces(&b, width > len ? width - len : 0);
            builder_string(&b, s);
            if (j + 1 < end)
            {
                builder_ascii(&b, ", ");
                if (!numbers)
                    spaces(&b, width > len ? width - len : 0);
            }
        }
        push(x, grouped, finish(x, &b));
    }
    if (count > MAX_ITEMS)
        push(x, grouped, list_at(output, data));
    js_unroot(js, 1);
    return grouped;
}

static value_t reduce_to_single_string(inspect_t *x, value_t output, value_t base, value_t open,
                                       const char *close, extras_t type, uint32_t depth,
                                       bool numbers)
{
    js_t *js = x->js;
    js_root(js, &output);
    uint32_t entries = list_length(output);
    if (type == EXTRAS_ARRAY && entries > 6)
        output = group_array_elements(x, output, numbers);
    builder_t b;
    builder_init(js, &b);
    if (is_string(base) && str_length(base))
    {
        builder_string(&b, base);
        builder_unit(&b, ' ');
    }
    builder_string(&b, open);
    if (x->current_depth - depth < COMPACT && entries == list_length(output))
    {
        uint32_t start = list_length(output) + x->indentation + str_length(open) +
                         (is_string(base) ? str_length(base) : 0) + 10;
        if (below_break_length(x, output, start, base))
        {
            builder_t line;
            builder_init(js, &line);
            for (uint32_t i = 0; i < list_length(output); ++i)
            {
                if (i)
                    builder_ascii(&line, ", ");
                builder_string(&line, list_at(output, i));
            }
            value_t joined = finish(x, &line);
            if (!has_unit(js, joined, '\n'))
            {
                builder_unit(&b, ' ');
                builder_string(&b, joined);
                builder_unit(&b, ' ');
                builder_ascii(&b, close);
                js_unroot(js, 1);
                return finish(x, &b);
            }
        }
    }
    for (uint32_t i = 0; i < list_length(output); ++i)
    {
        if (i)
            builder_unit(&b, ',');
        builder_unit(&b, '\n');
        spaces(&b, x->indentation + 2);
        builder_string(&b, list_at(output, i));
    }
    builder_unit(&b, '\n');
    spaces(&b, x->indentation);
    builder_ascii(&b, close);
    js_unroot(js, 1);
    return finish(x, &b);
}

static value_t function_base(inspect_t *x, object_t *o, value_t name, value_t tag)
{
    js_t *js = x->js;
    builder_t b;
    builder_init(js, &b);
    entry_t *n = prop_find(js, o, js->names[A_name]);
    value_t fn_name =
        n && !(n->flags & PROP_ACCESSOR) && is_string(n->value) ? n->value : js->names[A_empty];
    uint32_t flags = class_of(o) == CLASS_FUNCTION ? ((function_t *)o)->code->flags : 0;
    if (flags & CODE_CONSTRUCTOR)
    {
        builder_ascii(&b, "[class ");
        if (str_length(fn_name))
            builder_string(&b, fn_name);
        else
            builder_ascii(&b, "(anonymous)");
        if (o->proto && o->proto != js->protos[PROTO_FUNCTION])
        {
            entry_t *pn = prop_find(js, o->proto, js->names[A_name]);
            if (pn && !(pn->flags & PROP_ACCESSOR) && is_string(pn->value) && str_length(pn->value))
            {
                builder_ascii(&b, " extends ");
                builder_string(&b, pn->value);
            }
        }
        builder_unit(&b, ']');
        return finish(x, &b);
    }
    const char *type = (flags & CODE_ASYNC) && (flags & CODE_GENERATOR) ? "AsyncGeneratorFunction"
                       : (flags & CODE_ASYNC)                           ? "AsyncFunction"
                       : (flags & CODE_GENERATOR)                       ? "GeneratorFunction"
                                                                        : "Function";
    builder_unit(&b, '[');
    builder_ascii(&b, type);
    if (str_length(fn_name))
    {
        builder_ascii(&b, ": ");
        builder_string(&b, fn_name);
    }
    else
        builder_ascii(&b, " (anonymous)");
    builder_unit(&b, ']');
    if (name == V_NULL)
        builder_ascii(&b, " [null prototype]");
    else if (is_string(name) && !str_is_ascii_word(js, name, type))
    {
        builder_unit(&b, ' ');
        builder_string(&b, name);
    }
    if (is_string(tag) && !(is_string(name) && str_equal(js, name, tag)))
    {
        builder_ascii(&b, " [");
        builder_string(&b, tag);
        builder_unit(&b, ']');
    }
    return finish(x, &b);
}

/* The stack of errors, indented like the place they are shown at */
static value_t error_base(inspect_t *x, value_t v)
{
    js_t *js = x->js;
    object_t *o = object_of(v);
    value_t text = V_UNDEFINED;
    entry_t *s = prop_find(js, o, js->names[A_stack]);
    if (s && !(s->flags & PROP_ACCESSOR) && is_string(s->value))
        text = s->value;
    else
    {
        text = js_invoke(js, v, js->names[A_toString], 0, 0);
        if (text == V_EXCEPTION || !is_string(text))
        {
            js_catch(js);
            text = js->names[A_Error];
        }
    }
    if (!x->indentation || !has_unit(js, text, '\n'))
        return text;
    string_t *f = str_flat(js, text);
    builder_t b;
    builder_init(js, &b);
    for (uint32_t i = 0; f && i < f->length; ++i)
    {
        builder_unit(&b, str_at(f, i));
        if (str_at(f, i) == '\n')
            spaces(&b, x->indentation);
    }
    return finish(x, &b);
}

static bool element_is_number(js_t *js, object_t *o, uint32_t i)
{
    descriptor_t d;
    int found = obj_get_own_property(js, o, key_from_index(i), &d);
    if (found < 0)
    {
        js_catch(js);
        return false;
    }
    return found && d.get == V_NONE && d.set == V_NONE &&
           (is_number(d.value) || is_bigint(d.value));
}

static value_t format_raw(inspect_t *x, value_t v, uint32_t depth)
{
    js_t *js = x->js;
    object_t *o = object_of(v);
    object_class_t c = class_of(o);
    value_t name = constructor_name(js, o);
    value_t tag = string_tag(js, o);
    bool callable = js_is_callable(v);
    bool array = c == CLASS_ARRAY;
    if (depth > MAX_DEPTH)
    {
        builder_t b;
        builder_init(js, &b);
        builder_unit(&b, '[');
        if (array)
            builder_ascii(&b, "Array");
        else if (is_string(name))
            builder_string(&b, name);
        else
            builder_ascii(&b, name == V_NULL ? "Object: null prototype" : "Object");
        builder_unit(&b, ']');
        return finish(x, &b);
    }
    ++depth;
    if (!array_push(js, x->seen, v))
    {
        x->failed = true;
        return js->names[A_empty];
    }
    x->current_depth = depth;
    value_t output = array_new(js, 0), base = V_UNDEFINED, open = V_UNDEFINED;
    if (output == V_EXCEPTION)
    {
        js_catch(js);
        x->failed = true;
        return js->names[A_empty];
    }
    js_root(js, &output);
    js_root(js, &base);
    js_root(js, &open);
    builder_t b;
    builder_init(js, &b);
    const char *close = "}";
    extras_t type = EXTRAS_OBJECT;
    bool numbers = false, skip_indices = false;
    if (array || c == CLASS_ARGUMENTS || c == CLASS_TYPEDARRAY)
    {
        int64_t length = (int64_t)o->length;
        if (c == CLASS_TYPEDARRAY)
            length = typed_array_length(js, o);
        else if (c == CLASS_ARGUMENTS)
        {
            num_t n = 0;
            value_t l = js_get(js, v, js->names[A_length]);
            length = l == V_EXCEPTION || js_to_number(js, l, &n) < 0 ? -1 : num_to_int64(n);
        }
        if (length < 0)
        {
            js_catch(js);
            length = 0;
        }
        if (c == CLASS_ARGUMENTS)
            builder_ascii(&b, "[Arguments] ");
        else if (c == CLASS_TYPEDARRAY ||
                 !(is_string(name) && str_is_ascii_word(js, name, "Array")) || is_string(tag))
            prefix(&b, name, tag, c == CLASS_TYPEDARRAY ? "TypedArray" : "Array", (int32_t)length);
        builder_unit(&b, '[');
        open = finish(x, &b);
        close = "]";
        type = EXTRAS_ARRAY;
        skip_indices = true;
        uint32_t holes = 0, shown = 0;
        for (uint32_t i = 0; i < length && shown < MAX_ITEMS && !x->failed; ++i)
        {
            descriptor_t d;
            int found = obj_get_own_property(js, o, key_from_index(i), &d);
            if (found < 0)
            {
                js_catch(js);
                break;
            }
            if (!found)
            {
                ++holes;
                continue;
            }
            if (holes)
            {
                push(x, output,
                     js_format(js, "<%d empty item%s>", (int)holes, holes == 1 ? "" : "s"));
                ++shown;
                holes = 0;
                if (shown >= MAX_ITEMS)
                    break;
            }
            format_property(x, output, o, key_from_index(i), depth, EXTRAS_ARRAY);
            ++shown;
        }
        if (holes && shown < MAX_ITEMS)
        {
            push(x, output, js_format(js, "<%d empty item%s>", (int)holes, holes == 1 ? "" : "s"));
            ++shown;
        }
        if (shown >= MAX_ITEMS && length > MAX_ITEMS)
        {
            uint32_t more = (uint32_t)length - MAX_ITEMS;
            push(x, output, js_format(js, "... %d more item%s", (int)more, more == 1 ? "" : "s"));
        }
        numbers = true;
        for (uint32_t i = 0; i < list_length(output) && numbers; ++i)
            numbers = i < length && element_is_number(js, o, i);
    }
    else if (c == CLASS_MAP || c == CLASS_SET)
    {
        prefix(&b, name, tag, c == CLASS_MAP ? "Map" : "Set", (int32_t)collection_size(o));
        builder_unit(&b, '{');
        open = finish(x, &b);
        x->indentation += 2;
        uint32_t position = 0, shown = 0;
        value_t key = V_UNDEFINED, value = V_UNDEFINED;
        js_root(js, &key);
        js_root(js, &value);
        while (!x->failed && collection_next(o, &position, &key, &value))
        {
            if (shown++ >= MAX_ITEMS)
            {
                uint32_t more = collection_size(o) - MAX_ITEMS;
                push(x, output,
                     js_format(js, "... %d more item%s", (int)more, more == 1 ? "" : "s"));
                break;
            }
            value_t k = format_value(x, key, depth);
            js_root(js, &k);
            builder_t e;
            builder_init(js, &e);
            builder_string(&e, k);
            if (c == CLASS_MAP)
            {
                builder_ascii(&e, " => ");
                builder_string(&e, format_value(x, value, depth));
            }
            push(x, output, finish(x, &e));
            js_unroot(js, 1);
        }
        js_unroot(js, 2);
        x->indentation -= 2;
    }
    else if (c == CLASS_WEAKMAP || c == CLASS_WEAKSET)
    {
        prefix(&b, name, tag, c == CLASS_WEAKMAP ? "WeakMap" : "WeakSet", -1);
        builder_unit(&b, '{');
        open = finish(x, &b);
        push(x, output, js_format(js, "<items unknown>"));
    }
    else if (c == CLASS_PROMISE)
    {
        promise_t *p = (promise_t *)o;
        prefix(&b, name, tag, "Promise", -1);
        builder_unit(&b, '{');
        open = finish(x, &b);
        if (p->state == PROMISE_PENDING)
            push(x, output, js_format(js, "<pending>"));
        else
        {
            x->indentation += 2;
            value_t r = format_value(x, p->result, depth);
            x->indentation -= 2;
            push(x, output, p->state == PROMISE_REJECTED ? js_format(js, "<rejected> %v", r) : r);
        }
    }
    else if (c == CLASS_ARRAYBUFFER)
    {
        prefix(&b, name, tag, "ArrayBuffer", -1);
        builder_unit(&b, '{');
        open = finish(x, &b);
        uint32_t length;
        const uint8_t *data = array_buffer_data(o, &length);
        builder_t e;
        builder_init(js, &e);
        if (!data)
            builder_ascii(&e, "(detached)");
        else
        {
            builder_ascii(&e, "[Uint8Contents]: <");
            static const char hex[] = "0123456789abcdef";
            for (uint32_t i = 0; i < length && i < 50; ++i)
            {
                if (i)
                    builder_unit(&e, ' ');
                builder_unit(&e, (uint16_t)hex[data[i] >> 4]);
                builder_unit(&e, (uint16_t)hex[data[i] & 15]);
            }
            if (length > 50)
                builder_string(&e, js_format(js, " ... %d more byte%s", (int)(length - 50),
                                             length - 50 == 1 ? "" : "s"));
            builder_unit(&e, '>');
        }
        push(x, output, finish(x, &e));
        push(x, output, js_format(js, "[byteLength]: %d", (int)(data ? length : 0)));
    }
    else
    {
        /* Objects with a text of their own before the braces */
        if (callable)
            base = function_base(x, o, name, tag);
        else if (c == CLASS_ERROR)
        {
            base = error_base(x, v);
            entry_t *cause = prop_find(js, o, js->names[A_cause]);
            if (cause && !(cause->flags & PROP_ACCESSOR) && !(cause->flags & PROP_ENUMERABLE))
            {
                x->indentation += 2;
                value_t s = format_value(x, cause->value, depth);
                x->indentation -= 2;
                push(x, output, js_format(js, "[cause]: %v", s));
            }
            entry_t *errors = prop_find(js, o, js->names[A_errors]);
            if (errors && !(errors->flags & PROP_ACCESSOR) && !(errors->flags & PROP_ENUMERABLE))
            {
                x->indentation += 2;
                value_t s = format_value(x, errors->value, depth);
                x->indentation -= 2;
                push(x, output, js_format(js, "[errors]: %v", s));
            }
        }
        else if (c == CLASS_REGEXP)
        {
            regexp_t *r = (regexp_t *)o;
            base = js_format(js, "/%v/%v", r->source, r->flags);
        }
        else if (c == CLASS_DATE)
        {
            base = js_invoke(js, v, js->names[A_toISOString], 0, 0);
            if (base == V_EXCEPTION || !is_string(base))
            {
                js_catch(js);
                base = js_format(js, "Invalid Date");
            }
        }
        else if (c == CLASS_NUMBER || c == CLASS_STRING || c == CLASS_BOOLEAN ||
                 c == CLASS_BIGINT || c == CLASS_SYMBOL)
        {
            value_t inner = format_primitive(x, ((wrapper_t *)o)->value);
            base = js_format(js, "[%s: %v]",
                             c == CLASS_NUMBER    ? "Number"
                             : c == CLASS_STRING  ? "String"
                             : c == CLASS_BOOLEAN ? "Boolean"
                             : c == CLASS_BIGINT  ? "BigInt"
                                                  : "Symbol",
                             inner);
            skip_indices = c == CLASS_STRING;
        }
        if (!is_string(base) && (name == V_NULL || !is_string(name) ||
                                 !str_is_ascii_word(js, name, "Object") || is_string(tag)))
            prefix(&b, name, tag, "Object", -1);
        builder_unit(&b, '{');
        open = finish(x, &b);
    }
    format_keys(x, output, v, depth, skip_indices, type);
    /* Leave the list of the objects being shown */
    object_t *seen = object_of(x->seen);
    seen->length--;
    seen->element_count--;
    object_t *circular = object_of(x->circular);
    for (uint32_t i = 0; i < circular->length; ++i)
        if (circular->elements[i] == v)
        {
            value_t ref = js_format(js, "<ref *%d>", (int)i + 1);
            base = is_string(base) && str_length(base) ? js_format(js, "%v %v", ref, base) : ref;
            break;
        }
    value_t result;
    if (!list_length(output))
    {
        /* Nothing inside: the base alone, or empty braces */
        builder_t e;
        builder_init(js, &e);
        if (is_string(base) && c != CLASS_MAP && c != CLASS_SET && !array &&
            c != CLASS_TYPEDARRAY && c != CLASS_ARGUMENTS &&
            (callable || c == CLASS_ERROR || c == CLASS_REGEXP || c == CLASS_DATE ||
             (c >= CLASS_BOOLEAN && c <= CLASS_BIGINT)))
            builder_string(&e, base);
        else
        {
            if (is_string(base) && str_length(base))
            {
                builder_string(&e, base);
                builder_unit(&e, ' ');
            }
            builder_string(&e, open);
            builder_ascii(&e, close);
        }
        result = finish(x, &e);
    }
    else
        result = reduce_to_single_string(x, output, base, open, close, type, depth, numbers);
    js_unroot(js, 3);
    return result;
}

static value_t format_value(inspect_t *x, value_t v, uint32_t depth)
{
    if (x->failed)
        return x->js->names[A_empty];
    if (!is_object(v))
        return format_primitive(x, v);
    js_t *js = x->js;
    object_t *seen = object_of(x->seen);
    for (uint32_t i = 0; i < seen->length; ++i)
        if (seen->elements[i] == v)
        {
            object_t *circular = object_of(x->circular);
            uint32_t index = 0;
            while (index < circular->length && circular->elements[index] != v)
                ++index;
            if (index == circular->length && !array_push(js, x->circular, v))
                x->failed = true;
            return js_format(js, "[Circular *%d]", (int)index + 1);
        }
    js_root(js, &v);
    value_t r = format_raw(x, v, depth);
    js_unroot(js, 1);
    return r;
}

value_t js_inspect(js_t *js, value_t v, bool top)
{
    if (top && is_string(v))
        return v;
    inspect_t x;
    memset(&x, 0, sizeof(x));
    x.js = js;
    x.seen = array_new(js, 0);
    if (x.seen == V_EXCEPTION)
        return x.seen;
    js_root(js, &x.seen);
    x.circular = array_new(js, 0);
    if (x.circular == V_EXCEPTION)
    {
        js_unroot(js, 1);
        return x.circular;
    }
    js_root(js, &x.circular);
    js_root(js, &v);
    value_t r = format_value(&x, v, 0);
    js_unroot(js, 3);
    if (x.failed && !js->throwing)
        return js_throw_memory(js);
    return r;
}
