#include "gui.h"
#include "browser/engine.h"
#include "browser/store.h"
#include "lib/heap.h"

/* Cookies and web storage. Cookies are a list: each has its name, value, domain and path in one
   block of the heap. Those with an expiry date go to COOKIES.TXT, a line each with tabs between
   the fields. Storage areas keep their pairs in lists too; the local ones live in files named
   by a hash of their origin, whose first line is the origin. */

#define COOKIE_LIMIT 800u
#define COOKIE_SITE_LIMIT 80u
#define COOKIE_SIZE 4096u
#define COOKIE_FILE_LIMIT (1024u * 1024u)
#define AREA_LIMIT 24u
#define ORIGIN_CAPACITY 300u

typedef struct
{
    char *name; /* the block; value, domain and path follow it */
    char *value;
    char *domain;
    char *path;
    int64_t expires; /* 0 while the window is open */
    int64_t created;
    uint32_t used; /* order of the last use */
    bool host_only, secure, http_only;
    uint8_t same_site; /* 0 none given, 1 lax, 2 strict, 3 none */
} cookie_t;

static cookie_t *cookies;
static uint32_t cookie_count;
static uint32_t cookie_capacity;
static uint32_t use_serial;
static bool cookies_dirty;
static bool cookies_loaded;
static char *suffixes; /* SUFFIXES.TXT, a suffix on each line */
static bool suffixes_read;

/* Small text helpers */

static bool same_text_nocase(const char *a, uint32_t a_length, const char *b, uint32_t b_length)
{
    if (a_length != b_length)
        return false;
    for (uint32_t i = 0; i < a_length; ++i)
        if (ascii_lower(a[i]) != ascii_lower(b[i]))
            return false;
    return true;
}

static bool same_bytes(const char *a, const char *b, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool ends_with_label(const char *host, const char *domain)
{
    uint32_t h = text_length(host), d = text_length(domain);
    if (d > h)
        return false;
    if (!same_text_nocase(host + h - d, d, domain, d))
        return false;
    return d == h || host[h - d - 1] == '.';
}

static bool is_ip(const char *host)
{
    if (host[0] == '[')
        return true;
    for (const char *p = host; *p; ++p)
        if (!(*p >= '0' && *p <= '9') && *p != '.')
            return false;
    return *host != '\0';
}

static uint8_t *load_file(const char *path, uint32_t *size, uint32_t limit)
{
    fat32_entry_t entry;
    *size = 0;
    if (app_api->stat(path, &entry) != FAT32_OK || entry.size > limit)
        return 0;
    uint8_t *data = heap_alloc(entry.size + 1);
    if (!data)
        return 0;
    uint32_t got = 0;
    if (entry.size && app_api->read_file(path, data, entry.size, &got) != FAT32_OK)
    {
        heap_free(data);
        return 0;
    }
    data[got] = '\0';
    *size = got;
    return data;
}

/* Text that grows on the heap, for the files */
typedef struct
{
    char *data;
    uint32_t size, capacity;
    bool failed;
} text_t;

static void put(text_t *t, const char *part, uint32_t length)
{
    if (t->failed)
        return;
    if (t->size + length + 1 > t->capacity)
    {
        uint32_t capacity = t->capacity ? t->capacity : 4096u;
        while (capacity < t->size + length + 1)
            capacity *= 2;
        char *bigger = heap_resize(t->data, capacity);
        if (!bigger)
        {
            t->failed = true;
            return;
        }
        t->data = bigger;
        t->capacity = capacity;
    }
    memcpy(t->data + t->size, part, length);
    t->size += length;
    t->data[t->size] = '\0';
}

static void put_text(text_t *t, const char *part)
{
    put(t, part, text_length(part));
}

static void put_number(text_t *t, int64_t value)
{
    char digits[24];
    unsigned count = 0;
    bool negative = value < 0;
    uint64_t v = negative ? (uint64_t)-value : (uint64_t)value;
    do
    {
        /* Ten from a 64-bit number without 64-bit division: by parts of 32 bits */
        uint32_t high = (uint32_t)(v >> 32), low = (uint32_t)v;
        uint32_t high_q = high / 10u, rest = high % 10u;
        uint64_t part = ((uint64_t)rest << 32) | low;
        /* part < 10 * 2^32: divide by 10 in two steps of 16 bits */
        uint32_t upper = (uint32_t)(part >> 16), upper_q = upper / 10u, upper_r = upper % 10u;
        uint32_t lower = (upper_r << 16) | (uint32_t)(part & 0xFFFFu);
        uint32_t lower_q = lower / 10u, digit = lower % 10u;
        v = ((uint64_t)high_q << 32) + ((uint64_t)upper_q << 16) + lower_q;
        digits[count++] = (char)('0' + digit);
    } while (v);
    if (negative)
        put(t, "-", 1);
    while (count)
        put(t, &digits[--count], 1);
}

static int64_t parse_number64(const char *text, bool *ok)
{
    bool negative = *text == '-';
    if (negative || *text == '+')
        ++text;
    int64_t value = 0;
    unsigned digits = 0;
    while (*text >= '0' && *text <= '9')
    {
        if (value < 100000000000000000)
            value = value * 10 + (*text - '0');
        ++text;
        ++digits;
    }
    *ok = digits > 0;
    return negative ? -value : value;
}

/* Public suffixes */

static void read_suffixes(void)
{
    if (suffixes_read)
        return;
    suffixes_read = true;
    uint32_t size;
    suffixes = (char *)load_file(SUFFIXES_FILE, &size, 256u * 1024u);
}

/* The public suffix of host: the longest of the list that host ends with, or else its last
   label. */
static const char *public_suffix(const char *host, uint32_t *length)
{
    read_suffixes();
    uint32_t h = text_length(host);
    const char *best = 0;
    uint32_t best_length = 0;
    for (const char *line = suffixes; line && *line;)
    {
        const char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        uint32_t l = (uint32_t)(end - line);
        if (l && *line != '#' && l <= h && l > best_length &&
            same_text_nocase(host + h - l, l, line, l) && (l == h || host[h - l - 1] == '.'))
        {
            best = host + h - l;
            best_length = l;
        }
        while (*end == '\n' || *end == '\r')
            ++end;
        line = end;
    }
    if (!best)
    {
        best = host + h;
        while (best > host && best[-1] != '.')
            --best;
        best_length = (uint32_t)(host + h - best);
    }
    *length = best_length;
    return best;
}

/* The registrable domain of host: its public suffix and one label more; 0 when host is a
   public suffix itself. */
static const char *registrable(const char *host)
{
    if (is_ip(host))
        return host;
    uint32_t length;
    const char *suffix = public_suffix(host, &length);
    if (suffix == host)
        return 0;
    const char *start = suffix - 1; /* the dot */
    while (start > host && start[-1] != '.')
        --start;
    return start;
}

bool same_site(const char *a, const char *b)
{
    const char *ra = registrable(a), *rb = registrable(b);
    if (!ra || !rb)
        return text_same_nocase(a, b);
    return text_same_nocase(ra, rb);
}

/* Cookies */

static void cookie_free(uint32_t i)
{
    heap_free(cookies[i].name);
    cookies[i] = cookies[--cookie_count];
}

static bool domain_match(const char *host, const cookie_t *c)
{
    if (c->host_only || is_ip(host))
        return text_same_nocase(host, c->domain);
    return ends_with_label(host, c->domain);
}

static bool path_match(const char *path, const char *cookie_path)
{
    uint32_t c = text_length(cookie_path);
    uint32_t p = 0;
    while (path[p] && path[p] != '?' && path[p] != '#')
        ++p;
    if (c > p)
        return false;
    for (uint32_t i = 0; i < c; ++i)
        if (path[i] != cookie_path[i])
            return false;
    return c == p || cookie_path[c - 1] == '/' || path[c] == '/';
}

static void drop_expired(int64_t now)
{
    for (uint32_t i = 0; i < cookie_count;)
        if (cookies[i].expires && cookies[i].expires <= now)
        {
            cookies_dirty = true;
            cookie_free(i);
        }
        else
            ++i;
}

/* The date of an Expires attribute by the parsing algorithm of RFC 6265, 5.1.1 */
static int64_t days_from_civil64(int32_t y, uint32_t m, uint32_t d)
{
    y -= m <= 2;
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t of_era = (uint32_t)(y - era * 400);
    uint32_t of_year = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return (int64_t)era * 146097 + (int64_t)(of_era * 365 + of_era / 4 - of_era / 100 + of_year) -
           719468;
}

static bool parse_date(const char *text, int64_t *out)
{
    static const char months[] = "janfebmaraprmayjunjulaugsepoctnovdec";
    int32_t hour = -1, minute = 0, second = 0, day = -1, month = -1, year = -1;
    const char *p = text;
    while (*p)
    {
        /* Delimiters: anything but letters, digits and : */
        while (*p && !((*p >= '0' && *p <= '9') ||
                       (ascii_lower(*p) >= 'a' && ascii_lower(*p) <= 'z') || *p == ':'))
            ++p;
        const char *start = p;
        while (*p && ((*p >= '0' && *p <= '9') ||
                      (ascii_lower(*p) >= 'a' && ascii_lower(*p) <= 'z') || *p == ':'))
            ++p;
        uint32_t length = (uint32_t)(p - start);
        if (!length)
            continue;
        uint32_t digits = 0;
        while (digits < length && start[digits] >= '0' && start[digits] <= '9')
            ++digits;
        if (hour < 0 && digits >= 1 && digits <= 2 && digits < length && start[digits] == ':')
        {
            int32_t parts[3] = {0, 0, 0};
            unsigned count = 0;
            const char *q = start;
            bool ok = true;
            while (q < p && count < 3)
            {
                uint32_t n = 0, v = 0;
                while (q < p && *q >= '0' && *q <= '9' && n < 2)
                    v = v * 10 + (uint32_t)(*q++ - '0'), ++n;
                if (!n)
                {
                    ok = false;
                    break;
                }
                parts[count++] = (int32_t)v;
                if (q < p && *q == ':')
                    ++q;
                else
                    break;
            }
            if (ok && count == 3)
            {
                hour = parts[0];
                minute = parts[1];
                second = parts[2];
                continue;
            }
        }
        if (day < 0 && digits >= 1 && digits <= 2)
        {
            day = digits == 1 ? start[0] - '0' : (start[0] - '0') * 10 + start[1] - '0';
            continue;
        }
        if (month < 0 && length >= 3 && !digits)
        {
            for (int m = 0; m < 12; ++m)
                if (same_text_nocase(start, 3, months + m * 3, 3))
                    month = m + 1;
            if (month >= 0)
                continue;
        }
        if (year < 0 && digits >= 2 && digits <= 4)
        {
            int32_t v = 0;
            for (uint32_t i = 0; i < digits; ++i)
                v = v * 10 + start[i] - '0';
            year = v;
            continue;
        }
    }
    if (year >= 70 && year <= 99)
        year += 1900;
    else if (year >= 0 && year <= 69)
        year += 2000;
    if (day < 1 || day > 31 || month < 1 || year < 1601 || hour < 0 || hour > 23 || minute > 59 ||
        second > 59)
        return false;
    int64_t days = days_from_civil64(year, (uint32_t)month, (uint32_t)day);
    *out = ((days * 24 + hour) * 60 + minute) * 60 + second;
    return true;
}

static void trim(const char **start, const char **end)
{
    while (*start < *end && (**start == ' ' || **start == '\t'))
        ++*start;
    while (*end > *start && ((*end)[-1] == ' ' || (*end)[-1] == '\t'))
        --*end;
}

static bool add_cookie(const char *name, uint32_t name_length, const char *value,
                       uint32_t value_length, const char *domain, const char *path,
                       const cookie_t *flags)
{
    uint32_t d = text_length(domain), p = text_length(path);
    char *block = heap_alloc(name_length + value_length + d + p + 4);
    if (!block)
        return false;
    if (cookie_count == cookie_capacity)
    {
        uint32_t capacity = cookie_capacity ? cookie_capacity * 2 : 64;
        cookie_t *bigger = heap_resize(cookies, capacity * sizeof(cookie_t));
        if (!bigger)
        {
            heap_free(block);
            return false;
        }
        cookies = bigger;
        cookie_capacity = capacity;
    }
    cookie_t *c = &cookies[cookie_count++];
    *c = *flags;
    c->name = block;
    memcpy(c->name, name, name_length);
    c->name[name_length] = '\0';
    c->value = c->name + name_length + 1;
    memcpy(c->value, value, value_length);
    c->value[value_length] = '\0';
    c->domain = c->value + value_length + 1;
    memcpy(c->domain, domain, d + 1);
    for (char *q = c->domain; *q; ++q)
        *q = ascii_lower(*q);
    c->path = c->domain + d + 1;
    memcpy(c->path, path, p + 1);
    c->used = ++use_serial;
    return true;
}

/* Room for one more: the expired first, then the least used of the site, then of all */
static void make_room(const char *domain, int64_t now)
{
    drop_expired(now);
    const char *site = registrable(domain);
    uint32_t same = 0, oldest_same = UINT32_MAX, oldest = UINT32_MAX;
    for (uint32_t i = 0; i < cookie_count; ++i)
    {
        const char *other = registrable(cookies[i].domain);
        bool mine = site && other ? text_same_nocase(site, other) : false;
        if (mine)
        {
            ++same;
            if (oldest_same == UINT32_MAX || cookies[i].used < cookies[oldest_same].used)
                oldest_same = i;
        }
        if (oldest == UINT32_MAX || cookies[i].used < cookies[oldest].used)
            oldest = i;
    }
    if (same >= COOKIE_SITE_LIMIT && oldest_same != UINT32_MAX)
        cookie_free(oldest_same);
    else if (cookie_count >= COOKIE_LIMIT && oldest != UINT32_MAX)
        cookie_free(oldest);
}

void cookie_set(const char *host, const char *path, bool secure, const char *line, bool http,
                int64_t now)
{
    cookies_load();
    if (text_length(line) > COOKIE_SIZE)
        return;
    const char *end = line;
    while (*end && *end != ';')
        ++end;
    const char *equals = line;
    while (equals < end && *equals != '=')
        ++equals;
    const char *name = line, *name_end = equals < end ? equals : line;
    const char *value = equals < end ? equals + 1 : line, *value_end = end;
    trim(&name, &name_end);
    trim(&value, &value_end);
    if (name == name_end && value == value_end)
        return;
    for (const char *q = name; q < value_end; ++q)
        if ((uint8_t)*q < 0x20 || *q == 0x7F)
            return;
    cookie_t flags = {0};
    flags.created = now;
    char domain[256] = "";
    char cookie_path[512] = "";
    bool has_max_age = false;
    int64_t expires = 0;
    for (const char *a = end; *a == ';';)
    {
        const char *start = a + 1, *stop = start;
        while (*stop && *stop != ';')
            ++stop;
        a = stop;
        const char *key = start, *eq = start;
        while (eq < stop && *eq != '=')
            ++eq;
        const char *key_end = eq, *v = eq < stop ? eq + 1 : stop, *v_end = stop;
        trim(&key, &key_end);
        trim(&v, &v_end);
        uint32_t kl = (uint32_t)(key_end - key), vl = (uint32_t)(v_end - v);
        char text[256];
        if (vl >= sizeof(text))
            vl = sizeof(text) - 1;
        memcpy(text, v, vl);
        text[vl] = '\0';
        if (same_text_nocase(key, kl, "expires", 7) && !has_max_age)
        {
            int64_t when;
            if (parse_date(text, &when))
                expires = when <= 0 ? -1 : when;
        }
        else if (same_text_nocase(key, kl, "max-age", 7))
        {
            bool ok;
            int64_t seconds = parse_number64(text, &ok);
            if (ok && (text[0] == '-' || (text[0] >= '0' && text[0] <= '9')))
            {
                has_max_age = true;
                expires = seconds <= 0 ? -1 : now + seconds;
            }
        }
        else if (same_text_nocase(key, kl, "domain", 6) && vl)
            text_copy(domain, text[0] == '.' ? text + 1 : text, sizeof(domain));
        else if (same_text_nocase(key, kl, "path", 4) && vl && text[0] == '/')
            text_copy(cookie_path, text, sizeof(cookie_path));
        else if (same_text_nocase(key, kl, "secure", 6))
            flags.secure = true;
        else if (same_text_nocase(key, kl, "httponly", 8))
            flags.http_only = true;
        else if (same_text_nocase(key, kl, "samesite", 8))
            flags.same_site = same_text_nocase(text, vl, "strict", 6) ? 2
                              : same_text_nocase(text, vl, "none", 4) ? 3
                                                                      : 1;
    }
    if (flags.secure && !secure)
        return;
    if (flags.http_only && !http)
        return;
    if (domain[0])
    {
        for (char *q = domain; *q; ++q)
            *q = ascii_lower(*q);
        if (!registrable(domain) || is_ip(domain))
        {
            /* A public suffix, or an address: only for that very host */
            if (!text_same_nocase(domain, host))
                return;
            flags.host_only = true;
        }
        else if (!ends_with_label(host, domain) || (is_ip(host) && !text_same_nocase(host, domain)))
            return;
    }
    else
    {
        text_copy(domain, host, sizeof(domain));
        flags.host_only = true;
    }
    if (!cookie_path[0])
    {
        /* The folder of the address */
        uint32_t last = 0, i = 0;
        for (; path[i] && path[i] != '?' && path[i] != '#'; ++i)
            if (path[i] == '/')
                last = i;
        if (path[0] != '/' || last == 0)
            text_copy(cookie_path, "/", sizeof(cookie_path));
        else
        {
            if (last >= sizeof(cookie_path))
                last = sizeof(cookie_path) - 1;
            memcpy(cookie_path, path, last);
            cookie_path[last] = '\0';
        }
    }
    uint32_t nl = (uint32_t)(name_end - name);
    /* Prefixes of RFC 6265bis */
    if (nl >= 9 && same_text_nocase(name, 9, "__Secure-", 9) && !flags.secure)
        return;
    if (nl >= 7 && same_text_nocase(name, 7, "__Host-", 7) &&
        (!flags.secure || !flags.host_only || !text_same(cookie_path, "/")))
        return;
    flags.expires = expires;
    for (uint32_t i = 0; i < cookie_count; ++i)
    {
        cookie_t *c = &cookies[i];
        if (text_length(c->name) == nl && same_bytes(c->name, name, nl) &&
            text_same_nocase(c->domain, domain) && text_same(c->path, cookie_path) &&
            c->host_only == flags.host_only)
        {
            if (c->http_only && !http)
                return;
            flags.created = c->created;
            cookie_free(i);
            cookies_dirty = true;
            break;
        }
    }
    if (expires < 0)
        return; /* that was a deletion */
    make_room(domain, now);
    if (add_cookie(name, nl, value, (uint32_t)(value_end - value), domain, cookie_path, &flags) &&
        expires)
        cookies_dirty = true;
}

void cookie_header(const char *host, const char *path, bool secure, bool http, int64_t now,
                   char *out, uint32_t capacity)
{
    cookies_load();
    drop_expired(now);
    out[0] = '\0';
    uint32_t used = 0;
    /* Longer paths first, then the older ones: a simple choice of the next each time */
    static uint8_t taken[COOKIE_LIMIT + COOKIE_SITE_LIMIT];
    uint32_t count = cookie_count < sizeof(taken) ? cookie_count : sizeof(taken);
    memset(taken, 0, count);
    for (;;)
    {
        uint32_t best = UINT32_MAX;
        for (uint32_t i = 0; i < count; ++i)
        {
            const cookie_t *c = &cookies[i];
            if (taken[i] || !domain_match(host, c) || !path_match(path, c->path) ||
                (c->secure && !secure) || (c->http_only && !http))
                continue;
            if (best == UINT32_MAX || text_length(c->path) > text_length(cookies[best].path) ||
                (text_length(c->path) == text_length(cookies[best].path) &&
                 c->created < cookies[best].created))
                best = i;
        }
        if (best == UINT32_MAX)
            break;
        taken[best] = 1;
        cookie_t *c = &cookies[best];
        uint32_t n = text_length(c->name), v = text_length(c->value);
        uint32_t need = n + v + (n ? 1 : 0) + (used ? 2 : 0);
        if (used + need + 1 > capacity)
            continue;
        if (used)
        {
            out[used++] = ';';
            out[used++] = ' ';
        }
        memcpy(out + used, c->name, n);
        used += n;
        if (n)
            out[used++] = '=';
        memcpy(out + used, c->value, v);
        used += v;
        out[used] = '\0';
        c->used = ++use_serial;
    }
}

/* One field of a line of the file, ended in place */
static char *field(char **cursor)
{
    char *start = *cursor, *p = start;
    while (*p && *p != '\t')
        ++p;
    if (*p)
        *p++ = '\0';
    *cursor = p;
    return start;
}

void cookies_load(void)
{
    if (cookies_loaded)
        return;
    cookies_loaded = true;
    uint32_t size;
    char *text = (char *)load_file(COOKIES_FILE, &size, COOKIE_FILE_LIMIT);
    if (!text)
        return;
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        if (end > line && end[-1] == '\r')
            end[-1] = '\0';
        if (*line && *line != '#')
        {
            char *cursor = line;
            char *domain = field(&cursor), *host_only = field(&cursor), *path = field(&cursor);
            char *secure = field(&cursor), *http_only = field(&cursor), *same = field(&cursor);
            char *expires = field(&cursor), *created = field(&cursor), *name = field(&cursor);
            char *value = cursor;
            bool ok1, ok2;
            cookie_t flags = {0};
            flags.host_only = host_only[0] == '1';
            flags.secure = secure[0] == '1';
            flags.http_only = http_only[0] == '1';
            flags.same_site = (uint8_t)(same[0] >= '0' && same[0] <= '3' ? same[0] - '0' : 0);
            flags.expires = parse_number64(expires, &ok1);
            flags.created = parse_number64(created, &ok2);
            if (ok1 && ok2 && flags.expires > 0 && domain[0] && path[0] == '/' &&
                cookie_count < COOKIE_LIMIT)
                (void)add_cookie(name, text_length(name), value, text_length(value), domain, path,
                                 &flags);
        }
        line = next;
    }
    heap_free(text);
}

void cookies_save(void)
{
    if (!cookies_dirty)
        return;
    cookies_dirty = false;
    text_t t = {0};
    put_text(&t, "# Cookies of the browser: domain, host only, path, secure, HTTP only, "
                 "SameSite, expiry, creation, name and value\n");
    for (uint32_t i = 0; i < cookie_count; ++i)
    {
        const cookie_t *c = &cookies[i];
        if (!c->expires)
            continue;
        put_text(&t, c->domain);
        put_text(&t, c->host_only ? "\t1\t" : "\t0\t");
        put_text(&t, c->path);
        put_text(&t, c->secure ? "\t1" : "\t0");
        put_text(&t, c->http_only ? "\t1\t" : "\t0\t");
        char same[2] = {(char)('0' + c->same_site), 0};
        put_text(&t, same);
        put_text(&t, "\t");
        put_number(&t, c->expires);
        put_text(&t, "\t");
        put_number(&t, c->created);
        put_text(&t, "\t");
        put_text(&t, c->name);
        put_text(&t, "\t");
        put_text(&t, c->value);
        put_text(&t, "\n");
    }
    if (!t.failed)
        (void)app_api->write_file(COOKIES_FILE, (const uint8_t *)t.data, t.size);
    heap_free(t.data);
}

void cookies_clear(void)
{
    cookies_load();
    while (cookie_count)
        cookie_free(cookie_count - 1);
    cookies_dirty = true;
    cookies_save();
}

uint32_t cookies_count(void)
{
    cookies_load();
    return cookie_count;
}

/* Web storage */

struct storage_area
{
    char origin[ORIGIN_CAPACITY];
    int kind;
    char **keys; /* each key's block holds its value after it */
    uint32_t count, capacity;
    uint32_t bytes;
    bool dirty;
    char file[40];
};

static storage_area_t *areas[AREA_LIMIT];
static uint32_t area_count;

static uint32_t hash_text(const char *text)
{
    uint32_t h = 2166136261u;
    for (; *text; ++text)
        h = (h ^ (uint8_t)*text) * 16777619u;
    return h;
}

static const char *value_of(const char *key)
{
    return key + text_length(key) + 1;
}

static bool area_put(storage_area_t *a, const char *key, uint32_t key_length, const char *value,
                     uint32_t value_length)
{
    if (a->count == a->capacity)
    {
        uint32_t capacity = a->capacity ? a->capacity * 2 : 16;
        char **bigger = heap_resize(a->keys, capacity * sizeof(char *));
        if (!bigger)
            return false;
        a->keys = bigger;
        a->capacity = capacity;
    }
    char *block = heap_alloc(key_length + value_length + 2);
    if (!block)
        return false;
    memcpy(block, key, key_length);
    block[key_length] = '\0';
    memcpy(block + key_length + 1, value, value_length);
    block[key_length + 1 + value_length] = '\0';
    a->keys[a->count++] = block;
    a->bytes += key_length + value_length;
    return true;
}

/* \t, \n, \r and \ in the file */
static uint32_t unescape(char *text)
{
    char *out = text;
    for (char *p = text; *p; ++p)
    {
        if (*p == '\\' && p[1])
        {
            ++p;
            *out++ = *p == 't' ? '\t' : *p == 'n' ? '\n' : *p == 'r' ? '\r' : *p;
        }
        else
            *out++ = *p;
    }
    *out = '\0';
    return (uint32_t)(out - text);
}

static void put_escaped(text_t *t, const char *text)
{
    for (const char *p = text; *p;)
    {
        const char *start = p;
        while (*p && *p != '\t' && *p != '\n' && *p != '\r' && *p != '\\')
            ++p;
        put(t, start, (uint32_t)(p - start));
        if (!*p)
            break;
        put_text(t, *p == '\t' ? "\\t" : *p == '\n' ? "\\n" : *p == '\r' ? "\\r" : "\\\\");
        ++p;
    }
}

/* The file of a local area: the first of a few names by the hash that is free or its own */
static void area_load(storage_area_t *a)
{
    uint32_t h = hash_text(a->origin);
    for (unsigned attempt = 0; attempt < 4; ++attempt)
    {
        char name[40];
        name[0] = '\0';
        text_append(text_append_hex(text_append(name, STORAGE_FOLDER "/"), h + attempt, 8), ".TXT");
        uint32_t size;
        char *text = (char *)load_file(name, &size, STORAGE_QUOTA * 2u + 4096u);
        if (!text)
        {
            text_copy(a->file, name, sizeof(a->file));
            return;
        }
        char *line = text, *end = line;
        while (*end && *end != '\n')
            ++end;
        bool mine = (uint32_t)(end - line) == text_length(a->origin) &&
                    same_bytes(line, a->origin, text_length(a->origin));
        if (mine)
        {
            text_copy(a->file, name, sizeof(a->file));
            line = *end ? end + 1 : end;
            while (*line)
            {
                end = line;
                while (*end && *end != '\n')
                    ++end;
                char *next = *end ? end + 1 : end;
                *end = '\0';
                char *tab = line;
                while (*tab && *tab != '\t')
                    ++tab;
                if (*tab)
                {
                    *tab = '\0';
                    uint32_t kl = unescape(line), vl = unescape(tab + 1);
                    if (a->bytes + kl + vl <= STORAGE_QUOTA)
                        (void)area_put(a, line, kl, tab + 1, vl);
                }
                line = next;
            }
            heap_free(text);
            return;
        }
        heap_free(text);
    }
    a->file[0] = '\0'; /* no room: it lives while the window is open */
}

storage_area_t *storage_area(const char *origin, int kind)
{
    for (uint32_t i = 0; i < area_count; ++i)
        if (areas[i]->kind == kind && text_same(areas[i]->origin, origin))
            return areas[i];
    if (area_count == AREA_LIMIT)
    {
        /* The oldest goes; a local one is saved first */
        storage_save();
        storage_area_t *old = areas[0];
        storage_clear(old);
        heap_free(old->keys);
        heap_free(old);
        memmove(&areas[0], &areas[1], (AREA_LIMIT - 1) * sizeof(areas[0]));
        --area_count;
    }
    storage_area_t *a = heap_alloc(sizeof(storage_area_t));
    if (!a)
        return 0;
    memset(a, 0, sizeof(*a));
    text_copy(a->origin, origin, sizeof(a->origin));
    a->kind = kind;
    if (kind == 1)
        area_load(a);
    a->dirty = false;
    areas[area_count++] = a;
    return a;
}

uint32_t storage_count(storage_area_t *a)
{
    return a ? a->count : 0;
}

const char *storage_key(storage_area_t *a, uint32_t index)
{
    return a && index < a->count ? a->keys[index] : 0;
}

static int32_t find_key(storage_area_t *a, const char *key)
{
    for (uint32_t i = 0; a && i < a->count; ++i)
        if (text_same(a->keys[i], key))
            return (int32_t)i;
    return -1;
}

const char *storage_get(storage_area_t *a, const char *key)
{
    int32_t i = find_key(a, key);
    return i < 0 ? 0 : value_of(a->keys[i]);
}

static void drop_key(storage_area_t *a, uint32_t i)
{
    a->bytes -= text_length(a->keys[i]) + text_length(value_of(a->keys[i]));
    heap_free(a->keys[i]);
    memmove(&a->keys[i], &a->keys[i + 1], (a->count - i - 1) * sizeof(char *));
    --a->count;
    a->dirty = true;
}

bool storage_set(storage_area_t *a, const char *key, const char *value)
{
    if (!a)
        return false;
    uint32_t kl = text_length(key), vl = text_length(value);
    int32_t i = find_key(a, key);
    uint32_t old = i < 0 ? 0 : kl + text_length(value_of(a->keys[i]));
    if (a->bytes - old + kl + vl > STORAGE_QUOTA)
        return false;
    if (i >= 0 && text_same(value_of(a->keys[i]), value))
        return true;
    char *block = heap_alloc(kl + vl + 2);
    if (!block)
        return false;
    memcpy(block, key, kl + 1);
    memcpy(block + kl + 1, value, vl + 1);
    if (i >= 0)
    {
        a->bytes -= old;
        heap_free(a->keys[i]);
        a->keys[i] = block;
        a->bytes += kl + vl;
    }
    else
    {
        heap_free(block);
        if (!area_put(a, key, kl, value, vl))
            return false;
    }
    a->dirty = true;
    return true;
}

void storage_remove(storage_area_t *a, const char *key)
{
    int32_t i = find_key(a, key);
    if (i >= 0)
        drop_key(a, (uint32_t)i);
}

void storage_clear(storage_area_t *a)
{
    while (a && a->count)
        drop_key(a, a->count - 1);
}

void storage_save(void)
{
    bool folder = false;
    for (uint32_t i = 0; i < area_count; ++i)
    {
        storage_area_t *a = areas[i];
        if (a->kind != 1 || !a->dirty || !a->file[0])
            continue;
        a->dirty = false;
        if (!a->count)
        {
            (void)app_api->remove(a->file, false);
            continue;
        }
        if (!folder)
        {
            (void)app_api->make_directory(STORAGE_FOLDER);
            folder = true;
        }
        text_t t = {0};
        put_text(&t, a->origin);
        put_text(&t, "\n");
        for (uint32_t k = 0; k < a->count; ++k)
        {
            put_escaped(&t, a->keys[k]);
            put_text(&t, "\t");
            put_escaped(&t, value_of(a->keys[k]));
            put_text(&t, "\n");
        }
        if (!t.failed)
            (void)app_api->write_file(a->file, (const uint8_t *)t.data, t.size);
        heap_free(t.data);
    }
}

static char forget_names[64][13];
static uint32_t forget_count;

static void forget_visit(const fat32_entry_t *entry)
{
    if (forget_count < 64 && !entry->directory)
        text_copy(forget_names[forget_count++], entry->name, sizeof(forget_names[0]));
}

void storage_forget_all(void)
{
    for (uint32_t i = 0; i < area_count; ++i)
        if (areas[i]->kind == 1)
        {
            storage_clear(areas[i]);
            areas[i]->dirty = false;
        }
    /* The list is read in rounds, as the folder changes while files go */
    for (unsigned round = 0; round < 64; ++round)
    {
        forget_count = 0;
        if (app_api->list(STORAGE_FOLDER, forget_visit) != FAT32_OK || !forget_count)
            break;
        for (uint32_t i = 0; i < forget_count; ++i)
        {
            char path[40];
            text_append(text_append(path, STORAGE_FOLDER "/"), forget_names[i]);
            (void)app_api->remove(path, false);
        }
    }
}
