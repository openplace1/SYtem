#include "js/engine.h"
#include "lib/heap.h"

/* Strings are UTF-16 code units, kept in bytes while all of them are below 256. A + b of long
   strings makes a rope, which is made flat the first time its units are needed. */

#define ROPE_MINIMUM 32u /* shorter results are copied */
/* Deeper ropes are made flat: a string built one unit at a time (s += c) is copied only once
   per ROPE_DEPTH additions */
#define ROPE_DEPTH 4096u
#define ROPE_STACK 48u /* parts that wait on the C stack; deeper ropes take a block */

static string_t *string_alloc(js_t *js, uint32_t length, bool wide)
{
    uint32_t bytes = length << (wide ? 1 : 0);
    if (length > 0x3FFFFFFFu)
        return 0;
    string_t *s = gc_alloc(js, CELL_STRING, (uint32_t)offsetof(string_t, u) + (bytes ? bytes : 1));
    if (!s)
        return 0;
    s->length = length;
    if (wide)
        s->cell.bits |= STRING_WIDE;
    return s;
}

uint16_t str_at(string_t *s, uint32_t i)
{
    return (s->cell.bits & STRING_WIDE) ? s->u.wide[i] : s->u.narrow[i];
}

uint32_t str_length(value_t s)
{
    cell_t *c = pointer_of(s);
    return c->type == CELL_ROPE ? ((rope_t *)c)->length : ((string_t *)c)->length;
}

value_t str_latin1(js_t *js, const uint8_t *units, uint32_t length)
{
    string_t *s = string_alloc(js, length, false);
    if (!s)
        return js_throw_memory(js);
    memcpy(s->u.narrow, units, length);
    return v_string(s);
}

value_t str_wide(js_t *js, const uint16_t *units, uint32_t length)
{
    bool wide = false;
    for (uint32_t i = 0; i < length && !wide; ++i)
        wide = units[i] > 0xFF;
    string_t *s = string_alloc(js, length, wide);
    if (!s)
        return js_throw_memory(js);
    if (wide)
        memcpy(s->u.wide, units, length * 2u);
    else
        for (uint32_t i = 0; i < length; ++i)
            s->u.narrow[i] = (uint8_t)units[i];
    return v_string(s);
}

value_t str_ascii(js_t *js, const char *text)
{
    uint32_t n = 0;
    while (text[n])
        ++n;
    return str_latin1(js, (const uint8_t *)text, n);
}

/* UTF-8 */

uint32_t utf8_decode(const uint8_t *text, uint32_t length, uint32_t *at)
{
    uint32_t i = *at;
    uint8_t c = text[i++];
    uint32_t code = 0xFFFD, need = 0, least = 0;
    if (c < 0x80)
        code = c;
    else if (c >= 0xC2 && c < 0xE0)
        code = c & 0x1F, need = 1, least = 0x80;
    else if (c >= 0xE0 && c < 0xF0)
        code = c & 0x0F, need = 2, least = 0x800;
    else if (c >= 0xF0 && c < 0xF5)
        code = c & 0x07, need = 3, least = 0x10000;
    for (uint32_t k = 0; k < need; ++k)
    {
        if (i >= length || (text[i] & 0xC0) != 0x80)
        {
            *at = i;
            return 0xFFFD;
        }
        code = (code << 6) | (text[i++] & 0x3F);
    }
    if (need && (code < least || code > 0x10FFFF || (code >= 0xD800 && code < 0xE000)))
        code = 0xFFFD;
    *at = i;
    return code;
}

uint32_t utf8_encode(uint32_t c, char *out)
{
    if (c < 0x80)
    {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800)
    {
        out[0] = (char)(0xC0 | (c >> 6));
        out[1] = (char)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000)
    {
        out[0] = (char)(0xE0 | (c >> 12));
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (c >> 18));
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

value_t str_new(js_t *js, const char *utf8, uint32_t length)
{
    const uint8_t *text = (const uint8_t *)utf8;
    uint32_t units = 0;
    bool wide = false, plain = true;
    for (uint32_t i = 0; i < length;)
    {
        if (text[i] < 0x80)
        {
            ++i;
            ++units;
            continue;
        }
        plain = false;
        uint32_t c = utf8_decode(text, length, &i);
        units += c >= 0x10000 ? 2 : 1;
        wide = wide || c > 0xFF;
    }
    if (plain)
        return str_latin1(js, text, length);
    string_t *s = string_alloc(js, units, wide);
    if (!s)
        return js_throw_memory(js);
    uint32_t n = 0;
    for (uint32_t i = 0; i < length;)
    {
        uint32_t c = utf8_decode(text, length, &i);
        if (c >= 0x10000)
        {
            c -= 0x10000;
            s->u.wide[n++] = (uint16_t)(0xD800 + (c >> 10));
            s->u.wide[n++] = (uint16_t)(0xDC00 + (c & 0x3FF));
        }
        else if (wide)
            s->u.wide[n++] = (uint16_t)c;
        else
            s->u.narrow[n++] = (uint8_t)c;
    }
    return v_string(s);
}

/* Ropes */

static void copy_units(string_t *to, uint32_t at, string_t *from, uint32_t start, uint32_t end)
{
    bool tw = (to->cell.bits & STRING_WIDE) != 0, fw = (from->cell.bits & STRING_WIDE) != 0;
    uint32_t n = end - start;
    if (!tw && !fw)
        memcpy(to->u.narrow + at, from->u.narrow + start, n);
    else if (tw && fw)
        memcpy(to->u.wide + at, from->u.wide + start, n * 2u);
    else if (tw)
        for (uint32_t i = 0; i < n; ++i)
            to->u.wide[at + i] = from->u.narrow[start + i];
    else
        for (uint32_t i = 0; i < n; ++i)
            to->u.narrow[at + i] = (uint8_t)from->u.wide[start + i];
}

static bool is_wide_value(value_t v)
{
    cell_t *c = pointer_of(v);
    if (c->type == CELL_STRING)
        return (c->bits & STRING_WIDE) != 0;
    return (c->bits & STRING_WIDE) != 0; /* ropes keep the flag of their parts */
}

/* Writes the units of a rope into s from at, without recursion: the right parts wait */
static bool rope_write(string_t *s, value_t v, uint32_t depth)
{
    value_t near[ROPE_STACK * 2 + 8], *pending = near;
    if (depth > ROPE_STACK && !(pending = heap_alloc((depth * 2u + 8u) * sizeof(value_t))))
        return false;
    uint32_t count = 0, at = 0;
    pending[count++] = v;
    while (count)
    {
        value_t x = pending[--count];
        cell_t *c = pointer_of(x);
        if (c->type == CELL_ROPE)
        {
            rope_t *r = (rope_t *)c;
            if (r->right == V_NONE) /* made flat before */
                x = r->left;
            else
            {
                pending[count++] = r->right;
                pending[count++] = r->left;
                continue;
            }
        }
        string_t *part = string_of(x);
        copy_units(s, at, part, 0, part->length);
        at += part->length;
    }
    if (pending != near)
        heap_free(pending);
    return true;
}

string_t *str_flat(js_t *js, value_t v)
{
    cell_t *c = pointer_of(v);
    if (c->type == CELL_STRING)
        return (string_t *)c;
    rope_t *r = (rope_t *)c;
    if (r->right == V_NONE)
        return string_of(r->left);
    string_t *s = string_alloc(js, r->length, (c->bits & STRING_WIDE) != 0);
    if (!s || !rope_write(s, v, r->depth))
        return 0;
    r->left = v_string(s);
    r->right = V_NONE;
    r->depth = 0;
    return s;
}

static uint32_t depth_of(value_t v)
{
    cell_t *c = pointer_of(v);
    return c->type == CELL_ROPE ? ((rope_t *)c)->depth : 0;
}

value_t str_concat(js_t *js, value_t a, value_t b)
{
    uint32_t la = str_length(a), lb = str_length(b);
    if (!la)
        return b;
    if (!lb)
        return a;
    if ((uint64_t)la + lb > 0x3FFFFFFFu)
        return js_throw_error(js, ERR_RANGE, "Invalid string length");
    bool wide = is_wide_value(a) || is_wide_value(b);
    uint32_t depth = (depth_of(a) > depth_of(b) ? depth_of(a) : depth_of(b)) + 1;
    if (la + lb < ROPE_MINIMUM || depth > ROPE_DEPTH)
    {
        /* Allocations never collect, so the parts stay where they are */
        string_t *fa = str_flat(js, a), *fb = str_flat(js, b);
        string_t *s = fa && fb ? string_alloc(js, la + lb, wide) : 0;
        if (!s)
            return js_throw_memory(js);
        copy_units(s, 0, fa, 0, la);
        copy_units(s, la, fb, 0, lb);
        return v_string(s);
    }
    rope_t *r = gc_alloc(js, CELL_ROPE, sizeof(rope_t));
    if (!r)
        return js_throw_memory(js);
    r->length = la + lb;
    r->depth = depth;
    r->left = a;
    r->right = b;
    if (wide)
        r->cell.bits |= STRING_WIDE;
    return MAKE(TAG_STRING, (uintptr_t)r);
}

value_t str_unit(js_t *js, uint16_t unit)
{
    if (unit < 256u && js->units[unit] != V_UNDEFINED)
        return js->units[unit];
    value_t v = str_wide(js, &unit, 1);
    if (unit < 256u && v != V_EXCEPTION)
        js->units[unit] = v;
    return v;
}

value_t str_slice(js_t *js, value_t v, uint32_t start, uint32_t end)
{
    string_t *s = str_flat(js, v);
    if (!s)
        return js_throw_memory(js);
    if (start == 0 && end == s->length)
        return v_string(s);
    if (end <= start)
        return js->names[A_empty];
    if (end - start == 1)
        return str_unit(js, str_at(s, start));
    bool wide = false;
    if (s->cell.bits & STRING_WIDE)
        for (uint32_t i = start; i < end && !wide; ++i)
            wide = s->u.wide[i] > 0xFF;
    string_t *r = string_alloc(js, end - start, wide);
    if (!r)
        return js_throw_memory(js);
    copy_units(r, 0, s, start, end);
    return v_string(r);
}

/* Comparison */

uint32_t str_hash(string_t *s)
{
    if (s->hash)
        return s->hash;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        uint16_t u = str_at(s, i);
        h = (h ^ (u & 0xFF)) * 16777619u;
        h = (h ^ (u >> 8)) * 16777619u;
    }
    s->hash = h ? h : 1;
    return s->hash;
}

static bool flat_equal(string_t *a, string_t *b)
{
    if (a == b)
        return true;
    if (a->length != b->length)
        return false;
    if (a->hash && b->hash && a->hash != b->hash)
        return false;
    bool aw = (a->cell.bits & STRING_WIDE) != 0, bw = (b->cell.bits & STRING_WIDE) != 0;
    if (!aw && !bw)
    {
        for (uint32_t i = 0; i < a->length; ++i)
            if (a->u.narrow[i] != b->u.narrow[i])
                return false;
        return true;
    }
    for (uint32_t i = 0; i < a->length; ++i)
        if (str_at(a, i) != str_at(b, i))
            return false;
    return true;
}

bool str_equal(js_t *js, value_t a, value_t b)
{
    if (a == b)
        return true;
    if (str_length(a) != str_length(b))
        return false;
    string_t *fa = str_flat(js, a), *fb = str_flat(js, b);
    if (!fa || !fb)
        return false;
    /* Two atoms are equal only when they are the same */
    if ((fa->cell.bits & STRING_ATOM) && (fb->cell.bits & STRING_ATOM))
        return fa == fb;
    return flat_equal(fa, fb);
}

int str_compare(js_t *js, value_t a, value_t b)
{
    string_t *fa = str_flat(js, a), *fb = str_flat(js, b);
    if (!fa || !fb)
        return 0;
    uint32_t n = fa->length < fb->length ? fa->length : fb->length;
    for (uint32_t i = 0; i < n; ++i)
    {
        uint16_t x = str_at(fa, i), y = str_at(fb, i);
        if (x != y)
            return x < y ? -1 : 1;
    }
    return fa->length < fb->length ? -1 : fa->length > fb->length ? 1 : 0;
}

bool str_is_ascii_word(js_t *js, value_t v, const char *word)
{
    string_t *s = str_flat(js, v);
    if (!s)
        return false;
    uint32_t i = 0;
    for (; word[i]; ++i)
        if (i >= s->length || str_at(s, i) != (uint8_t)word[i])
            return false;
    return i == s->length;
}

/* Text out */

char *str_utf8(js_t *js, value_t v, uint32_t *length)
{
    string_t *s = str_flat(js, v);
    if (!s)
        return 0;
    uint32_t bytes = 0;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        uint32_t u = str_at(s, i);
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < s->length && str_at(s, i + 1) >= 0xDC00 &&
            str_at(s, i + 1) < 0xE000)
        {
            bytes += 4;
            ++i;
        }
        else
            bytes += u < 0x80 ? 1 : u < 0x800 ? 2 : 3;
    }
    char *out = heap_alloc(bytes + 1);
    if (!out)
        return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        uint32_t u = str_at(s, i);
        if (u >= 0xD800 && u < 0xDC00 && i + 1 < s->length && str_at(s, i + 1) >= 0xDC00 &&
            str_at(s, i + 1) < 0xE000)
        {
            u = 0x10000 + ((u - 0xD800) << 10) + (str_at(s, i + 1) - 0xDC00);
            ++i;
        }
        else if (u >= 0xD800 && u < 0xE000)
            u = 0xFFFD; /* a lone surrogate */
        n += utf8_encode(u, out + n);
    }
    out[n] = '\0';
    if (length)
        *length = n;
    return out;
}

uint32_t str_to_ascii(js_t *js, value_t v, char *out, uint32_t capacity)
{
    string_t *s = str_flat(js, v);
    uint32_t n = 0;
    if (s)
        for (; n < s->length && n + 1 < capacity; ++n)
        {
            uint16_t u = str_at(s, n);
            out[n] = u >= 0x20 && u < 0x7F ? (char)u : '?';
        }
    if (capacity)
        out[n] = '\0';
    return n;
}

/* Builders */

void builder_init(js_t *js, builder_t *b)
{
    b->js = js;
    b->units = 0;
    b->length = b->capacity = 0;
    b->wide = false;
    b->failed = false;
}

static bool builder_room(builder_t *b, uint32_t more)
{
    if (b->failed)
        return false;
    if (b->length + more <= b->capacity)
        return true;
    uint32_t capacity = b->capacity ? b->capacity : 32;
    while (capacity < b->length + more)
    {
        if (capacity > 0x20000000u)
        {
            b->failed = true;
            return false;
        }
        capacity *= 2;
    }
    uint16_t *larger = gc_block_resize(b->js, b->units, b->capacity * 2u, capacity * 2u);
    if (!larger)
    {
        b->failed = true;
        return false;
    }
    b->units = larger;
    b->capacity = capacity;
    return true;
}

void builder_unit(builder_t *b, uint16_t unit)
{
    if (!builder_room(b, 1))
        return;
    b->units[b->length++] = unit;
    b->wide = b->wide || unit > 0xFF;
}

void builder_code_point(builder_t *b, uint32_t c)
{
    if (c >= 0x10000)
    {
        c -= 0x10000;
        builder_unit(b, (uint16_t)(0xD800 + (c >> 10)));
        builder_unit(b, (uint16_t)(0xDC00 + (c & 0x3FF)));
    }
    else
        builder_unit(b, (uint16_t)c);
}

void builder_ascii(builder_t *b, const char *text)
{
    while (*text)
        builder_unit(b, (uint8_t)*text++);
}

void builder_units(builder_t *b, string_t *s, uint32_t start, uint32_t end)
{
    if (end <= start || !builder_room(b, end - start))
        return;
    if (s->cell.bits & STRING_WIDE)
        for (uint32_t i = start; i < end; ++i)
        {
            uint16_t u = s->u.wide[i];
            b->units[b->length++] = u;
            b->wide = b->wide || u > 0xFF;
        }
    else
        for (uint32_t i = start; i < end; ++i)
            b->units[b->length++] = s->u.narrow[i];
}

void builder_string(builder_t *b, value_t v)
{
    string_t *s = str_flat(b->js, v);
    if (!s)
    {
        b->failed = true;
        return;
    }
    builder_units(b, s, 0, s->length);
}

void builder_free(builder_t *b)
{
    gc_block_free(b->js, b->units, b->capacity * 2u);
    b->units = 0;
    b->capacity = b->length = 0;
}

value_t builder_finish(builder_t *b)
{
    if (b->failed)
    {
        builder_free(b);
        return js_throw_error(b->js, ERR_RANGE, "Invalid string length");
    }
    value_t r = str_wide(b->js, b->units, b->length);
    builder_free(b);
    return r;
}

/* Numbers and strings */

value_t str_from_int(js_t *js, int32_t i)
{
    char text[16];
    uint32_t n = 0, u = i < 0 ? 0u - (uint32_t)i : (uint32_t)i;
    char reversed[12];
    uint32_t r = 0;
    do
    {
        reversed[r++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    if (i < 0)
        text[n++] = '-';
    while (r)
        text[n++] = reversed[--r];
    return str_latin1(js, (const uint8_t *)text, n);
}

value_t str_from_number(js_t *js, value_t v)
{
    if (is_int(v))
        return str_from_int(js, int_of(v));
    char text[NUM_TEXT];
    uint32_t n = num_format(v, text);
    return str_latin1(js, (const uint8_t *)text, n);
}

static bool same_ascii(const char *a, const char *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool white_space(uint16_t u)
{
    return u == 9 || u == 10 || u == 11 || u == 12 || u == 13 || u == 32 || u == 0xA0 ||
           u == 0x1680 || (u >= 0x2000 && u <= 0x200A) || u == 0x2028 || u == 0x2029 ||
           u == 0x202F || u == 0x205F || u == 0x3000 || u == 0xFEFF;
}

bool js_white_space(uint16_t u)
{
    return white_space(u);
}

num_t str_to_number(js_t *js, value_t v)
{
    string_t *s = str_flat(js, v);
    if (!s)
        return NUM_NAN;
    uint32_t start = 0, end = s->length;
    while (start < end && white_space(str_at(s, start)))
        ++start;
    while (end > start && white_space(str_at(s, end - 1)))
        --end;
    if (start == end)
        return 0;
    uint32_t n = end - start;
    if (n > 4000)
        n = 4000; /* longer numbers are malformed or infinite anyway */
    char text[4001];
    for (uint32_t i = 0; i < n; ++i)
    {
        uint16_t u = str_at(s, start + i);
        text[i] = u < 0x80 ? (char)u : '\x7f';
    }
    text[n] = '\0';
    if (end - start != n)
        return NUM_NAN;
    uint32_t used;
    if (n > 2 && text[0] == '0' && (text[1] | 0x20) != 'e' && (text[1] < '0' || text[1] > '9') &&
        text[1] != '.')
    {
        uint32_t radix = (text[1] | 0x20) == 'x'   ? 16
                         : (text[1] | 0x20) == 'o' ? 8
                         : (text[1] | 0x20) == 'b' ? 2
                                                   : 0;
        if (!radix)
            return NUM_NAN;
        num_t x = num_parse_radix(text + 2, n - 2, radix, &used);
        return used == n - 2 ? x : NUM_NAN;
    }
    uint32_t at = 0;
    bool negative = false;
    if (text[0] == '+' || text[0] == '-')
    {
        negative = text[0] == '-';
        at = 1;
    }
    num_t x;
    if (n - at == 8 && same_ascii(text + at, "Infinity", 8))
        x = NUM_INFINITY;
    else
    {
        x = num_parse(text + at, n - at, &used);
        if (!used || used != n - at)
            return NUM_NAN;
    }
    return negative ? num_negate(x) : x;
}

/* Array indices: canonical numbers from 0 to 2^32 - 2 */
bool str_index(js_t *js, value_t v, uint32_t *index)
{
    string_t *s = str_flat(js, v);
    if (!s || !s->length || s->length > 10)
        return false;
    if (s->cell.bits & STRING_NUMERIC)
    {
        if (!(s->cell.bits & STRING_INDEX))
            return false;
        *index = s->index;
        return true;
    }
    uint64_t value = 0;
    bool ok = true;
    for (uint32_t i = 0; i < s->length && ok; ++i)
    {
        uint16_t u = str_at(s, i);
        if (u < '0' || u > '9' || (i == 0 && u == '0' && s->length > 1))
            ok = false;
        else
            value = value * 10 + (u - '0');
    }
    ok = ok && value < 0xFFFFFFFFu;
    s->cell.bits |= STRING_NUMERIC;
    if (ok)
    {
        s->cell.bits |= STRING_INDEX;
        s->index = (uint32_t)value;
        *index = (uint32_t)value;
    }
    return ok;
}

/* Atoms */

static bool atoms_grow(js_t *js)
{
    uint32_t slots = js->atom_slots ? js->atom_slots * 2 : 1024;
    string_t **fresh = heap_alloc(slots * (uint32_t)sizeof(string_t *));
    if (!fresh)
        return false;
    memset(fresh, 0, slots * sizeof(string_t *));
    for (uint32_t i = 0; i < js->atom_slots; ++i)
    {
        string_t *s = js->atoms[i];
        if (!s)
            continue;
        uint32_t at = s->hash & (slots - 1);
        while (fresh[at])
            at = (at + 1) & (slots - 1);
        fresh[at] = s;
    }
    heap_free(js->atoms);
    js->atoms = fresh;
    js->atom_slots = slots;
    return true;
}

value_t atom_of(js_t *js, value_t v)
{
    string_t *s = str_flat(js, v);
    if (!s)
        return js_throw_memory(js);
    if (s->cell.bits & STRING_ATOM)
        return v_string(s);
    if ((js->atom_count + 1) * 2 > js->atom_slots && !atoms_grow(js))
        return js_throw_memory(js);
    uint32_t h = str_hash(s), mask = js->atom_slots - 1, at = h & mask;
    while (js->atoms[at])
    {
        string_t *other = js->atoms[at];
        if (other->hash == h && flat_equal(other, s))
            return v_string(other);
        at = (at + 1) & mask;
    }
    s->cell.bits |= STRING_ATOM;
    js->atoms[at] = s;
    ++js->atom_count;
    return v_string(s);
}

value_t atom_utf8(js_t *js, const char *utf8, uint32_t length)
{
    /* An ASCII name that is an atom already makes no string, as for each name the lexer
       meets. */
    uint32_t h = 2166136261u, i = 0;
    for (; i < length && (uint8_t)utf8[i] < 0x80; ++i)
        h = (h ^ (uint8_t)utf8[i]) * 16777619u * 16777619u;
    if (i == length && js->atom_slots)
    {
        if (!h)
            h = 1;
        uint32_t mask = js->atom_slots - 1;
        for (uint32_t at = h & mask; js->atoms[at]; at = (at + 1) & mask)
        {
            string_t *other = js->atoms[at];
            if (other->hash != h || other->length != length || (other->cell.bits & STRING_WIDE))
                continue;
            uint32_t k = 0;
            while (k < length && other->u.narrow[k] == (uint8_t)utf8[k])
                ++k;
            if (k == length)
                return v_string(other);
        }
    }
    value_t s = str_new(js, utf8, length);
    if (s == V_EXCEPTION)
        return s;
    return atom_of(js, s);
}

value_t atom_new(js_t *js, const char *ascii)
{
    uint32_t n = 0;
    while (ascii[n])
        ++n;
    return atom_utf8(js, ascii, n);
}

key_t key_of(js_t *js, value_t v)
{
    if (is_symbol(v))
        return v;
    if (is_int(v) && int_of(v) >= 0)
        return key_from_index((uint32_t)int_of(v));
    if (is_string(v))
    {
        uint32_t index;
        if (str_index(js, v, &index))
            return key_from_index(index);
        return atom_of(js, v);
    }
    /* Other numbers go through their text */
    value_t s = str_from_number(js, v);
    if (s == V_EXCEPTION)
        return s;
    return key_of(js, s);
}

value_t key_to_value(js_t *js, key_t k)
{
    if (key_is_index(k))
    {
        uint32_t i = key_index(k);
        if (i <= 0x7FFFFFFFu)
            return str_from_int(js, (int32_t)i);
        return str_from_number(js, num_from_uint(i));
    }
    return k;
}
