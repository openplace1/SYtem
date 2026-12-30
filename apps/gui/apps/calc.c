#include "ui.h"

/* /GUI/Apps/Calculator.bin: a calculator. Standard mode works with decimal numbers of 16 digits
   (kept to 18 inside, with exponents for very large and small results); Programmer mode with
   whole numbers of 8 to 64 bits shown in hexadecimal, decimal, octal and binary, with bit
   operations and a keypad of bits. There is no floating point in programs, so the numbers are
   made of 64-bit whole numbers and powers of ten. */

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Calculator",
    .keys = "abcdefg",
    .colors = {0x1E242Eu, 0x3A4250u, 0xC8E6C9u, 0x2E4A30u, 0xE6E9EFu, 0xF29D38u, 0x2F81F7u},
    .pixels = {
        "                                ",
        "                                ",
        "      aaaaaaaaaaaaaaaaaaaa      ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbaaaaaaaaaaaaaaaabba     ",
        "     abbaccccccccccccccabba     ",
        "     abbaccccccccccccccabba     ",
        "     abbaccccccdddddddcabba     ",
        "     abbaccccccccccccccabba     ",
        "     abbaaaaaaaaaaaaaaaabba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbeeebeeebeeebfffbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "     abbeeebeeebeeebgggbbba     ",
        "     abbeeebeeebeeebgggbbba     ",
        "     abbeeebeeebeeebgggbbba     ",
        "     abbbbbbbbbbbbbbbbbbbba     ",
        "      aaaaaaaaaaaaaaaaaaaa      ",
        "                                ",
        "                                ",
    },
};

#define DIGITS 16
#define LIMIT 1000000000000000000ull /* 10^18: mantissas stay below it */
#define CONFIG "/GUI/CALC.CFG"

/* Decimal numbers: (neg ? -1 : 1) * m * 10^e */
typedef struct
{
    bool neg;
    uint64_t m;
    int e;
} dec_t;

static uint32_t divl(uint32_t high, uint32_t low, uint32_t divisor, uint32_t *rem)
{
    uint32_t quotient;
    uint32_t remainder;
    __asm__("divl %4" : "=a"(quotient), "=d"(remainder) : "0"(low), "1"(high), "rm"(divisor) : "cc");
    *rem = remainder;
    return quotient;
}

static uint64_t div_small(uint64_t n, uint32_t divisor, uint32_t *rem)
{
    uint32_t high = (uint32_t)(n >> 32);
    uint32_t r = high % divisor;
    uint32_t low = divl(r, (uint32_t)n, divisor, &r);
    if (rem)
        *rem = r;
    return (uint64_t)(high / divisor) << 32 | low;
}

static uint64_t udivmod(uint64_t n, uint64_t d, uint64_t *rem)
{
    uint64_t q = 0;
    uint64_t r = 0;
    for (int i = 63; i >= 0; --i)
    {
        bool carry = (r >> 63) != 0;
        r = r << 1 | (n >> i & 1u);
        if (carry || r >= d)
        {
            r -= d;
            q |= 1ull << i;
        }
    }
    if (rem)
        *rem = r;
    return q;
}

static int digit_count(uint64_t m)
{
    int n = 1;
    uint64_t power = 10;
    while (n < 19 && m >= power)
    {
        ++n;
        power *= 10;
    }
    return n;
}

static const dec_t zero = {false, 0, 0};

/* Brings m under LIMIT, rounding on the last dropped digit, and drops trailing zeros. */
static dec_t tidy(bool neg, uint64_t m, int e, uint32_t last)
{
    while (m >= LIMIT)
    {
        m = div_small(m, 10, &last);
        ++e;
    }
    if (last >= 5 && ++m >= LIMIT)
    {
        m = div_small(m, 10, 0);
        ++e;
    }
    uint32_t r = 0;
    while (m)
    {
        uint64_t q = div_small(m, 10, &r);
        if (r)
            break;
        m = q;
        ++e;
    }
    return m ? (dec_t){neg, m, e} : zero;
}

static dec_t dec_add(dec_t a, dec_t b)
{
    if (!a.m)
        return b;
    if (!b.m)
        return a;
    if (a.e < b.e)
    {
        dec_t swap = a;
        a = b;
        b = swap;
    }
    while (a.e > b.e && a.m < LIMIT / 10)
    {
        a.m *= 10;
        --a.e;
    }
    uint32_t last = 0;
    while (b.e < a.e && b.m)
    {
        b.m = div_small(b.m, 10, &last);
        ++b.e;
    }
    if (a.neg == b.neg)
        return tidy(a.neg, a.m + b.m, a.e, last);
    if (a.m >= b.m)
        return tidy(a.neg, a.m - b.m, a.e, 0);
    return tidy(b.neg, b.m - a.m, a.e, 0);
}

static dec_t dec_negate(dec_t a)
{
    if (a.m)
        a.neg = !a.neg;
    return a;
}

static dec_t dec_mul(dec_t a, dec_t b)
{
    if (!a.m || !b.m)
        return zero;
    uint64_t al = (uint32_t)a.m;
    uint64_t ah = a.m >> 32;
    uint64_t bl = (uint32_t)b.m;
    uint64_t bh = b.m >> 32;
    uint64_t p0 = al * bl;
    uint64_t p1 = al * bh;
    uint64_t p2 = ah * bl;
    uint64_t p3 = ah * bh;
    uint64_t mid = (p0 >> 32) + (uint32_t)p1 + (uint32_t)p2;
    uint64_t high = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    uint32_t limbs[4] = {(uint32_t)(high >> 32), (uint32_t)high, (uint32_t)mid, (uint32_t)p0};
    int e = a.e + b.e;
    uint32_t last = 0;
    while (limbs[0] || limbs[1])
    {
        uint32_t r = 0;
        for (int i = 0; i < 4; ++i)
            limbs[i] = divl(r, limbs[i], 10, &r);
        last = r;
        ++e;
    }
    return tidy(a.neg != b.neg, (uint64_t)limbs[2] << 32 | limbs[3], e, last);
}

static bool dec_div(dec_t a, dec_t b, dec_t *out)
{
    if (!b.m)
        return false;
    if (!a.m)
    {
        *out = zero;
        return true;
    }
    uint64_t r = a.m;
    uint64_t d = b.m;
    int e = a.e - b.e;
    while (r < d)
    {
        r *= 10;
        --e;
    }
    uint64_t q = 0;
    int count = 0;
    while (count < 18 && r)
    {
        uint32_t digit = 0;
        while (r >= d)
        {
            r -= d;
            ++digit;
        }
        q = q * 10 + digit;
        ++count;
        r *= 10;
    }
    uint32_t next = 0;
    while (r >= d && next < 9)
    {
        r -= d;
        ++next;
    }
    *out = tidy(a.neg != b.neg, q, e - (count - 1), next);
    return true;
}

static bool dec_sqrt(dec_t a, dec_t *out)
{
    if (a.neg)
        return false;
    if (!a.m)
    {
        *out = zero;
        return true;
    }
    int lead = a.e + digit_count(a.m) - 1;
    dec_t x = {false, lead % 2 ? 3 : 1, lead / 2 - (lead < 0 && lead % 2 ? 1 : 0)};
    const dec_t half = {false, 5, -1};
    for (int i = 0; i < 80; ++i)
    {
        dec_t q;
        (void)dec_div(a, x, &q);
        dec_t next = dec_mul(dec_add(x, q), half);
        if (next.m == x.m && next.e == x.e)
            break;
        x = next;
    }
    *out = x;
    return true;
}

static bool too_big(dec_t a)
{
    return a.m && (a.e > 9000 || a.e < -9000);
}

/* Up to DIGITS significant digits; exponents for numbers out of reach. */
static void dec_text(dec_t x, char *out, bool group)
{
    char *o = out;
    if (!x.m)
    {
        text_copy(out, "0", 2);
        return;
    }
    uint64_t m = x.m;
    int e = x.e;
    int n = digit_count(m);
    uint32_t last = 0;
    while (n > DIGITS)
    {
        m = div_small(m, 10, &last);
        ++e;
        --n;
    }
    if (last >= 5 && digit_count(++m) > DIGITS)
    {
        m = div_small(m, 10, 0);
        ++e;
    }
    uint32_t r = 0;
    while (m)
    {
        uint64_t q = div_small(m, 10, &r);
        if (r)
            break;
        m = q;
        ++e;
    }
    n = digit_count(m);
    char digits[24];
    for (int i = n - 1; i >= 0; --i)
    {
        m = div_small(m, 10, &r);
        digits[i] = (char)('0' + r);
    }
    int lead = e + n - 1;
    if (x.neg)
        *o++ = '-';
    if (lead >= DIGITS || lead < -8)
    {
        *o++ = digits[0];
        if (n > 1)
            *o++ = '.';
        for (int i = 1; i < n; ++i)
            *o++ = digits[i];
        *o++ = 'e';
        *o++ = lead < 0 ? '-' : '+';
        text_append_number(o, (uint32_t)(lead < 0 ? -lead : lead));
        return;
    }
    if (lead >= 0)
    {
        for (int i = 0; i <= lead; ++i)
        {
            if (group && i > 0 && (lead + 1 - i) % 3 == 0)
                *o++ = ',';
            *o++ = i < n ? digits[i] : '0';
        }
        if (n > lead + 1)
        {
            *o++ = '.';
            for (int i = lead + 1; i < n; ++i)
                *o++ = digits[i];
        }
    }
    else
    {
        *o++ = '0';
        *o++ = '.';
        for (int i = 0; i < -lead - 1; ++i)
            *o++ = '0';
        for (int i = 0; i < n; ++i)
            *o++ = digits[i];
    }
    *o = '\0';
}

/* Reads "-12.5", "1,234" or "3e-7"; false when there is no number. */
static bool dec_parse(const char *text, dec_t *out)
{
    bool neg = false;
    uint64_t m = 0;
    int e = 0;
    int count = 0;
    bool point = false;
    bool any = false;
    while (*text == ' ')
        ++text;
    if (*text == '-' || *text == '+')
        neg = *text++ == '-';
    for (; *text; ++text)
    {
        char c = *text;
        if (c == '.' && !point)
            point = true;
        else if (c == ',' || c == ' ')
            continue;
        else if (c >= '0' && c <= '9')
        {
            any = true;
            if (count < 18)
            {
                if (m || c != '0')
                    ++count;
                m = m * 10 + (uint64_t)(c - '0');
                if (point)
                    --e;
            }
            else if (!point)
                ++e;
        }
        else if ((c == 'e' || c == 'E') && any)
        {
            ++text;
            bool down = *text == '-';
            if (*text == '-' || *text == '+')
                ++text;
            int power = 0;
            while (*text >= '0' && *text <= '9' && power < 100000)
                power = power * 10 + (*text++ - '0');
            e += down ? -power : power;
            break;
        }
        else
            break;
    }
    if (!any)
        return false;
    *out = tidy(neg, m, e, 0);
    return !too_big(*out);
}

/* State */

enum
{
    MODE_STANDARD,
    MODE_PROGRAMMER
};

static int mode = MODE_STANDARD;
static bool grouping = true;
static const char *error;
static char expression[96];

/* Standard */
static char entry[32] = "0";
static bool typing;
static bool operand_ready;
static bool after_equals;
static dec_t value;
static dec_t acc;
static char op;
static char last_op;
static dec_t last_operand;
static dec_t memory;
static bool memory_set;

/* Programmer */
static uint64_t pvalue;
static uint64_t pacc;
static uint64_t plast;
static char pop;
static char plast_op;
static bool ptyping;
static bool pready;
static int base = 10;
static int word = 64;
static const int words[4] = {64, 32, 16, 8};
static const char *const word_names[4] = {"QWORD", "DWORD", "WORD", "BYTE"};

static ui_widget_t widgets[64];
static ui_widget_t *display;
static ui_widget_t *bases_widget;
static ui_widget_t *bits_widget;
static ui_widget_t *word_list;
static ui_widget_t *digit_keys[16];
static ui_widget_t *memory_keys[2];

static uint64_t word_mask(void)
{
    return word == 64 ? ~0ull : (1ull << word) - 1;
}

static int64_t as_signed(uint64_t v)
{
    v &= word_mask();
    if (word == 64)
        return (int64_t)v;
    uint64_t sign = 1ull << (word - 1);
    return (int64_t)((v ^ sign) - sign);
}

static const char *op_text(char o)
{
    switch (o)
    {
    case '+': return " + ";
    case '-': return " - ";
    case '*': return " x ";
    case '/': return " ÷ ";
    case '%': return " Mod ";
    case '&': return " And ";
    case '|': return " Or ";
    case '^': return " Xor ";
    case '<': return " Lsh ";
    case '>': return " Rsh ";
    default: return " ";
    }
}

/* Programmer numbers in a base, grouped by 4 (or 3 in decimal and octal). */
static void prog_text(uint64_t v, int in_base, char *out, bool group)
{
    v &= word_mask();
    char digits[80];
    int n = 0;
    bool neg = false;
    if (in_base == 10)
    {
        int64_t s = as_signed(v);
        neg = s < 0;
        v = neg ? -(uint64_t)s : (uint64_t)s;
        do
        {
            uint32_t r;
            v = div_small(v, 10, &r);
            digits[n++] = (char)('0' + r);
        } while (v);
    }
    else
    {
        int bits = in_base == 16 ? 4 : (in_base == 8 ? 3 : 1);
        do
        {
            uint32_t r = (uint32_t)(v & (uint64_t)(in_base - 1));
            digits[n++] = (char)(r < 10 ? '0' + r : 'A' + r - 10);
            v >>= bits;
        } while (v);
    }
    char *o = out;
    if (neg)
        *o++ = '-';
    int size = in_base == 10 || in_base == 8 ? 3 : 4;
    for (int i = n - 1; i >= 0; --i)
    {
        *o++ = digits[i];
        if (group && i > 0 && i % size == 0)
            *o++ = in_base == 10 ? ',' : ' ';
    }
    *o = '\0';
}

static void show(void)
{
    ui_refresh(display);
    if (mode == MODE_PROGRAMMER)
    {
        ui_refresh(bases_widget);
        ui_refresh(bits_widget);
    }
}

/* Standard mode */

static dec_t current(void)
{
    dec_t x;
    if (typing && dec_parse(entry, &x))
        return x;
    return typing ? zero : value;
}

static void set_error(const char *text)
{
    error = text;
    typing = false;
    op = 0;
    show();
}

static void clear_all(void)
{
    error = 0;
    typing = operand_ready = after_equals = false;
    value = acc = zero;
    op = last_op = 0;
    text_copy(entry, "0", sizeof(entry));
    expression[0] = '\0';
    pvalue = pacc = 0;
    pop = plast_op = 0;
    ptyping = pready = false;
    show();
}

static void set_value(dec_t x)
{
    if (too_big(x))
    {
        set_error("Overflow");
        return;
    }
    value = x;
    typing = false;
    show();
}

static bool apply(dec_t a, char o, dec_t b, dec_t *out)
{
    switch (o)
    {
    case '+': *out = dec_add(a, b); return true;
    case '-': *out = dec_add(a, dec_negate(b)); return true;
    case '*': *out = dec_mul(a, b); return true;
    case '/':
        if (dec_div(a, b, out))
            return true;
        set_error(a.m ? "Cannot divide by zero" : "Result is undefined");
        return false;
    default: *out = b; return true;
    }
}

static void append_number(char *to, dec_t x)
{
    char text[48];
    dec_text(x, text, grouping);
    text_append(to + text_length(to), text);
}

static void type_digit(char c)
{
    if (after_equals)
    {
        expression[0] = '\0';
        after_equals = false;
    }
    if (!typing)
    {
        text_copy(entry, "0", sizeof(entry));
        typing = true;
    }
    int count = 0;
    for (const char *p = entry; *p; ++p)
        count += *p >= '0' && *p <= '9';
    if (c == '.')
    {
        for (const char *p = entry; *p; ++p)
            if (*p == '.')
                return;
        text_append(entry + text_length(entry), ".");
    }
    else if (count < DIGITS)
    {
        if (text_same(entry, "0") || text_same(entry, "-0"))
            entry[text_length(entry) - 1] = c;
        else
        {
            char add[2] = {c, '\0'};
            text_append(entry + text_length(entry), add);
        }
    }
    operand_ready = true;
    show();
}

static void binary(char o)
{
    dec_t x = current();
    if (op && operand_ready)
    {
        if (!apply(acc, op, x, &acc))
            return;
        if (too_big(acc))
        {
            set_error("Overflow");
            return;
        }
    }
    else if (!op || after_equals)
        acc = x;
    op = o;
    operand_ready = after_equals = false;
    expression[0] = '\0';
    append_number(expression, acc);
    text_append(expression + text_length(expression), op_text(o));
    set_value(acc);
}

static void equals(void)
{
    dec_t left;
    dec_t right;
    char o;
    if (op)
    {
        left = acc;
        right = operand_ready ? current() : acc;
        o = op;
    }
    else if (last_op)
    {
        left = current();
        right = last_operand;
        o = last_op;
    }
    else
    {
        expression[0] = '\0';
        append_number(expression, current());
        text_append(expression + text_length(expression), " =");
        set_value(current());
        after_equals = true;
        return;
    }
    dec_t result;
    expression[0] = '\0';
    append_number(expression, left);
    text_append(expression + text_length(expression), op_text(o));
    append_number(expression, right);
    text_append(expression + text_length(expression), " =");
    if (!apply(left, o, right, &result))
        return;
    last_op = o;
    last_operand = right;
    op = 0;
    operand_ready = false;
    after_equals = true;
    acc = result;
    set_value(result);
}

static void unary(char kind)
{
    dec_t x = current();
    dec_t result = x;
    const char *name = "";
    switch (kind)
    {
    case 'r':
        name = "1/";
        if (!dec_div((dec_t){false, 1, 0}, x, &result))
        {
            set_error("Cannot divide by zero");
            return;
        }
        break;
    case 'q':
        name = "sqr";
        result = dec_mul(x, x);
        break;
    case '@':
        name = "√";
        if (!dec_sqrt(x, &result))
        {
            set_error("Invalid input");
            return;
        }
        break;
    case '%':
        name = "";
        {
            dec_t hundredth = {false, 1, -2};
            result = op == '+' || op == '-' ? dec_mul(dec_mul(acc, x), hundredth) : dec_mul(x, hundredth);
        }
        break;
    case 'n':
        if (typing)
        {
            if (text_same(entry, "0"))
                return;
            if (entry[0] == '-')
                memmove(entry, entry + 1, text_length(entry));
            else
            {
                memmove(entry + 1, entry, text_length(entry) + 1);
                entry[0] = '-';
            }
            show();
            return;
        }
        result = dec_negate(x);
        break;
    default:
        return;
    }
    if (kind != 'n' && kind != '%')
    {
        /* The expression line shows what was done, such as sqr(12). */
        char *end = expression;
        if (op && !after_equals)
            end += text_length(expression);
        else
            *end = '\0';
        end = text_append(end, name);
        end = text_append(end, "(");
        char text[48];
        dec_text(x, text, grouping);
        end = text_append(end, text);
        text_append(end, ")");
    }
    if (after_equals)
    {
        op = 0;
        after_equals = false;
    }
    operand_ready = true;
    set_value(result);
}

static void back_space(void)
{
    if (!typing)
    {
        if (after_equals)
        {
            expression[0] = '\0';
            show();
        }
        return;
    }
    unsigned length = text_length(entry);
    if (length)
        entry[--length] = '\0';
    if (!length || text_same(entry, "-"))
        text_copy(entry, "0", sizeof(entry));
    show();
}

static void update_memory_keys(void)
{
    for (int i = 0; i < 2; ++i)
        if (memory_keys[i])
            ui_enable(memory_keys[i], memory_set);
}

static void memory_key(char kind)
{
    switch (kind)
    {
    case 'c':
        memory_set = false;
        memory = zero;
        break;
    case 'r':
        if (!memory_set)
            return;
        if (mode == MODE_STANDARD)
        {
            value = memory;
            typing = false;
            operand_ready = true;
        }
        break;
    case '+':
        memory = dec_add(memory, current());
        memory_set = true;
        break;
    case '-':
        memory = dec_add(memory, dec_negate(current()));
        memory_set = true;
        break;
    case 's':
        memory = current();
        memory_set = true;
        break;
    default:
        break;
    }
    update_memory_keys();
    show();
}

/* Programmer mode */

static bool prog_apply(uint64_t a, char o, uint64_t b, uint64_t *out)
{
    uint64_t mask = word_mask();
    switch (o)
    {
    case '+': *out = a + b; break;
    case '-': *out = a - b; break;
    case '*': *out = a * b; break;
    case '&': *out = a & b; break;
    case '|': *out = a | b; break;
    case '^': *out = a ^ b; break;
    case '<': *out = (b & mask) >= (uint64_t)word ? 0 : a << (b & 63); break;
    case '>':
    {
        int64_t s = as_signed(a);
        uint64_t count = b & mask;
        if (count >= (uint64_t)word)
            *out = s < 0 ? ~0ull : 0;
        else
            *out = (uint64_t)(s < 0 ? ~(~(uint64_t)s >> count) : (uint64_t)s >> count);
        break;
    }
    case '/':
    case '%':
    {
        int64_t x = as_signed(a);
        int64_t y = as_signed(b);
        if (!y)
        {
            set_error("Cannot divide by zero");
            return false;
        }
        bool nx = x < 0;
        bool ny = y < 0;
        uint64_t r;
        uint64_t q = udivmod(nx ? -(uint64_t)x : (uint64_t)x, ny ? -(uint64_t)y : (uint64_t)y, &r);
        *out = o == '%' ? (nx ? -r : r) : (nx != ny ? -q : q);
        break;
    }
    default: *out = b; break;
    }
    *out &= mask;
    return true;
}

static void prog_expression(uint64_t left, char o, const uint64_t *right)
{
    char text[96];
    prog_text(left, base, text, grouping);
    char *end = text_append(expression, text);
    end = text_append(end, op_text(o));
    if (right)
    {
        prog_text(*right, base, text, grouping);
        text_append(text_append(end, text), " =");
    }
}

static void prog_digit(int digit)
{
    if (digit >= base)
        return;
    if (!ptyping)
    {
        if (!pop && plast_op)
            expression[0] = '\0';
        pvalue = 0;
        ptyping = true;
    }
    /* A digit that would not fit the word is left out. */
    uint64_t mask = word_mask();
    uint64_t next;
    if (base == 10)
    {
        bool neg = as_signed(pvalue) < 0;
        uint64_t magnitude = neg ? -(uint64_t)as_signed(pvalue) : pvalue;
        uint64_t limit = word == 64 ? (~0ull >> 1) : (mask >> 1);
        uint64_t room = udivmod(limit - (uint64_t)digit, 10, 0);
        if (magnitude > room)
            return;
        magnitude = magnitude * 10 + (uint64_t)digit;
        next = neg ? -magnitude : magnitude;
    }
    else
    {
        int bits = base == 16 ? 4 : (base == 8 ? 3 : 1);
        if (pvalue & mask & ~(mask >> bits))
            return;
        next = pvalue << bits | (uint64_t)digit;
    }
    pvalue = next & mask;
    pready = true;
    show();
}

static void prog_binary(char o)
{
    if (pop && pready)
    {
        if (!prog_apply(pacc, pop, pvalue, &pacc))
            return;
    }
    else if (!pop)
        pacc = pvalue;
    pop = o;
    pready = ptyping = false;
    expression[0] = '\0';
    prog_expression(pacc, o, 0);
    pvalue = pacc;
    show();
}

static void prog_equals(void)
{
    uint64_t left;
    uint64_t right;
    char o;
    if (pop)
    {
        left = pacc;
        right = pready ? pvalue : pacc;
        o = pop;
    }
    else if (plast_op)
    {
        left = pvalue;
        right = plast;
        o = plast_op;
    }
    else
        return;
    expression[0] = '\0';
    prog_expression(left, o, &right);
    uint64_t result;
    if (!prog_apply(left, o, right, &result))
        return;
    plast_op = o;
    plast = right;
    pop = 0;
    pready = ptyping = false;
    pacc = pvalue = result;
    show();
}

static void prog_unary(char kind)
{
    uint64_t mask = word_mask();
    uint64_t top = 1ull << (word - 1);
    switch (kind)
    {
    case '~': pvalue = ~pvalue & mask; break;
    case 'n': pvalue = -pvalue & mask; break;
    case 'l': pvalue = (pvalue << 1 | ((pvalue & top) ? 1 : 0)) & mask; break;
    case 'R': pvalue = (pvalue >> 1 | ((pvalue & 1) ? top : 0)) & mask; break;
    default: return;
    }
    ptyping = false;
    pready = true;
    show();
}

static void prog_back(void)
{
    if (!ptyping)
        return;
    if (base == 10)
    {
        int64_t s = as_signed(pvalue);
        bool neg = s < 0;
        uint64_t magnitude = udivmod(neg ? -(uint64_t)s : (uint64_t)s, 10, 0);
        pvalue = (neg ? -magnitude : magnitude) & word_mask();
    }
    else
        pvalue >>= base == 16 ? 4 : (base == 8 ? 3 : 1);
    show();
}

/* Keys */

static void press(int key);

static void key_clicked(ui_widget_t *widget)
{
    press(widget->id);
}

enum
{
    K_CE = 256,
    K_C,
    K_BACK,
    K_EQUALS,
    K_MC,
    K_MR,
    K_MPLUS,
    K_MMINUS,
    K_MS,
    K_ROL,
    K_ROR
};

static void press(int key)
{
    if (error && key != K_MC && key != K_MS)
    {
        bool clear_only = key == K_C || key == K_CE || key == K_BACK;
        clear_all();
        if (clear_only)
            return;
    }
    if (key >= K_MC && key <= K_MS)
    {
        static const char kinds[] = {'c', 'r', '+', '-', 's'};
        memory_key(kinds[key - K_MC]);
        return;
    }
    if (key == K_C)
    {
        clear_all();
        return;
    }
    if (mode == MODE_PROGRAMMER)
    {
        if (key >= '0' && key <= '9')
            prog_digit(key - '0');
        else if (key >= 'A' && key <= 'F')
            prog_digit(key - 'A' + 10);
        else if (key == K_CE)
        {
            pvalue = 0;
            ptyping = false;
            show();
        }
        else if (key == K_BACK)
            prog_back();
        else if (key == K_EQUALS)
            prog_equals();
        else if (key == K_ROL)
            prog_unary('l');
        else if (key == K_ROR)
            prog_unary('R');
        else if (key == '~' || key == 'n')
            prog_unary((char)key);
        else if (key == '+' || key == '-' || key == '*' || key == '/' || key == '%' || key == '&' ||
                 key == '|' || key == '^' || key == '<' || key == '>')
            prog_binary((char)key);
        return;
    }
    if ((key >= '0' && key <= '9') || key == '.')
        type_digit((char)key);
    else if (key == K_CE)
    {
        text_copy(entry, "0", sizeof(entry));
        typing = true;
        operand_ready = true;
        show();
    }
    else if (key == K_BACK)
        back_space();
    else if (key == K_EQUALS)
        equals();
    else if (key == '+' || key == '-' || key == '*' || key == '/')
        binary((char)key);
    else if (key == 'r' || key == 'q' || key == '@' || key == '%' || key == 'n')
        unary((char)key);
}

/* Drawing */

static void draw_display(ui_widget_t *widget)
{
    rect_t a = widget->area;
    ui_draw_sunken(a.x, a.y, a.w, a.h);
    int right = a.x + a.w - 10;
    char text[128];
    if (expression[0])
    {
        int width = gfx_text_width(expression);
        int room = a.w - 40;
        gfx_text_fit(width > room ? a.x + 30 : right - width, a.y + 6, expression, room, theme->muted);
    }
    if (memory_set)
        gfx_text(a.x + 8, a.y + 6, "M", theme->accent);
    if (error)
        text_copy(text, error, sizeof(text));
    else if (mode == MODE_PROGRAMMER)
        prog_text(pvalue, base, text, grouping);
    else if (typing)
    {
        /* Typed digits get the grouping too. */
        dec_t x;
        const char *point = entry;
        while (*point && *point != '.')
            ++point;
        if (grouping && dec_parse(entry, &x) && !*point)
            dec_text(x, text, true);
        else if (grouping && dec_parse(entry, &x))
        {
            char whole[40];
            text_copy(whole, entry, (unsigned)(point - entry) + 1);
            dec_t w;
            if (dec_parse(whole, &w))
                dec_text(w, text, true);
            else
                text_copy(text, whole, sizeof(text));
            if (entry[0] == '-' && !w.m)
            {
                memmove(text + 1, text, text_length(text) + 1);
                text[0] = '-';
            }
            text_append(text + text_length(text), point);
        }
        else
            text_copy(text, entry, sizeof(text));
    }
    else
        dec_text(value, text, grouping);
    int width = gfx_text_width(text);
    int room = a.w - 20;
    int bottom = a.y + a.h - 8;
    if (width * 3 <= room && mode == MODE_STANDARD && !error)
        gfx_text_scaled(right - width * 3, bottom - FONT_HEIGHT * 3, text, 3, theme->text);
    else if (width * 2 <= room)
        gfx_text_scaled(right - width * 2, bottom - FONT_HEIGHT * 2, text, 2, theme->text);
    else if (width <= room)
        gfx_text(right - width, bottom - FONT_HEIGHT, text, theme->text);
    else
    {
        /* Long binary numbers take two lines. */
        int per_line = room / FONT_WIDTH;
        unsigned length = text_length(text);
        unsigned split = length - (unsigned)per_line;
        while (split < length && text[split] != ' ')
            ++split;
        char first[128];
        text_copy(first, text, split + 1);
        gfx_text(right - gfx_text_width(first), bottom - 2 * FONT_HEIGHT - 2, first, theme->text);
        const char *second = text + split + (text[split] == ' ' ? 1 : 0);
        gfx_text(right - gfx_text_width(second), bottom - FONT_HEIGHT, second, theme->text);
    }
}

#define BASE_ROW 19

static void draw_bases(ui_widget_t *widget)
{
    rect_t a = widget->area;
    static const int bases[4] = {16, 10, 8, 2};
    static const char *const names[4] = {"HEX", "DEC", "OCT", "BIN"};
    for (int i = 0; i < 4; ++i)
    {
        int y = a.y + i * BASE_ROW;
        bool chosen = bases[i] == base;
        if (chosen)
            gfx_fill(a.x, y + 3, 3, BASE_ROW - 6, theme->accent);
        gfx_text(a.x + 10, y + 2, names[i], chosen ? theme->accent : theme->muted);
        char text[96];
        prog_text(pvalue, bases[i], text, true);
        int room = a.w - 60;
        int width = gfx_text_width(text);
        const char *shown_text = text;
        while (width > room && *shown_text)
        {
            ++shown_text;
            width -= FONT_WIDTH;
        }
        gfx_text(a.x + 60, y + 2, shown_text, chosen ? theme->text : theme->muted);
    }
}

static void base_chosen(int next);

static void mouse_bases(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    (void)x;
    static const int bases[4] = {16, 10, 8, 2};
    /* a base is chosen when the button is let go over the row it was pressed on */
    static int held = -1;
    int row = y >= 0 && y < 4 * BASE_ROW ? y / BASE_ROW : -1;
    if (event == UI_MOUSE_PRESS)
        held = row;
    else if (event == UI_MOUSE_RELEASE)
    {
        if (row >= 0 && row == held)
            base_chosen(bases[row]);
        held = -1;
    }
}

#define BIT_W 11
#define BIT_GROUP 6
#define BIT_ROW 18

static int bit_x(int column)
{
    return 26 + column * BIT_W + (column / 4) * BIT_GROUP;
}

static void draw_bits(ui_widget_t *widget)
{
    rect_t a = widget->area;
    for (int row = 0; row < 4; ++row)
    {
        int top_bit = 63 - row * 16;
        char label[4];
        text_append_number(label, (uint32_t)top_bit);
        gfx_text(a.x, a.y + row * BIT_ROW + 1, label, theme->muted);
        for (int column = 0; column < 16; ++column)
        {
            int bit = top_bit - column;
            char digit[2] = {(pvalue >> bit) & 1 ? '1' : '0', '\0'};
            uint32_t color = bit >= word ? theme->line : ((pvalue >> bit) & 1 ? theme->accent : theme->text);
            gfx_text(a.x + bit_x(column), a.y + row * BIT_ROW + 1, digit, color);
        }
    }
}

static void mouse_bits(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event != UI_MOUSE_PRESS && event != UI_MOUSE_DOUBLE)
        return;
    int row = y / BIT_ROW;
    if (row < 0 || row > 3)
        return;
    for (int column = 0; column < 16; ++column)
        if (x >= bit_x(column) - 2 && x < bit_x(column) + BIT_W - 1)
        {
            int bit = 63 - row * 16 - column;
            if (bit >= word)
                return;
            if (error)
                clear_all();
            pvalue ^= 1ull << bit;
            ptyping = false;
            pready = true;
            show();
            return;
        }
}

/* Building the two modes */

static void layout(void);

static void base_chosen(int next)
{
    if (next == base)
        return;
    base = next;
    ptyping = false;
    for (int i = 0; i < 16; ++i)
        if (digit_keys[i])
            ui_enable(digit_keys[i], i < base);
    expression[0] = '\0';
    ui_refresh(0);
}

static void word_chosen(ui_widget_t *widget)
{
    word = words[widget->value];
    pvalue &= word_mask();
    pacc &= word_mask();
    ui_refresh(0);
}

static ui_widget_t *key_button(int x, int y, int w, int h, const char *text, int id)
{
    ui_widget_t *button = ui_button(x, y, w, text, key_clicked);
    button->h = (int16_t)h;
    button->id = id;
    button->flags |= UI_NO_FOCUS;
    return button;
}

static void command(int menu, int item);

static gui_menu_item_t view_items[] = {{"Standard\tAlt+1", 0},
                                       {"Programmer\tAlt+2", 0},
                                       {"Digit grouping", MENU_SEPARATOR}};
static gui_menu_item_t edit_items[] = {{"Copy\tCtrl+C", 0}, {"Paste\tCtrl+V", 0}};
static gui_menu_item_t help_items[] = {{"Keyboard", 0}, {"About Calculator", 0}};
static const ui_menu_t menus[] = {{"View", view_items, 3}, {"Edit", edit_items, 2}, {"Help", help_items, 2}};

static void menu_chosen(ui_widget_t *widget)
{
    command(widget->value, widget->id);
}

static void display_mouse(ui_widget_t *widget, int event, int x, int y)
{
    if (event != UI_MOUSE_RIGHT)
        return;
    switch (gui_menu(widget->area.x + x, widget->area.y + y, edit_items, 2))
    {
    case 0: command(1, 0); break;
    case 1: command(1, 1); break;
    default: break;
    }
}

#define STANDARD_W 320
#define STANDARD_H 440
#define PROGRAMMER_W 452
#define PROGRAMMER_H 492

static void build_standard(void)
{
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 3, menu_chosen);
    display = ui_canvas(8, UI_MENUBAR_HEIGHT + 8, -8, 86, draw_display, display_mouse);
    memset(digit_keys, 0, sizeof(digit_keys));
    static const char *const memory_names[5] = {"MC", "MR", "M+", "M-", "MS"};
    int width = (STANDARD_W - 16 - 4 * 4) / 5;
    for (int i = 0; i < 5; ++i)
    {
        ui_widget_t *button = key_button(8 + i * (width + 4), UI_MENUBAR_HEIGHT + 100, width, 24, memory_names[i],
                                         K_MC + i);
        button->flags |= UI_MUTED;
        if (i < 2)
            memory_keys[i] = button;
    }
    static const char *const names[6][4] = {{"%", "CE", "C", "←"},
                                            {"1/x", "x²", "√x", "÷"},
                                            {"7", "8", "9", "x"},
                                            {"4", "5", "6", "-"},
                                            {"1", "2", "3", "+"},
                                            {"±", "0", ".", "="}};
    static const int ids[6][4] = {{'%', K_CE, K_C, K_BACK},
                                  {'r', 'q', '@', '/'},
                                  {'7', '8', '9', '*'},
                                  {'4', '5', '6', '-'},
                                  {'1', '2', '3', '+'},
                                  {'n', '0', '.', K_EQUALS}};
    int top = UI_MENUBAR_HEIGHT + 132;
    int key_w = (STANDARD_W - 16 - 3 * 4) / 4;
    int key_h = (STANDARD_H - top - 8 - 5 * 4) / 6;
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 4; ++column)
        {
            ui_widget_t *button = key_button(8 + column * (key_w + 4), top + row * (key_h + 4), key_w, key_h,
                                             names[row][column], ids[row][column]);
            if (ids[row][column] == K_EQUALS)
                button->flags |= UI_DEFAULT;
            int id = ids[row][column];
            if (id >= '0' && id <= '9')
                button->flags |= UI_BOLD;
        }
    update_memory_keys();
}

static void build_programmer(void)
{
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    ui_menubar(menus, 3, menu_chosen);
    display = ui_canvas(8, UI_MENUBAR_HEIGHT + 8, -8, 70, draw_display, display_mouse);
    bases_widget = ui_canvas(8, UI_MENUBAR_HEIGHT + 84, -8, 4 * BASE_ROW, draw_bases, mouse_bases);
    bits_widget = ui_canvas(8, UI_MENUBAR_HEIGHT + 166, 26 + bit_x(16), 4 * BIT_ROW, draw_bits, mouse_bits);
    int index = 0;
    while (index < 3 && words[index] != word)
        ++index;
    word_list = ui_dropdown(-150, UI_MENUBAR_HEIGHT + 168, 142, word_names, 4, index, word_chosen);
    word_list->flags |= UI_NO_FOCUS;
    ui_widget_t *memory_store = key_button(-150, UI_MENUBAR_HEIGHT + 202, 69, 24, "MS", K_MS);
    memory_store->flags |= UI_MUTED;
    memory_keys[0] = key_button(-77, UI_MENUBAR_HEIGHT + 202, 69, 24, "MR", K_MR);
    memory_keys[0]->flags |= UI_MUTED;
    memory_keys[1] = 0;
    static const char *const names[6][6] = {{"And", "Or", "Xor", "Not", "Lsh", "Rsh"},
                                            {"Mod", "CE", "C", "←", "±", "÷"},
                                            {"A", "B", "7", "8", "9", "x"},
                                            {"C", "D", "4", "5", "6", "-"},
                                            {"E", "F", "1", "2", "3", "+"},
                                            {"RoL", "RoR", "0", "", "=", ""}};
    static const int ids[6][6] = {{'&', '|', '^', '~', '<', '>'},
                                  {'%', K_CE, K_C, K_BACK, 'n', '/'},
                                  {'A', 'B', '7', '8', '9', '*'},
                                  {'C', 'D', '4', '5', '6', '-'},
                                  {'E', 'F', '1', '2', '3', '+'},
                                  {K_ROL, K_ROR, '0', 0, K_EQUALS, 0}};
    int top = UI_MENUBAR_HEIGHT + 244;
    int key_w = (PROGRAMMER_W - 16 - 5 * 4) / 6;
    int key_h = (PROGRAMMER_H - top - 8 - 5 * 4) / 6;
    memset(digit_keys, 0, sizeof(digit_keys));
    for (int row = 0; row < 6; ++row)
        for (int column = 0; column < 6; ++column)
        {
            int id = ids[row][column];
            if (!id)
                continue;
            int span = row == 5 && column >= 2 ? 2 : 1;
            ui_widget_t *button = key_button(8 + column * (key_w + 4), top + row * (key_h + 4),
                                             key_w * span + (span - 1) * 4, key_h, names[row][column], id);
            if (id == K_EQUALS)
                button->flags |= UI_DEFAULT;
            int digit = id >= '0' && id <= '9' ? id - '0' : (id >= 'A' && id <= 'F' ? id - 'A' + 10 : -1);
            if (digit >= 0)
            {
                digit_keys[digit] = button;
                button->flags |= UI_BOLD;
                if (digit >= base)
                    button->flags |= UI_DISABLED;
            }
        }
    update_memory_keys();
}

static void save_settings(void)
{
    char text[96];
    char *end = text_append(text, "MODE=");
    end = text_append(end, mode == MODE_PROGRAMMER ? "PROGRAMMER" : "STANDARD");
    end = text_append(end, "\nGROUPING=");
    end = text_append(end, grouping ? "1" : "0");
    end = text_append(end, "\nBASE=");
    end = text_append_number(end, (uint32_t)base);
    end = text_append(end, "\nWORD=");
    end = text_append_number(end, (uint32_t)word);
    end = text_append(end, "\n");
    (void)app_api->write_file(CONFIG, (const uint8_t *)text, (uint32_t)(end - text));
}

static void load_settings(void)
{
    static char text[256];
    uint32_t count = 0;
    if (app_api->read_file(CONFIG, (uint8_t *)text, sizeof(text) - 1, &count) != FAT32_OK)
        return;
    text[count] = '\0';
    const char *line = text;
    while (*line)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        uint32_t number = 0;
        if (text_starts_with(line, "MODE="))
            mode = text_starts_with(line + 5, "PROGRAMMER") ? MODE_PROGRAMMER : MODE_STANDARD;
        else if (text_starts_with(line, "GROUPING="))
            grouping = line[9] == '1';
        else if (text_starts_with(line, "BASE=") && text_parse_number(line + 5, &number) &&
                 (number == 2 || number == 8 || number == 10 || number == 16))
            base = (int)number;
        else if (text_starts_with(line, "WORD=") && text_parse_number(line + 5, &number) &&
                 (number == 8 || number == 16 || number == 32 || number == 64))
            word = (int)number;
        line = *end ? end + 1 : end;
    }
}

static void set_mode(int next)
{
    if (next == mode)
        return;
    mode = next;
    clear_all();
    layout();
    save_settings();
}

static void layout(void)
{
    if (mode == MODE_PROGRAMMER)
        build_programmer();
    else
        build_standard();
    int w = mode == MODE_PROGRAMMER ? PROGRAMMER_W : STANDARD_W;
    int h = mode == MODE_PROGRAMMER ? PROGRAMMER_H : STANDARD_H;
    if (gui_width() != w || gui_height() != h)
        gui_geometry(GUI_PLACE, GUI_PLACE, w, h);
    gui_set_title(mode == MODE_PROGRAMMER ? "Calculator - Programmer" : "Calculator");
    ui_layout();
    ui_refresh(0);
}

static void copy_number(void)
{
    char text[128];
    if (error)
        return;
    if (mode == MODE_PROGRAMMER)
        prog_text(pvalue, base, text, false);
    else
        dec_text(current(), text, false);
    ui_copy(text, text_length(text));
}

static void pasted(const char *text, unsigned length)
{
    char number[96];
    text_copy(number, text, length + 1 < sizeof(number) ? length + 1 : sizeof(number));
    if (mode == MODE_STANDARD)
    {
        dec_t x;
        if (!dec_parse(number, &x))
        {
            set_error("Invalid input");
            return;
        }
        if (after_equals)
        {
            expression[0] = '\0';
            after_equals = false;
        }
        value = x;
        typing = false;
        operand_ready = true;
        show();
        return;
    }
    uint64_t v = 0;
    bool neg = false;
    const char *p = number;
    while (*p == ' ')
        ++p;
    if (*p == '-')
    {
        neg = true;
        ++p;
    }
    bool any = false;
    for (; *p; ++p)
    {
        char c = text_upper(*p);
        int digit = c >= '0' && c <= '9' ? c - '0' : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1);
        if (c == ' ' || c == ',' || c == '_')
            continue;
        if (digit < 0 || digit >= base)
            break;
        v = v * (uint64_t)base + (uint64_t)digit;
        any = true;
    }
    if (!any)
    {
        set_error("Invalid input");
        return;
    }
    pvalue = (neg ? -v : v) & word_mask();
    ptyping = false;
    pready = true;
    show();
}

static void command(int menu, int item)
{
    switch (menu * 100 + item)
    {
    case 0: set_mode(MODE_STANDARD); break;
    case 1: set_mode(MODE_PROGRAMMER); break;
    case 2:
        grouping = !grouping;
        save_settings();
        ui_refresh(0);
        break;
    case 100: copy_number(); break;
    case 101: ui_paste(pasted); break;
    case 200:
        gui_alert("Keyboard", "Digits, point, + - * / and Enter or = work as on the keys. Esc clears, Del "
                              "clears the entry, Backspace takes back a digit. R is 1/x, Q squares, @ is "
                              "the square root, % percent (Mod in Programmer), F9 changes the sign. "
                              "Programmer: A-F, & | ^ ~ < > for And, Or, Xor, Not and shifts; F5-F8 "
                              "choose HEX, DEC, OCT and BIN.");
        break;
    case 201:
        gui_alert("About Calculator", "SYtem Calculator: 16-digit decimal numbers and 8 to 64-bit whole numbers "
                                      "for programmers.");
        break;
    default:
        break;
    }
    view_items[0].flags = mode == MODE_STANDARD ? MENU_CHECKED : 0;
    view_items[1].flags = mode == MODE_PROGRAMMER ? MENU_CHECKED : 0;
    view_items[2].flags = MENU_SEPARATOR | (grouping ? MENU_CHECKED : 0);
}

static void key(uint8_t key, uint8_t mods)
{
    if (mods & KEY_MOD_ALT)
    {
        if (key == '1' || key == '2')
        {
            set_mode(key == '1' ? MODE_STANDARD : MODE_PROGRAMMER);
            command(-1, 0);
        }
        return;
    }
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'c')
            command(1, 0);
        else if (key == 'v')
            command(1, 1);
        return;
    }
    if (mode == MODE_PROGRAMMER)
    {
        char upper = text_upper((char)key);
        if (upper >= 'A' && upper <= 'F')
        {
            press(upper);
            return;
        }
        if (key >= KEY_F5 && key <= KEY_F8)
        {
            static const int bases[4] = {16, 10, 8, 2};
            base_chosen(bases[key - KEY_F5]);
            return;
        }
        if (key == '&' || key == '|' || key == '^' || key == '~' || key == '<' || key == '>')
        {
            press(key);
            return;
        }
    }
    switch (key)
    {
    case '\n':
    case '=':
        press(K_EQUALS);
        break;
    case 27: press(K_C); break;
    case KEY_DELETE: press(K_CE); break;
    case '\b': press(K_BACK); break;
    case ',': press('.'); break;
    case KEY_F9: press('n'); break;
    default:
        if ((key >= '0' && key <= '9') || key == '.' || key == '+' || key == '-' || key == '*' || key == '/' ||
            key == '%')
            press(key);
        else if (mode == MODE_STANDARD && (key == 'r' || key == 'q' || key == '@'))
            press(key);
        break;
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    load_settings();
    command(-1, 0);
    gui_spec_t spec = {.title = "Calculator",
                       .width = mode == MODE_PROGRAMMER ? PROGRAMMER_W : STANDARD_W,
                       .height = mode == MODE_PROGRAMMER ? PROGRAMMER_H : STANDARD_H,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    layout();
    ui_run(&(gui_handlers_t){.key = key});
    return 0;
}
