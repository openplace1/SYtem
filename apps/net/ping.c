#include "runtime.h"
#include "net/client.h"

/* ping [-4|-6] HOST [COUNT]: sends ICMP echoes (ICMPv6 for IPv6) once a second and reports
   the answers. A name is pinged over IPv4 when it has an IPv4 address, unless -6 asks for
   IPv6. */

#define DATA_SIZE 56u
#define TIMEOUT_MS 4000u
#define INTERVAL_MS 1000u
#define COUNT_LIMIT 1000u

static void print(const char *text)
{
    app_api->print(text);
}

static void print_number(uint32_t value)
{
    char digits[12];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count)
        app_api->putc(digits[--count]);
}

static void print_address(const net_ip_t *address)
{
    char text[NET_IP_TEXT];
    net_format_ip(address, text);
    print(text);
}

/* One echo over IPv4 or IPv6: from, ttl and time from the answer */
static int32_t echo(const net_ip_t *address, uint32_t sequence, net_ip_t *from, uint32_t *ttl, uint32_t *time_ms)
{
    uint32_t v4;
    int32_t got;
    if (net_ip_v4(address, &v4))
    {
        static net_ping_t ping;
        ping = (net_ping_t){.header.type = NET_PING, .address = v4, .size = DATA_SIZE, .timeout_ms = TIMEOUT_MS,
                            .sequence = sequence};
        got = net_call(&ping, sizeof(ping), &ping, sizeof(ping), TIMEOUT_MS + 2000u);
        *from = ping.from ? net_ip_from4(ping.from) : (net_ip_t){{0}};
        *ttl = ping.ttl;
        *time_ms = ping.time_ms;
        return got;
    }
    static net_ping6_t ping6;
    ping6 = (net_ping6_t){.header.type = NET_PING6, .address = *address, .size = DATA_SIZE,
                          .timeout_ms = TIMEOUT_MS, .sequence = sequence};
    got = net_call(&ping6, sizeof(ping6), &ping6, sizeof(ping6), TIMEOUT_MS + 2000u);
    *from = ping6.from;
    *ttl = ping6.ttl;
    *time_ms = ping6.time_ms;
    return got;
}

/* true when the addresses differ */
static bool different_ip(const net_ip_t *a, const net_ip_t *b)
{
    for (unsigned i = 0; i < 16; ++i)
        if (a->bytes[i] != b->bytes[i])
            return true;
    return false;
}

static bool parse_count(const char *text, uint32_t *count)
{
    uint32_t value = 0;
    unsigned digits = 0;
    for (; *text >= '0' && *text <= '9' && digits < 5; ++text, ++digits)
        value = value * 10u + (uint32_t)(*text - '0');
    if (!digits || *text || !value || value > COUNT_LIMIT)
        return false;
    *count = value;
    return true;
}

static int usage(void)
{
    print("Usage: ping [-4|-6] HOST [COUNT], such as ping 10.0.2.2, ping gateway 2 or ping fec0::2\n");
    return 1;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 10)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[4];
    unsigned count = 0;
    const char *source = api->command_line ? api->command_line : "";
    unsigned length = 0;
    while (source[length] && length + 1 < sizeof(line))
    {
        line[length] = source[length];
        ++length;
    }
    line[length] = '\0';
    for (char *c = line; *c;)
    {
        while (*c == ' ' || *c == '\t')
            *c++ = '\0';
        if (!*c)
            break;
        if (count < 4)
            words[count] = c;
        ++count;
        while (*c && *c != ' ' && *c != '\t')
            ++c;
    }
    uint32_t echoes = 4;
    unsigned first = 1, family = 0;
    if (count >= 2 && (words[1][0] == '-' && (words[1][1] == '4' || words[1][1] == '6') && !words[1][2]))
    {
        family = (unsigned)(words[1][1] - '0');
        first = 2;
    }
    if (count < first + 1 || count > first + 2 || count > 4 ||
        (count == first + 2 && !parse_count(words[first + 1], &echoes)))
        return usage();
    const char *host = words[first];

    net_ip_t address;
    const char *text = host;
    bool literal = net_parse_ip(&text, &address) && !*text;
    int32_t got = 0;
    if (!literal)
    {
        static net_resolve6_t resolve;
        got = net_resolve6(host, &resolve);
        bool found = false;
        /* IPv4 first unless -6; IPv6 only if that is all there is or -6 asked for it */
        for (unsigned pass = 0; pass < 2 && !found && !got; ++pass)
            for (uint32_t i = 0; i < resolve.count && !found; ++i)
            {
                bool four = net_ip_v4(&resolve.addresses[i], 0);
                bool wanted = family == 4 ? four : family == 6 ? !four : four == (pass == 0);
                if (wanted)
                {
                    address = resolve.addresses[i];
                    found = true;
                }
            }
        if (!got && !found)
            got = NET_NOT_FOUND;
    }
    else if ((family == 4 && !net_ip_v4(&address, 0)) || (family == 6 && net_ip_v4(&address, 0)))
        got = NET_INVALID;
    if (got < 0)
    {
        print("ping: ");
        print(host);
        print(": ");
        if (literal)
            print(family == 6 ? "-6 needs an IPv6 address" : "-4 needs an IPv4 address");
        else if (got == NET_NOT_FOUND && family)
            print(family == 6 ? "the host has no IPv6 address" : "the host has no IPv4 address");
        else
            print(net_error(got));
        print(".\n");
        return 1;
    }
    print("Pinging ");
    print(host);
    if (!literal)
    {
        print(" (");
        print_address(&address);
        print(")");
    }
    print(" with ");
    print_number(DATA_SIZE);
    print(" bytes of data:\n");

    uint32_t sent = 0, received = 0;
    for (uint32_t sequence = 1; sequence <= echoes; ++sequence)
    {
        ++sent;
        uint32_t started = app_api->milliseconds();
        net_ip_t from;
        uint32_t ttl = 0, time_ms = 0;
        got = echo(&address, sequence, &from, &ttl, &time_ms);
        if (got >= 0)
        {
            ++received;
            print("Reply from ");
            print_address(&from);
            print(": time=");
            print_number(time_ms);
            print(net_ip_v4(&address, 0) ? " ms TTL=" : " ms hops=");
            print_number(ttl);
            app_api->putc('\n');
        }
        else
        {
            /* A router that reports the problem is named. */
            if (!net_ip_empty(&from) && !net_ip_v4(&from, 0) == !net_ip_v4(&address, 0) &&
                different_ip(&from, &address) && got != NET_NO_DRIVER)
            {
                print("Reply from ");
                print_address(&from);
                print(": ");
            }
            else
                print("No reply: ");
            print(net_error(got));
            print(".\n");
            if (got == NET_NO_DRIVER || got == NET_NO_ADDRESS || got == NET_INVALID)
                break;
        }
        uint32_t spent = app_api->milliseconds() - started;
        if (sequence < echoes && spent < INTERVAL_MS)
            app_api->sleep(INTERVAL_MS - spent);
    }
    print_number(sent);
    print(" sent, ");
    print_number(received);
    print(" received, ");
    print_number((sent - received) * 100u / sent);
    print("% lost\n");
    return received ? 0 : 1;
}
