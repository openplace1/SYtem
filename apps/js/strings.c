#include "js/engine.h"

/* String and its iterator */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

static value_t this_string(js_t *js, value_t self, const char *method)
{
    if (is_string(self))
        return self;
    if (is_nullish(self))
        return js_throw_error(js, ERR_TYPE, "String.prototype.%s called on null or undefined",
                              method);
    return js_to_string(js, self);
}

/* The flat units of a string, with s kept as a root by the caller */
static string_t *flat(js_t *js, value_t s)
{
    string_t *f = str_flat(js, s);
    if (!f)
        js_throw_memory(js);
    return f;
}

NATIVE(string_constructor)
{
    UNUSED;
    value_t s = js->names[A_empty];
    if (argc)
    {
        if (is_undefined(js->new_target) && is_symbol(argv[0]))
        {
            symbol_t *sym = pointer_of(argv[0]);
            return js_format(js, "Symbol(%v)",
                             is_undefined(sym->description) ? js->names[A_empty]
                                                            : sym->description);
        }
        s = js_to_string(js, argv[0]);
        if (s == V_EXCEPTION)
            return s;
    }
    if (is_undefined(js->new_target))
        return s;
    js_root(js, &s);
    object_t *proto = js_proto_from(js, js->new_target, PROTO_STRING);
    js_unroot(js, 1);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_STRING, sizeof(wrapper_t));
    if (!o)
        return js_throw_memory(js);
    ((wrapper_t *)o)->value = s;
    return v_object(o);
}

NATIVE(string_from_char_code)
{
    UNUSED;
    builder_t b;
    builder_init(js, &b);
    for (int i = 0; i < argc; ++i)
    {
        uint32_t u;
        if (js_to_uint32(js, argv[i], &u) < 0)
        {
            builder_free(&b);
            return V_EXCEPTION;
        }
        builder_unit(&b, (uint16_t)u);
    }
    return builder_finish(&b);
}

NATIVE(string_from_code_point)
{
    UNUSED;
    builder_t b;
    builder_init(js, &b);
    for (int i = 0; i < argc; ++i)
    {
        num_t x;
        if (js_to_number(js, argv[i], &x) < 0)
        {
            builder_free(&b);
            return V_EXCEPTION;
        }
        if (!num_is_integer(x) || num_less(x, 0) || num_less(num_from_int(0x10FFFF), x))
        {
            builder_free(&b);
            return js_throw_error(js, ERR_RANGE, "Invalid code point %v", v_number(x));
        }
        builder_code_point(&b, (uint32_t)num_to_int32(x));
    }
    return builder_finish(&b);
}

NATIVE(string_raw)
{
    UNUSED;
    value_t cooked = js_to_object(js, arg(argc, argv, 0));
    if (cooked == V_EXCEPTION)
        return cooked;
    value_t raw = js_get(js, cooked, js->names[A_raw]);
    if (raw == V_EXCEPTION)
        return raw;
    raw = js_to_object(js, raw);
    if (raw == V_EXCEPTION)
        return raw;
    js_root(js, &raw);
    int64_t length = js_length_of(js, raw);
    builder_t b;
    builder_init(js, &b);
    value_t result = V_EXCEPTION;
    if (length < 0)
        goto done;
    for (int64_t i = 0; i < length; ++i)
    {
        value_t part = js_get_index(js, raw, (uint32_t)i);
        if (part == V_EXCEPTION || (part = js_to_string(js, part)) == V_EXCEPTION)
            goto done;
        builder_string(&b, part);
        if (i + 1 < length && i + 1 < argc)
        {
            value_t sub = js_to_string(js, argv[i + 1]);
            if (sub == V_EXCEPTION)
                goto done;
            builder_string(&b, sub);
        }
    }
    result = builder_finish(&b);
    js_unroot(js, 1);
    return result;
done:
    builder_free(&b);
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* at 0, charAt 1, charCodeAt 2, codePointAt 3 */
NATIVE(string_char_at)
{
    UNUSED;
    value_t s = this_string(js, self, "charAt");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    num_t x;
    int r = js_to_integer(js, arg(argc, argv, 0), &x);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    int64_t length = str_length(s);
    int64_t i = num_is_finite(x) ? num_to_int64(x) : (num_is_negative(x) ? -1 : length);
    if (magic == 0 && i < 0)
        i += length;
    if (i < 0 || i >= length)
        return magic == 1 ? js->names[A_empty] : magic == 2 ? v_num(NUM_NAN) : V_UNDEFINED;
    string_t *f = flat(js, s);
    if (!f)
        return V_EXCEPTION;
    uint16_t u = str_at(f, (uint32_t)i);
    if (magic == 2)
        return v_int(u);
    if (magic == 3)
    {
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < length)
        {
            uint16_t d = str_at(f, (uint32_t)i + 1);
            if (d >= 0xDC00 && d <= 0xDFFF)
                return v_int(0x10000 + ((u - 0xD800) << 10) + (d - 0xDC00));
        }
        return v_int(u);
    }
    return str_wide(js, &u, 1);
}

NATIVE(string_concat)
{
    UNUSED;
    value_t s = this_string(js, self, "concat");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    for (int i = 0; i < argc; ++i)
    {
        value_t t = js_to_string(js, argv[i]);
        if (t == V_EXCEPTION || (s = str_concat(js, s, t)) == V_EXCEPTION)
        {
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
    }
    js_unroot(js, 1);
    return s;
}

static bool is_regexp(js_t *js, value_t v, bool *out)
{
    *out = false;
    if (!is_object(v))
        return true;
    value_t m = js_get(js, v, js->symbols[SYM_MATCH]);
    if (m == V_EXCEPTION)
        return false;
    if (!is_undefined(m))
        *out = js_truthy(m);
    else
        *out = class_of(object_of(v)) == CLASS_REGEXP;
    return true;
}

/* Finds needle in haystack from start: the index or -1 */
static int64_t find(const string_t *h, const string_t *n, int64_t start)
{
    uint32_t hl = h->length, nl = n->length;
    if (nl > hl)
        return -1;
    for (int64_t i = start; i + nl <= hl; ++i)
    {
        uint32_t k = 0;
        while (k < nl && str_at((string_t *)h, (uint32_t)i + k) == str_at((string_t *)n, k))
            ++k;
        if (k == nl)
            return i;
    }
    return -1;
}

static int64_t find_last(const string_t *h, const string_t *n, int64_t start)
{
    uint32_t hl = h->length, nl = n->length;
    if (nl > hl)
        return -1;
    if (start > hl - nl)
        start = hl - nl;
    for (int64_t i = start; i >= 0; --i)
    {
        uint32_t k = 0;
        while (k < nl && str_at((string_t *)h, (uint32_t)i + k) == str_at((string_t *)n, k))
            ++k;
        if (k == nl)
            return i;
    }
    return -1;
}

/* includes 0, startsWith 1, endsWith 2, indexOf 3, lastIndexOf 4 */
NATIVE(string_search_text)
{
    UNUSED;
    static const char *const names[] = {"includes", "startsWith", "endsWith", "indexOf",
                                        "lastIndexOf"};
    value_t s = this_string(js, self, names[magic]);
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    value_t search = arg(argc, argv, 0);
    if (magic <= 2)
    {
        bool re;
        if (!is_regexp(js, search, &re))
            goto failed;
        if (re)
        {
            js_throw_error(js, ERR_TYPE,
                           "First argument to String.prototype.%s must not be a regular expression",
                           names[magic]);
            goto failed;
        }
    }
    value_t needle = js_to_string(js, search);
    if (needle == V_EXCEPTION)
        goto failed;
    js_root(js, &needle);
    int64_t length = str_length(s), position;
    value_t p = arg(argc, argv, 1);
    if (magic == 4)
    {
        num_t x;
        if (js_to_number(js, p, &x) < 0)
            goto failed2;
        if (num_is_nan(x))
            position = length;
        else
        {
            x = num_trunc(x);
            position = num_less(x, 0)                        ? 0
                       : num_less(x, num_from_int64(length)) ? num_to_int64(x)
                                                             : length;
        }
    }
    else
    {
        num_t x;
        if (magic == 2 && is_undefined(p))
            x = num_from_int64(length);
        else if (js_to_integer(js, p, &x) < 0)
            goto failed2;
        position = num_less(x, 0)                        ? 0
                   : num_less(x, num_from_int64(length)) ? num_to_int64(x)
                                                         : length;
    }
    string_t *h = flat(js, s), *n = flat(js, needle);
    if (!h || !n)
        goto failed2;
    js_unroot(js, 2);
    switch (magic)
    {
    case 0:
        return v_bool(find(h, n, position) >= 0);
    case 1:
        if (position + n->length > h->length)
            return V_FALSE;
        for (uint32_t k = 0; k < n->length; ++k)
            if (str_at(h, (uint32_t)position + k) != str_at(n, k))
                return V_FALSE;
        return V_TRUE;
    case 2:
    {
        int64_t start = position - n->length;
        if (start < 0)
            return V_FALSE;
        for (uint32_t k = 0; k < n->length; ++k)
            if (str_at(h, (uint32_t)start + k) != str_at(n, k))
                return V_FALSE;
        return V_TRUE;
    }
    case 3:
        return v_number(num_from_int64(find(h, n, position)));
    default:
        return v_number(num_from_int64(find_last(h, n, position)));
    }
failed2:
    js_unroot(js, 1);
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* slice 0, substring 1, substr 2 */
NATIVE(string_slice)
{
    UNUSED;
    value_t s = this_string(js, self, magic == 0 ? "slice" : magic == 1 ? "substring" : "substr");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    int64_t length = str_length(s), start, end;
    num_t a, b;
    if (js_to_integer(js, arg(argc, argv, 0), &a) < 0)
        goto failed;
    if (magic == 2)
    {
        if (is_undefined(arg(argc, argv, 1)))
            b = num_from_int64(length);
        else if (js_to_integer(js, argv[1], &b) < 0)
            goto failed;
    }
    else if (is_undefined(arg(argc, argv, 1)))
        b = num_from_int64(length);
    else if (js_to_integer(js, argv[1], &b) < 0)
        goto failed;
    js_unroot(js, 1);
    {
        num_t n = num_from_int64(length);
        if (magic == 1)
        {
            start = num_less(a, 0) ? 0 : num_less(a, n) ? num_to_int64(a) : length;
            end = num_less(b, 0) ? 0 : num_less(b, n) ? num_to_int64(b) : length;
            if (start > end)
            {
                int64_t t = start;
                start = end;
                end = t;
            }
        }
        else
        {
            if (num_less(a, 0))
            {
                a = num_add(a, n);
                start = num_less(a, 0) ? 0 : num_to_int64(a);
            }
            else
                start = num_less(a, n) ? num_to_int64(a) : length;
            if (magic == 2)
            {
                int64_t count = num_less(b, 0) ? 0 : num_less(b, n) ? num_to_int64(b) : length;
                end = start + count < length ? start + count : length;
            }
            else if (num_less(b, 0))
            {
                b = num_add(b, n);
                end = num_less(b, 0) ? 0 : num_to_int64(b);
            }
            else
                end = num_less(b, n) ? num_to_int64(b) : length;
        }
    }
    if (end <= start)
        return js->names[A_empty];
    return str_slice(js, s, (uint32_t)start, (uint32_t)end);
failed:
    js_unroot(js, 1);
    return V_EXCEPTION;
}

/* padStart 0, padEnd 1 */
NATIVE(string_pad)
{
    UNUSED;
    value_t s = this_string(js, self, magic ? "padEnd" : "padStart");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    uint64_t target;
    value_t filler = V_UNDEFINED;
    js_root(js, &filler);
    if (js_to_length(js, arg(argc, argv, 0), &target) < 0)
        goto failed;
    filler = is_undefined(arg(argc, argv, 1)) ? str_ascii(js, " ") : js_to_string(js, argv[1]);
    if (filler == V_EXCEPTION)
        goto failed;
    uint32_t length = str_length(s);
    if (target <= length || !str_length(filler))
    {
        js_unroot(js, 2);
        return s;
    }
    if (target > 0x3FFFFFFF)
    {
        js_throw_error(js, ERR_RANGE, "Invalid string length");
        goto failed;
    }
    string_t *f = flat(js, filler);
    if (!f)
        goto failed;
    builder_t b;
    builder_init(js, &b);
    if (magic)
        builder_string(&b, s);
    uint32_t need = (uint32_t)target - length;
    for (uint32_t i = 0; i < need; ++i)
        builder_unit(&b, str_at(f, i % f->length));
    if (!magic)
        builder_string(&b, s);
    js_unroot(js, 2);
    return builder_finish(&b);
failed:
    js_unroot(js, 2);
    return V_EXCEPTION;
}

NATIVE(string_repeat)
{
    UNUSED;
    value_t s = this_string(js, self, "repeat");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    num_t x;
    int r = js_to_integer(js, arg(argc, argv, 0), &x);
    js_unroot(js, 1);
    if (r < 0)
        return V_EXCEPTION;
    if (num_less(x, 0) || !num_is_finite(x))
        return js_throw_error(js, ERR_RANGE, "Invalid count value: %v", v_number(x));
    if (!str_length(s) || num_is_zero(x))
        return js->names[A_empty];
    if (num_less(num_from_uint(0x3FFFFFFFu / str_length(s)), x))
        return js_throw_error(js, ERR_RANGE, "Invalid string length");
    uint32_t n = (uint32_t)num_to_int32(x);
    builder_t b;
    builder_init(js, &b);
    for (uint32_t i = 0; i < n && !b.failed; ++i)
        builder_string(&b, s);
    return builder_finish(&b);
}

/* trim 0, trimStart 1, trimEnd 2 */
NATIVE(string_trim)
{
    UNUSED;
    value_t s = this_string(js, self, "trim");
    if (s == V_EXCEPTION)
        return s;
    string_t *f = flat(js, s);
    if (!f)
        return V_EXCEPTION;
    uint32_t start = 0, end = f->length;
    if (magic != 2)
        while (start < end && js_white_space(str_at(f, start)))
            ++start;
    if (magic != 1)
        while (end > start && js_white_space(str_at(f, end - 1)))
            --end;
    if (start == 0 && end == f->length)
        return s;
    return str_slice(js, s, start, end);
}

/* toLowerCase 0, toUpperCase 1 */
NATIVE(string_case)
{
    UNUSED;
    value_t s = this_string(js, self, magic ? "toUpperCase" : "toLowerCase");
    if (s == V_EXCEPTION)
        return s;
    string_t *f = flat(js, s);
    if (!f)
        return V_EXCEPTION;
    builder_t b;
    builder_init(js, &b);
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint32_t c = str_at(f, i);
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < f->length && str_at(f, i + 1) >= 0xDC00 &&
            str_at(f, i + 1) <= 0xDFFF)
            c = 0x10000 + ((c - 0xD800) << 10) + (str_at(f, ++i) - 0xDC00);
        uint32_t out[3], n;
        if (!magic && c == 0x3A3)
        {
            /* Final sigma: after a letter and not before one */
            bool before = i > 0 && unicode_id_start(str_at(f, i - 1));
            bool after = i + 1 < f->length && unicode_id_start(str_at(f, i + 1));
            out[0] = before && !after ? 0x3C2 : 0x3C3;
            n = 1;
        }
        else
            n = magic ? unicode_upper(c, out) : unicode_lower(c, out);
        for (uint32_t k = 0; k < n; ++k)
            builder_code_point(&b, out[k]);
    }
    return builder_finish(&b);
}

NATIVE(string_value_of)
{
    UNUSED;
    if (is_string(self))
        return self;
    if (is_object(self) && class_of(object_of(self)) == CLASS_STRING)
        return ((wrapper_t *)object_of(self))->value;
    return js_throw_error(js, ERR_TYPE, "String.prototype.%s requires that 'this' be a String",
                          magic ? "valueOf" : "toString");
}

NATIVE(string_locale_compare)
{
    UNUSED;
    value_t s = this_string(js, self, "localeCompare");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    value_t t = js_to_string(js, arg(argc, argv, 0));
    js_unroot(js, 1);
    if (t == V_EXCEPTION)
        return t;
    /* Letters first by their lower case, then upper before lower: close to the root locale */
    string_t *a = flat(js, s), *b = flat(js, t);
    if (!a || !b)
        return V_EXCEPTION;
    uint32_t n = a->length < b->length ? a->length : b->length;
    int tie = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        uint32_t x = str_at(a, i), y = str_at(b, i);
        if (x == y)
            continue;
        uint32_t lx[3], ly[3];
        unicode_lower(x, lx);
        unicode_lower(y, ly);
        if (lx[0] != ly[0])
            return v_int(lx[0] < ly[0] ? -1 : 1);
        if (!tie)
            tie = x < y ? 1 : -1;
    }
    if (a->length != b->length)
        return v_int(a->length < b->length ? -1 : 1);
    return v_int(tie);
}

NATIVE(string_normalize)
{
    UNUSED;
    value_t s = this_string(js, self, "normalize");
    if (s == V_EXCEPTION)
        return s;
    value_t form = arg(argc, argv, 0);
    if (!is_undefined(form))
    {
        js_root(js, &s);
        form = js_to_string(js, form);
        js_unroot(js, 1);
        if (form == V_EXCEPTION)
            return form;
        if (!str_is_ascii_word(js, form, "NFC") && !str_is_ascii_word(js, form, "NFD") &&
            !str_is_ascii_word(js, form, "NFKC") && !str_is_ascii_word(js, form, "NFKD"))
            return js_throw_error(js, ERR_RANGE,
                                  "The normalization form should be one of NFC, NFD, NFKC, NFKD.");
    }
    /* Without the tables of decompositions the text stays as it is */
    return s;
}

/* isWellFormed 0, toWellFormed 1 */
NATIVE(string_well_formed)
{
    UNUSED;
    value_t s = this_string(js, self, magic ? "toWellFormed" : "isWellFormed");
    if (s == V_EXCEPTION)
        return s;
    string_t *f = flat(js, s);
    if (!f)
        return V_EXCEPTION;
    builder_t b;
    if (magic)
        builder_init(js, &b);
    for (uint32_t i = 0; i < f->length; ++i)
    {
        uint16_t c = str_at(f, i);
        bool lone = false;
        if (c >= 0xD800 && c <= 0xDBFF)
        {
            if (i + 1 < f->length && str_at(f, i + 1) >= 0xDC00 && str_at(f, i + 1) <= 0xDFFF)
            {
                if (magic)
                {
                    builder_unit(&b, c);
                    builder_unit(&b, str_at(f, i + 1));
                }
                ++i;
                continue;
            }
            lone = true;
        }
        else if (c >= 0xDC00 && c <= 0xDFFF)
            lone = true;
        if (lone && !magic)
            return V_FALSE;
        if (magic)
            builder_unit(&b, lone ? 0xFFFD : c);
    }
    return magic ? builder_finish(&b) : V_TRUE;
}

/* GetSubstitution: $$, $&, $`, $', $n, $nn and $<name> */
value_t get_substitution(js_t *js, value_t matched, value_t str, uint32_t position,
                         value_t captures, value_t groups, value_t replacement)
{
    string_t *r = str_flat(js, replacement), *s = str_flat(js, str);
    if (!r || !s)
        return js_throw_memory(js);
    uint32_t match_length = str_length(matched);
    uint32_t m = is_object(captures) ? object_of(captures)->length : 0;
    builder_t b;
    builder_init(js, &b);
    for (uint32_t i = 0; i < r->length; ++i)
    {
        uint16_t c = str_at(r, i);
        if (c != '$' || i + 1 >= r->length)
        {
            builder_unit(&b, c);
            continue;
        }
        uint16_t d = str_at(r, i + 1);
        if (d == '$')
        {
            builder_unit(&b, '$');
            ++i;
        }
        else if (d == '&')
        {
            builder_string(&b, matched);
            ++i;
        }
        else if (d == '`')
        {
            builder_units(&b, s, 0, position);
            ++i;
        }
        else if (d == '\'')
        {
            uint32_t tail = position + match_length;
            if (tail < s->length)
                builder_units(&b, s, tail, s->length);
            ++i;
        }
        else if (d >= '0' && d <= '9')
        {
            uint32_t n = d - '0', used = 1;
            if (i + 2 < r->length && str_at(r, i + 2) >= '0' && str_at(r, i + 2) <= '9')
            {
                uint32_t nn = n * 10 + (str_at(r, i + 2) - '0');
                if (nn >= 1 && nn <= m)
                    n = nn, used = 2;
            }
            if (n >= 1 && n <= m)
            {
                value_t cap = object_of(captures)->elements[n - 1];
                if (!is_undefined(cap))
                    builder_string(&b, cap);
                i += used;
            }
            else
                builder_unit(&b, '$');
        }
        else if (d == '<' && !is_undefined(groups))
        {
            uint32_t close = i + 2;
            while (close < r->length && str_at(r, close) != '>')
                ++close;
            if (close >= r->length)
            {
                builder_unit(&b, '$');
                continue;
            }
            value_t name = str_slice(js, replacement, i + 2, close);
            key_t key = name == V_EXCEPTION ? name : key_of(js, name);
            value_t v = key == V_EXCEPTION ? key : js_get(js, groups, key);
            if (v != V_EXCEPTION && !is_undefined(v))
                v = js_to_string(js, v);
            if (v == V_EXCEPTION)
            {
                builder_free(&b);
                return v;
            }
            if (!is_undefined(v))
                builder_string(&b, v);
            r = str_flat(js, replacement);
            s = str_flat(js, str);
            if (!r || !s)
            {
                builder_free(&b);
                return js_throw_memory(js);
            }
            i = close;
        }
        else
            builder_unit(&b, '$');
    }
    return builder_finish(&b);
}

/* match 0, matchAll 1, search 2, replace 3, replaceAll 4, split 5: a method of the pattern
   by its symbol, or the plain way for strings */
NATIVE(string_by_symbol)
{
    UNUSED;
    static const int symbols[] = {SYM_MATCH,   SYM_MATCH_ALL, SYM_SEARCH,
                                  SYM_REPLACE, SYM_REPLACE,   SYM_SPLIT};
    static const char *const names[] = {"match",   "matchAll",   "search",
                                        "replace", "replaceAll", "split"};
    if (is_nullish(self))
        return js_throw_error(js, ERR_TYPE, "String.prototype.%s called on null or undefined",
                              names[magic]);
    value_t pattern = arg(argc, argv, 0);
    value_t extra = arg(argc, argv, 1);
    if (!is_nullish(pattern))
    {
        if (magic == 1 || magic == 4)
        {
            bool re;
            if (!is_regexp(js, pattern, &re))
                return V_EXCEPTION;
            if (re)
            {
                value_t flags = js_get(js, pattern, js->names[A_flags]);
                if (flags == V_EXCEPTION)
                    return flags;
                if (is_nullish(flags))
                    return js_throw_error(js, ERR_TYPE, "flags of the regular expression is %v",
                                          flags);
                flags = js_to_string(js, flags);
                if (flags == V_EXCEPTION)
                    return flags;
                string_t *f = flat(js, flags);
                bool global = false;
                for (uint32_t i = 0; f && i < f->length; ++i)
                    if (str_at(f, i) == 'g')
                        global = true;
                if (!global)
                    return js_throw_error(js, ERR_TYPE, "%s must be called with a global RegExp",
                                          names[magic]);
            }
        }
        if (is_object(pattern) || magic == 1)
        {
            value_t method = js_get_method(js, pattern, js->symbols[symbols[magic]]);
            if (method == V_EXCEPTION)
                return method;
            if (!is_undefined(method))
            {
                value_t args[2] = {self, extra};
                return js_call(js, method, pattern, magic == 3 || magic == 4 || magic == 5 ? 2 : 1,
                               args);
            }
        }
    }
    value_t s = js_to_string(js, self);
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    value_t result = V_EXCEPTION;
    if (magic <= 2)
    {
        /* A new RegExp of the pattern does the work */
        value_t rx;
        if (magic == 1)
        {
            value_t args[2] = {pattern, str_ascii(js, "g")};
            rx = js_construct(js, v_object(js->ctors[CTOR_REGEXP]), 2, args,
                              v_object(js->ctors[CTOR_REGEXP]));
        }
        else
        {
            value_t args[1] = {pattern};
            rx = js_construct(js, v_object(js->ctors[CTOR_REGEXP]), 1, args,
                              v_object(js->ctors[CTOR_REGEXP]));
        }
        if (rx != V_EXCEPTION)
            result = js_invoke(js, rx, js->symbols[symbols[magic]], 1, &s);
        js_unroot(js, 1);
        return result;
    }
    if (magic == 5)
    {
        /* split by a string */
        uint32_t limit = 0xFFFFFFFFu;
        if (!is_undefined(extra) && js_to_uint32(js, extra, &limit) < 0)
            goto done;
        value_t sep = js_to_string(js, pattern);
        if (sep == V_EXCEPTION)
            goto done;
        js_root(js, &sep);
        value_t a = array_new(js, 0);
        js_root(js, &a);
        if (a == V_EXCEPTION || !limit)
        {
            js_unroot(js, 2);
            result = a;
            goto done;
        }
        if (is_undefined(pattern))
        {
            if (!array_push(js, a, s))
                a = js_throw_memory(js);
            js_unroot(js, 2);
            result = a;
            goto done;
        }
        string_t *h = flat(js, s), *n = flat(js, sep);
        if (!h || !n)
        {
            js_unroot(js, 2);
            goto done;
        }
        if (!n->length)
        {
            for (uint32_t i = 0; i < h->length && object_of(a)->length < limit; ++i)
            {
                uint16_t u = str_at(h, i);
                value_t c = str_wide(js, &u, 1);
                if (c == V_EXCEPTION || !array_push(js, a, c))
                {
                    a = V_EXCEPTION;
                    break;
                }
                h = str_flat(js, s);
            }
            js_unroot(js, 2);
            result = a;
            goto done;
        }
        uint32_t p = 0;
        for (;;)
        {
            h = str_flat(js, s);
            n = str_flat(js, sep);
            int64_t q = h && n ? find(h, n, p) : -1;
            uint32_t end = q < 0 ? h->length : (uint32_t)q;
            value_t part = str_slice(js, s, p, end);
            if (part == V_EXCEPTION || !array_push(js, a, part))
            {
                a = V_EXCEPTION;
                break;
            }
            if (q < 0 || object_of(a)->length >= limit)
                break;
            p = (uint32_t)q + n->length;
        }
        js_unroot(js, 2);
        result = a;
        goto done;
    }
    /* replace and replaceAll by a string */
    {
        value_t search = js_to_string(js, pattern);
        if (search == V_EXCEPTION)
            goto done;
        js_root(js, &search);
        value_t replace = extra;
        bool functional = js_is_callable(replace);
        if (!functional)
            replace = js_to_string(js, replace);
        js_root(js, &replace);
        if (replace == V_EXCEPTION)
        {
            js_unroot(js, 2);
            goto done;
        }
        builder_t b;
        builder_init(js, &b);
        uint32_t last = 0;
        int64_t p = 0;
        bool failed = false;
        uint32_t search_length = str_length(search);
        for (;;)
        {
            string_t *h = flat(js, s), *n = flat(js, search);
            if (!h || !n)
            {
                failed = true;
                break;
            }
            int64_t q = find(h, n, p);
            if (q < 0)
                break;
            value_t piece;
            if (functional)
            {
                value_t args[3] = {search, v_number(num_from_int64(q)), s};
                piece = js_call(js, replace, V_UNDEFINED, 3, args);
                if (piece != V_EXCEPTION)
                    piece = js_to_string(js, piece);
            }
            else
                piece =
                    get_substitution(js, search, s, (uint32_t)q, V_UNDEFINED, V_UNDEFINED, replace);
            if (piece == V_EXCEPTION)
            {
                failed = true;
                break;
            }
            h = flat(js, s);
            if (!h)
            {
                failed = true;
                break;
            }
            builder_units(&b, h, last, (uint32_t)q);
            builder_string(&b, piece);
            last = (uint32_t)q + search_length;
            if (magic == 3)
                break;
            p = q + (search_length ? search_length : 1);
            if (p > h->length)
                break;
        }
        if (failed)
        {
            builder_free(&b);
            js_unroot(js, 2);
            goto done;
        }
        string_t *h = flat(js, s);
        if (h && last < h->length)
            builder_units(&b, h, last, h->length);
        result = builder_finish(&b);
        js_unroot(js, 2);
    }
done:
    js_unroot(js, 1);
    return result;
}

/* HTML methods of Annex B: magic indexes the table */
static const struct
{
    const char *tag, *attribute;
} html[] = {{"a", "name"},     {"big", 0},       {"blink", 0}, {"b", 0},      {"tt", 0},
            {"font", "color"}, {"font", "size"}, {"i", 0},     {"a", "href"}, {"small", 0},
            {"strike", 0},     {"sub", 0},       {"sup", 0}};

NATIVE(string_html)
{
    UNUSED;
    value_t s = this_string(js, self, "anchor");
    if (s == V_EXCEPTION)
        return s;
    js_root(js, &s);
    builder_t b;
    builder_init(js, &b);
    builder_unit(&b, '<');
    builder_ascii(&b, html[magic].tag);
    if (html[magic].attribute)
    {
        value_t v = js_to_string(js, arg(argc, argv, 0));
        string_t *f = v == V_EXCEPTION ? 0 : str_flat(js, v);
        if (!f)
        {
            builder_free(&b);
            js_unroot(js, 1);
            return V_EXCEPTION;
        }
        builder_unit(&b, ' ');
        builder_ascii(&b, html[magic].attribute);
        builder_ascii(&b, "=\"");
        for (uint32_t i = 0; i < f->length; ++i)
        {
            if (str_at(f, i) == '"')
                builder_ascii(&b, "&quot;");
            else
                builder_unit(&b, str_at(f, i));
        }
        builder_unit(&b, '"');
    }
    builder_unit(&b, '>');
    builder_string(&b, s);
    builder_ascii(&b, "</");
    builder_ascii(&b, html[magic].tag);
    builder_unit(&b, '>');
    js_unroot(js, 1);
    return builder_finish(&b);
}

/* The iterator of code points */
NATIVE(string_iterator)
{
    UNUSED;
    value_t s = this_string(js, self, "[Symbol.iterator]");
    if (s == V_EXCEPTION)
        return s;
    return builtin_iterator_new(js, PROTO_STRING_ITERATOR, s, ITER_VALUES);
}

NATIVE(string_iterator_next)
{
    UNUSED;
    if (!is_object(self) || class_of(object_of(self)) != CLASS_ITERATOR)
        return js_throw_error(js, ERR_TYPE, "next method called on incompatible %v", self);
    builtin_iterator_t *it = (builtin_iterator_t *)object_of(self);
    if (!is_string(it->target))
        return iter_result(js, V_UNDEFINED, true);
    string_t *f = flat(js, it->target);
    if (!f)
        return V_EXCEPTION;
    if (it->index >= f->length)
    {
        it->target = V_UNDEFINED;
        return iter_result(js, V_UNDEFINED, true);
    }
    uint16_t units[2];
    uint32_t n = 1;
    units[0] = str_at(f, it->index);
    if (units[0] >= 0xD800 && units[0] <= 0xDBFF && it->index + 1 < f->length &&
        str_at(f, it->index + 1) >= 0xDC00 && str_at(f, it->index + 1) <= 0xDFFF)
        units[n++] = str_at(f, it->index + 1);
    it->index += n;
    value_t c = str_wide(js, units, n);
    if (c == V_EXCEPTION)
        return c;
    return iter_result(js, c, false);
}

void init_string(js_t *js)
{
    object_t *proto = js->protos[PROTO_STRING];
    object_t *ctor = make_constructor(js, "String", string_constructor, 1, proto, 0);
    js_method(js, ctor, "fromCharCode", string_from_char_code, 1, 0);
    js_method(js, ctor, "fromCodePoint", string_from_code_point, 1, 0);
    js_method(js, ctor, "raw", string_raw, 1, 0);
    js_method(js, proto, "at", string_char_at, 1, 0);
    js_method(js, proto, "charAt", string_char_at, 1, 1);
    js_method(js, proto, "charCodeAt", string_char_at, 1, 2);
    js_method(js, proto, "codePointAt", string_char_at, 1, 3);
    js_method(js, proto, "concat", string_concat, 1, 0);
    js_method(js, proto, "endsWith", string_search_text, 1, 2);
    js_method(js, proto, "includes", string_search_text, 1, 0);
    js_method(js, proto, "indexOf", string_search_text, 1, 3);
    js_method(js, proto, "isWellFormed", string_well_formed, 0, 0);
    js_method(js, proto, "lastIndexOf", string_search_text, 1, 4);
    js_method(js, proto, "localeCompare", string_locale_compare, 1, 0);
    js_method(js, proto, "match", string_by_symbol, 1, 0);
    js_method(js, proto, "matchAll", string_by_symbol, 1, 1);
    js_method(js, proto, "normalize", string_normalize, 0, 0);
    js_method(js, proto, "padEnd", string_pad, 1, 1);
    js_method(js, proto, "padStart", string_pad, 1, 0);
    js_method(js, proto, "repeat", string_repeat, 1, 0);
    js_method(js, proto, "replace", string_by_symbol, 2, 3);
    js_method(js, proto, "replaceAll", string_by_symbol, 2, 4);
    js_method(js, proto, "search", string_by_symbol, 1, 2);
    js_method(js, proto, "slice", string_slice, 2, 0);
    js_method(js, proto, "split", string_by_symbol, 2, 5);
    js_method(js, proto, "startsWith", string_search_text, 1, 1);
    js_method(js, proto, "substr", string_slice, 2, 2);
    js_method(js, proto, "substring", string_slice, 2, 1);
    js_method(js, proto, "toLocaleLowerCase", string_case, 0, 0);
    js_method(js, proto, "toLocaleUpperCase", string_case, 0, 1);
    js_method(js, proto, "toLowerCase", string_case, 0, 0);
    js_method(js, proto, "toString", string_value_of, 0, 0);
    js_method(js, proto, "toUpperCase", string_case, 0, 1);
    js_method(js, proto, "toWellFormed", string_well_formed, 0, 1);
    js_method(js, proto, "trim", string_trim, 0, 0);
    js_method(js, proto, "trimEnd", string_trim, 0, 2);
    js_method(js, proto, "trimStart", string_trim, 0, 1);
    js_define(js, proto, atom_new(js, "trimLeft"),
              js_get(js, v_object(proto), atom_new(js, "trimStart")), PROP_HIDDEN);
    js_define(js, proto, atom_new(js, "trimRight"),
              js_get(js, v_object(proto), atom_new(js, "trimEnd")), PROP_HIDDEN);
    js_method(js, proto, "valueOf", string_value_of, 0, 1);
    js_method(js, proto, "@@iterator", string_iterator, 0, 0);
    static const char *const html_names[] = {"anchor",    "big",      "blink",   "bold", "fixed",
                                             "fontcolor", "fontsize", "italics", "link", "small",
                                             "strike",    "sub",      "sup"};
    for (int i = 0; i < 13; ++i)
        js_method(js, proto, html_names[i], string_html, html[i].attribute ? 1 : 0, i);
    object_t *si = js->protos[PROTO_STRING_ITERATOR];
    js_method(js, si, "next", string_iterator_next, 0, 0);
    js_define_tag(js, si, "String Iterator");
}
