#include "js/parse.h"
#include "lib/heap.h"

/* The lexer reads UTF-8 and hands out one token at a time. Regular expressions and the parts
   of templates after } depend on the grammar, so the parser asks for them. */

static const char *const keywords[K_COUNT] = {
    0,           "await",   "break",   "case",     "catch",     "class",  "const",  "continue",
    "debugger",  "default", "delete",  "do",       "else",      "enum",   "export", "extends",
    "false",     "finally", "for",     "function", "if",        "import", "in",     "instanceof",
    "new",       "null",    "return",  "super",    "switch",    "this",   "throw",  "true",
    "try",       "typeof",  "var",     "void",     "while",     "with",   "yield",  "implements",
    "interface", "let",     "package", "private",  "protected", "public", "static"};

static uint32_t peek_char(parser_t *p, uint32_t at, uint32_t *next)
{
    if (at >= p->length)
    {
        *next = at;
        return 0xFFFFFFFFu;
    }
    if (p->source[at] < 0x80)
    {
        *next = at + 1;
        return p->source[at];
    }
    uint32_t i = at;
    uint32_t c = utf8_decode(p->source, p->length, &i);
    *next = i;
    return c;
}

static bool line_terminator(uint32_t c)
{
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

static bool space(uint32_t c)
{
    if (c == ' ' || c == '\t' || c == 0x0B || c == 0x0C || c == 0xA0 || c == 0xFEFF)
        return true;
    if (c < 0x1680)
        return false;
    return c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000;
}

static bool id_start(uint32_t c)
{
    if (c < 0x80)
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_';
    return unicode_id_start(c);
}

static bool id_part(uint32_t c)
{
    if (c < 0x80)
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '$' || c == '_';
    return c == 0x200C || c == 0x200D || unicode_id_continue(c);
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

/* Lines and columns of offsets, from a table of where lines start made when first needed */
uint32_t lex_line(parser_t *p, uint32_t at, uint32_t *column)
{
    if (!p->line_starts)
    {
        uint32_t count = 1;
        for (uint32_t i = 0; i < p->length; ++i)
        {
            uint8_t c = p->source[i];
            if (c == '\n' || (c == '\r' && !(i + 1 < p->length && p->source[i + 1] == '\n')))
                ++count;
        }
        uint32_t *starts = heap_alloc(count * 4u);
        if (!starts)
        {
            if (column)
                *column = 1;
            return 1;
        }
        uint32_t n = 0;
        starts[n++] = 0;
        for (uint32_t i = 0; i < p->length; ++i)
        {
            uint8_t c = p->source[i];
            if (c == '\n' || (c == '\r' && !(i + 1 < p->length && p->source[i + 1] == '\n')))
                starts[n++] = i + 1;
        }
        p->line_starts = starts;
        p->line_count = n;
    }
    uint32_t low = 0, high = p->line_count;
    while (high - low > 1)
    {
        uint32_t middle = (low + high) / 2;
        if (p->line_starts[middle] <= at)
            low = middle;
        else
            high = middle;
    }
    if (column)
    {
        /* Columns count characters, not bytes */
        uint32_t c = 1, from = p->line_starts[low];
        bool known = p->column_value && p->column_line == low;
        if (known && p->column_at <= at)
        {
            c = p->column_value;
            from = p->column_at;
        }
        else if (known && p->column_at - at < at - from)
        {
            /* back from the last one */
            c = p->column_value;
            for (uint32_t i = at; i < p->column_at; ++i)
                if ((p->source[i] & 0xC0) != 0x80)
                    --c;
            from = at;
        }
        for (uint32_t i = from; i < at && i < p->length; ++i)
            if ((p->source[i] & 0xC0) != 0x80)
                ++c;
        *column = c;
        p->column_line = low;
        p->column_at = at < p->length ? at : p->length;
        p->column_value = c;
    }
    return low + (p->input->line ? p->input->line : 1);
}

/* Comments and spaces; true when a line ended among them */
static bool skip_space(parser_t *p)
{
    bool newline = false;
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (space(c))
        {
            p->at = next;
            continue;
        }
        if (line_terminator(c))
        {
            p->at = next;
            newline = true;
            /* --> at the start of a line is a comment in scripts */
            uint32_t i = p->at;
            while (i < p->length && (p->source[i] == ' ' || p->source[i] == '\t'))
                ++i;
            if (!p->module && i + 2 < p->length && p->source[i] == '-' && p->source[i + 1] == '-' &&
                p->source[i + 2] == '>')
            {
                p->at = i + 3;
                while (p->at < p->length)
                {
                    uint32_t n, d = peek_char(p, p->at, &n);
                    if (line_terminator(d))
                        break;
                    p->at = n;
                }
            }
            continue;
        }
        if (c == '/' && p->at + 1 < p->length && p->source[p->at + 1] == '/')
        {
            p->at += 2;
            while (p->at < p->length)
            {
                uint32_t n, d = peek_char(p, p->at, &n);
                if (line_terminator(d))
                    break;
                p->at = n;
            }
            continue;
        }
        if (c == '/' && p->at + 1 < p->length && p->source[p->at + 1] == '*')
        {
            uint32_t start = p->at;
            p->at += 2;
            for (;;)
            {
                if (p->at >= p->length)
                    parse_error(p, start, "Unterminated comment");
                if (p->source[p->at] == '*' && p->at + 1 < p->length && p->source[p->at + 1] == '/')
                {
                    p->at += 2;
                    break;
                }
                uint32_t n, d = peek_char(p, p->at, &n);
                if (line_terminator(d))
                    newline = true;
                p->at = n;
            }
            continue;
        }
        if (c == '<' && !p->module && p->at + 3 < p->length && p->source[p->at + 1] == '!' &&
            p->source[p->at + 2] == '-' && p->source[p->at + 3] == '-')
        {
            while (p->at < p->length)
            {
                uint32_t n, d = peek_char(p, p->at, &n);
                if (line_terminator(d))
                    break;
                p->at = n;
            }
            continue;
        }
        return newline;
    }
}

/* \uXXXX and \u{X...}; at is after the backslash */
static uint32_t unicode_escape(parser_t *p, uint32_t *at)
{
    uint32_t i = *at;
    if (i >= p->length || p->source[i] != 'u')
        parse_error(p, i, "Invalid Unicode escape sequence");
    ++i;
    uint32_t value = 0;
    if (i < p->length && p->source[i] == '{')
    {
        ++i;
        uint32_t digits = 0;
        while (i < p->length && p->source[i] != '}')
        {
            int h = hex_value(p->source[i]);
            if (h < 0)
                parse_error(p, i, "Invalid Unicode escape sequence");
            value = value * 16 + (uint32_t)h;
            if (value > 0x10FFFF)
                parse_error(p, i, "Undefined Unicode code-point");
            ++i;
            ++digits;
        }
        if (i >= p->length || !digits)
            parse_error(p, *at, "Invalid Unicode escape sequence");
        ++i;
    }
    else
    {
        for (int k = 0; k < 4; ++k)
        {
            int h = i < p->length ? hex_value(p->source[i]) : -1;
            if (h < 0)
                parse_error(p, *at, "Invalid Unicode escape sequence");
            value = value * 16 + (uint32_t)h;
            ++i;
        }
    }
    *at = i;
    return value;
}

/* Builders parse_error frees when it jumps out of the function that fills them */
static void hold(parser_t *p, builder_t *a, builder_t *b)
{
    p->held[0] = a;
    p->held[1] = b;
}

static void read_identifier(parser_t *p, token_t *t, bool private_name)
{
    builder_t b;
    bool plain = true;
    uint32_t start = p->at;
    builder_init(p->js, &b);
    hold(p, &b, 0);
    if (private_name)
        builder_unit(&b, '#'); /* #x, unlike x */
    bool first = true;
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (c == '\\')
        {
            uint32_t at = p->at + 1;
            c = unicode_escape(p, &at);
            if (first ? !id_start(c) : !id_part(c))
                parse_error(p, p->at, "Invalid Unicode escape sequence");
            if (plain)
            {
                /* What came before was plain: copy it */
                for (uint32_t i = start; i < p->at; ++i)
                    builder_unit(&b, p->source[i]);
                plain = false;
            }
            builder_code_point(&b, c);
            p->at = at;
            t->escaped = true;
        }
        else if (first ? id_start(c) : id_part(c))
        {
            if (!plain)
                builder_code_point(&b, c);
            p->at = next;
        }
        else
            break;
        first = false;
    }
    if (first)
        parse_error(p, start, "Invalid or unexpected token");
    hold(p, 0, 0); /* b is freed below */
    value_t name;
    if (plain)
    {
        builder_free(&b);
        name = private_name
                   ? atom_utf8(p->js, (const char *)p->source + start - 1, p->at - start + 1)
                   : atom_utf8(p->js, (const char *)p->source + start, p->at - start);
    }
    else
    {
        name = builder_finish(&b);
        if (name != V_EXCEPTION)
            name = atom_of(p->js, name);
    }
    if (name == V_EXCEPTION)
        parse_error(p, start, "Out of memory");
    t->value = name;
    t->keyword = K_NONE;
    if (private_name)
        return;
    /* Keywords */
    string_t *s = string_of(name);
    if (s->length >= 2 && s->length <= 10 && !(s->cell.bits & STRING_WIDE))
        for (int k = 1; k < K_COUNT; ++k)
        {
            const char *w = keywords[k];
            uint32_t i = 0;
            while (w[i] && i < s->length && w[i] == (char)s->u.narrow[i])
                ++i;
            if (!w[i] && i == s->length)
            {
                t->keyword = k;
                break;
            }
        }
}

static void numeric_separator_error(parser_t *p, uint32_t at)
{
    parse_error(p, at, "Numeric separators are not allowed here");
}

/* Digits of a radix with separators into text; returns how many digits */
static uint32_t read_digits(parser_t *p, uint32_t radix, char *text, uint32_t *n, uint32_t room,
                            bool separators)
{
    uint32_t count = 0;
    bool last_separator = false;
    while (p->at < p->length)
    {
        uint8_t c = p->source[p->at];
        if (c == '_' && separators)
        {
            if (!count || last_separator)
                numeric_separator_error(p, p->at);
            last_separator = true;
            ++p->at;
            continue;
        }
        int v = hex_value(c);
        if (v < 0 || (uint32_t)v >= radix)
            break;
        if (*n + 1 < room)
            text[(*n)++] = (char)c;
        else
            parse_error(p, p->at, "Number too long");
        ++count;
        last_separator = false;
        ++p->at;
    }
    if (last_separator)
        numeric_separator_error(p, p->at - 1);
    return count;
}

#define NUMBER_ROOM 2048u

static void read_number(parser_t *p, token_t *t)
{
    uint32_t start = p->at;
    char text[NUMBER_ROOM];
    uint32_t n = 0;
    uint8_t c = p->source[p->at];
    uint32_t radix = 10;
    bool bigint = false, legacy = false;
    if (c == '0' && p->at + 1 < p->length)
    {
        uint8_t d = p->source[p->at + 1] | 0x20;
        if (d == 'x')
            radix = 16;
        else if (d == 'o')
            radix = 8;
        else if (d == 'b')
            radix = 2;
        else if (p->source[p->at + 1] >= '0' && p->source[p->at + 1] <= '9')
            legacy = true;
    }
    if (radix != 10)
    {
        p->at += 2;
        if (!read_digits(p, radix, text, &n, NUMBER_ROOM, true))
            parse_error(p, start, "Invalid or unexpected token");
        if (p->at < p->length && p->source[p->at] == 'n')
        {
            ++p->at;
            bigint = true;
        }
        text[n] = '\0';
        if (bigint)
        {
            value_t s = str_latin1(p->js, (const uint8_t *)p->source + start, p->at - 1 - start);
            t->type = T_BIGINT;
            t->value = s == V_EXCEPTION ? s : bigint_parse(p->js, s, true);
        }
        else
        {
            uint32_t used;
            t->type = T_NUMBER;
            t->value = v_number(num_parse_radix(text, n, radix, &used));
        }
    }
    else if (legacy)
    {
        /* 010 is octal; 019 is decimal; both only in sloppy code */
        ++p->at;
        uint32_t digits_start = p->at;
        bool octal = true;
        while (p->at < p->length && p->source[p->at] >= '0' && p->source[p->at] <= '9')
        {
            if (p->source[p->at] >= '8')
                octal = false;
            if (n + 1 < NUMBER_ROOM)
                text[n++] = (char)p->source[p->at];
            ++p->at;
        }
        t->octal = true;
        if (p->strict)
            parse_error(p, start,
                        octal ? "Octal literals are not allowed in strict mode"
                              : "Decimals with leading zeros are not allowed in strict mode");
        if (octal)
        {
            uint32_t used;
            t->type = T_NUMBER;
            t->value = v_number(num_parse_radix(text, n, 8, &used));
        }
        else
        {
            p->at = digits_start - 1;
            n = 0;
            goto decimal;
        }
        (void)digits_start;
    }
    else
    {
    decimal:;
        uint32_t whole = 0;
        if (p->source[p->at] != '.')
            whole = read_digits(p, 10, text, &n, NUMBER_ROOM, !t->octal);
        bool fraction = false, exponent = false;
        if (p->at < p->length && p->source[p->at] == 'n' && !t->octal)
        {
            ++p->at;
            text[n] = '\0';
            value_t s = str_latin1(p->js, (const uint8_t *)text, n);
            t->type = T_BIGINT;
            t->value = s == V_EXCEPTION ? s : bigint_parse(p->js, s, true);
            goto done;
        }
        if (p->at < p->length && p->source[p->at] == '.')
        {
            fraction = true;
            text[n++] = '.';
            ++p->at;
            if (p->at < p->length && p->source[p->at] == '_')
                numeric_separator_error(p, p->at);
            uint32_t f = read_digits(p, 10, text, &n, NUMBER_ROOM, true);
            if (!whole && !f)
                parse_error(p, start, "Invalid or unexpected token");
        }
        if (p->at < p->length && (p->source[p->at] | 0x20) == 'e')
        {
            exponent = true;
            text[n++] = 'e';
            ++p->at;
            if (p->at < p->length && (p->source[p->at] == '+' || p->source[p->at] == '-'))
                text[n++] = (char)p->source[p->at++];
            if (!read_digits(p, 10, text, &n, NUMBER_ROOM, true))
                parse_error(p, start, "Invalid or unexpected token");
        }
        (void)fraction;
        (void)exponent;
        text[n] = '\0';
        uint32_t used;
        t->type = T_NUMBER;
        t->value = v_number(num_parse(text, n, &used));
    }
done:
    if (t->value == V_EXCEPTION)
        parse_error(p, start, "Out of memory");
    /* 3in and 3x are errors */
    uint32_t next, after = peek_char(p, p->at, &next);
    if (after != 0xFFFFFFFFu &&
        (id_start(after) || after == '\\' || (after >= '0' && after <= '9')))
        parse_error(p, p->at, "Invalid or unexpected token");
}

/* An escape in a string or template after the backslash. Returns false for an escape that
   is invalid in templates (their cooked value becomes undefined); strings throw. */
static bool read_escape(parser_t *p, builder_t *b, bool template, token_t *t)
{
    uint32_t start = p->at - 1;
    uint32_t next, c = peek_char(p, p->at, &next);
    if (c == 0xFFFFFFFFu)
        parse_error(p, start, "Invalid or unexpected token");
    p->at = next;
    switch (c)
    {
    case 'n':
        builder_unit(b, '\n');
        return true;
    case 't':
        builder_unit(b, '\t');
        return true;
    case 'r':
        builder_unit(b, '\r');
        return true;
    case 'b':
        builder_unit(b, '\b');
        return true;
    case 'f':
        builder_unit(b, '\f');
        return true;
    case 'v':
        builder_unit(b, '\v');
        return true;
    case '\r':
        if (p->at < p->length && p->source[p->at] == '\n')
            ++p->at;
        return true;
    case '\n':
    case 0x2028:
    case 0x2029:
        return true;
    case 'x':
    {
        int h1 = p->at < p->length ? hex_value(p->source[p->at]) : -1;
        int h2 = p->at + 1 < p->length ? hex_value(p->source[p->at + 1]) : -1;
        if (h1 < 0 || h2 < 0)
        {
            if (template)
                return false;
            parse_error(p, start, "Invalid hexadecimal escape sequence");
        }
        p->at += 2;
        builder_unit(b, (uint16_t)(h1 * 16 + h2));
        return true;
    }
    case 'u':
    {
        p->at = start + 1;
        if (template)
        {
            /* Check first, so that a bad escape does not throw */
            uint32_t i = p->at + 1;
            bool ok = true;
            if (i < p->length && p->source[i] == '{')
            {
                uint32_t value = 0, digits = 0;
                ++i;
                while (i < p->length && hex_value(p->source[i]) >= 0 && value <= 0x10FFFF)
                    value = value * 16 + (uint32_t)hex_value(p->source[i++]), ++digits;
                ok = digits && i < p->length && p->source[i] == '}' && value <= 0x10FFFF;
            }
            else
                for (int k = 0; k < 4 && ok; ++k, ++i)
                    ok = i < p->length && hex_value(p->source[i]) >= 0;
            if (!ok)
            {
                p->at = start + 2;
                return false;
            }
        }
        uint32_t value = unicode_escape(p, &p->at);
        builder_code_point(b, value);
        return true;
    }
    default:
        if (c >= '0' && c <= '9')
        {
            uint32_t next_digit = p->at < p->length ? p->source[p->at] : 0;
            if (c == '0' && !(next_digit >= '0' && next_digit <= '9'))
            {
                builder_unit(b, 0);
                return true;
            }
            if (template)
                return false;
            if (c >= '8')
            {
                t->octal = true;
                if (p->strict)
                    parse_error(p, start, "\\%c is not allowed in strict mode", (int)c);
                builder_unit(b, (uint16_t)c);
                return true;
            }
            /* Legacy octal: up to 377 */
            uint32_t value = c - '0';
            if (next_digit >= '0' && next_digit <= '7')
            {
                value = value * 8 + (next_digit - '0');
                ++p->at;
                uint32_t third = p->at < p->length ? p->source[p->at] : 0;
                if (c <= '3' && third >= '0' && third <= '7')
                {
                    value = value * 8 + (third - '0');
                    ++p->at;
                }
            }
            t->octal = true;
            if (p->strict)
                parse_error(p, start, "Octal escape sequences are not allowed in strict mode");
            builder_unit(b, (uint16_t)value);
            return true;
        }
        builder_code_point(b, c);
        return true;
    }
}

static void read_string(parser_t *p, token_t *t)
{
    uint32_t start = p->at;
    uint8_t quote = p->source[p->at++];
    builder_t b;
    builder_init(p->js, &b);
    hold(p, &b, 0); /* read_escape may fail too */
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (c == 0xFFFFFFFFu || c == '\n' || c == '\r')
            parse_error(p, start, "Invalid or unexpected token");
        p->at = next;
        if (c == quote)
            break;
        if (c == '\\')
            read_escape(p, &b, false, t);
        else
            builder_code_point(&b, c);
    }
    hold(p, 0, 0);
    t->type = T_STRING;
    t->value = builder_finish(&b);
    if (t->value == V_EXCEPTION)
        parse_error(p, start, "Out of memory");
}

/* A part of a template from after ` or } to after ` or ${ */
static void read_template(parser_t *p, token_t *t)
{
    uint32_t start = p->at;
    builder_t cooked, raw;
    builder_init(p->js, &cooked);
    builder_init(p->js, &raw);
    hold(p, &cooked, &raw);
    bool valid = true;
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (c == 0xFFFFFFFFu)
            parse_error(p, start, "Unterminated template literal");
        if (c == '`')
        {
            p->at = next;
            t->template_tail = true;
            break;
        }
        if (c == '$' && p->at + 1 < p->length && p->source[p->at + 1] == '{')
        {
            p->at += 2;
            t->template_tail = false;
            break;
        }
        if (c == '\\')
        {
            uint32_t escape_start = p->at;
            p->at = next;
            if (!read_escape(p, &cooked, true, t))
            {
                valid = false;
                /* Skip what remains of the bad escape: the raw text keeps it */
            }
            /* Raw: the source, with line terminators made \n */
            for (uint32_t i = escape_start; i < p->at; ++i)
            {
                uint8_t r = p->source[i];
                if (r == '\r')
                {
                    builder_unit(&raw, '\n');
                    if (i + 1 < p->at && p->source[i + 1] == '\n')
                        ++i;
                }
                else if (r < 0x80)
                    builder_unit(&raw, r);
                else
                {
                    uint32_t k = i;
                    builder_code_point(&raw, utf8_decode(p->source, p->length, &k));
                    i = k - 1;
                }
            }
            continue;
        }
        p->at = next;
        if (c == '\r')
        {
            if (p->at < p->length && p->source[p->at] == '\n')
                ++p->at;
            c = '\n';
        }
        builder_code_point(&cooked, c);
        builder_code_point(&raw, c);
    }
    hold(p, 0, 0);
    t->type = T_TEMPLATE;
    t->raw = builder_finish(&raw);
    if (valid)
        t->value = builder_finish(&cooked);
    else
    {
        builder_free(&cooked);
        t->value = V_UNDEFINED;
    }
    if (t->value == V_EXCEPTION || t->raw == V_EXCEPTION)
        parse_error(p, start, "Out of memory");
}

static int punctuator(parser_t *p)
{
    const uint8_t *s = p->source + p->at;
    uint32_t left = p->length - p->at;
#define AT(i) (left > (i) ? s[i] : 0)
    uint8_t c = s[0];
    int type = c;
    uint32_t n = 1;
    switch (c)
    {
    case '=':
        if (AT(1) == '>')
            type = T_ARROW, n = 2;
        else if (AT(1) == '=')
            type = AT(2) == '=' ? (n = 3, T_STRICT_EQ) : (n = 2, T_EQ);
        break;
    case '!':
        if (AT(1) == '=')
            type = AT(2) == '=' ? (n = 3, T_STRICT_NE) : (n = 2, T_NE);
        break;
    case '<':
        if (AT(1) == '<')
            type = AT(2) == '=' ? (n = 3, T_ASSIGN_SHL) : (n = 2, T_SHL);
        else if (AT(1) == '=')
            type = T_LE, n = 2;
        break;
    case '>':
        if (AT(1) == '>')
        {
            if (AT(2) == '>')
                type = AT(3) == '=' ? (n = 4, T_ASSIGN_SHR) : (n = 3, T_SHR);
            else
                type = AT(2) == '=' ? (n = 3, T_ASSIGN_SAR) : (n = 2, T_SAR);
        }
        else if (AT(1) == '=')
            type = T_GE, n = 2;
        break;
    case '&':
        if (AT(1) == '&')
            type = AT(2) == '=' ? (n = 3, T_ASSIGN_AND) : (n = 2, T_AND);
        else if (AT(1) == '=')
            type = T_ASSIGN_BITAND, n = 2;
        break;
    case '|':
        if (AT(1) == '|')
            type = AT(2) == '=' ? (n = 3, T_ASSIGN_OR) : (n = 2, T_OR);
        else if (AT(1) == '=')
            type = T_ASSIGN_BITOR, n = 2;
        break;
    case '?':
        if (AT(1) == '?')
            type = AT(2) == '=' ? (n = 3, T_ASSIGN_NULLISH) : (n = 2, T_NULLISH);
        else if (AT(1) == '.' && !(AT(2) >= '0' && AT(2) <= '9'))
            type = T_OPTIONAL, n = 2;
        break;
    case '+':
        if (AT(1) == '+')
            type = T_INC, n = 2;
        else if (AT(1) == '=')
            type = T_ASSIGN_ADD, n = 2;
        break;
    case '-':
        if (AT(1) == '-')
            type = T_DEC, n = 2;
        else if (AT(1) == '=')
            type = T_ASSIGN_SUB, n = 2;
        break;
    case '*':
        if (AT(1) == '*')
            type = AT(2) == '=' ? (n = 3, T_ASSIGN_POW) : (n = 2, T_POW);
        else if (AT(1) == '=')
            type = T_ASSIGN_MUL, n = 2;
        break;
    case '/':
        if (AT(1) == '=')
            type = T_ASSIGN_DIV, n = 2;
        break;
    case '%':
        if (AT(1) == '=')
            type = T_ASSIGN_MOD, n = 2;
        break;
    case '^':
        if (AT(1) == '=')
            type = T_ASSIGN_BITXOR, n = 2;
        break;
    case '.':
        if (AT(1) == '.' && AT(2) == '.')
            type = T_ELLIPSIS, n = 3;
        break;
    case '{':
    case '}':
    case '(':
    case ')':
    case '[':
    case ']':
    case ';':
    case ',':
    case '~':
    case ':':
        break;
    default:
        return -1;
    }
#undef AT
    p->at += n;
    return type;
}

static void scan(parser_t *p, token_t *t)
{
    t->newline_before = skip_space(p);
    t->escaped = false;
    t->octal = false;
    t->keyword = K_NONE;
    t->value = V_UNDEFINED;
    t->raw = V_UNDEFINED;
    t->start = p->at;
    if (p->at >= p->length)
    {
        t->type = T_EOF;
        t->end = p->at;
        return;
    }
    uint32_t next, c = peek_char(p, p->at, &next);
    if (id_start(c) || c == '\\')
    {
        t->type = T_IDENT;
        read_identifier(p, t, false);
    }
    else if (c == '#')
    {
        ++p->at;
        t->type = T_PRIVATE;
        read_identifier(p, t, true);
    }
    else if ((c >= '0' && c <= '9') || (c == '.' && p->at + 1 < p->length &&
                                        p->source[p->at + 1] >= '0' && p->source[p->at + 1] <= '9'))
        read_number(p, t);
    else if (c == '"' || c == '\'')
        read_string(p, t);
    else if (c == '`')
    {
        ++p->at;
        read_template(p, t);
    }
    else
    {
        int type = punctuator(p);
        if (type < 0)
            parse_error(p, p->at, "Invalid or unexpected token");
        t->type = type;
    }
    t->end = p->at;
}

void lex_init(parser_t *p)
{
    p->at = 0;
    /* A hashbang line */
    if (p->length >= 2 && p->source[0] == '#' && p->source[1] == '!')
        while (p->at < p->length && p->source[p->at] != '\n' && p->source[p->at] != '\r')
            ++p->at;
    p->token.type = T_EOF;
    lex_next(p);
}

void lex_next(parser_t *p)
{
    p->previous = p->token;
    scan(p, &p->token);
}

int lex_peek(parser_t *p, token_t *out)
{
    uint32_t at = p->at;
    scan(p, out);
    p->at = at;
    return out->type;
}

bool lex_peek_newline(parser_t *p)
{
    token_t t;
    lex_peek(p, &t);
    return t.newline_before;
}

void lex_regexp(parser_t *p)
{
    token_t *t = &p->token;
    uint32_t start = t->start;
    p->at = start + 1;
    bool in_class = false;
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (c == 0xFFFFFFFFu || line_terminator(c))
            parse_error(p, start, "Invalid regular expression: missing /");
        p->at = next;
        if (c == '\\')
        {
            c = peek_char(p, p->at, &next);
            if (c == 0xFFFFFFFFu || line_terminator(c))
                parse_error(p, start, "Invalid regular expression: missing /");
            p->at = next;
        }
        else if (c == '[')
            in_class = true;
        else if (c == ']')
            in_class = false;
        else if (c == '/' && !in_class)
            break;
    }
    uint32_t body_end = p->at - 1;
    uint32_t flags_start = p->at;
    for (;;)
    {
        uint32_t next, c = peek_char(p, p->at, &next);
        if (c == '\\')
            parse_error(p, p->at, "Invalid regular expression flags");
        if (c == 0xFFFFFFFFu || !id_part(c))
            break;
        p->at = next;
    }
    t->type = T_REGEXP;
    t->value = str_new(p->js, (const char *)p->source + start + 1, body_end - start - 1);
    t->raw = str_new(p->js, (const char *)p->source + flags_start, p->at - flags_start);
    if (t->value == V_EXCEPTION || t->raw == V_EXCEPTION)
        parse_error(p, start, "Out of memory");
    t->end = p->at;
}

void lex_template_more(parser_t *p)
{
    token_t *t = &p->token;
    p->at = t->start + 1;
    t->octal = false;
    read_template(p, t);
    t->end = p->at;
}
