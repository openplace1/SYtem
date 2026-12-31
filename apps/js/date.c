#include "js/engine.h"

/* Date: time values are whole milliseconds since 1970 in UTC, NaN when invalid. The
   arithmetic of days and times is in int64 with division by 32-bit constants. */

#define NATIVE(name) static value_t name(js_t *js, value_t self, int argc, value_t *argv, int magic)
#define UNUSED (void)self, (void)argc, (void)argv, (void)magic

#define MS_PER_DAY 86400000u
#define MAX_TIME 8640000000000000LL

static const char *const day_names[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const month_names[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

/* Floor division of a by d: the quotient, and the remainder in 0..d-1 */
static int64_t floor_div(int64_t a, uint32_t d, uint32_t *rem)
{
    uint64_t n = a < 0 ? (uint64_t)-a : (uint64_t)a;
    uint32_t r = num_div_small(&n, d);
    int64_t q = (int64_t)n;
    if (a < 0)
    {
        q = -q;
        if (r)
        {
            --q;
            r = d - r;
        }
    }
    if (rem)
        *rem = r;
    return q;
}

/* Days from 1970-01-01 of a civil date, and back (H. Hinnant's algorithms); month 0..11 */
static int64_t days_from_civil(int64_t y, int32_t m, int32_t d)
{
    ++m;
    y -= m <= 2;
    uint32_t yoe;
    int64_t era = floor_div(y, 400, &yoe);
    int32_t y32 = (int32_t)yoe;
    int32_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int32_t doe = y32 * 365 + y32 / 4 - y32 / 100 + doy;
    return era * 146097 + doe - 719468;
}

typedef struct
{
    int64_t year;
    int32_t month, day, hours, minutes, seconds, ms, weekday;
} fields_t;

static void civil_from_time(int64_t t, fields_t *f)
{
    uint32_t in_day;
    int64_t z = floor_div(t, MS_PER_DAY, &in_day);
    uint32_t wd;
    floor_div(z + 4, 7, &wd);
    f->weekday = (int32_t)wd;
    z += 719468;
    uint32_t doe32;
    int64_t era = floor_div(z, 146097, &doe32);
    int32_t doe = (int32_t)doe32;
    int32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    int32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int32_t mp = (5 * doy + 2) / 153;
    f->day = doy - (153 * mp + 2) / 5 + 1;
    int32_t m = mp < 10 ? mp + 3 : mp - 9;
    f->year = y + (m <= 2);
    f->month = m - 1;
    f->ms = (int32_t)(in_day % 1000);
    f->seconds = (int32_t)(in_day / 1000 % 60);
    f->minutes = (int32_t)(in_day / 60000 % 60);
    f->hours = (int32_t)(in_day / 3600000);
}

/* TimeClip: NaN or an integer value */
static num_t time_clip(num_t t)
{
    if (!num_is_finite(t) || num_less(num_from_int64(MAX_TIME), num_abs(t)))
        return NUM_NAN;
    t = num_trunc(t);
    return num_is_zero(t) ? 0 : t; /* +0 */
}

static num_t to_integer_num(num_t x)
{
    return num_trunc(x);
}

/* MakeDay and MakeTime of the standard, in doubles */
static num_t make_day(num_t year, num_t month, num_t date)
{
    if (!num_is_finite(year) || !num_is_finite(month) || !num_is_finite(date))
        return NUM_NAN;
    num_t y = to_integer_num(year), m = to_integer_num(month), dt = to_integer_num(date);
    num_t ym = num_add(y, num_floor(num_div(m, num_from_int(12))));
    if (num_less(num_from_int(400000), num_abs(ym)))
        return NUM_NAN;
    num_t mn = num_rem(m, num_from_int(12));
    if (num_less(mn, 0))
        mn = num_add(mn, num_from_int(12));
    int64_t days = days_from_civil(num_to_int64(ym), num_to_int32(mn), 1);
    return num_add(num_from_int64(days), num_sub(dt, NUM_ONE));
}

static num_t make_time(num_t h, num_t m, num_t s, num_t ms)
{
    if (!num_is_finite(h) || !num_is_finite(m) || !num_is_finite(s) || !num_is_finite(ms))
        return NUM_NAN;
    num_t t = num_mul(to_integer_num(h), num_from_int(3600000));
    t = num_add(t, num_mul(to_integer_num(m), num_from_int(60000)));
    t = num_add(t, num_mul(to_integer_num(s), num_from_int(1000)));
    return num_add(t, to_integer_num(ms));
}

static num_t make_date(num_t day, num_t time)
{
    if (!num_is_finite(day) || !num_is_finite(time))
        return NUM_NAN;
    num_t tv = num_add(num_mul(day, num_from_uint(MS_PER_DAY)), time);
    return num_is_finite(tv) ? tv : NUM_NAN;
}

/* Local time: minutes from the host */
static int32_t offset_minutes(js_t *js, int64_t utc)
{
    return js->host.local_offset ? js->host.local_offset(js->host.data, utc) : 0;
}

static int64_t local_time(js_t *js, int64_t t)
{
    return t + (int64_t)offset_minutes(js, t) * 60000;
}

static num_t utc_of_local(js_t *js, num_t t)
{
    if (!num_is_finite(t))
        return NUM_NAN;
    if (num_less(num_from_int64(MAX_TIME + MS_PER_DAY), num_abs(t)))
        return t;
    int64_t local = num_to_int64(t);
    int64_t guess = local - (int64_t)offset_minutes(js, local) * 60000;
    int64_t utc = local - (int64_t)offset_minutes(js, guess) * 60000;
    return num_from_int64(utc);
}

static num_t now(js_t *js)
{
    return js->host.date_now ? num_from_int64(js->host.date_now(js->host.data)) : 0;
}

/* Parsing */

static bool digits(const char *s, uint32_t length, uint32_t *at, uint32_t count, int32_t *out)
{
    int32_t v = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (*at >= length || s[*at] < '0' || s[*at] > '9')
            return false;
        v = v * 10 + (s[(*at)++] - '0');
    }
    *out = v;
    return true;
}

/* The format of toISOString and its shorter forms */
static bool parse_iso(js_t *js, const char *s, uint32_t n, num_t *out)
{
    uint32_t at = 0;
    int32_t year, month = 1, day = 1, h = 0, mi = 0, sec = 0, ms = 0;
    int sign = 1;
    if (at < n && (s[at] == '+' || s[at] == '-'))
    {
        sign = s[at] == '-' ? -1 : 1;
        ++at;
        if (!digits(s, n, &at, 6, &year))
            return false;
        if (sign < 0 && year == 0)
            return false;
    }
    else if (!digits(s, n, &at, 4, &year))
        return false;
    year *= sign;
    bool date_only = true, utc = false;
    int32_t offset = 0;
    if (at < n && s[at] == '-')
    {
        ++at;
        if (!digits(s, n, &at, 2, &month) || month < 1 || month > 12)
            return false;
        if (at < n && s[at] == '-')
        {
            ++at;
            if (!digits(s, n, &at, 2, &day) || day < 1 || day > 31)
                return false;
        }
    }
    if (at < n && (s[at] == 'T' || s[at] == 't' || s[at] == ' '))
    {
        ++at;
        date_only = false;
        if (!digits(s, n, &at, 2, &h) || at >= n || s[at++] != ':' || !digits(s, n, &at, 2, &mi))
            return false;
        if (at < n && s[at] == ':')
        {
            ++at;
            if (!digits(s, n, &at, 2, &sec))
                return false;
            if (at < n && (s[at] == '.' || s[at] == ','))
            {
                ++at;
                int32_t scale = 100, count = 0;
                while (at < n && s[at] >= '0' && s[at] <= '9')
                {
                    ms += (s[at++] - '0') * scale;
                    scale /= 10;
                    ++count;
                }
                if (!count)
                    return false;
            }
        }
        if (h > 24 || mi > 59 || sec > 59 || (h == 24 && (mi || sec || ms)))
            return false;
        if (at < n && (s[at] == 'Z' || s[at] == 'z'))
        {
            ++at;
            utc = true;
        }
        else if (at < n && (s[at] == '+' || s[at] == '-'))
        {
            int osign = s[at++] == '-' ? -1 : 1;
            int32_t oh, om;
            if (!digits(s, n, &at, 2, &oh))
                return false;
            if (at < n && s[at] == ':')
                ++at;
            if (!digits(s, n, &at, 2, &om))
                return false;
            offset = osign * (oh * 60 + om);
            utc = true;
        }
    }
    if (at != n)
        return false;
    num_t dayv = make_day(num_from_int(year), num_from_int(month - 1), num_from_int(day));
    num_t t = make_date(
        dayv, make_time(num_from_int(h), num_from_int(mi), num_from_int(sec), num_from_int(ms)));
    if (date_only || utc)
        t = num_sub(t, num_from_int(offset * 60000));
    else
        t = utc_of_local(js, t);
    *out = t;
    return true;
}

static int month_of(const char *word, uint32_t length)
{
    if (length < 3)
        return -1;
    for (int i = 0; i < 12; ++i)
    {
        const char *m = month_names[i];
        if ((word[0] | 0x20) == (m[0] | 0x20) && (word[1] | 0x20) == m[1] &&
            (word[2] | 0x20) == m[2])
            return i;
    }
    return -1;
}

/* The formats of toString and toUTCString, and common ones like "Oct 23, 2026 10:00" */
static bool parse_loose(js_t *js, const char *s, uint32_t n, num_t *out)
{
    int32_t numbers[3];
    int count = 0;
    int month = -1;
    int32_t h = 0, mi = 0, sec = 0, ms = 0;
    bool have_time = false, utc = false, pm = false, am = false;
    int32_t offset = 0;
    uint32_t at = 0;
    while (at < n)
    {
        char c = s[at];
        if (c >= '0' && c <= '9')
        {
            int32_t v = 0;
            uint32_t start = at;
            while (at < n && s[at] >= '0' && s[at] <= '9')
                v = v * 10 + (s[at++] - '0');
            if (at < n && s[at] == ':' && !have_time)
            {
                have_time = true;
                h = v;
                ++at;
                if (!digits(s, n, &at, 2, &mi))
                    return false;
                if (at < n && s[at] == ':')
                {
                    ++at;
                    if (!digits(s, n, &at, 2, &sec))
                        return false;
                    if (at < n && s[at] == '.')
                    {
                        ++at;
                        int32_t scale = 100;
                        while (at < n && s[at] >= '0' && s[at] <= '9')
                        {
                            ms += (s[at++] - '0') * scale;
                            scale /= 10;
                        }
                    }
                }
                continue;
            }
            if (start > 0 && (s[start - 1] == '+' || s[start - 1] == '-') && have_time &&
                at - start == 4)
            {
                offset = (s[start - 1] == '-' ? -1 : 1) * (v / 100 * 60 + v % 100);
                utc = true;
                continue;
            }
            if (count == 3)
                return false;
            numbers[count++] = v;
            continue;
        }
        if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')
        {
            uint32_t start = at;
            while (at < n && (s[at] | 0x20) >= 'a' && (s[at] | 0x20) <= 'z')
                ++at;
            uint32_t len = at - start;
            const char *w = s + start;
            if (len == 2 && (w[0] | 0x20) == 'a' && (w[1] | 0x20) == 'm')
                am = true;
            else if (len == 2 && (w[0] | 0x20) == 'p' && (w[1] | 0x20) == 'm')
                pm = true;
            else if ((len == 3 && (w[0] | 0x20) == 'g' && (w[1] | 0x20) == 'm' &&
                      (w[2] | 0x20) == 't') ||
                     (len == 3 && (w[0] | 0x20) == 'u' && (w[1] | 0x20) == 't' &&
                      (w[2] | 0x20) == 'c') ||
                     (len == 1 && (w[0] | 0x20) == 'z'))
                utc = true;
            else if (month < 0 && month_of(w, len) >= 0)
                month = month_of(w, len);
            /* Names of days and other words are left out */
            continue;
        }
        if (c == '(')
        {
            while (at < n && s[at] != ')')
                ++at;
            ++at;
            continue;
        }
        ++at;
    }
    int32_t year, day;
    if (month >= 0)
    {
        if (count != 2)
            return false;
        /* "Oct 23 2026" or "23 Oct 2026" */
        if (numbers[0] > 31)
            year = numbers[0], day = numbers[1];
        else
            day = numbers[0], year = numbers[1];
    }
    else
    {
        if (count != 3)
            return false;
        /* "2026/10/23" or "10/23/2026" */
        if (numbers[0] > 31)
            year = numbers[0], month = numbers[1] - 1, day = numbers[2];
        else
            month = numbers[0] - 1, day = numbers[1], year = numbers[2];
    }
    if (year < 50 && year >= 0)
        year += 2000;
    else if (year < 100 && year >= 0)
        year += 1900;
    if (pm && h < 12)
        h += 12;
    if (am && h == 12)
        h = 0;
    if (month < 0 || month > 11 || day < 1 || day > 31 || h > 24 || mi > 59 || sec > 59)
        return false;
    num_t t = make_date(
        make_day(num_from_int(year), num_from_int(month), num_from_int(day)),
        make_time(num_from_int(h), num_from_int(mi), num_from_int(sec), num_from_int(ms)));
    t = utc ? num_sub(t, num_from_int(offset * 60000)) : utc_of_local(js, t);
    *out = t;
    return true;
}

static num_t parse_date(js_t *js, value_t text)
{
    char s[128];
    uint32_t n = str_to_ascii(js, text, s, sizeof(s));
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\n'))
        --n;
    uint32_t start = 0;
    while (start < n && (s[start] == ' ' || s[start] == '\t' || s[start] == '\n'))
        ++start;
    num_t t;
    if (parse_iso(js, s + start, n - start, &t) || parse_loose(js, s + start, n - start, &t))
        return time_clip(t);
    return NUM_NAN;
}

/* Formatting */

static void put_number(builder_t *b, int64_t v, int width)
{
    char text[24];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    do
    {
        text[n++] = (char)('0' + num_div_small(&u, 10));
    } while (u);
    if (v < 0)
        builder_unit(b, '-');
    for (int i = n; i < width; ++i)
        builder_unit(b, '0');
    while (n)
        builder_unit(b, (uint8_t)text[--n]);
}

static void put_year(builder_t *b, int64_t year)
{
    if (year < 0)
    {
        builder_unit(b, '-');
        put_number(b, -year, 4);
    }
    else
        put_number(b, year, 4);
}

static void put_date(builder_t *b, const fields_t *f)
{
    builder_ascii(b, day_names[f->weekday]);
    builder_unit(b, ' ');
    builder_ascii(b, month_names[f->month]);
    builder_unit(b, ' ');
    put_number(b, f->day, 2);
    builder_unit(b, ' ');
    put_year(b, f->year);
}

static void put_time(builder_t *b, const fields_t *f)
{
    put_number(b, f->hours, 2);
    builder_unit(b, ':');
    put_number(b, f->minutes, 2);
    builder_unit(b, ':');
    put_number(b, f->seconds, 2);
}

static void put_zone(builder_t *b, int32_t offset)
{
    builder_ascii(b, "GMT");
    builder_unit(b, offset < 0 ? '-' : '+');
    int32_t a = offset < 0 ? -offset : offset;
    put_number(b, a / 60, 2);
    put_number(b, a % 60, 2);
}

/* toString 0, toDateString 1, toTimeString 2, toUTCString 3, toISOString 4,
   toLocaleString 5, toLocaleDateString 6, toLocaleTimeString 7 */
static value_t format_date(js_t *js, num_t tv, int kind)
{
    if (num_is_nan(tv))
    {
        if (kind == 4)
            return js_throw_error(js, ERR_RANGE, "Invalid time value");
        return str_ascii(js, "Invalid Date");
    }
    int64_t t = num_to_int64(tv);
    int32_t offset = offset_minutes(js, t);
    fields_t f;
    civil_from_time(kind == 3 || kind == 4 ? t : t + (int64_t)offset * 60000, &f);
    builder_t b;
    builder_init(js, &b);
    switch (kind)
    {
    case 0:
        put_date(&b, &f);
        builder_unit(&b, ' ');
        put_time(&b, &f);
        builder_unit(&b, ' ');
        put_zone(&b, offset);
        break;
    case 1:
        put_date(&b, &f);
        break;
    case 2:
        put_time(&b, &f);
        builder_unit(&b, ' ');
        put_zone(&b, offset);
        break;
    case 3:
        builder_ascii(&b, day_names[f.weekday]);
        builder_ascii(&b, ", ");
        put_number(&b, f.day, 2);
        builder_unit(&b, ' ');
        builder_ascii(&b, month_names[f.month]);
        builder_unit(&b, ' ');
        put_year(&b, f.year);
        builder_unit(&b, ' ');
        put_time(&b, &f);
        builder_ascii(&b, " GMT");
        break;
    case 4:
        if (f.year >= 0 && f.year <= 9999)
            put_number(&b, f.year, 4);
        else
        {
            builder_unit(&b, f.year < 0 ? '-' : '+');
            put_number(&b, f.year < 0 ? -f.year : f.year, 6);
        }
        builder_unit(&b, '-');
        put_number(&b, f.month + 1, 2);
        builder_unit(&b, '-');
        put_number(&b, f.day, 2);
        builder_unit(&b, 'T');
        put_time(&b, &f);
        builder_unit(&b, '.');
        put_number(&b, f.ms, 3);
        builder_unit(&b, 'Z');
        break;
    default:
        /* en-US: 10/23/2026, 1:05:09 PM */
        if (kind != 7)
        {
            put_number(&b, f.month + 1, 1);
            builder_unit(&b, '/');
            put_number(&b, f.day, 1);
            builder_unit(&b, '/');
            put_number(&b, f.year, 1);
        }
        if (kind == 5)
            builder_ascii(&b, ", ");
        if (kind != 6)
        {
            int32_t h = f.hours % 12;
            put_number(&b, h ? h : 12, 1);
            builder_unit(&b, ':');
            put_number(&b, f.minutes, 2);
            builder_unit(&b, ':');
            put_number(&b, f.seconds, 2);
            builder_ascii(&b, f.hours < 12 ? " AM" : " PM");
        }
        break;
    }
    return builder_finish(&b);
}

/* The object */

static bool this_time(js_t *js, value_t self, num_t *out)
{
    if (is_object(self) && class_of(object_of(self)) == CLASS_DATE)
    {
        *out = num_of(((wrapper_t *)object_of(self))->value);
        return true;
    }
    js_throw_error(js, ERR_TYPE, "this is not a Date object.");
    return false;
}

static void set_time_value(value_t self, num_t t)
{
    ((wrapper_t *)object_of(self))->value = v_number(t);
}

/* The time of components given as arguments: year, month, ... in local time or UTC */
static int components(js_t *js, int argc, value_t *argv, num_t *out)
{
    num_t v[7] = {0, 0, NUM_ONE, 0, 0, 0, 0};
    for (int i = 0; i < argc && i < 7; ++i)
        if (js_to_number(js, argv[i], &v[i]) < 0)
            return -1;
    if (num_is_finite(v[0]))
    {
        num_t y = num_trunc(v[0]);
        if (!num_less(y, 0) && !num_less(num_from_int(99), y))
            v[0] = num_add(y, num_from_int(1900));
    }
    *out = make_date(make_day(v[0], v[1], v[2]), make_time(v[3], v[4], v[5], v[6]));
    return 0;
}

NATIVE(date_constructor)
{
    UNUSED;
    if (is_undefined(js->new_target))
        return format_date(js, now(js), 0);
    num_t tv;
    if (argc == 0)
        tv = now(js);
    else if (argc == 1)
    {
        value_t v = argv[0];
        if (is_object(v) && class_of(object_of(v)) == CLASS_DATE)
            tv = num_of(((wrapper_t *)object_of(v))->value);
        else
        {
            v = js_to_primitive(js, v, 0);
            if (v == V_EXCEPTION)
                return v;
            if (is_string(v))
                tv = parse_date(js, v);
            else if (js_to_number(js, v, &tv) < 0)
                return V_EXCEPTION;
        }
        tv = time_clip(tv);
    }
    else
    {
        if (components(js, argc, argv, &tv) < 0)
            return V_EXCEPTION;
        tv = time_clip(utc_of_local(js, tv));
    }
    object_t *proto = js_proto_from(js, js->new_target, PROTO_DATE);
    if (!proto)
        return V_EXCEPTION;
    object_t *o = object_new(js, proto, CLASS_DATE, sizeof(wrapper_t));
    if (!o)
        return js_throw_memory(js);
    ((wrapper_t *)o)->value = v_number(tv);
    return v_object(o);
}

NATIVE(date_now)
{
    UNUSED;
    return v_number(now(js));
}

NATIVE(date_parse)
{
    UNUSED;
    value_t s = js_to_string(js, arg(argc, argv, 0));
    if (s == V_EXCEPTION)
        return s;
    return v_number(parse_date(js, s));
}

NATIVE(date_utc)
{
    UNUSED;
    num_t t;
    if (components(js, argc, argv, &t) < 0)
        return V_EXCEPTION;
    if (argc == 0)
        return v_num(NUM_NAN);
    return v_number(time_clip(t));
}

/* Getters: magic & 15 is the field (0 year, 1 month, 2 date, 3 hours, 4 minutes, 5 seconds,
   6 ms, 7 day of week, 8 time, 9 timezone offset, 10 getYear), magic & 16 for UTC */
NATIVE(date_get)
{
    UNUSED;
    num_t tv;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    int field = magic & 15;
    if (field == 8)
        return v_number(tv);
    if (num_is_nan(tv))
        return v_num(NUM_NAN);
    int64_t t = num_to_int64(tv);
    if (field == 9)
        return v_number(num_from_int(-offset_minutes(js, t)));
    fields_t f;
    civil_from_time((magic & 16) ? t : local_time(js, t), &f);
    switch (field)
    {
    case 0:
        return v_number(num_from_int64(f.year));
    case 1:
        return v_int(f.month);
    case 2:
        return v_int(f.day);
    case 3:
        return v_int(f.hours);
    case 4:
        return v_int(f.minutes);
    case 5:
        return v_int(f.seconds);
    case 6:
        return v_int(f.ms);
    case 7:
        return v_int(f.weekday);
    default:
        return v_number(num_from_int64(f.year - 1900));
    }
}

/* Setters: magic & 7 the first field, (magic >> 3) & 7 the most arguments, magic & 64 for UTC */
NATIVE(date_set)
{
    UNUSED;
    num_t tv;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    int first = magic & 7, most = (magic >> 3) & 7;
    bool utc = (magic & 64) != 0;
    num_t given[4];
    int count = argc < most ? argc : most;
    if (count < 1)
        count = 1;
    for (int i = 0; i < count; ++i)
        if (js_to_number(js, arg(argc, argv, i), &given[i]) < 0)
            return V_EXCEPTION;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    num_t v[7];
    int64_t t = 0;
    if (num_is_nan(tv))
    {
        if (first != 0)
            return v_num(NUM_NAN);
    }
    else
        t = utc ? num_to_int64(tv) : local_time(js, num_to_int64(tv));
    fields_t f;
    civil_from_time(t, &f);
    v[0] = num_from_int64(f.year);
    v[1] = num_from_int(f.month);
    v[2] = num_from_int(f.day);
    v[3] = num_from_int(f.hours);
    v[4] = num_from_int(f.minutes);
    v[5] = num_from_int(f.seconds);
    v[6] = num_from_int(f.ms);
    for (int i = 0; i < count; ++i)
        v[first + i] = given[i];
    num_t r = make_date(make_day(v[0], v[1], v[2]), make_time(v[3], v[4], v[5], v[6]));
    if (!utc)
        r = utc_of_local(js, r);
    r = time_clip(r);
    set_time_value(self, r);
    return v_number(r);
}

NATIVE(date_set_time)
{
    UNUSED;
    num_t tv;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    num_t t;
    if (js_to_number(js, arg(argc, argv, 0), &t) < 0)
        return V_EXCEPTION;
    t = time_clip(t);
    set_time_value(self, t);
    return v_number(t);
}

NATIVE(date_set_year)
{
    UNUSED;
    num_t tv;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    num_t y;
    if (js_to_number(js, arg(argc, argv, 0), &y) < 0)
        return V_EXCEPTION;
    if (num_is_nan(y))
    {
        set_time_value(self, NUM_NAN);
        return v_num(NUM_NAN);
    }
    y = num_trunc(y);
    if (!num_less(y, 0) && !num_less(num_from_int(99), y))
        y = num_add(y, num_from_int(1900));
    int64_t t = num_is_nan(tv) ? 0 : local_time(js, num_to_int64(tv));
    fields_t f;
    civil_from_time(t, &f);
    num_t r = make_date(make_day(y, num_from_int(f.month), num_from_int(f.day)),
                        make_time(num_from_int(f.hours), num_from_int(f.minutes),
                                  num_from_int(f.seconds), num_from_int(f.ms)));
    r = time_clip(utc_of_local(js, r));
    set_time_value(self, r);
    return v_number(r);
}

NATIVE(date_format)
{
    UNUSED;
    num_t tv;
    if (!this_time(js, self, &tv))
        return V_EXCEPTION;
    return format_date(js, tv, magic);
}

NATIVE(date_to_json)
{
    UNUSED;
    value_t o = js_to_object(js, self);
    if (o == V_EXCEPTION)
        return o;
    js_root(js, &o);
    value_t tv = js_to_primitive(js, o, 1);
    value_t r;
    if (tv == V_EXCEPTION)
        r = tv;
    else if (is_number(tv) && !num_is_finite(num_of(tv)))
        r = V_NULL;
    else
        r = js_invoke(js, o, js->names[A_toISOString], 0, 0);
    js_unroot(js, 1);
    return r;
}

NATIVE(date_to_primitive)
{
    UNUSED;
    if (!is_object(self))
        return js_throw_error(js, ERR_TYPE,
                              "Date.prototype[Symbol.toPrimitive] called on non-object");
    value_t hint = arg(argc, argv, 0);
    int kind;
    if (!is_string(hint))
        return js_throw_error(js, ERR_TYPE, "Invalid hint: %v", hint);
    if (str_is_ascii_word(js, hint, "string") || str_is_ascii_word(js, hint, "default"))
        kind = 2;
    else if (str_is_ascii_word(js, hint, "number"))
        kind = 1;
    else
        return js_throw_error(js, ERR_TYPE, "Invalid hint: %v", hint);
    /* OrdinaryToPrimitive */
    static const int orders[2][2] = {{A_valueOf, A_toString}, {A_toString, A_valueOf}};
    js_root(js, &self);
    for (int i = 0; i < 2; ++i)
    {
        value_t f = js_get(js, self, js->names[orders[kind - 1][i]]);
        if (f == V_EXCEPTION)
        {
            js_unroot(js, 1);
            return f;
        }
        if (js_is_callable(f))
        {
            value_t r = js_call(js, f, self, 0, 0);
            if (r == V_EXCEPTION || !is_object(r))
            {
                js_unroot(js, 1);
                return r;
            }
        }
    }
    js_unroot(js, 1);
    return js_throw_error(js, ERR_TYPE, "Cannot convert object to primitive value");
}

void init_date(js_t *js)
{
    object_t *proto = js->protos[PROTO_DATE];
    object_t *ctor = make_constructor(js, "Date", date_constructor, 7, proto, 0);
    if (!ctor)
        return;
    js_method(js, ctor, "now", date_now, 0, 0);
    js_method(js, ctor, "parse", date_parse, 1, 0);
    js_method(js, ctor, "UTC", date_utc, 7, 0);
    static const struct
    {
        const char *name;
        int magic;
    } getters[] = {{"getFullYear", 0},       {"getMonth", 1},       {"getDate", 2},
                   {"getHours", 3},          {"getMinutes", 4},     {"getSeconds", 5},
                   {"getMilliseconds", 6},   {"getDay", 7},         {"getTime", 8},
                   {"getTimezoneOffset", 9}, {"getYear", 10},       {"getUTCFullYear", 16},
                   {"getUTCMonth", 17},      {"getUTCDate", 18},    {"getUTCHours", 19},
                   {"getUTCMinutes", 20},    {"getUTCSeconds", 21}, {"getUTCMilliseconds", 22},
                   {"getUTCDay", 23},        {"valueOf", 8}};
    for (uint32_t i = 0; i < sizeof(getters) / sizeof(getters[0]); ++i)
        js_method(js, proto, getters[i].name, date_get, 0, getters[i].magic);
    static const struct
    {
        const char *name;
        int first, most;
    } setters[] = {{"FullYear", 0, 3}, {"Month", 1, 2},   {"Date", 2, 1},        {"Hours", 3, 4},
                   {"Minutes", 4, 3},  {"Seconds", 5, 2}, {"Milliseconds", 6, 1}};
    for (uint32_t i = 0; i < sizeof(setters) / sizeof(setters[0]); ++i)
    {
        char name[32] = "set", utc_name[32] = "setUTC";
        uint32_t n = 3, m = 6;
        for (const char *p = setters[i].name; *p; ++p)
            name[n++] = *p, utc_name[m++] = *p;
        name[n] = utc_name[m] = '\0';
        js_method(js, proto, name, date_set, setters[i].most,
                  setters[i].first | setters[i].most << 3);
        js_method(js, proto, utc_name, date_set, setters[i].most,
                  setters[i].first | setters[i].most << 3 | 64);
    }
    js_method(js, proto, "setTime", date_set_time, 1, 0);
    js_method(js, proto, "setYear", date_set_year, 1, 0);
    static const char *const formats[] = {
        "toString",    "toDateString",   "toTimeString",       "toUTCString",
        "toISOString", "toLocaleString", "toLocaleDateString", "toLocaleTimeString"};
    for (int i = 0; i < 8; ++i)
        js_method(js, proto, formats[i], date_format, 0, i);
    js_define(js, proto, atom_new(js, "toGMTString"),
              js_get(js, v_object(proto), atom_new(js, "toUTCString")), PROP_HIDDEN);
    js_method(js, proto, "toJSON", date_to_json, 1, 0);
    js_method(js, proto, "@@toPrimitive", date_to_primitive, 1, 0);
    entry_t *e = prop_find(js, proto, js->symbols[SYM_TO_PRIMITIVE]);
    if (e)
        e->flags = PROP_CONFIGURABLE;
}
