#include "calc.h"

static bool expression(const char **text, int64_t *value, int depth);

static int64_t magnitude(int64_t value)
{
    return value < 0 ? -value : value;
}

static void spaces(const char **text)
{
    while (**text == ' ')
        ++*text;
}

static bool number(const char **text, int64_t *value, int depth)
{
    spaces(text);
    if (**text == '-' || **text == '+')
    {
        bool minus = **text == '-';
        ++*text;
        if (depth > 16 || !number(text, value, depth + 1))
            return false;
        if (minus)
            *value = -*value;
        return true;
    }
    if (**text == '(')
    {
        ++*text;
        if (depth > 16 || !expression(text, value, depth + 1))
            return false;
        spaces(text);
        if (**text != ')')
            return false;
        ++*text;
        return true;
    }
    int64_t whole = 0, part = 0, scale = CALC_ONE;
    bool digits = false;
    while (**text >= '0' && **text <= '9')
    {
        whole = whole * 10 + (**text - '0');
        if (whole > CALC_LIMIT)
            return false;
        ++*text;
        digits = true;
    }
    if (**text == '.' || **text == ',')
    {
        ++*text;
        while (**text >= '0' && **text <= '9')
        {
            if (scale > 1)
            {
                scale /= 10;
                part += (**text - '0') * scale;
            }
            ++*text;
            digits = true;
        }
    }
    *value = whole * CALC_ONE + part;
    return digits;
}

static bool in_range(int64_t value)
{
    return magnitude(value) <= CALC_LIMIT * CALC_ONE;
}

static bool term(const char **text, int64_t *value, int depth)
{
    if (!number(text, value, depth))
        return false;
    for (;;)
    {
        spaces(text);
        char op = **text;
        if (op != '*' && op != 'x' && op != '/' && op != ':' && op != '%')
            return true;
        ++*text;
        int64_t right;
        if (!number(text, &right, depth))
            return false;
        if (op == '*' || op == 'x')
        {
            /* both are below 4e15, so the whole parts multiply in 128 bits' worth of checks */
            int64_t a = *value, b = right;
            int64_t whole_a = a / CALC_ONE, part_a = a % CALC_ONE;
            if (whole_a && magnitude(b) > CALC_LIMIT * CALC_ONE / magnitude(whole_a))
                return false;
            *value = whole_a * b + part_a * (b / CALC_ONE) + part_a * (b % CALC_ONE) / CALC_ONE;
        }
        else if (!right)
            return false;
        else if (op == '%')
            *value %= right;
        else
        {
            /* a / b in millionths, long division so nothing overflows */
            bool negative = (*value < 0) != (right < 0);
            uint64_t a = (uint64_t)magnitude(*value), b = (uint64_t)magnitude(right);
            uint64_t quotient = a / b, rest = a % b;
            if (quotient > (uint64_t)CALC_LIMIT)
                return false;
            uint64_t out = quotient * (uint64_t)CALC_ONE;
            for (int64_t place = CALC_ONE / 10; place >= 1; place /= 10)
            {
                rest *= 10;
                out += rest / b * (uint64_t)place;
                rest %= b;
            }
            *value = negative ? -(int64_t)out : (int64_t)out;
        }
        if (!in_range(*value))
            return false;
    }
}

static bool expression(const char **text, int64_t *value, int depth)
{
    if (!term(text, value, depth))
        return false;
    for (;;)
    {
        spaces(text);
        char op = **text;
        if (op != '+' && op != '-')
            return true;
        ++*text;
        int64_t right;
        if (!term(text, &right, depth))
            return false;
        *value = op == '+' ? *value + right : *value - right;
        if (!in_range(*value))
            return false;
    }
}

bool calc_eval(const char *text, int64_t *value)
{
    if (!text || !value)
        return false;
    /* one operation at least, after the first letter (a lone "-5" is a number, not a sum) */
    bool operation = false;
    for (const char *c = text[0] ? text + 1 : text; *c; ++c)
        operation |= *c == '+' || *c == '-' || *c == '*' || *c == '/' || *c == 'x' || *c == ':' || *c == '%';
    const char *at = text;
    int64_t result;
    if (!operation || !expression(&at, &result, 0))
        return false;
    spaces(&at);
    if (*at)
        return false;
    *value = result;
    return true;
}

void calc_format(int64_t value, char *out, unsigned capacity)
{
    char text[40];
    unsigned length = 0;
    if (value < 0)
    {
        text[length++] = '-';
        value = -value;
    }
    uint64_t whole = (uint64_t)value / (uint64_t)CALC_ONE, part = (uint64_t)value % (uint64_t)CALC_ONE;
    char digits[24];
    int count = 0;
    do
    {
        digits[count++] = (char)('0' + whole % 10);
        whole /= 10;
    } while (whole);
    while (count)
        text[length++] = digits[--count];
    if (part)
    {
        text[length++] = '.';
        for (uint64_t place = (uint64_t)CALC_ONE / 10; place && part; place /= 10)
        {
            text[length++] = (char)('0' + part / place);
            part %= place;
        }
    }
    text[length] = '\0';
    if (!capacity)
        return;
    unsigned i = 0;
    for (; i + 1 < capacity && text[i]; ++i)
        out[i] = text[i];
    out[i] = '\0';
}
