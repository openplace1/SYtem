#include "js/engine.h"
#include "js/regexp.h"

/* JSON */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

/* JSON.parse */

typedef struct
{
    js_t *js;
    string_t *s;
    value_t source;
    uint32_t at;
    uint32_t depth;
} json_parser_t;

static uint16_t jpeek(json_parser_t *p)
{
    return p->at < p->s->length ? str_at(p->s, p->at) : 0;
}

static void jspace(json_parser_t *p)
{
    while (p->at < p->s->length)
    {
        uint16_t c = str_at(p->s, p->at);
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
            break;
        ++p->at;
    }
}

static value_t jfail(json_parser_t *p)
{
    if (p->at >= p->s->length)
        return js_throw_error(p->js, ERR_SYNTAX, "Unexpected end of JSON input");
    uint16_t c = str_at(p->s, p->at);
    return js_throw_error(p->js, ERR_SYNTAX,
                          "Unexpected token '%c', JSON at position %d is not valid JSON", c,
                          (int)p->at);
}

static value_t jvalue(json_parser_t *p);

static value_t jstring(json_parser_t *p)
{
    ++p->at;
    builder_t b;
    builder_init(p->js, &b);
    for (;;)
    {
        if (p->at >= p->s->length)
        {
            builder_free(&b);
            return js_throw_error(p->js, ERR_SYNTAX, "Unterminated string in JSON at position %d",
                                  (int)p->at);
        }
        uint16_t c = str_at(p->s, p->at++);
        if (c == '"')
            break;
        if (c < 0x20)
        {
            builder_free(&b);
            --p->at;
            return js_throw_error(p->js, ERR_SYNTAX,
                                  "Bad control character in string literal in JSON at position %d",
                                  (int)p->at);
        }
        if (c != '\\')
        {
            builder_unit(&b, c);
            continue;
        }
        uint16_t e = jpeek(p);
        ++p->at;
        switch (e)
        {
        case '"':
        case '\\':
        case '/':
            builder_unit(&b, e);
            break;
        case 'b':
            builder_unit(&b, 8);
            break;
        case 'f':
            builder_unit(&b, 12);
            break;
        case 'n':
            builder_unit(&b, 10);
            break;
        case 'r':
            builder_unit(&b, 13);
            break;
        case 't':
            builder_unit(&b, 9);
            break;
        case 'u':
        {
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i)
            {
                uint16_t h = jpeek(p);
                int d = h >= '0' && h <= '9'                       ? h - '0'
                        : ((h | 0x20) >= 'a' && (h | 0x20) <= 'f') ? (h | 0x20) - 'a' + 10
                                                                   : -1;
                if (d < 0)
                {
                    builder_free(&b);
                    return js_throw_error(p->js, ERR_SYNTAX,
                                          "Bad Unicode escape in JSON at position %d", (int)p->at);
                }
                v = v * 16 + (uint32_t)d;
                ++p->at;
            }
            builder_unit(&b, (uint16_t)v);
            break;
        }
        default:
            builder_free(&b);
            --p->at;
            return js_throw_error(p->js, ERR_SYNTAX, "Bad escaped character in JSON at position %d",
                                  (int)p->at);
        }
    }
    return builder_finish(&b);
}

static value_t jnumber(json_parser_t *p)
{
    uint32_t start = p->at;
    char text[400];
    uint32_t n = 0;
    if (jpeek(p) == '-')
        text[n++] = '-', ++p->at;
    if (jpeek(p) == '0')
        text[n++] = '0', ++p->at;
    else if (jpeek(p) >= '1' && jpeek(p) <= '9')
        while (jpeek(p) >= '0' && jpeek(p) <= '9')
        {
            if (n < sizeof(text) - 8)
                text[n++] = (char)jpeek(p);
            ++p->at;
        }
    else
        return jfail(p);
    if (jpeek(p) == '.')
    {
        text[n++] = '.';
        ++p->at;
        if (!(jpeek(p) >= '0' && jpeek(p) <= '9'))
            return jfail(p);
        while (jpeek(p) >= '0' && jpeek(p) <= '9')
        {
            if (n < sizeof(text) - 8)
                text[n++] = (char)jpeek(p);
            ++p->at;
        }
    }
    if ((jpeek(p) | 0x20) == 'e')
    {
        text[n++] = 'e';
        ++p->at;
        if (jpeek(p) == '+' || jpeek(p) == '-')
            text[n++] = (char)str_at(p->s, p->at++);
        if (!(jpeek(p) >= '0' && jpeek(p) <= '9'))
            return jfail(p);
        while (jpeek(p) >= '0' && jpeek(p) <= '9')
        {
            if (n < sizeof(text) - 2)
                text[n++] = (char)jpeek(p);
            ++p->at;
        }
    }
    (void)start;
    uint32_t used;
    bool negative = text[0] == '-';
    num_t x = num_parse(text + negative, n - negative, &used);
    return v_number(negative ? num_negate(x) : x);
}

static bool jword(json_parser_t *p, const char *word)
{
    uint32_t n = cstring_length(word);
    for (uint32_t i = 0; i < n; ++i)
        if (p->at + i >= p->s->length || str_at(p->s, p->at + i) != (uint8_t)word[i])
            return false;
    p->at += n;
    return true;
}

static value_t jvalue(json_parser_t *p)
{
    js_t *js = p->js;
    jspace(p);
    uint16_t c = jpeek(p);
    if (++p->depth > 2000)
        return js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
    value_t result;
    if (c == '{')
    {
        ++p->at;
        result = object_plain(js);
        if (result == V_EXCEPTION)
            return result;
        js_root(js, &result);
        jspace(p);
        if (jpeek(p) == '}')
            ++p->at;
        else
            for (;;)
            {
                jspace(p);
                if (jpeek(p) != '"')
                {
                    result = jfail(p);
                    break;
                }
                value_t k = jstring(p);
                if (k == V_EXCEPTION)
                {
                    result = k;
                    break;
                }
                key_t key = key_of(js, k);
                if (key == V_EXCEPTION)
                {
                    result = key;
                    break;
                }
                js_root(js, &key);
                jspace(p);
                if (jpeek(p) != ':')
                {
                    js_unroot(js, 1);
                    result = jfail(p);
                    break;
                }
                ++p->at;
                value_t v = jvalue(p);
                js_unroot(js, 1);
                if (v == V_EXCEPTION || js_create_data(js, object_of(result), key, v) < 0)
                {
                    result = V_EXCEPTION;
                    break;
                }
                jspace(p);
                if (jpeek(p) == ',')
                {
                    ++p->at;
                    continue;
                }
                if (jpeek(p) == '}')
                {
                    ++p->at;
                    break;
                }
                result = jfail(p);
                break;
            }
        js_unroot(js, 1);
    }
    else if (c == '[')
    {
        ++p->at;
        result = array_new(js, 0);
        if (result == V_EXCEPTION)
            return result;
        js_root(js, &result);
        jspace(p);
        if (jpeek(p) == ']')
            ++p->at;
        else
            for (;;)
            {
                value_t v = jvalue(p);
                if (v == V_EXCEPTION || !array_push(js, result, v))
                {
                    if (v != V_EXCEPTION)
                        js_throw_memory(js);
                    result = V_EXCEPTION;
                    break;
                }
                jspace(p);
                if (jpeek(p) == ',')
                {
                    ++p->at;
                    continue;
                }
                if (jpeek(p) == ']')
                {
                    ++p->at;
                    break;
                }
                result = jfail(p);
                break;
            }
        js_unroot(js, 1);
    }
    else if (c == '"')
        result = jstring(p);
    else if (c == '-' || (c >= '0' && c <= '9'))
        result = jnumber(p);
    else if (jword(p, "true"))
        result = V_TRUE;
    else if (jword(p, "false"))
        result = V_FALSE;
    else if (jword(p, "null"))
        result = V_NULL;
    else
        result = jfail(p);
    --p->depth;
    if (result != V_EXCEPTION)
    {
        /* The parser keeps a flat pointer; strings made on the way may move nothing */
        p->s = str_flat(js, p->source);
    }
    return result;
}

static value_t internalize(js_t *js, value_t holder, key_t key, value_t reviver)
{
    value_t v = js_get(js, holder, key);
    if (v == V_EXCEPTION)
        return v;
    js_root(js, &v);
    if (is_object(v))
    {
        bool array;
        if (!js_is_array(js, v, &array))
            goto failed;
        if (array)
        {
            int64_t n = js_length_of(js, v);
            if (n < 0)
                goto failed;
            for (int64_t i = 0; i < n; ++i)
            {
                key_t k = key_from_int64(js, i);
                value_t e = k == V_EXCEPTION ? k : internalize(js, v, k, reviver);
                if (e == V_EXCEPTION)
                    goto failed;
                if (is_undefined(e) ? obj_delete(js, object_of(v), k, false) < 0
                                    : js_create_data(js, object_of(v), k, e) < 0)
                    goto failed;
            }
        }
        else
        {
            value_t keys = obj_own_keys(js, object_of(v));
            if (keys == V_EXCEPTION)
                goto failed;
            js_root(js, &keys);
            object_t *list = object_of(keys);
            for (uint32_t i = 0; i < list->length; ++i)
            {
                value_t k = list->elements[i];
                if (is_symbol(k))
                    continue;
                key_t kk = key_of(js, k);
                descriptor_t d;
                int found = kk == V_EXCEPTION ? -1 : obj_get_own_property(js, object_of(v), kk, &d);
                if (found < 0)
                {
                    js_unroot(js, 1);
                    goto failed;
                }
                if (!found || d.enumerable != 1)
                    continue;
                value_t e = internalize(js, v, kk, reviver);
                if (e == V_EXCEPTION ||
                    (is_undefined(e) ? obj_delete(js, object_of(v), kk, false) < 0
                                     : js_create_data(js, object_of(v), kk, e) < 0))
                {
                    js_unroot(js, 1);
                    goto failed;
                }
            }
            js_unroot(js, 1);
        }
    }
    {
        value_t name = key_is_index(key) ? key_to_value(js, key) : key;
        value_t args[2] = {name, v};
        js_unroot(js, 1);
        return name == V_EXCEPTION ? name : js_call(js, reviver, holder, 2, args);
    }
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

NATIVE(json_parse)
{
    UNUSED;
    value_t text = js_to_string(js, arg(argc, argv, 0));
    if (text == V_EXCEPTION)
        return text;
    js_root(js, &text);
    json_parser_t p = {js, str_flat(js, text), text, 0, 0};
    if (!p.s)
    {
        js_unroot(js, 1);
        return js_throw_memory(js);
    }
    value_t v = jvalue(&p);
    if (v != V_EXCEPTION)
    {
        jspace(&p);
        if (p.at < p.s->length)
            v = jfail(&p);
    }
    js_unroot(js, 1);
    value_t reviver = arg(argc, argv, 1);
    if (v == V_EXCEPTION || !js_is_callable(reviver))
        return v;
    js_root(js, &v);
    value_t root = object_plain(js);
    js_unroot(js, 1);
    if (root == V_EXCEPTION)
        return root;
    js_create_data(js, object_of(root), js->names[A_empty], v);
    js_root(js, &root);
    value_t r = internalize(js, root, js->names[A_empty], reviver);
    js_unroot(js, 1);
    return r;
}

/* JSON.stringify */

typedef struct
{
    js_t *js;
    builder_t b;
    value_t replacer; /* a function or undefined */
    value_t keys;     /* the property list of an array replacer, or undefined */
    value_t indent;   /* a string */
    value_t stack;    /* objects being written, for cycles */
    uint32_t depth;
} json_writer_t;

static void quote(builder_t *b, value_t s, js_t *js)
{
    string_t *f = str_flat(js, s);
    if (!f)
    {
        b->failed = true;
        return;
    }
    static const char hex[] = "0123456789abcdef";
    builder_unit(b, '"');
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        switch (c)
        {
        case '"':
            builder_ascii(b, "\\\"");
            continue;
        case '\\':
            builder_ascii(b, "\\\\");
            continue;
        case 8:
            builder_ascii(b, "\\b");
            continue;
        case 12:
            builder_ascii(b, "\\f");
            continue;
        case 10:
            builder_ascii(b, "\\n");
            continue;
        case 13:
            builder_ascii(b, "\\r");
            continue;
        case 9:
            builder_ascii(b, "\\t");
            continue;
        default:
            break;
        }
        bool lone = false;
        if (c >= 0xD800 && c <= 0xDBFF)
        {
            if (i + 1 < f->length && str_at(f, i + 1) >= 0xDC00 && str_at(f, i + 1) <= 0xDFFF)
            {
                builder_unit(b, c);
                builder_unit(b, str_at(f, ++i));
                continue;
            }
            lone = true;
        }
        else if (c >= 0xDC00 && c <= 0xDFFF)
            lone = true;
        if (c < 0x20 || lone)
        {
            builder_ascii(b, "\\u");
            for (int k = 12; k >= 0; k -= 4)
                builder_unit(b, (uint8_t)hex[(c >> k) & 15]);
        }
        else
            builder_unit(b, c);
    }
    builder_unit(b, '"');
}

static void newline(json_writer_t *w)
{
    if (!str_length(w->indent))
        return;
    builder_unit(&w->b, '\n');
    for (uint32_t i = 0; i < w->depth; ++i)
        builder_string(&w->b, w->indent);
}

/* 1 written, 0 nothing (undefined), -1 thrown */
static int serialize(json_writer_t *w, value_t holder, key_t key, value_t v);

static int serialize_object(json_writer_t *w, value_t v, bool array)
{
    js_t *js = w->js;
    object_t *stack = object_of(w->stack);
    for (uint32_t i = 0; i < stack->length; ++i)
        if (stack->elements[i] == v)
            return js_throw_error(js, ERR_TYPE, "Converting circular structure to JSON"), -1;
    if (w->depth > 1000)
        return js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded"), -1;
    if (!array_push(js, w->stack, v))
        return js_throw_memory(js), -1;
    ++w->depth;
    int result = 0;
    bool any = false;
    builder_unit(&w->b, array ? '[' : '{');
    if (array)
    {
        int64_t n = js_length_of(js, v);
        if (n < 0)
            result = -1;
        for (int64_t i = 0; i < n && !result; ++i)
        {
            if (i)
                builder_unit(&w->b, ',');
            newline(w);
            key_t k = key_from_int64(js, i);
            int r = k == V_EXCEPTION ? -1 : serialize(w, v, k, V_NONE);
            if (r < 0)
                result = -1;
            else if (!r)
                builder_ascii(&w->b, "null");
            any = true;
        }
    }
    else
    {
        value_t keys = w->keys;
        if (is_undefined(keys))
        {
            keys = obj_own_keys(js, object_of(v));
            if (keys == V_EXCEPTION)
                result = -1;
        }
        js_root(js, &keys);
        for (uint32_t i = 0; !result && i < object_of(keys)->length; ++i)
        {
            value_t k = object_of(keys)->elements[i];
            if (is_symbol(k))
                continue;
            key_t kk = key_of(js, k);
            if (kk == V_EXCEPTION)
            {
                result = -1;
                break;
            }
            if (is_undefined(w->keys))
            {
                descriptor_t d;
                int found = obj_get_own_property(js, object_of(v), kk, &d);
                if (found < 0)
                {
                    result = -1;
                    break;
                }
                if (!found || d.enumerable != 1)
                    continue;
            }
            uint32_t mark = w->b.length;
            if (any)
                builder_unit(&w->b, ',');
            newline(w);
            quote(&w->b, key_is_index(kk) ? key_to_value(js, kk) : k, js);
            builder_unit(&w->b, ':');
            if (str_length(w->indent))
                builder_unit(&w->b, ' ');
            int r = serialize(w, v, kk, V_NONE);
            if (r < 0)
                result = -1;
            else if (!r)
                w->b.length = mark; /* undefined members are left out */
            else
                any = true;
        }
        js_unroot(js, 1);
    }
    --w->depth;
    if (any && !result)
        newline(w);
    builder_unit(&w->b, array ? ']' : '}');
    object_of(w->stack)->length--;
    object_of(w->stack)->element_count--;
    return result < 0 ? -1 : 1;
}

static int serialize(json_writer_t *w, value_t holder, key_t key, value_t v)
{
    js_t *js = w->js;
    if (v == V_NONE)
        v = js_get(js, holder, key);
    if (v == V_EXCEPTION)
        return -1;
    js_root(js, &v);
    int result = -1;
    if (is_object(v) || is_bigint(v))
    {
        value_t f = js_get(js, v, js->names[A_toJSON]);
        if (f == V_EXCEPTION)
            goto done;
        if (js_is_callable(f))
        {
            value_t name = key_is_index(key) ? key_to_value(js, key) : key;
            v = js_call(js, f, v, 1, &name);
            if (v == V_EXCEPTION)
                goto done;
        }
    }
    if (!is_undefined(w->replacer))
    {
        value_t name = key_is_index(key) ? key_to_value(js, key) : key;
        value_t args[2] = {name, v};
        v = js_call(js, w->replacer, holder, 2, args);
        if (v == V_EXCEPTION)
            goto done;
    }
    if (is_object(v))
    {
        object_class_t c = class_of(object_of(v));
        if (c == CLASS_NUMBER)
        {
            num_t x;
            if (js_to_number(js, v, &x) < 0)
                goto done;
            v = v_number(x);
        }
        else if (c == CLASS_STRING)
        {
            v = js_to_string(js, v);
            if (v == V_EXCEPTION)
                goto done;
        }
        else if (c == CLASS_BOOLEAN || c == CLASS_BIGINT)
            v = ((wrapper_t *)object_of(v))->value;
    }
    if (v == V_NULL)
        builder_ascii(&w->b, "null");
    else if (v == V_TRUE)
        builder_ascii(&w->b, "true");
    else if (v == V_FALSE)
        builder_ascii(&w->b, "false");
    else if (is_string(v))
        quote(&w->b, v, js);
    else if (is_number(v))
    {
        if (num_is_finite(num_of(v)))
            builder_string(&w->b, str_from_number(js, v));
        else
            builder_ascii(&w->b, "null");
    }
    else if (is_bigint(v))
    {
        js_throw_error(js, ERR_TYPE, "Do not know how to serialize a BigInt");
        goto done;
    }
    else if (is_object(v) && !js_is_callable(v))
    {
        bool array;
        if (!js_is_array(js, v, &array))
            goto done;
        result = serialize_object(w, v, array);
        goto done;
    }
    else
    {
        result = 0;
        goto done;
    }
    result = 1;
done:
    js_unroot(js, 1);
    return result;
}

value_t json_stringify(js_t *js, value_t v, value_t replacer, value_t space)
{
    json_writer_t w;
    w.js = js;
    w.replacer = V_UNDEFINED;
    w.keys = V_UNDEFINED;
    w.indent = js->names[A_empty];
    w.stack = V_UNDEFINED;
    w.depth = 0;
    js_root(js, &w.replacer);
    js_root(js, &w.keys);
    js_root(js, &w.indent);
    js_root(js, &w.stack);
    js_root(js, &v);
    value_t result = V_EXCEPTION;
    if (js_is_callable(replacer))
        w.replacer = replacer;
    else if (is_object(replacer))
    {
        bool array;
        if (!js_is_array(js, replacer, &array))
            goto done;
        if (array)
        {
            w.keys = array_new(js, 0);
            if (w.keys == V_EXCEPTION)
                goto done;
            int64_t n = js_length_of(js, replacer);
            if (n < 0)
                goto done;
            for (int64_t i = 0; i < n; ++i)
            {
                value_t e = js_get_index(js, replacer, (uint32_t)i);
                if (e == V_EXCEPTION)
                    goto done;
                value_t item = V_UNDEFINED;
                if (is_string(e))
                    item = e;
                else if (is_number(e))
                    item = js_to_string(js, e);
                else if (is_object(e) && (class_of(object_of(e)) == CLASS_STRING ||
                                          class_of(object_of(e)) == CLASS_NUMBER))
                    item = js_to_string(js, e);
                if (item == V_EXCEPTION)
                    goto done;
                if (is_undefined(item))
                    continue;
                object_t *list = object_of(w.keys);
                bool seen = false;
                for (uint32_t k = 0; k < list->length && !seen; ++k)
                    seen = str_equal(js, list->elements[k], item);
                if (!seen && !array_push(js, w.keys, item))
                    goto done;
            }
        }
    }
    if (is_object(space))
    {
        if (class_of(object_of(space)) == CLASS_NUMBER)
        {
            num_t x;
            if (js_to_number(js, space, &x) < 0)
                goto done;
            space = v_number(x);
        }
        else if (class_of(object_of(space)) == CLASS_STRING)
        {
            space = js_to_string(js, space);
            if (space == V_EXCEPTION)
                goto done;
        }
    }
    if (is_number(space))
    {
        num_t x;
        js_to_integer(js, space, &x);
        int n = num_less(x, num_from_int(10)) ? (num_less(x, NUM_ONE) ? 0 : num_to_int32(x)) : 10;
        w.indent = str_latin1(js, (const uint8_t *)"          ", (uint32_t)n);
    }
    else if (is_string(space))
        w.indent = str_length(space) > 10 ? str_slice(js, space, 0, 10) : space;
    if (w.indent == V_EXCEPTION)
        goto done;
    w.stack = array_new(js, 0);
    if (w.stack == V_EXCEPTION)
        goto done;
    {
        value_t holder = object_plain(js);
        if (holder == V_EXCEPTION)
            goto done;
        js_create_data(js, object_of(holder), js->names[A_empty], v);
        js_root(js, &holder);
        builder_init(js, &w.b);
        int r = serialize(&w, holder, js->names[A_empty], V_NONE);
        js_unroot(js, 1);
        if (r < 0)
        {
            builder_free(&w.b);
            goto done;
        }
        if (!r)
        {
            builder_free(&w.b);
            result = V_UNDEFINED;
            goto done;
        }
        if (w.b.failed)
        {
            builder_free(&w.b);
            js_throw_error(js, ERR_RANGE, "Invalid string length");
            goto done;
        }
        result = builder_finish(&w.b);
    }
done:
    js_unroot(js, 5);
    return result;
}

NATIVE(json_stringify_native)
{
    UNUSED;
    return json_stringify(js, arg(argc, argv, 0), arg(argc, argv, 1), arg(argc, argv, 2));
}

void init_json(js_t *js)
{
    object_t *json = object_new(js, js->protos[PROTO_OBJECT], CLASS_OBJECT, sizeof(object_t));
    if (!json)
        return;
    js_define(js, js->global, js->names[A_JSON], v_object(json), PROP_HIDDEN);
    js_method(js, json, "parse", json_parse, 2, 0);
    js_method(js, json, "stringify", json_stringify_native, 3, 0);
    js_define_tag(js, json, "JSON");
}
