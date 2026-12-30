#include "js/engine.h"
#include "js/parse.h"
#include "js/regexp.h"
#include "lib/heap.h"

/* Regular expressions: the pattern becomes a tree, the tree a program, and a machine with a
   stack of choices to come back to runs the program over the units of a string. Lookbehind
   runs its part of the program backwards. */

/* Sets of code points: sorted ranges that do not touch, and strings (only with v) */

typedef struct set_string
{
    struct set_string *next;
    uint32_t length;
    uint32_t *points;
} set_string_t;

typedef struct
{
    uint32_t *ranges; /* first and last of each */
    uint32_t count, capacity;
    set_string_t *strings;
} set_t;

enum
{
    R_EMPTY,
    R_CHAR,
    R_ANY,
    R_SET,
    R_SEQ,
    R_ALT,
    R_GROUP,
    R_LOOK,
    R_REPEAT,
    R_BACKREF,
    R_BOL,
    R_EOL,
    R_WORD,
    R_NOT_WORD
};

typedef struct rnode
{
    int kind;
    struct rnode *child; /* the first, for SEQ and ALT; the body of others */
    struct rnode *next;
    uint32_t c;
    set_t *set;
    bool invert;
    uint32_t min, max;
    bool greedy;
    int group;                       /* GROUP: the capture, or -1; BACKREF: the group */
    int look;                        /* 0 =, 1 !, 2 <=, 3 <! */
    uint32_t first_group, group_end; /* captures inside a repeat: [first, end) */
    const uint16_t *name;            /* named BACKREF before the groups are known */
    uint32_t name_length;
} rnode_t;

typedef struct arena_block
{
    struct arena_block *next;
    uint32_t used, size;
} arena_block_t;

typedef struct
{
    js_t *js;
    const uint16_t *s;
    uint32_t length, at;
    uint32_t flags;
    bool unicode;    /* u or v */
    bool sets;       /* v */
    bool named;      /* the pattern has named groups */
    uint32_t groups; /* captures, counting the whole match */
    uint32_t group_counter;
    /* Names of groups by number, 0 for unnamed */
    const uint16_t **names;
    uint32_t *name_lengths;
    uint32_t names_capacity;
    arena_block_t *arena;
    const char *error;
    js_jump_t jump;
    uint32_t depth;
    /* The program */
    uint32_t *code;
    uint32_t size, capacity;
    uint32_t registers;
} rparser_t;

/* Allocations of the parser; all go at the end */
static void *ralloc(rparser_t *p, uint32_t size);

_Noreturn static void rfail(rparser_t *p, const char *message)
{
    p->error = message;
    js_longjmp(&p->jump, 1);
}

static void *ralloc(rparser_t *p, uint32_t size)
{
    size = (size + 7) & ~7u;
    arena_block_t *b = p->arena;
    if (!b || b->used + size > b->size)
    {
        uint32_t room = size > 8192 ? size : 8192;
        b = heap_alloc((uint32_t)sizeof(arena_block_t) + room);
        if (!b)
            rfail(p, "Out of memory");
        b->next = p->arena;
        b->used = 0;
        b->size = room;
        p->arena = b;
    }
    void *r = (uint8_t *)(b + 1) + b->used;
    b->used += size;
    memset(r, 0, size);
    return r;
}

static void arena_release(rparser_t *p)
{
    while (p->arena)
    {
        arena_block_t *next = p->arena->next;
        heap_free(p->arena);
        p->arena = next;
    }
}

/* Sets */

static set_t *set_new(rparser_t *p)
{
    return ralloc(p, sizeof(set_t));
}

static void set_add(rparser_t *p, set_t *s, uint32_t first, uint32_t last)
{
    if (first > last)
        return;
    if (s->count == s->capacity)
    {
        uint32_t capacity = s->capacity ? s->capacity * 2 : 8;
        uint32_t *r = ralloc(p, capacity * 8u);
        if (s->count)
            memcpy(r, s->ranges, s->count * 8u);
        s->ranges = r;
        s->capacity = capacity;
    }
    s->ranges[2 * s->count] = first;
    s->ranges[2 * s->count + 1] = last;
    ++s->count;
}

/* Sorts and merges the ranges */
static void set_normalize(set_t *s)
{
    /* Insertion sort: sets are small, or come sorted */
    for (uint32_t i = 1; i < s->count; ++i)
    {
        uint32_t a = s->ranges[2 * i], b = s->ranges[2 * i + 1];
        uint32_t j = i;
        while (j > 0 && s->ranges[2 * (j - 1)] > a)
        {
            s->ranges[2 * j] = s->ranges[2 * (j - 1)];
            s->ranges[2 * j + 1] = s->ranges[2 * (j - 1) + 1];
            --j;
        }
        s->ranges[2 * j] = a;
        s->ranges[2 * j + 1] = b;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < s->count; ++i)
    {
        uint32_t a = s->ranges[2 * i], b = s->ranges[2 * i + 1];
        if (n && a <= s->ranges[2 * (n - 1) + 1] + 1)
        {
            if (b > s->ranges[2 * (n - 1) + 1])
                s->ranges[2 * (n - 1) + 1] = b;
        }
        else
        {
            s->ranges[2 * n] = a;
            s->ranges[2 * n + 1] = b;
            ++n;
        }
    }
    s->count = n;
}

static void set_union(rparser_t *p, set_t *into, const set_t *from)
{
    for (uint32_t i = 0; i < from->count; ++i)
        set_add(p, into, from->ranges[2 * i], from->ranges[2 * i + 1]);
    for (set_string_t *x = from->strings; x; x = x->next)
    {
        set_string_t *copy = ralloc(p, sizeof(set_string_t));
        *copy = *x;
        copy->next = into->strings;
        into->strings = copy;
    }
    set_normalize(into);
}

static set_t *set_complement(rparser_t *p, const set_t *s, uint32_t top)
{
    set_t *r = set_new(p);
    uint32_t next = 0;
    for (uint32_t i = 0; i < s->count; ++i)
    {
        if (s->ranges[2 * i] > next)
            set_add(p, r, next, s->ranges[2 * i] - 1);
        next = s->ranges[2 * i + 1] + 1;
    }
    if (next <= top)
        set_add(p, r, next, top);
    return r;
}

static bool set_has(const uint32_t *ranges, uint32_t count, uint32_t c)
{
    uint32_t low = 0, high = count;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (c < ranges[2 * middle])
            high = middle;
        else if (c > ranges[2 * middle + 1])
            low = middle + 1;
        else
            return true;
    }
    return false;
}

static bool strings_equal(const set_string_t *a, const set_string_t *b)
{
    if (a->length != b->length)
        return false;
    for (uint32_t i = 0; i < a->length; ++i)
        if (a->points[i] != b->points[i])
            return false;
    return true;
}

static bool set_has_string(const set_t *s, const set_string_t *x)
{
    for (const set_string_t *y = s->strings; y; y = y->next)
        if (strings_equal(x, y))
            return true;
    return false;
}

static set_t *set_intersect(rparser_t *p, const set_t *a, const set_t *b)
{
    set_t *na = set_complement(p, a, 0x10FFFF), *nb = set_complement(p, b, 0x10FFFF);
    set_union(p, na, nb);
    set_t *r = set_complement(p, na, 0x10FFFF);
    for (set_string_t *x = a->strings; x; x = x->next)
        if (set_has_string(b, x))
        {
            set_string_t *copy = ralloc(p, sizeof(set_string_t));
            *copy = *x;
            copy->next = r->strings;
            r->strings = copy;
        }
    return r;
}

static set_t *set_subtract(rparser_t *p, const set_t *a, const set_t *b)
{
    set_t *nb = set_complement(p, b, 0x10FFFF);
    set_t *r = set_intersect(p, a, nb);
    r->strings = 0;
    for (set_string_t *x = a->strings; x; x = x->next)
        if (!set_has_string(b, x))
        {
            set_string_t *copy = ralloc(p, sizeof(set_string_t));
            *copy = *x;
            copy->next = r->strings;
            r->strings = copy;
        }
    return r;
}

/* Case: Canonicalize of the standard */
static uint32_t canonicalize(uint32_t c, bool unicode)
{
    if (unicode)
        return unicode_fold(c);
    if (c < 128)
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    uint32_t out[3];
    if (unicode_upper(c, out) != 1)
        return c;
    if (out[0] < 128)
        return c;
    return out[0];
}

static void add_class_escape(rparser_t *p, set_t *s, uint32_t kind)
{
    switch (kind | 0x20)
    {
    case 'd':
        set_add(p, s, '0', '9');
        break;
    case 's':
        set_add(p, s, 9, 13);
        set_add(p, s, 32, 32);
        set_add(p, s, 0xA0, 0xA0);
        set_add(p, s, 0x1680, 0x1680);
        set_add(p, s, 0x2000, 0x200A);
        set_add(p, s, 0x2028, 0x2029);
        set_add(p, s, 0x202F, 0x202F);
        set_add(p, s, 0x205F, 0x205F);
        set_add(p, s, 0x3000, 0x3000);
        set_add(p, s, 0xFEFF, 0xFEFF);
        break;
    case 'w':
        set_add(p, s, '0', '9');
        set_add(p, s, 'A', 'Z');
        set_add(p, s, '_', '_');
        set_add(p, s, 'a', 'z');
        if (p->unicode && (p->flags & RE_IGNORE_CASE))
        {
            set_add(p, s, 0x17F, 0x17F);
            set_add(p, s, 0x212A, 0x212A);
        }
        break;
    default:
        break;
    }
    set_normalize(s);
}

/* The parser of patterns */

static uint32_t peek(rparser_t *p)
{
    return p->at < p->length ? p->s[p->at] : 0xFFFFFFFFu;
}

static bool eat(rparser_t *p, uint32_t c)
{
    if (peek(p) == c)
    {
        ++p->at;
        return true;
    }
    return false;
}

/* The next character: a code point with u and v, a unit without */
static uint32_t next_char(rparser_t *p)
{
    uint32_t c = p->s[p->at++];
    if (p->unicode && c >= 0xD800 && c <= 0xDBFF && p->at < p->length && p->s[p->at] >= 0xDC00 &&
        p->s[p->at] <= 0xDFFF)
        c = 0x10000 + ((c - 0xD800) << 10) + (p->s[p->at++] - 0xDC00);
    return c;
}

static rnode_t *node(rparser_t *p, int kind)
{
    rnode_t *n = ralloc(p, sizeof(rnode_t));
    n->kind = kind;
    n->group = -1;
    return n;
}

static int hex_value(uint32_t c)
{
    if (c >= '0' && c <= '9')
        return (int)(c - '0');
    c |= 0x20;
    if (c >= 'a' && c <= 'f')
        return (int)(c - 'a' + 10);
    return -1;
}

static bool syntax_char(uint32_t c)
{
    switch (c)
    {
    case '^':
    case '$':
    case '\\':
    case '.':
    case '*':
    case '+':
    case '?':
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '|':
        return true;
    default:
        return false;
    }
}

/* \u escapes; at is after the u. 0xFFFFFFFF when it is not one */
static uint32_t unicode_escape(rparser_t *p)
{
    uint32_t start = p->at;
    if (p->unicode && eat(p, '{'))
    {
        uint32_t v = 0;
        bool any = false;
        while (hex_value(peek(p)) >= 0)
        {
            v = v * 16 + (uint32_t)hex_value(peek(p));
            if (v > 0x10FFFF)
                rfail(p, "Invalid Unicode escape");
            ++p->at;
            any = true;
        }
        if (!any || !eat(p, '}'))
            rfail(p, "Invalid Unicode escape");
        return v;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
    {
        int h = hex_value(peek(p));
        if (h < 0)
        {
            p->at = start;
            if (p->unicode)
                rfail(p, "Invalid Unicode escape");
            return 0xFFFFFFFFu;
        }
        v = v * 16 + (uint32_t)h;
        ++p->at;
    }
    /* A pair of escapes for one code point */
    if (p->unicode && v >= 0xD800 && v <= 0xDBFF && peek(p) == '\\' && p->at + 1 < p->length &&
        p->s[p->at + 1] == 'u')
    {
        uint32_t save = p->at;
        p->at += 2;
        uint32_t w = 0;
        bool ok = true;
        for (int i = 0; i < 4; ++i)
        {
            int h = hex_value(peek(p));
            if (h < 0)
            {
                ok = false;
                break;
            }
            w = w * 16 + (uint32_t)h;
            ++p->at;
        }
        if (ok && w >= 0xDC00 && w <= 0xDFFF)
            return 0x10000 + ((v - 0xD800) << 10) + (w - 0xDC00);
        p->at = save;
    }
    return v;
}

/* A name of a group after (?< or \k<, up to and with the > */
static void group_name(rparser_t *p, const uint16_t **name, uint32_t *length)
{
    uint16_t *out = ralloc(p, (p->length - p->at + 1) * 2u);
    uint32_t n = 0;
    bool first = true;
    for (;;)
    {
        if (p->at >= p->length)
            rfail(p, "Invalid capture group name");
        uint32_t c;
        if (eat(p, '>'))
            break;
        if (eat(p, '\\'))
        {
            if (!eat(p, 'u'))
                rfail(p, "Invalid capture group name");
            bool saved = p->unicode;
            p->unicode = true;
            c = unicode_escape(p);
            p->unicode = saved;
        }
        else
        {
            c = p->s[p->at++];
            if (c >= 0xD800 && c <= 0xDBFF && p->at < p->length && p->s[p->at] >= 0xDC00 &&
                p->s[p->at] <= 0xDFFF)
                c = 0x10000 + ((c - 0xD800) << 10) + (p->s[p->at++] - 0xDC00);
        }
        bool ok = first ? (c == '$' || c == '_' || unicode_id_start(c))
                        : (c == '$' || c == 0x200C || c == 0x200D || unicode_id_continue(c));
        if (!ok)
            rfail(p, "Invalid capture group name");
        first = false;
        if (c >= 0x10000)
        {
            out[n++] = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            out[n++] = (uint16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
        }
        else
            out[n++] = (uint16_t)c;
    }
    if (!n)
        rfail(p, "Invalid capture group name");
    *name = out;
    *length = n;
}

static bool names_equal(const uint16_t *a, uint32_t an, const uint16_t *b, uint32_t bn)
{
    if (an != bn)
        return false;
    for (uint32_t i = 0; i < an; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

/* Counts the groups and finds the names before parsing, for \10 and \k<later> */
static void prescan(rparser_t *p)
{
    bool in_class = false;
    uint32_t groups = 1;
    for (uint32_t i = 0; i < p->length; ++i)
    {
        uint16_t c = p->s[i];
        if (c == '\\')
            ++i;
        else if (c == '[')
            in_class = true;
        else if (c == ']')
            in_class = false;
        else if (c == '(' && !in_class)
        {
            if (i + 1 < p->length && p->s[i + 1] == '?')
            {
                if (i + 2 < p->length && p->s[i + 2] == '<' && i + 3 < p->length &&
                    p->s[i + 3] != '=' && p->s[i + 3] != '!')
                {
                    ++groups;
                    p->named = true;
                }
            }
            else
                ++groups;
        }
    }
    p->groups = groups;
    p->names = ralloc(p, groups * (uint32_t)sizeof(uint16_t *));
    p->name_lengths = ralloc(p, groups * 4u);
}

static rnode_t *parse_disjunction(rparser_t *p);

static uint32_t parse_decimal(rparser_t *p, bool *overflow)
{
    uint32_t v = 0;
    *overflow = false;
    while (peek(p) >= '0' && peek(p) <= '9')
    {
        uint32_t d = p->s[p->at++] - '0';
        if (v > 429496728u)
            *overflow = true;
        else
            v = v * 10 + d;
    }
    return v;
}

/* \p{...}: the set of a property */
static void property_escape(rparser_t *p, set_t *s, bool negate)
{
    if (!eat(p, '{'))
        rfail(p, "Invalid property name");
    char name[96];
    uint32_t n = 0;
    while (peek(p) != '}')
    {
        uint32_t c = peek(p);
        if (c == 0xFFFFFFFFu || n + 1 >= sizeof(name) ||
            !(((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') || c == '_' ||
              c == '='))
            rfail(p, "Invalid property name");
        name[n++] = (char)c;
        ++p->at;
    }
    ++p->at;
    int property = unicode_property_find(name, n);
    if (property < 0)
    {
        /* Without the tables: the few that need none */
        set_t *t = set_new(p);
        bool known = true;
        if (n == 5 && name[0] == 'A' && name[1] == 'S' && name[2] == 'C')
            set_add(p, t, 0, 127);
        else if (n == 3 && name[0] == 'A' && name[1] == 'n' && name[2] == 'y')
            set_add(p, t, 0, 0x10FFFF);
        else
            known = false;
        if (!known)
            rfail(p, "Invalid property name");
        set_union(p, s, negate ? set_complement(p, t, 0x10FFFF) : t);
        return;
    }
    const uint32_t *ranges;
    uint32_t count = unicode_property_ranges(property, &ranges);
    set_t *t = set_new(p);
    for (uint32_t i = 0; i < count; ++i)
        set_add(p, t, ranges[2 * i], ranges[2 * i + 1]);
    set_normalize(t);
    set_union(p, s, negate ? set_complement(p, t, 0x10FFFF) : t);
}

/* An escape that stands for one character, in classes and outside; at is after the \ */
static uint32_t character_escape(rparser_t *p, bool in_class)
{
    uint32_t c = next_char(p);
    switch (c)
    {
    case 'f':
        return '\f';
    case 'n':
        return '\n';
    case 'r':
        return '\r';
    case 't':
        return '\t';
    case 'v':
        return '\v';
    case 'c':
    {
        uint32_t l = peek(p);
        if (((l | 0x20) >= 'a' && (l | 0x20) <= 'z'))
        {
            ++p->at;
            return l % 32;
        }
        if (!p->unicode && in_class && ((l >= '0' && l <= '9') || l == '_'))
        {
            ++p->at;
            return l % 32;
        }
        if (p->unicode)
            rfail(p, "Invalid unicode escape");
        /* The backslash is itself */
        --p->at;
        return '\\';
    }
    case '0':
        if (!(peek(p) >= '0' && peek(p) <= '9'))
            return 0;
        if (p->unicode)
            rfail(p, "Invalid decimal escape");
        /* Legacy octal */
        {
            uint32_t v = 0, digits = 0;
            --p->at;
            while (digits < 3 && peek(p) >= '0' && peek(p) <= '7' &&
                   v * 8 + (peek(p) - '0') <= 0377)
            {
                v = v * 8 + (p->s[p->at++] - '0');
                ++digits;
            }
            return v;
        }
    case 'x':
    {
        int a = hex_value(peek(p)), b = p->at + 1 < p->length ? hex_value(p->s[p->at + 1]) : -1;
        if (a >= 0 && b >= 0)
        {
            p->at += 2;
            return (uint32_t)(a * 16 + b);
        }
        if (p->unicode)
            rfail(p, "Invalid escape");
        return 'x';
    }
    case 'u':
    {
        uint32_t v = unicode_escape(p);
        return v == 0xFFFFFFFFu ? 'u' : v;
    }
    default:
        break;
    }
    if (p->unicode)
    {
        if (syntax_char(c) || c == '/' || (in_class && c == '-'))
            return c;
        rfail(p, "Invalid escape");
    }
    if (c >= '1' && c <= '7' && in_class)
    {
        /* Octal in classes of patterns without u */
        uint32_t v = c - '0';
        if (peek(p) >= '0' && peek(p) <= '7')
        {
            v = v * 8 + (p->s[p->at++] - '0');
            if (v < 040 && peek(p) >= '0' && peek(p) <= '7')
                v = v * 8 + (p->s[p->at++] - '0');
        }
        return v;
    }
    if (c == 'k' && p->named)
        rfail(p, "Invalid named reference");
    return c;
}

/* A class escape: \d and friends and \p into s; false when it is a single character */
static bool class_escape(rparser_t *p, set_t *s)
{
    uint32_t c = peek(p);
    switch (c)
    {
    case 'd':
    case 'D':
    case 's':
    case 'S':
    case 'w':
    case 'W':
    {
        ++p->at;
        set_t *t = set_new(p);
        add_class_escape(p, t, c);
        if (c < 'a')
            t = set_complement(p, t, p->unicode ? 0x10FFFF : 0xFFFF);
        set_union(p, s, t);
        return true;
    }
    case 'p':
    case 'P':
        if (!p->unicode)
            return false;
        ++p->at;
        property_escape(p, s, c == 'P');
        return true;
    default:
        return false;
    }
}

/* Classes with v: operands, unions, && and -- */
static set_t *parse_class_set(rparser_t *p);

static set_string_t *string_of_points(rparser_t *p, const uint32_t *points, uint32_t n)
{
    set_string_t *x = ralloc(p, sizeof(set_string_t));
    x->length = n;
    x->points = ralloc(p, (n ? n : 1) * 4u);
    for (uint32_t i = 0; i < n; ++i)
        x->points[i] = points[i];
    return x;
}

static bool class_set_reserved(rparser_t *p)
{
    if (p->at + 1 >= p->length || p->s[p->at] != p->s[p->at + 1])
        return false;
    switch (p->s[p->at])
    {
    case '&':
    case '!':
    case '#':
    case '$':
    case '%':
    case '*':
    case '+':
    case ',':
    case '.':
    case ':':
    case ';':
    case '<':
    case '=':
    case '>':
    case '?':
    case '@':
    case '^':
    case '`':
    case '~':
        return true;
    default:
        return false;
    }
}

static bool reserved_punctuator(uint32_t c)
{
    switch (c)
    {
    case '&':
    case '-':
    case '!':
    case '#':
    case '%':
    case ',':
    case ':':
    case ';':
    case '<':
    case '=':
    case '>':
    case '@':
    case '`':
    case '~':
        return true;
    default:
        return false;
    }
}

/* One character of a class with v; 0xFFFFFFFF when the operand was a set and went into s */
static uint32_t class_set_character(rparser_t *p, set_t *s)
{
    uint32_t c = peek(p);
    if (c == '\\')
    {
        ++p->at;
        if (class_escape(p, s))
            return 0xFFFFFFFFu;
        if (eat(p, 'q'))
        {
            if (!eat(p, '{'))
                rfail(p, "Invalid escape");
            uint32_t points[256], n = 0;
            for (;;)
            {
                uint32_t d = peek(p);
                if (d == 0xFFFFFFFFu)
                    rfail(p, "Invalid escape");
                if (d == '}' || d == '|')
                {
                    ++p->at;
                    if (n == 1)
                        set_add(p, s, points[0], points[0]);
                    else
                    {
                        set_string_t *x = string_of_points(p, points, n);
                        x->next = s->strings;
                        s->strings = x;
                    }
                    n = 0;
                    if (d == '}')
                        break;
                    continue;
                }
                uint32_t e;
                if (eat(p, '\\'))
                    e = character_escape(p, true);
                else
                    e = next_char(p);
                if (n < 256)
                    points[n++] = e;
            }
            set_normalize(s);
            return 0xFFFFFFFFu;
        }
        if (peek(p) == 'b')
        {
            ++p->at;
            return 8;
        }
        uint32_t d = peek(p);
        if (d != 0xFFFFFFFFu && reserved_punctuator(d))
        {
            ++p->at;
            return d;
        }
        return character_escape(p, true);
    }
    if (c == '[')
    {
        ++p->at;
        set_t *inner = parse_class_set(p);
        set_union(p, s, inner);
        return 0xFFFFFFFFu;
    }
    if (class_set_reserved(p))
        rfail(p, "Invalid set operation in character class");
    switch (c)
    {
    case '(':
    case ')':
    case '{':
    case '}':
    case '/':
    case '-':
    case '|':
        rfail(p, "Invalid character in character class");
    default:
        break;
    }
    return next_char(p);
}

static set_t *parse_class_set(rparser_t *p)
{
    bool negate = eat(p, '^');
    set_t *result = set_new(p);
    int mode = 0; /* 0 not known yet, 1 union, 2 &&, 3 -- */
    bool first = true;
    for (;;)
    {
        if (p->at >= p->length)
            rfail(p, "Unterminated character class");
        if (eat(p, ']'))
            break;
        if (!first && p->at + 1 < p->length && p->s[p->at] == '&' && p->s[p->at + 1] == '&')
        {
            if (mode == 1 || mode == 3)
                rfail(p, "Invalid set operation in character class");
            mode = 2;
            p->at += 2;
            if (peek(p) == '&')
                rfail(p, "Invalid set operation in character class");
            set_t *operand = set_new(p);
            uint32_t c = class_set_character(p, operand);
            if (c != 0xFFFFFFFFu)
                set_add(p, operand, c, c);
            set_normalize(operand);
            result = set_intersect(p, result, operand);
            continue;
        }
        if (!first && p->at + 1 < p->length && p->s[p->at] == '-' && p->s[p->at + 1] == '-')
        {
            if (mode == 1 || mode == 2)
                rfail(p, "Invalid set operation in character class");
            mode = 3;
            p->at += 2;
            set_t *operand = set_new(p);
            uint32_t c = class_set_character(p, operand);
            if (c != 0xFFFFFFFFu)
                set_add(p, operand, c, c);
            set_normalize(operand);
            result = set_subtract(p, result, operand);
            continue;
        }
        if (mode >= 2)
            rfail(p, "Invalid set operation in character class");
        set_t *operand = set_new(p);
        uint32_t c = class_set_character(p, operand);
        if (c != 0xFFFFFFFFu)
        {
            if (peek(p) == '-' && !(p->at + 1 < p->length && p->s[p->at + 1] == '-'))
            {
                ++p->at;
                uint32_t d = class_set_character(p, operand);
                if (d == 0xFFFFFFFFu)
                    rfail(p, "Invalid character class");
                if (d < c)
                    rfail(p, "Range out of order in character class");
                set_add(p, operand, c, d);
            }
            else
                set_add(p, operand, c, c);
        }
        set_normalize(operand);
        if (!first && mode == 0)
            mode = 1;
        if (first)
            result = operand;
        else
            set_union(p, result, operand);
        first = false;
    }
    if (negate)
    {
        if (result->strings)
            rfail(p, "Negated character class may contain strings");
        result = set_complement(p, result, 0x10FFFF);
    }
    return result;
}

/* Classes without v */
static rnode_t *parse_class(rparser_t *p)
{
    rnode_t *n = node(p, R_SET);
    n->invert = eat(p, '^');
    set_t *s = set_new(p);
    n->set = s;
    if (p->sets)
    {
        n->set = parse_class_set(p);
        if (n->invert)
        {
            if (n->set->strings)
                rfail(p, "Negated character class may contain strings");
            n->set = set_complement(p, n->set, 0x10FFFF);
            n->invert = false;
        }
        return n;
    }
    for (;;)
    {
        if (p->at >= p->length)
            rfail(p, "Unterminated character class");
        if (eat(p, ']'))
            break;
        /* An atom: a character, or a set from an escape */
        uint32_t a;
        bool a_set = false;
        if (eat(p, '\\'))
        {
            if (class_escape(p, s))
                a_set = true, a = 0;
            else if (eat(p, 'b'))
                a = 8;
            else if (p->unicode && eat(p, '-'))
                a = '-';
            else
                a = character_escape(p, true);
        }
        else
            a = next_char(p);
        if (peek(p) == '-' && p->at + 1 < p->length && p->s[p->at + 1] != ']')
        {
            ++p->at;
            uint32_t b;
            bool b_set = false;
            if (eat(p, '\\'))
            {
                if (class_escape(p, s))
                    b_set = true, b = 0;
                else if (eat(p, 'b'))
                    b = 8;
                else if (p->unicode && eat(p, '-'))
                    b = '-';
                else
                    b = character_escape(p, true);
            }
            else
                b = next_char(p);
            if (a_set || b_set)
            {
                if (p->unicode)
                    rfail(p, "Invalid character class");
                /* Annex B: the dash is itself */
                if (!a_set)
                    set_add(p, s, a, a);
                if (!b_set)
                    set_add(p, s, b, b);
                set_add(p, s, '-', '-');
            }
            else
            {
                if (b < a)
                    rfail(p, "Range out of order in character class");
                set_add(p, s, a, b);
            }
        }
        else if (!a_set)
            set_add(p, s, a, a);
    }
    set_normalize(s);
    return n;
}

/* Atoms and their escapes */
static rnode_t *parse_atom_escape(rparser_t *p)
{
    uint32_t c = peek(p);
    if (c == 'b' || c == 'B')
    {
        ++p->at;
        return node(p, c == 'b' ? R_WORD : R_NOT_WORD);
    }
    if (c >= '1' && c <= '9')
    {
        uint32_t start = p->at;
        bool overflow;
        uint32_t v = parse_decimal(p, &overflow);
        if (!overflow && v < p->groups)
        {
            rnode_t *n = node(p, R_BACKREF);
            n->group = (int)v;
            return n;
        }
        if (p->unicode)
            rfail(p, "Invalid escape");
        p->at = start;
        if (c >= '8')
        {
            ++p->at;
            rnode_t *n = node(p, R_CHAR);
            n->c = c;
            return n;
        }
        /* Legacy octal */
        uint32_t o = 0, digits = 0;
        while (digits < 3 && peek(p) >= '0' && peek(p) <= '7' && o * 8 + (peek(p) - '0') <= 0377)
        {
            o = o * 8 + (p->s[p->at++] - '0');
            ++digits;
        }
        rnode_t *n = node(p, R_CHAR);
        n->c = o;
        return n;
    }
    if (c == 'k' && (p->unicode || p->named))
    {
        ++p->at;
        if (!eat(p, '<'))
            rfail(p, "Invalid named reference");
        rnode_t *n = node(p, R_BACKREF);
        group_name(p, &n->name, &n->name_length);
        return n;
    }
    set_t *s = set_new(p);
    if (class_escape(p, s))
    {
        rnode_t *n = node(p, R_SET);
        n->set = s;
        return n;
    }
    rnode_t *n = node(p, R_CHAR);
    n->c = character_escape(p, false);
    return n;
}

/* {n}, {n,}, {n,m}: false (and at unchanged) when it is not one */
static bool braced_quantifier(rparser_t *p, uint32_t *min, uint32_t *max)
{
    uint32_t start = p->at;
    if (!eat(p, '{'))
        return false;
    if (!(peek(p) >= '0' && peek(p) <= '9'))
    {
        p->at = start;
        return false;
    }
    bool overflow;
    *min = parse_decimal(p, &overflow);
    if (overflow)
        *min = 0xFFFFFFFEu;
    *max = *min;
    if (eat(p, ','))
    {
        if (peek(p) >= '0' && peek(p) <= '9')
        {
            *max = parse_decimal(p, &overflow);
            if (overflow)
                *max = 0xFFFFFFFEu;
        }
        else
            *max = RE_INFINITY;
    }
    if (!eat(p, '}'))
    {
        p->at = start;
        return false;
    }
    return true;
}

static rnode_t *parse_term(rparser_t *p, bool *was_empty)
{
    uint32_t c = peek(p);
    rnode_t *atom = 0;
    bool quantifiable = true;
    *was_empty = false;
    switch (c)
    {
    case '^':
        ++p->at;
        return node(p, R_BOL);
    case '$':
        ++p->at;
        return node(p, R_EOL);
    case '.':
        ++p->at;
        atom = node(p, R_ANY);
        break;
    case '(':
    {
        ++p->at;
        if (++p->depth > 200)
            rfail(p, "Regular expression too large");
        rnode_t *n;
        if (eat(p, '?'))
        {
            uint32_t k = peek(p);
            if (k == ':')
            {
                ++p->at;
                n = node(p, R_GROUP);
                n->child = parse_disjunction(p);
            }
            else if (k == '=' || k == '!')
            {
                ++p->at;
                n = node(p, R_LOOK);
                n->look = k == '=' ? 0 : 1;
                n->child = parse_disjunction(p);
                quantifiable = !p->unicode;
            }
            else if (k == '<' && p->at + 1 < p->length &&
                     (p->s[p->at + 1] == '=' || p->s[p->at + 1] == '!'))
            {
                n = node(p, R_LOOK);
                n->look = p->s[p->at + 1] == '=' ? 2 : 3;
                p->at += 2;
                n->child = parse_disjunction(p);
                quantifiable = false;
            }
            else if (k == '<')
            {
                ++p->at;
                n = node(p, R_GROUP);
                n->group = (int)p->group_counter++;
                const uint16_t *name;
                uint32_t length;
                group_name(p, &name, &length);
                for (uint32_t i = 1; i < (uint32_t)n->group; ++i)
                    if (p->names[i] && names_equal(p->names[i], p->name_lengths[i], name, length))
                        rfail(p, "Duplicate capture group name");
                if ((uint32_t)n->group < p->groups)
                {
                    p->names[n->group] = name;
                    p->name_lengths[n->group] = length;
                }
                n->child = parse_disjunction(p);
            }
            else
                rfail(p, "Invalid group");
        }
        else
        {
            n = node(p, R_GROUP);
            n->group = (int)p->group_counter++;
            n->child = parse_disjunction(p);
        }
        if (!eat(p, ')'))
            rfail(p, "Unterminated group");
        --p->depth;
        if (n->kind == R_LOOK && !quantifiable)
            return n;
        atom = n;
        break;
    }
    case ')':
        rfail(p, "Unmatched ')'");
    case '[':
        ++p->at;
        atom = parse_class(p);
        break;
    case '*':
    case '+':
    case '?':
        rfail(p, "Nothing to repeat");
    case '{':
    {
        uint32_t a, b;
        if (p->unicode)
            rfail(p, "Lone quantifier brackets");
        if (braced_quantifier(p, &a, &b))
            rfail(p, "Nothing to repeat");
        ++p->at;
        atom = node(p, R_CHAR);
        atom->c = '{';
        break;
    }
    case '}':
    case ']':
        if (p->unicode)
            rfail(p, "Lone quantifier brackets");
        ++p->at;
        atom = node(p, R_CHAR);
        atom->c = c;
        break;
    case '\\':
        ++p->at;
        if (p->at >= p->length)
            rfail(p, "\\ at end of pattern");
        atom = parse_atom_escape(p);
        if (atom->kind == R_WORD || atom->kind == R_NOT_WORD)
            return atom;
        break;
    default:
        atom = node(p, R_CHAR);
        atom->c = next_char(p);
        break;
    }
    /* The quantifier */
    uint32_t min, max;
    c = peek(p);
    uint32_t groups_before = 0;
    (void)groups_before;
    if (c == '*')
        min = 0, max = RE_INFINITY, ++p->at;
    else if (c == '+')
        min = 1, max = RE_INFINITY, ++p->at;
    else if (c == '?')
        min = 0, max = 1, ++p->at;
    else if (c == '{' && braced_quantifier(p, &min, &max))
    {
        if (max < min)
            rfail(p, "numbers out of order in {} quantifier");
    }
    else if (c == '{' && p->unicode)
        rfail(p, "Incomplete quantifier");
    else
        return atom;
    rnode_t *r = node(p, R_REPEAT);
    r->child = atom;
    r->min = min;
    r->max = max;
    r->greedy = !eat(p, '?');
    return r;
}

/* The groups inside a node, for resetting them on each repeat */
static void groups_inside(rnode_t *n, uint32_t *first, uint32_t *end)
{
    for (; n; n = n->next)
    {
        if (n->kind == R_GROUP && n->group >= 0)
        {
            if ((uint32_t)n->group < *first)
                *first = (uint32_t)n->group;
            if ((uint32_t)n->group + 1 > *end)
                *end = (uint32_t)n->group + 1;
        }
        if (n->child)
            groups_inside(n->child, first, end);
    }
}

static rnode_t *parse_alternative(rparser_t *p)
{
    rnode_t *seq = node(p, R_SEQ), **tail = &seq->child;
    while (p->at < p->length && peek(p) != '|' && peek(p) != ')')
    {
        bool empty;
        rnode_t *t = parse_term(p, &empty);
        if (t->kind == R_REPEAT)
        {
            uint32_t first = 0xFFFFFFFFu, end = 0;
            groups_inside(t->child, &first, &end);
            t->first_group = first == 0xFFFFFFFFu ? 0 : first;
            t->group_end = end;
        }
        *tail = t;
        tail = &t->next;
    }
    return seq;
}

static rnode_t *parse_disjunction(rparser_t *p)
{
    rnode_t *first = parse_alternative(p);
    if (peek(p) != '|')
        return first;
    rnode_t *alt = node(p, R_ALT);
    alt->child = first;
    rnode_t **tail = &first->next;
    while (eat(p, '|'))
    {
        rnode_t *a = parse_alternative(p);
        *tail = a;
        tail = &a->next;
    }
    return alt;
}

/* Named references find their groups once all are known */
static void resolve_names(rparser_t *p, rnode_t *n)
{
    for (; n; n = n->next)
    {
        if (n->kind == R_BACKREF && n->name)
        {
            n->group = -1;
            for (uint32_t i = 1; i < p->groups; ++i)
                if (p->names[i] &&
                    names_equal(p->names[i], p->name_lengths[i], n->name, n->name_length))
                    n->group = (int)i;
            if (n->group < 0)
                rfail(p, "Invalid named capture referenced");
        }
        if (n->child)
            resolve_names(p, n->child);
    }
}

/* The program */

static void emit(rparser_t *p, uint32_t w)
{
    if (p->size == p->capacity)
    {
        uint32_t capacity = p->capacity ? p->capacity * 2 : 64;
        if (capacity > (1u << 22))
            rfail(p, "Regular expression too large");
        uint32_t *c = heap_resize(p->code, capacity * 4u);
        if (!c)
            rfail(p, "Out of memory");
        p->code = c;
        p->capacity = capacity;
    }
    p->code[p->size++] = w;
}

static bool single_char(const rnode_t *n)
{
    return n->kind == R_CHAR || n->kind == R_ANY || (n->kind == R_SET && !n->set->strings);
}

static void compile_node(rparser_t *p, rnode_t *n, bool back);

static void compile_set(rparser_t *p, rnode_t *n, uint32_t dir)
{
    set_t *s = n->set;
    if (!s->strings)
    {
        emit(p, I_SET | dir);
        emit(p, n->invert);
        emit(p, s->count);
        for (uint32_t i = 0; i < 2 * s->count; ++i)
            emit(p, s->ranges[i]);
        return;
    }
    /* Strings first, the longest first, then the single characters */
    uint32_t count = 0;
    for (set_string_t *x = s->strings; x; x = x->next)
        ++count;
    set_string_t **list = ralloc(p, count * (uint32_t)sizeof(set_string_t *));
    uint32_t k = 0;
    for (set_string_t *x = s->strings; x; x = x->next)
        list[k++] = x;
    for (uint32_t i = 1; i < count; ++i)
        for (uint32_t j = i; j > 0 && list[j - 1]->length < list[j]->length; --j)
        {
            set_string_t *t = list[j];
            list[j] = list[j - 1];
            list[j - 1] = t;
        }
    uint32_t *jumps = ralloc(p, (count + 1) * 4u);
    for (uint32_t i = 0; i < count; ++i)
    {
        emit(p, I_SPLIT);
        uint32_t split = p->size;
        emit(p, 0);
        set_string_t *x = list[i];
        for (uint32_t j = 0; j < x->length; ++j)
        {
            uint32_t c = x->points[dir ? x->length - 1 - j : j];
            emit(p, I_CHAR | dir);
            emit(p, (p->flags & RE_IGNORE_CASE) ? canonicalize(c, true) : c);
        }
        emit(p, I_JUMP);
        jumps[i] = p->size;
        emit(p, 0);
        p->code[split] = p->size;
    }
    emit(p, I_SET | dir);
    emit(p, 0);
    emit(p, s->count);
    for (uint32_t i = 0; i < 2 * s->count; ++i)
        emit(p, s->ranges[i]);
    for (uint32_t i = 0; i < count; ++i)
        p->code[jumps[i]] = p->size;
}

static void compile_list(rparser_t *p, rnode_t *first, bool back)
{
    if (!back)
    {
        for (rnode_t *n = first; n; n = n->next)
            compile_node(p, n, back);
        return;
    }
    uint32_t count = 0;
    for (rnode_t *n = first; n; n = n->next)
        ++count;
    rnode_t **list = ralloc(p, (count ? count : 1) * (uint32_t)sizeof(rnode_t *));
    uint32_t i = 0;
    for (rnode_t *n = first; n; n = n->next)
        list[i++] = n;
    while (i)
        compile_node(p, list[--i], back);
}

static void compile_node(rparser_t *p, rnode_t *n, bool back)
{
    uint32_t dir = back ? I_BACK : 0;
    bool icase = (p->flags & RE_IGNORE_CASE) != 0;
    switch (n->kind)
    {
    case R_EMPTY:
        break;
    case R_CHAR:
        emit(p, I_CHAR | dir);
        emit(p, icase ? canonicalize(n->c, p->unicode) : n->c);
        break;
    case R_ANY:
        emit(p, ((p->flags & RE_DOT_ALL) ? I_ANY_ALL : I_ANY) | dir);
        break;
    case R_SET:
        compile_set(p, n, dir);
        break;
    case R_SEQ:
        compile_list(p, n->child, back);
        break;
    case R_ALT:
    {
        /* The jumps to the end wait in a chain through their own targets: each holds the
           place of the one before, 0 ending it */
        uint32_t last_jump = 0;
        for (rnode_t *a = n->child; a; a = a->next)
        {
            if (a->next)
            {
                emit(p, I_SPLIT);
                uint32_t split = p->size;
                emit(p, 0);
                compile_node(p, a, back);
                emit(p, I_JUMP);
                uint32_t jump = p->size;
                emit(p, last_jump);
                last_jump = jump;
                p->code[split] = p->size;
            }
            else
                compile_node(p, a, back);
        }
        while (last_jump)
        {
            uint32_t before = p->code[last_jump];
            p->code[last_jump] = p->size;
            last_jump = before;
        }
        break;
    }
    case R_GROUP:
        if (n->group < 0)
        {
            compile_node(p, n->child, back);
            break;
        }
        emit(p, I_SAVE);
        emit(p, 2u * (uint32_t)n->group + (back ? 1 : 0));
        compile_node(p, n->child, back);
        emit(p, I_SAVE);
        emit(p, 2u * (uint32_t)n->group + (back ? 0 : 1));
        break;
    case R_LOOK:
    {
        emit(p, I_LOOK);
        emit(p, (uint32_t)n->look);
        uint32_t end = p->size;
        emit(p, 0);
        compile_node(p, n->child, n->look >= 2);
        emit(p, I_LOOK_END);
        p->code[end] = p->size;
        break;
    }
    case R_REPEAT:
    {
        rnode_t *body = n->child;
        if (n->max == 0)
            break;
        if (n->min == 1 && n->max == 1)
        {
            compile_node(p, body, back);
            break;
        }
        if (single_char(body) && n->greedy && !back)
        {
            emit(p, I_LOOP_CHAR);
            emit(p, n->min);
            emit(p, n->max);
            uint32_t length = p->size;
            emit(p, 0);
            compile_node(p, body, false);
            p->code[length] = p->size - length - 1;
            break;
        }
        uint32_t r = p->registers;
        p->registers += 2;
        emit(p, I_REPEAT_INIT);
        emit(p, r);
        uint32_t loop = p->size;
        emit(p, I_REPEAT);
        emit(p, r);
        emit(p, n->min);
        emit(p, n->max);
        emit(p, n->greedy);
        uint32_t exit = p->size;
        emit(p, 0);
        emit(p, I_REPEAT_ENTER);
        emit(p, r);
        if (n->group_end > n->first_group)
        {
            emit(p, I_RESET);
            emit(p, 2 * n->first_group);
            emit(p, 2 * n->group_end);
        }
        compile_node(p, body, back);
        emit(p, I_REPEAT_END);
        emit(p, r);
        emit(p, n->min);
        emit(p, loop);
        p->code[exit] = p->size;
        break;
    }
    case R_BACKREF:
        emit(p, I_BACKREF | dir);
        emit(p, (uint32_t)n->group);
        break;
    case R_BOL:
        emit(p, (p->flags & RE_MULTILINE) ? I_BOL_M : I_BOL);
        break;
    case R_EOL:
        emit(p, (p->flags & RE_MULTILINE) ? I_EOL_M : I_EOL);
        break;
    case R_WORD:
        emit(p, I_WORD);
        break;
    case R_NOT_WORD:
        emit(p, I_NOT_WORD);
        break;
    default:
        break;
    }
}

/* Flags from their text; -1 when they are not valid */
int regexp_parse_flags(js_t *js, value_t text)
{
    string_t *s = str_flat(js, text);
    if (!s)
        return -1;
    int flags = 0;
    for (uint32_t i = 0; i < s->length; ++i)
    {
        int f;
        switch (str_at(s, i))
        {
        case 'd':
            f = RE_INDICES;
            break;
        case 'g':
            f = RE_GLOBAL;
            break;
        case 'i':
            f = RE_IGNORE_CASE;
            break;
        case 'm':
            f = RE_MULTILINE;
            break;
        case 's':
            f = RE_DOT_ALL;
            break;
        case 'u':
            f = RE_UNICODE;
            break;
        case 'v':
            f = RE_SETS;
            break;
        case 'y':
            f = RE_STICKY;
            break;
        default:
            return -1;
        }
        if (flags & f)
            return -1;
        flags |= f;
    }
    if ((flags & RE_UNICODE) && (flags & RE_SETS))
        return -1;
    return flags;
}

/* Compiles a pattern: the program as a blob and the names of groups as a box (undefined
   without names). The message is set when the pattern is not valid. */
bool regexp_compile(js_t *js, value_t source, int flags, value_t *program, value_t *names,
                    const char **message)
{
    string_t *s = str_flat(js, source);
    if (!s)
    {
        *message = "Out of memory";
        return false;
    }
    rparser_t p;
    memset(&p, 0, sizeof(p));
    p.js = js;
    p.length = s->length;
    p.flags = (uint32_t)flags;
    p.unicode = (flags & (RE_UNICODE | RE_SETS)) != 0;
    p.sets = (flags & RE_SETS) != 0;
    uint16_t *units = heap_alloc((s->length ? s->length : 1) * 2u);
    if (!units)
    {
        *message = "Out of memory";
        return false;
    }
    for (uint32_t i = 0; i < s->length; ++i)
        units[i] = str_at(s, i);
    p.s = units;
    if (js_setjmp(&p.jump))
    {
        *message = p.error;
        arena_release(&p);
        heap_free(p.code);
        heap_free(units);
        return false;
    }
    prescan(&p);
    p.group_counter = 1;
    rnode_t *tree = parse_disjunction(&p);
    if (p.at < p.length)
        rfail(&p, peek(&p) == ')' ? "Unmatched ')'" : "Unexpected character");
    resolve_names(&p, tree);
    compile_node(&p, tree, false);
    emit(&p, I_MATCH);
    /* The blob: flags, groups, registers, then the code */
    blob_t *b =
        gc_alloc(js, CELL_BLOB, (uint32_t)offsetof(blob_t, words) + (p.size + RE_HEADER) * 4u);
    if (!b)
        rfail(&p, "Out of memory");
    b->count = p.size + RE_HEADER;
    b->words[0] = (uint32_t)flags;
    b->words[1] = p.groups;
    b->words[2] = p.registers;
    memcpy(b->words + RE_HEADER, p.code, p.size * 4u);
    *program = v_cell(b);
    *names = V_UNDEFINED;
    if (p.named)
    {
        value_box_t *box = box_new(js, p.groups);
        if (!box)
            rfail(&p, "Out of memory");
        *names = v_cell(box);
        for (uint32_t i = 1; i < p.groups; ++i)
            if (p.names[i])
            {
                value_t name = str_wide(js, p.names[i], p.name_lengths[i]);
                if (name == V_EXCEPTION)
                    rfail(&p, "Out of memory");
                box->values[i] = name;
            }
    }
    arena_release(&p);
    heap_free(p.code);
    heap_free(units);
    return true;
}

/* The machine */

typedef struct
{
    uint32_t kind, a, b, c;
} choice_t;

enum
{
    C_BRANCH,  /* a: pc, b: position */
    C_CAPTURE, /* a: slot, b: old value */
    C_REGISTER,
    C_BARRIER,  /* a: kind of look, b: position, c: the barrier before */
    C_GIVE_BACK /* a: pc after, b: position now, c: the least position */
};

typedef struct
{
    const string_t *s;
    uint32_t length;
    bool wide;
    bool unicode, icase;
    choice_t *stack;
    uint32_t count, capacity;
    int32_t *captures;
    int32_t *registers;
    uint32_t steps;
    js_t *js;
} machine_t;

static uint32_t unit(const machine_t *m, uint32_t i)
{
    return m->wide ? m->s->u.wide[i] : m->s->u.narrow[i];
}

/* The character at pos going forwards, and its width */
static uint32_t char_at(const machine_t *m, uint32_t pos, uint32_t *width)
{
    uint32_t c = unit(m, pos);
    *width = 1;
    if (m->unicode && c >= 0xD800 && c <= 0xDBFF && pos + 1 < m->length)
    {
        uint32_t d = unit(m, pos + 1);
        if (d >= 0xDC00 && d <= 0xDFFF)
        {
            *width = 2;
            return 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
        }
    }
    return c;
}

/* The character before pos */
static uint32_t char_before(const machine_t *m, uint32_t pos, uint32_t *width)
{
    uint32_t c = unit(m, pos - 1);
    *width = 1;
    if (m->unicode && c >= 0xDC00 && c <= 0xDFFF && pos >= 2)
    {
        uint32_t h = unit(m, pos - 2);
        if (h >= 0xD800 && h <= 0xDBFF)
        {
            *width = 2;
            return 0x10000 + ((h - 0xD800) << 10) + (c - 0xDC00);
        }
    }
    return c;
}

static bool line_terminator(uint32_t c)
{
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

static bool word_char(const machine_t *m, uint32_t c)
{
    if (((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || (c >= '0' && c <= '9') || c == '_')
        return true;
    return m->unicode && m->icase && (c == 0x17F || c == 0x212A);
}

static bool word_at(const machine_t *m, int64_t i)
{
    if (i < 0 || i >= m->length)
        return false;
    return word_char(m, unit(m, (uint32_t)i));
}

/* Whether a set of the program has c; with i, any character of the same case counts */
static bool set_matches(const machine_t *m, const uint32_t *ins, uint32_t c)
{
    uint32_t count = ins[2];
    const uint32_t *ranges = ins + 3;
    bool found = set_has(ranges, count, c);
    if (!found && m->icase)
    {
        uint32_t canon = canonicalize(c, m->unicode), out[3];
        uint32_t candidates[6];
        uint32_t n = 0;
        candidates[n++] = canon;
        if (unicode_lower(c, out) == 1)
            candidates[n++] = out[0];
        if (unicode_upper(c, out) == 1)
            candidates[n++] = out[0];
        if (unicode_lower(canon, out) == 1)
            candidates[n++] = out[0];
        if (unicode_upper(canon, out) == 1)
            candidates[n++] = out[0];
        for (uint32_t i = 0; i < n && !found; ++i)
            if (candidates[i] != c && canonicalize(candidates[i], m->unicode) == canon &&
                set_has(ranges, count, candidates[i]))
                found = true;
    }
    return found != (ins[1] != 0);
}

/* One character of CHAR, ANY or SET at pos forwards; the new position or -1 */
static int64_t match_one(const machine_t *m, const uint32_t *ins, uint32_t pos)
{
    if (pos >= m->length)
        return -1;
    uint32_t width, c = char_at(m, pos, &width);
    switch (ins[0])
    {
    case I_CHAR:
        if (c == ins[1] || (m->icase && canonicalize(c, m->unicode) == ins[1]))
            return pos + width;
        return -1;
    case I_ANY:
        return line_terminator(c) ? -1 : (int64_t)pos + width;
    case I_ANY_ALL:
        return pos + width;
    case I_SET:
        return set_matches(m, ins, c) ? (int64_t)pos + width : -1;
    default:
        return -1;
    }
}

static int64_t match_one_back(const machine_t *m, const uint32_t *ins, uint32_t pos)
{
    if (pos == 0)
        return -1;
    uint32_t width, c = char_before(m, pos, &width);
    switch (ins[0] & ~I_BACK)
    {
    case I_CHAR:
        if (c == ins[1] || (m->icase && canonicalize(c, m->unicode) == ins[1]))
            return pos - width;
        return -1;
    case I_ANY:
        return line_terminator(c) ? -1 : (int64_t)pos - width;
    case I_ANY_ALL:
        return pos - width;
    case I_SET:
        return set_matches(m, ins, c) ? (int64_t)pos - width : -1;
    default:
        return -1;
    }
}

static bool push(machine_t *m, uint32_t kind, uint32_t a, uint32_t b, uint32_t c)
{
    if (m->count == m->capacity)
    {
        uint32_t capacity = m->capacity ? m->capacity * 2 : 256;
        if (capacity > (1u << 22))
            return false;
        choice_t *s = heap_resize(m->stack, capacity * (uint32_t)sizeof(choice_t));
        if (!s)
            return false;
        m->stack = s;
        m->capacity = capacity;
    }
    m->stack[m->count++] = (choice_t){kind, a, b, c};
    return true;
}

static uint32_t instruction_size(const uint32_t *ins)
{
    switch (ins[0] & ~I_BACK)
    {
    case I_CHAR:
    case I_BACKREF:
        return 2;
    case I_SET:
        return 3 + 2 * ins[2];
    default:
        return 1;
    }
}

/* Runs the program from start: 1 matched (captures set), 0 not, -1 error (thrown) */
static int run_at(machine_t *m, const uint32_t *code, uint32_t start, uint32_t groups)
{
    uint32_t pc = 0, pos = start;
    uint32_t barrier = 0xFFFFFFFFu;
    m->count = 0;
    for (uint32_t i = 0; i < 2 * groups; ++i)
        m->captures[i] = -1;
    m->captures[0] = (int32_t)start;
    for (;;)
    {
        const uint32_t *ins = code + pc;
        bool ok = true;
        switch (ins[0])
        {
        case I_MATCH:
            m->captures[1] = (int32_t)pos;
            return 1;
        case I_CHAR:
        case I_ANY:
        case I_ANY_ALL:
        case I_SET:
        {
            int64_t r = match_one(m, ins, pos);
            if (r < 0)
                ok = false;
            else
            {
                pos = (uint32_t)r;
                pc += instruction_size(ins);
            }
            break;
        }
        case I_CHAR | I_BACK:
        case I_ANY | I_BACK:
        case I_ANY_ALL | I_BACK:
        case I_SET | I_BACK:
        {
            int64_t r = match_one_back(m, ins, pos);
            if (r < 0)
                ok = false;
            else
            {
                pos = (uint32_t)r;
                pc += instruction_size(ins);
            }
            break;
        }
        case I_SPLIT:
            if (!push(m, C_BRANCH, ins[1], pos, 0))
                return -2;
            pc += 2;
            break;
        case I_JUMP:
            pc = ins[1];
            break;
        case I_SAVE:
            if (!push(m, C_CAPTURE, ins[1], (uint32_t)m->captures[ins[1]], 0))
                return -2;
            m->captures[ins[1]] = (int32_t)pos;
            pc += 2;
            break;
        case I_RESET:
            for (uint32_t i = ins[1]; i < ins[2]; ++i)
                if (m->captures[i] >= 0)
                {
                    if (!push(m, C_CAPTURE, i, (uint32_t)m->captures[i], 0))
                        return -2;
                    m->captures[i] = -1;
                }
            pc += 3;
            break;
        case I_BOL:
            ok = pos == 0;
            pc += 1;
            break;
        case I_BOL_M:
            ok = pos == 0 || line_terminator(unit(m, pos - 1));
            pc += 1;
            break;
        case I_EOL:
            ok = pos == m->length;
            pc += 1;
            break;
        case I_EOL_M:
            ok = pos == m->length || line_terminator(unit(m, pos));
            pc += 1;
            break;
        case I_WORD:
        case I_NOT_WORD:
        {
            bool a = word_at(m, (int64_t)pos - 1), b = word_at(m, pos);
            ok = (a != b) == (ins[0] == I_WORD);
            pc += 1;
            break;
        }
        case I_BACKREF:
        case I_BACKREF | I_BACK:
        {
            int32_t s = m->captures[2 * ins[1]], e = m->captures[2 * ins[1] + 1];
            pc += 2;
            if (s < 0 || e < 0)
                break;
            uint32_t n = (uint32_t)(e - s);
            bool back = (ins[0] & I_BACK) != 0;
            if (back ? pos < n : pos + n > m->length)
            {
                ok = false;
                break;
            }
            uint32_t from = back ? pos - n : pos;
            for (uint32_t i = 0; i < n && ok; ++i)
            {
                uint32_t x = unit(m, (uint32_t)s + i), y = unit(m, from + i);
                if (x != y &&
                    !(m->icase && canonicalize(x, m->unicode) == canonicalize(y, m->unicode)))
                    ok = false;
            }
            if (ok)
                pos = back ? pos - n : pos + n;
            break;
        }
        case I_LOOK:
            if (!push(m, C_BARRIER, ins[1] | (ins[2] << 2), pos, barrier))
                return -2;
            barrier = m->count - 1;
            pc += 3;
            break;
        case I_LOOK_END:
        {
            choice_t b = m->stack[barrier];
            uint32_t kind = b.a & 3, end = b.a >> 2;
            if (kind == 0 || kind == 2)
            {
                /* Keep the undo records, drop the choices: the look is atomic */
                uint32_t n = barrier;
                for (uint32_t i = barrier + 1; i < m->count; ++i)
                    if (m->stack[i].kind == C_CAPTURE || m->stack[i].kind == C_REGISTER)
                        m->stack[n++] = m->stack[i];
                m->count = n;
                barrier = b.c;
                pos = b.b;
                pc = end;
            }
            else
            {
                /* A negative look matched: undo all back to it, then fail */
                while (m->count > barrier)
                {
                    choice_t c = m->stack[--m->count];
                    if (c.kind == C_CAPTURE)
                        m->captures[c.a] = (int32_t)c.b;
                    else if (c.kind == C_REGISTER)
                        m->registers[c.a] = (int32_t)c.b;
                }
                barrier = b.c;
                ok = false;
            }
            break;
        }
        case I_LOOP_CHAR:
        {
            uint32_t min = ins[1], max = ins[2], length = ins[3];
            const uint32_t *atom = ins + 4;
            uint32_t count = 0, least = pos;
            while (count < max)
            {
                int64_t r = match_one(m, atom, pos);
                if (r < 0)
                    break;
                pos = (uint32_t)r;
                if (++count == min)
                    least = pos;
            }
            if (count < min)
            {
                ok = false;
                break;
            }
            pc += 4 + length;
            if (pos > least && !push(m, C_GIVE_BACK, pc, pos, least))
                return -2;
            break;
        }
        case I_REPEAT_INIT:
            if (!push(m, C_REGISTER, ins[1], (uint32_t)m->registers[ins[1]], 0) ||
                !push(m, C_REGISTER, ins[1] + 1, (uint32_t)m->registers[ins[1] + 1], 0))
                return -2;
            m->registers[ins[1]] = 0;
            m->registers[ins[1] + 1] = -1;
            pc += 2;
            break;
        case I_REPEAT:
        {
            uint32_t count = (uint32_t)m->registers[ins[1]];
            uint32_t min = ins[2], max = ins[3];
            if (count < min)
                pc += 6;
            else if (count >= max)
                pc = ins[5];
            else if (ins[4])
            {
                if (!push(m, C_BRANCH, ins[5], pos, 0))
                    return -2;
                pc += 6;
            }
            else
            {
                if (!push(m, C_BRANCH, pc + 6, pos, 0))
                    return -2;
                pc = ins[5];
            }
            break;
        }
        case I_REPEAT_ENTER:
        {
            uint32_t r = ins[1];
            if (!push(m, C_REGISTER, r, (uint32_t)m->registers[r], 0) ||
                !push(m, C_REGISTER, r + 1, (uint32_t)m->registers[r + 1], 0))
                return -2;
            m->registers[r] += 1;
            m->registers[r + 1] = (int32_t)pos;
            pc += 2;
            break;
        }
        case I_REPEAT_END:
        {
            uint32_t r = ins[1];
            if ((uint32_t)m->registers[r] > ins[2] && m->registers[r + 1] == (int32_t)pos)
                ok = false;
            else
                pc = ins[3];
            break;
        }
        default:
            return -1;
        }
        if (ok)
            continue;
        /* Back to the last choice */
        for (;;)
        {
            if (!m->count)
                return 0;
            if (!--m->steps)
            {
                m->steps = 100000;
                if (regexp_interrupted(m->js))
                    return -1;
            }
            choice_t c = m->stack[--m->count];
            if (c.kind == C_BRANCH)
            {
                pc = c.a;
                pos = c.b;
                break;
            }
            if (c.kind == C_CAPTURE)
                m->captures[c.a] = (int32_t)c.b;
            else if (c.kind == C_REGISTER)
                m->registers[c.a] = (int32_t)c.b;
            else if (c.kind == C_GIVE_BACK)
            {
                uint32_t width;
                char_before(m, c.b, &width);
                uint32_t p = c.b - width;
                if (p < c.c)
                    p = c.c;
                if (p > c.c)
                    m->stack[m->count++] = (choice_t){C_GIVE_BACK, c.a, p, c.c};
                pc = c.a;
                pos = p;
                break;
            }
            else if (c.kind == C_BARRIER)
            {
                barrier = c.c;
                uint32_t kind = c.a & 3;
                if (kind == 1 || kind == 3)
                {
                    /* The negative look found nothing: it holds */
                    pc = c.a >> 2;
                    pos = c.b;
                    break;
                }
            }
        }
    }
}

/* Matches from index: 1 with captures (2 per group, -1 for none), 0 none, -1 thrown */
int regexp_match(js_t *js, value_t program, value_t subject, uint32_t index, int32_t *captures)
{
    blob_t *b = pointer_of(program);
    uint32_t flags = b->words[0], groups = b->words[1], registers = b->words[2];
    const uint32_t *code = b->words + RE_HEADER;
    string_t *s = str_flat(js, subject);
    if (!s)
    {
        js_throw_memory(js);
        return -1;
    }
    machine_t m;
    memset(&m, 0, sizeof(m));
    m.s = s;
    m.length = s->length;
    m.wide = (s->cell.bits & STRING_WIDE) != 0;
    m.unicode = (flags & (RE_UNICODE | RE_SETS)) != 0;
    m.icase = (flags & RE_IGNORE_CASE) != 0;
    m.captures = captures;
    m.js = js;
    m.steps = 100000;
    int32_t local_registers[32];
    m.registers = registers <= 32 ? local_registers : heap_alloc(registers * 4u);
    if (!m.registers)
    {
        js_throw_memory(js);
        return -1;
    }
    for (uint32_t i = 0; i < registers; ++i)
        m.registers[i] = 0;
    int result = 0;
    bool sticky = (flags & RE_STICKY) != 0;
    /* A literal first character skips the places that cannot match */
    bool first_literal = code[0] == I_CHAR && !m.icase && code[1] < 0x10000;
    for (uint32_t at = index; at <= m.length; ++at)
    {
        if (first_literal && !sticky)
        {
            while (at < m.length && unit(&m, at) != code[1])
                ++at;
            if (at >= m.length)
                break;
        }
        result = run_at(&m, code, at, groups);
        if (result != 0 || sticky)
            break;
        /* With u, not inside a pair */
        if (m.unicode && at + 1 < m.length && unit(&m, at) >= 0xD800 && unit(&m, at) <= 0xDBFF &&
            unit(&m, at + 1) >= 0xDC00 && unit(&m, at + 1) <= 0xDFFF)
            ++at;
    }
    if (m.registers != local_registers)
        heap_free(m.registers);
    heap_free(m.stack);
    if (result == -2)
    {
        js_throw_error(js, ERR_RANGE, "Maximum call stack size exceeded");
        return -1;
    }
    if (result < 0 && !js->throwing)
        js_throw_error(js, ERR_ERROR, "Script stopped: it ran too long");
    return result;
}

bool regexp_interrupted(js_t *js)
{
    return js_check_time(js) < 0;
}

/* Early errors of literals: the pattern is compiled once to see that it is valid */
void regexp_check(parser_t *p, node_t *n)
{
    int flags = regexp_parse_flags(p->js, n->value2);
    if (flags < 0)
        parse_error(p, n->start, "Invalid regular expression flags");
    value_t program, names;
    const char *message;
    if (!regexp_compile(p->js, n->value, flags, &program, &names, &message))
        parse_error(p, n->start, "Invalid regular expression: /%v/: %s", n->value, message);
}
