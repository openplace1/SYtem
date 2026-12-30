#include "stack.h"

/* Names that are not in HOSTS go to the DNS servers over UDP, IPv4 or IPv6 as the server's
   address is. NET_RESOLVE asks for A records only; NET_RESOLVE6 asks for AAAA and A at once
   and answers when both are in (or have failed). Answers stay in a small cache for as long
   as the server allows, at most an hour. */

#define QUERY_LIMIT 16u
#define CACHE_LIMIT 32u
#define TRY_MS 2000u
#define TRY_LIMIT 4u
#define TTL_MIN 10u
#define TTL_MAX 3600u
#define RECORD_LIMIT 32u
#define ALIAS_LIMIT 8u
#define DNS_HEADER 12u
#define DNS_PORT_FIRST 49152u
#define TYPE_A 1u
#define TYPE_CNAME 5u
#define TYPE_AAAA 28u
#define CLASS_IN 1u
#define FOUR_LIMIT NET_RESOLVE_LIMIT
#define SIX_LIMIT NET_RESOLVE_LIMIT
#define WANT_A 1u
#define WANT_AAAA 2u

typedef struct
{
    bool used;
    uint32_t expires;
    bool six; /* AAAA records were asked too */
    uint32_t four_count, six_count;
    uint32_t four[FOUR_LIMIT];
    net_ip_t sixes[SIX_LIMIT];
    char name[NET_NAME_CAPACITY];
    char canonical[NET_NAME_CAPACITY];
} entry_t;

typedef struct
{
    bool used;
    bool six;        /* a NET_RESOLVE6 request */
    uint8_t pending; /* WANT_* not answered yet */
    uint32_t sender;
    uint32_t id;
    uint32_t reply_size;
    uint16_t query_id; /* A; AAAA uses query_id + 1 */
    unsigned tries;
    int32_t failure; /* the result of a part that failed */
    net_ip_t server;
    uint16_t server_port;
    uint32_t deadline;
    char name[NET_NAME_CAPACITY];
    entry_t found;
} query_t;

typedef struct
{
    uint32_t owner; /* where the name starts in the message */
    uint32_t type;
    uint32_t ttl;
    uint32_t data;
    uint32_t length;
} record_t;

static query_t queries[QUERY_LIMIT];
static entry_t cache[CACHE_LIMIT];
static unsigned cache_next;
static uint16_t port;

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b))
    {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static void copy_name(char *target, const char *source)
{
    unsigned i = 0;
    for (; source[i] && i + 1 < NET_NAME_CAPACITY; ++i)
        target[i] = source[i];
    target[i] = '\0';
}

/* Letters, digits, hyphens and underscores in labels of 1 to 63 characters. */
static bool valid_name(const char *name)
{
    unsigned label = 0;
    unsigned length = 0;
    for (; name[length]; ++length)
    {
        char c = lower(name[length]);
        if (c == '.')
        {
            if (!label)
                return false;
            label = 0;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') ||
            ++label > 63)
            return false;
    }
    return length > 0 && label > 0;
}

/* Reads a name that may point to earlier ones; *at moves past it where it is written. */
static bool read_name(const uint8_t *message, uint32_t size, uint32_t *at, char *name)
{
    uint32_t position = *at;
    unsigned length = 0;
    bool jumped = false;
    for (unsigned steps = 0; steps < 64; ++steps)
    {
        if (position >= size)
            return false;
        uint8_t count = message[position];
        if (count >= 0xC0u)
        {
            if (position + 1 >= size)
                return false;
            if (!jumped)
                *at = position + 2;
            jumped = true;
            position = (uint32_t)(count & 0x3Fu) << 8 | message[position + 1];
            continue;
        }
        if (count > 63)
            return false;
        if (!count)
        {
            if (!jumped)
                *at = position + 1;
            name[length] = '\0';
            return true;
        }
        if (position + 1u + count > size || length + count + 2u > NET_NAME_CAPACITY)
            return false;
        if (length)
            name[length++] = '.';
        for (unsigned i = 0; i < count; ++i)
            name[length++] = (char)message[position + 1 + i];
        position += 1u + count;
    }
    return false;
}

/* Up to NET_RESOLVE6_LIMIT: IPv6 addresses first, at most half of the list while there are
   IPv4 ones too */
static uint32_t both(const entry_t *entry, net_ip_t *out)
{
    uint32_t count = 0, six = 0, four = 0;
    uint32_t six_room = entry->four_count ? NET_RESOLVE6_LIMIT / 2u : NET_RESOLVE6_LIMIT;
    for (; six < entry->six_count && count < six_room; ++six)
        out[count++] = entry->sixes[six];
    for (; four < entry->four_count && count < NET_RESOLVE6_LIMIT; ++four)
        out[count++] = net_ip4(entry->four[four]);
    for (; six < entry->six_count && count < NET_RESOLVE6_LIMIT; ++six)
        out[count++] = entry->sixes[six];
    return count;
}

static void reply(const query_t *query, int32_t result, const entry_t *entry)
{
    static union
    {
        net_resolve_t four;
        net_resolve6_t six;
    } answer;
    memset(&answer, 0, sizeof(answer));
    if (query->six)
    {
        answer.six.header = (net_header_t){.type = NET_RESOLVE6, .id = query->id};
        copy_name(answer.six.name, query->name);
        if (entry && !result)
        {
            answer.six.count = both(entry, answer.six.addresses);
            copy_name(answer.six.canonical, entry->canonical);
        }
        stack_reply(query->sender, &answer, sizeof(answer.six), result);
        return;
    }
    answer.four.header = (net_header_t){.type = NET_RESOLVE, .id = query->id};
    copy_name(answer.four.name, query->name);
    if (entry && !result)
    {
        answer.four.address = entry->four[0];
        answer.four.count = entry->four_count;
        for (unsigned i = 0; i < entry->four_count; ++i)
            answer.four.addresses[i] = entry->four[i];
        copy_name(answer.four.canonical, entry->canonical);
    }
    stack_reply(query->sender, &answer, query->reply_size, result);
}

static const entry_t *cached(const char *name, bool six, uint32_t now)
{
    for (unsigned i = 0; i < CACHE_LIMIT; ++i)
        if (cache[i].used && (int32_t)(cache[i].expires - now) > 0 && (cache[i].six || !six) &&
            same_name(cache[i].name, name))
            return &cache[i];
    return 0;
}

static void send_one(const query_t *query, uint16_t id, uint16_t type)
{
    uint8_t *message = udp_payload(&query->server);
    net_put16(message, id);
    net_put16(message + 2, 0x0100u); /* a standard query; recursion is welcome */
    net_put16(message + 4, 1);
    net_put16(message + 6, 0);
    net_put16(message + 8, 0);
    net_put16(message + 10, 0);
    uint32_t at = DNS_HEADER;
    for (const char *label = query->name; *label;)
    {
        const char *end = label;
        while (*end && *end != '.')
            ++end;
        message[at++] = (uint8_t)(end - label);
        while (label < end)
            message[at++] = (uint8_t)*label++;
        if (*label == '.')
            ++label;
    }
    message[at++] = 0;
    net_put16(message + at, type);
    net_put16(message + at + 2, CLASS_IN);
    (void)udp_send(&query->server, port, query->server_port, at + 4);
}

/* The servers are taken in turn, skipping those this computer has no address to reach. */
static bool send_query(query_t *query)
{
    static net_ip_t servers[STACK_DNS_LIMIT];
    uint16_t ports[STACK_DNS_LIMIT];
    unsigned count = stack_dns_servers(servers, ports);
    for (unsigned skipped = 0; skipped < count; ++skipped)
    {
        unsigned index = (query->tries + skipped) % count;
        net_ip_t source;
        if (!inet_source(&servers[index], &source))
            continue;
        query->server = servers[index];
        query->server_port = ports[index];
        query->deadline = stack_now() + TRY_MS;
        if (query->pending & WANT_AAAA)
            send_one(query, (uint16_t)(query->query_id + 1u), TYPE_AAAA);
        if (query->pending & WANT_A)
            send_one(query, query->query_id, TYPE_A);
        return true;
    }
    return false;
}

/* Some server is reachable from an address this computer has */
static bool reachable_server(void)
{
    static net_ip_t servers[STACK_DNS_LIMIT];
    uint16_t ports[STACK_DNS_LIMIT];
    unsigned count = stack_dns_servers(servers, ports);
    for (unsigned i = 0; i < count; ++i)
    {
        net_ip_t source;
        if (inet_source(&servers[i], &source))
            return true;
    }
    return false;
}

static void start(query_t *asked)
{
    const entry_t *entry = cached(asked->name, asked->six, stack_now());
    if (entry)
    {
        bool any = asked->six ? entry->four_count || entry->six_count : entry->four_count != 0;
        reply(asked, any ? 0 : NET_NOT_FOUND, entry);
        return;
    }
    static net_ip_t servers[STACK_DNS_LIMIT];
    uint16_t ports[STACK_DNS_LIMIT];
    if (!stack_dns_servers(servers, ports))
    {
        reply(asked, NET_NO_SERVER, 0);
        return;
    }
    if (!port || !reachable_server())
    {
        reply(asked, NET_NO_ADDRESS, 0);
        return;
    }
    for (unsigned i = 0; i < QUERY_LIMIT; ++i)
        if (!queries[i].used)
        {
            query_t *query = &queries[i];
            *query = *asked;
            query->used = true;
            query->pending = (uint8_t)(WANT_A | (asked->six ? WANT_AAAA : 0));
            query->query_id = (uint16_t)(stack_random() & 0xFFFEu);
            query->failure = NET_NOT_FOUND;
            query->found = (entry_t){.used = true, .six = asked->six};
            copy_name(query->found.name, asked->name);
            query->found.expires = TTL_MAX;
            (void)send_query(query);
            return;
        }
    reply(asked, NET_BUSY, 0);
}

static bool prepare(query_t *asked, const char *name)
{
    copy_name(asked->name, name);
    unsigned length = 0;
    while (asked->name[length])
        ++length;
    if (length && asked->name[length - 1] == '.')
        asked->name[length - 1] = '\0';
    if (!valid_name(asked->name))
    {
        reply(asked, NET_NOT_FOUND, 0);
        return false;
    }
    return true;
}

void dns_resolve(uint32_t sender, const net_resolve_t *request, uint32_t size)
{
    query_t asked = {.sender = sender, .id = request->header.id, .reply_size = size};
    if (prepare(&asked, request->name))
        start(&asked);
}

void dns_resolve6(uint32_t sender, const net_resolve6_t *request)
{
    query_t asked = {.sender = sender, .id = request->header.id, .six = true,
                     .reply_size = sizeof(net_resolve6_t)};
    if (prepare(&asked, request->name))
        start(&asked);
}

/* Follows the aliases from the name asked and adds the addresses of the last one of the
   type asked to entry; entry->expires keeps the smallest lifetime in seconds. */
static int32_t read_answer(const uint8_t *message, uint32_t size, const query_t *query, uint16_t type,
                           entry_t *entry)
{
    uint32_t flags = net_get16(message + 2);
    uint32_t questions = net_get16(message + 4);
    uint32_t answers = net_get16(message + 6);
    if (!(flags & 0x8000u) || (flags >> 11 & 15u) || questions != 1)
        return NET_INVALID;
    static char name[NET_NAME_CAPACITY];
    uint32_t at = DNS_HEADER;
    if (!read_name(message, size, &at, name) || at + 4 > size || !same_name(name, query->name) ||
        net_get16(message + at) != type || net_get16(message + at + 2) != CLASS_IN)
        return NET_INVALID;
    at += 4;
    uint32_t code = flags & 15u;
    if (code == 3)
        return NET_NOT_FOUND;
    if (code)
        return NET_UNREACHABLE; /* the server failed or refused; another may help */
    static record_t records[RECORD_LIMIT];
    unsigned count = 0;
    for (uint32_t i = 0; i < answers && count < RECORD_LIMIT; ++i)
    {
        record_t *record = &records[count];
        record->owner = at;
        if (!read_name(message, size, &at, name) || at + 10 > size)
            return NET_INVALID;
        record->type = net_get16(message + at);
        uint32_t class = net_get16(message + at + 2);
        record->ttl = net_get32(message + at + 4);
        record->length = net_get16(message + at + 8);
        record->data = at + 10;
        at = record->data + record->length;
        if (at > size)
            return NET_INVALID;
        if (class == CLASS_IN && (record->type == type || record->type == TYPE_CNAME))
            ++count;
    }
    static char current[NET_NAME_CAPACITY];
    copy_name(current, query->name);
    uint32_t ttl = entry->expires;
    for (unsigned alias = 0; alias <= ALIAS_LIMIT; ++alias)
    {
        bool followed = false;
        for (unsigned i = 0; i < count && !followed; ++i)
        {
            uint32_t owner = records[i].owner;
            if (records[i].type != TYPE_CNAME || !read_name(message, size, &owner, name) ||
                !same_name(name, current))
                continue;
            uint32_t target = records[i].data;
            if (!read_name(message, size, &target, name))
                return NET_INVALID;
            copy_name(current, name);
            if (records[i].ttl < ttl)
                ttl = records[i].ttl;
            followed = true;
        }
        if (!followed)
            break;
    }
    unsigned added = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        uint32_t owner = records[i].owner;
        if (records[i].type != type || records[i].length != (type == TYPE_A ? 4u : 16u) ||
            !read_name(message, size, &owner, name) || !same_name(name, current))
            continue;
        const uint8_t *data = message + records[i].data;
        if (type == TYPE_A && entry->four_count < FOUR_LIMIT)
            entry->four[entry->four_count++] = net_get_address(data);
        else if (type == TYPE_AAAA && entry->six_count < SIX_LIMIT)
            memcpy(entry->sixes[entry->six_count++].bytes, data, 16);
        else
            continue;
        ++added;
        if (records[i].ttl < ttl)
            ttl = records[i].ttl;
    }
    entry->expires = ttl;
    if (!same_name(current, query->name))
        copy_name(entry->canonical, current);
    return added ? 0 : NET_NOT_FOUND;
}

static void finish(query_t *query)
{
    entry_t *entry = &query->found;
    bool any = entry->four_count || entry->six_count;
    if (!any)
    {
        reply(query, query->failure, 0);
        query->used = false;
        return;
    }
    uint32_t ttl = entry->expires < TTL_MIN ? TTL_MIN : entry->expires;
    entry->expires = stack_now() + ttl * 1000u;
    cache[cache_next] = *entry;
    cache_next = (cache_next + 1) % CACHE_LIMIT;
    /* an IPv4 request finds no IPv4 address even if it has IPv6 ones */
    reply(query, query->six || entry->four_count ? 0 : NET_NOT_FOUND, entry);
    query->used = false;
}

static void answer(const net_ip_t *source, uint16_t source_port, const uint8_t *message, uint32_t size)
{
    if (size < DNS_HEADER)
        return;
    query_t *query = 0;
    uint16_t id = net_get16(message);
    uint8_t part = 0;
    for (unsigned i = 0; i < QUERY_LIMIT && !query; ++i)
    {
        query_t *q = &queries[i];
        if (!q->used || !net_ip_same(&q->server, source) || q->server_port != source_port)
            continue;
        if ((q->pending & WANT_A) && id == q->query_id)
            part = WANT_A;
        else if ((q->pending & WANT_AAAA) && id == (uint16_t)(q->query_id + 1u))
            part = WANT_AAAA;
        else
            continue;
        query = q;
    }
    if (!query)
        return;
    int32_t result = read_answer(message, size, query, part == WANT_A ? TYPE_A : TYPE_AAAA, &query->found);
    if (result == NET_INVALID)
        return; /* not a real answer: wait for one */
    if (result == NET_UNREACHABLE && query->tries + 1 < TRY_LIMIT)
    {
        ++query->tries;
        if (send_query(query))
            return;
    }
    query->pending &= (uint8_t)~part;
    if (result && result != NET_NOT_FOUND)
        query->failure = result;
    if (!query->pending)
        finish(query);
}

void dns_start(void)
{
    for (unsigned tries = 0; tries < 8 && !port; ++tries)
    {
        uint16_t chosen = (uint16_t)(DNS_PORT_FIRST + stack_random() % 16000u);
        if (udp_listen(chosen, answer))
            port = chosen;
    }
}

void dns_forget(void)
{
    for (unsigned i = 0; i < CACHE_LIMIT; ++i)
        cache[i].used = false;
}

uint32_t dns_run(uint32_t now)
{
    uint32_t next = NO_TIMER;
    for (unsigned i = 0; i < QUERY_LIMIT; ++i)
    {
        query_t *query = &queries[i];
        if (!query->used)
            continue;
        if ((int32_t)(now - query->deadline) >= 0)
        {
            if (++query->tries >= TRY_LIMIT || !send_query(query))
            {
                /* what came in is used: an AAAA server that never answers does not stop A */
                if (query->found.four_count || query->found.six_count)
                    finish(query);
                else
                {
                    reply(query, reachable_server() ? NET_TIMEOUT : NET_NO_ADDRESS, 0);
                    query->used = false;
                }
                continue;
            }
        }
        next = stack_sooner(next, query->deadline - now);
    }
    return next;
}
