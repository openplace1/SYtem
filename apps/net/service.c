#include "stack.h"

/* The settings in NETWORK.CFG, the names in HOSTS, the requests of programs and the parts of
   the stack that the driver calls. */

#define TEXT_LIMIT 2048u
#define HOST_LIMIT 32u
#define HOST_NAME_CAPACITY 32u

typedef struct
{
    bool dhcp;
    uint32_t address;
    uint32_t netmask;
    uint32_t gateway;
    bool ipv6;
    unsigned dns_count;
    net_ip_t dns[NET_DNS_SERVERS];
    uint16_t dns_port[NET_DNS_SERVERS];
} settings_t;

typedef struct
{
    net_ip_t address;
    char name[HOST_NAME_CAPACITY];
} host_t;

uint8_t stack_mac[6];
uint32_t stack_address;
uint32_t stack_netmask;
uint32_t stack_gateway;

static settings_t settings;
static uint32_t dhcp_dns[NET_DNS_SERVERS];
static host_t hosts[HOST_LIMIT];
static unsigned host_count;
static bool link_up;
static uint32_t received, sent, received_bytes, sent_bytes, dropped;

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool blank(char c)
{
    return c == ' ' || c == '\t';
}

/* Matches "KEY=" at the start of a line, in any case, and points value after it. */
static bool key_is(const char *line, const char *key, const char **value)
{
    while (*key && upper(*line) == *key)
    {
        ++line;
        ++key;
    }
    if (*key || *line != '=')
        return false;
    *value = line + 1;
    return true;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b))
    {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static bool end_of_value(const char *text)
{
    while (blank(*text))
        ++text;
    return !*text;
}

/* a.b.c.d, a.b.c.d:port, an IPv6 address, or [IPv6]:port; up to two, comma separated */
static bool parse_dns(const char *text, settings_t *into)
{
    into->dns_count = 0;
    for (unsigned i = 0; i < NET_DNS_SERVERS; ++i)
    {
        while (blank(*text))
            ++text;
        bool bracket = *text == '[';
        if (!net_parse_ip(&text, &into->dns[i]) || net_ip_none(&into->dns[i]))
            return false;
        /* a port follows a bracket or an IPv4 address only: a:b::c:53 would be ambiguous */
        if (!bracket && !net_ip_is4(&into->dns[i]) && *text == ':')
            return false;
        into->dns_count = i + 1;
        into->dns_port[i] = 53;
        if (*text == ':')
        {
            uint32_t port = 0;
            unsigned digits = 0;
            for (++text; *text >= '0' && *text <= '9' && digits < 6; ++text, ++digits)
                port = port * 10u + (uint32_t)(*text - '0');
            if (!digits || !port || port > 65535)
                return false;
            into->dns_port[i] = (uint16_t)port;
        }
        if (*text != ',')
            return end_of_value(text);
        ++text;
    }
    return false;
}

/* Lines a driver cannot use are reported once on the console; the rest still counts. */
static void report(unsigned number, const char *problem)
{
    char digits[12];
    unsigned length = 0;
    do
    {
        digits[length++] = (char)('0' + number % 10u);
        number /= 10u;
    } while (number);
    app_api->print("NET: " NET_SETTINGS_PATH " line ");
    while (length)
        app_api->putc(digits[--length]);
    app_api->print(": ");
    app_api->print(problem);
    app_api->print(".\n");
}

/* Splits text into lines and hands each one that is not empty or a comment to visit. */
static void each_line(char *text, void (*visit)(char *line, unsigned number))
{
    unsigned number = 0;
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        if (*end == '\r' && *next == '\n')
            ++next;
        *end = '\0';
        ++number;
        while (blank(*line))
            ++line;
        if (*line && *line != '#')
            visit(line, number);
        line = next;
    }
}

static bool read_text(const char *path, char *text)
{
    uint32_t size = 0;
    if (app_api->read_file(path, (uint8_t *)text, TEXT_LIMIT - 1, &size) != FAT32_OK)
        return false;
    text[size] = '\0';
    return true;
}

static void settings_line(char *line, unsigned number)
{
    const char *value;
    if (key_is(line, "MODE", &value))
    {
        if (same_name(value, "DHCP") || same_name(value, "STATIC"))
            settings.dhcp = same_name(value, "DHCP");
        else
            report(number, "MODE is DHCP or STATIC");
    }
    else if (key_is(line, "ADDRESS", &value))
    {
        uint32_t bits = 0;
        unsigned digits = 0;
        if (net_parse_address(&value, &settings.address) && *value++ == '/')
            for (; *value >= '0' && *value <= '9' && digits < 3; ++value, ++digits)
                bits = bits * 10u + (uint32_t)(*value - '0');
        if (!digits || bits < 1 || bits > 30 || !end_of_value(value))
        {
            settings.address = 0;
            report(number, "ADDRESS takes an address and the bits of its network, such as 10.0.2.15/24");
        }
        else
            settings.netmask = net_bits_mask(bits);
    }
    else if (key_is(line, "GATEWAY", &value))
    {
        if (!net_parse_address(&value, &settings.gateway) || !end_of_value(value))
        {
            settings.gateway = 0;
            report(number, "GATEWAY takes an address, such as 10.0.2.2");
        }
    }
    else if (key_is(line, "DNS", &value))
    {
        if (!parse_dns(value, &settings))
        {
            memset(settings.dns, 0, sizeof(settings.dns));
            settings.dns_count = 0;
            report(number, "DNS takes up to 2 addresses, each with an optional port, such as 10.0.2.3 or [fec0::3]:53");
        }
    }
    else if (key_is(line, "IPV6", &value))
    {
        if (same_name(value, "ON") || same_name(value, "OFF"))
            settings.ipv6 = same_name(value, "ON");
        else
            report(number, "IPV6 is ON or OFF");
    }
    else
        report(number, "the settings are MODE, ADDRESS, GATEWAY, DNS and IPV6");
}

static void load_settings(void)
{
    static char text[TEXT_LIMIT];
    settings = (settings_t){.dhcp = true, .ipv6 = true};
    if (read_text(NET_SETTINGS_PATH, text))
        each_line(text, settings_line);
    if (!settings.dhcp && !settings.address)
    {
        app_api->print("NET: MODE=STATIC needs ADDRESS in " NET_SETTINGS_PATH "; asking a DHCP server.\n");
        settings.dhcp = true;
    }
}

/* HOSTS: an address and its names on each line. */
static void hosts_line(char *line, unsigned number)
{
    (void)number;
    net_ip_t address;
    const char *text = line;
    if (!net_parse_ip(&text, &address) || !blank(*text))
        return;
    while (*text && host_count < HOST_LIMIT)
    {
        while (blank(*text))
            ++text;
        unsigned length = 0;
        host_t *host = &hosts[host_count];
        while (*text && !blank(*text))
        {
            if (length + 1 < HOST_NAME_CAPACITY)
                host->name[length++] = *text;
            ++text;
        }
        host->name[length] = '\0';
        if (length)
        {
            host->address = address;
            ++host_count;
        }
    }
}

static void load_hosts(void)
{
    static char text[TEXT_LIMIT];
    host_count = 0;
    if (read_text(NET_HOSTS_PATH, text))
        each_line(text, hosts_line);
}

/* An address written out, or the names in HOSTS: IPv4 ones only unless six */
static unsigned resolve(const char *name, bool six, net_ip_t *addresses, unsigned limit)
{
    const char *text = name;
    net_ip_t literal;
    if (net_parse_ip(&text, &literal) && !*text)
    {
        if (!six && !net_ip_is4(&literal))
            return 0;
        addresses[0] = literal;
        return 1;
    }
    unsigned count = 0;
    for (unsigned i = 0; i < host_count && count < limit; ++i)
        if (same_name(hosts[i].name, name) && (six || net_ip_is4(&hosts[i].address)))
            addresses[count++] = hosts[i].address;
    return count;
}

/* Connections end when the address changes; the names known stay while the DNS servers do. */
void stack_configure(uint32_t address, uint32_t netmask, uint32_t gateway, const uint32_t dns[NET_DNS_SERVERS])
{
    bool moved = address != stack_address;
    uint32_t old = stack_address;
    bool servers_changed = false;
    stack_address = address;
    stack_netmask = address ? netmask : 0;
    stack_gateway = address ? gateway : 0;
    for (unsigned i = 0; i < NET_DNS_SERVERS; ++i)
    {
        uint32_t server = dns ? dns[i] : 0;
        servers_changed |= server != dhcp_dns[i];
        dhcp_dns[i] = server;
    }
    if (moved && old)
    {
        net_ip_t gone = net_ip4(old);
        tcp_address_lost(&gone);
    }
    if (moved || servers_changed)
        dns_forget();
}

/* The servers in NETWORK.CFG, or else those from DHCP and then those from the router */
unsigned stack_dns_servers(net_ip_t addresses[STACK_DNS_LIMIT], uint16_t ports[STACK_DNS_LIMIT])
{
    unsigned count = 0;
    if (settings.dns_count)
    {
        for (unsigned i = 0; i < settings.dns_count; ++i)
        {
            addresses[count] = settings.dns[i];
            ports[count++] = settings.dns_port[i];
        }
        return count;
    }
    for (unsigned i = 0; i < NET_DNS_SERVERS; ++i)
        if (dhcp_dns[i])
        {
            addresses[count] = net_ip4(dhcp_dns[i]);
            ports[count++] = 53;
        }
    unsigned six = ip6_dns_servers(addresses + count, STACK_DNS_LIMIT - count);
    for (unsigned i = 0; i < six; ++i)
        ports[count++] = 53;
    return count;
}

/* DHCP needs the cable; a fixed address stays even while it is out, and so does a lease
   (dhcp.c checks it when the cable is back). A lease already being kept is not given up, so
   reading the same settings again changes nothing. */
static void apply(void)
{
    ip6_start(settings.ipv6);
    if (!settings.dhcp)
    {
        dhcp_stop();
        stack_configure(settings.address, settings.netmask, settings.gateway, 0);
    }
    else if (!link_up)
        dhcp_link_lost();
    else if (!dhcp_running())
        dhcp_start();
}

bool stack_send_frame(uint8_t *frame, const uint8_t destination[6], uint32_t length)
{
    memcpy(frame, destination, 6);
    memcpy(frame + 6, stack_mac, 6);
    if (!link_up || !nic_send(frame, length))
    {
        ++dropped;
        return false;
    }
    ++sent;
    sent_bytes += length;
    return true;
}

void stack_start(const uint8_t mac[6])
{
    memcpy(stack_mac, mac, 6);
    tcp_start();
    dns_start();
    load_hosts();
    load_settings();
    apply();
}

void stack_link(bool up)
{
    if (up == link_up)
        return;
    static bool reported;
    if (reported)
        app_api->print(up ? "NET: link up.\n" : "NET: link down.\n");
    reported = true;
    link_up = up;
    ip6_link(up);
    if (!settings.dhcp)
        apply();
    else if (!up)
        dhcp_link_lost();
    else
        dhcp_link_back();
}

void stack_frame(const uint8_t *frame, uint32_t length)
{
    ++received;
    received_bytes += length;
    if (length < ETHER_HEADER)
        return;
    uint16_t type = net_get16(frame + 12);
    if (type == ETHER_ARP)
        arp_packet(frame + ETHER_HEADER, length - ETHER_HEADER);
    /* Loopback addresses never come over the cable. */
    else if (type == ETHER_IP && length >= ETHER_HEADER + IP_HEADER && frame[ETHER_HEADER + 12] != 127 &&
             frame[ETHER_HEADER + 16] != 127)
        ip_packet(frame + ETHER_HEADER, length - ETHER_HEADER);
    else if (type == ETHER_IP6)
        ip6_packet(frame + ETHER_HEADER, length - ETHER_HEADER);
}

void stack_dropped(uint32_t frames)
{
    dropped += frames;
}

uint32_t stack_run(void)
{
    uint32_t now = stack_now();
    uint32_t next = ip_run();
    next = stack_sooner(next, arp_run(now));
    next = stack_sooner(next, icmp_run(now));
    next = stack_sooner(next, dhcp_run(now));
    next = stack_sooner(next, dns_run(now));
    next = stack_sooner(next, ip6_run(now));
    next = stack_sooner(next, tcp_run(now));
    return next == NO_TIMER ? MSG_WAIT : next;
}

static void fill_status(net_status_t *status)
{
    memcpy(status->mac, stack_mac, 6);
    status->link = link_up;
    status->dhcp = settings.dhcp;
    status->state = !link_up && settings.dhcp ? NET_STATE_NO_LINK
                    : stack_address           ? NET_STATE_READY
                                              : NET_STATE_NO_ADDRESS;
    status->address = stack_address;
    status->netmask = stack_netmask;
    status->gateway = stack_gateway;
    /* IPv4 servers only; NET_STATUS6 shows the IPv6 ones */
    unsigned shown = 0;
    for (unsigned i = 0; i < NET_DNS_SERVERS; ++i)
    {
        if (settings.dns_count)
        {
            if (i < settings.dns_count && net_ip_is4(&settings.dns[i]))
            {
                status->dns[shown] = net_ip_get4(&settings.dns[i]);
                status->dns_port[shown++] = settings.dns_port[i];
            }
        }
        else if (dhcp_dns[i])
        {
            status->dns[shown] = dhcp_dns[i];
            status->dns_port[shown++] = 53;
        }
    }
    uint32_t now = stack_now();
    status->dhcp_server = settings.dhcp ? dhcp_server() : 0;
    status->lease_seconds = settings.dhcp ? dhcp_lease_left(now) : 0;
    status->received = received;
    status->sent = sent;
    status->received_bytes = received_bytes;
    status->sent_bytes = sent_bytes;
    status->dropped = dropped;
}

static void fill_status6(net_status6_t *status)
{
    ip6_status(status);
    unsigned shown = 0;
    if (settings.dns_count)
    {
        for (unsigned i = 0; i < settings.dns_count; ++i)
            if (!net_ip_is4(&settings.dns[i]))
            {
                status->dns[shown] = settings.dns[i];
                status->dns_port[shown++] = settings.dns_port[i];
            }
        return;
    }
    shown = ip6_dns_servers(status->dns, NET_DNS_SERVERS);
    for (unsigned i = 0; i < shown; ++i)
        status->dns_port[i] = 53;
}

void stack_reply(uint32_t sender, void *message, uint32_t size, int32_t result)
{
    ((net_header_t *)message)->result = result;
    (void)app_api->msg_send(sender, message, size);
}

void stack_request(uint32_t sender, const void *message, uint32_t size)
{
    static union
    {
        net_header_t header;
        net_status_t status;
        net_resolve_t resolve;
        net_ping_t ping;
        net_neighbours_t neighbours;
        net_status6_t status6;
        net_resolve6_t resolve6;
        net_ping6_t ping6;
    } answer;
    if (size < sizeof(net_header_t))
        return;
    uint32_t type = ((const net_header_t *)message)->type;
    if (type == NET_TCP_OPEN || type == NET_TCP_SEND || type == NET_TCP_RECEIVE || type == NET_TCP_CLOSE ||
        type == NET_TCP_OPEN6 || type == NET_TCP_LISTEN || type == NET_TCP_ACCEPT)
    {
        tcp_request(sender, message, size);
        return;
    }
    memset(&answer, 0, sizeof(answer));
    memcpy(&answer, message, size < sizeof(answer) ? size : sizeof(answer));
    if (size > sizeof(answer))
    {
        stack_reply(sender, &answer, sizeof(answer.header), NET_INVALID);
        return;
    }
    switch (answer.header.type)
    {
    case NET_RELOAD:
        load_hosts();
        load_settings();
        apply();
        /* fall through */
    case NET_STATUS:
        fill_status(&answer.status);
        stack_reply(sender, &answer, sizeof(answer.status), 0);
        return;
    case NET_RENEW:
        if (settings.dhcp && link_up)
            dhcp_renew();
        stack_reply(sender, &answer, sizeof(answer.header), settings.dhcp ? 0 : NET_INVALID);
        return;
    case NET_RESOLVE:
        /* Programs built before DNS send the request without the list of addresses. */
        if (size != NET_RESOLVE_FIRST_SIZE && size != sizeof(net_resolve_t))
            break;
    {
        answer.resolve.name[NET_NAME_CAPACITY - 1] = '\0';
        net_ip_t found[NET_RESOLVE_LIMIT];
        unsigned count = resolve(answer.resolve.name, false, found, NET_RESOLVE_LIMIT);
        if (!count)
        {
            dns_resolve(sender, &answer.resolve, size);
            return;
        }
        answer.resolve.address = net_ip_get4(&found[0]);
        if (size == sizeof(net_resolve_t))
        {
            answer.resolve.count = count;
            for (unsigned i = 0; i < count; ++i)
                answer.resolve.addresses[i] = net_ip_get4(&found[i]);
        }
        stack_reply(sender, &answer, size, 0);
        return;
    }
    case NET_STATUS6:
        if (size != sizeof(net_header_t) && size != sizeof(net_status6_t))
            break;
        fill_status6(&answer.status6);
        stack_reply(sender, &answer, sizeof(answer.status6), 0);
        return;
    case NET_RESOLVE6:
        if (size != sizeof(net_resolve6_t))
            break;
        answer.resolve6.name[NET_NAME_CAPACITY - 1] = '\0';
        answer.resolve6.count = resolve(answer.resolve6.name, true, answer.resolve6.addresses, NET_RESOLVE6_LIMIT);
        if (answer.resolve6.count)
            stack_reply(sender, &answer, size, 0);
        else
            dns_resolve6(sender, &answer.resolve6);
        return;
    case NET_PING6:
    {
        if (size != sizeof(net_ping6_t))
            break;
        int32_t result = icmp6_ping(sender, &answer.ping6);
        if (result)
            stack_reply(sender, &answer, sizeof(answer.ping6), result);
        return;
    }
    case NET_PING:
    {
        if (size != sizeof(net_ping_t))
            break;
        int32_t result = icmp_ping(sender, &answer.ping);
        if (result)
            stack_reply(sender, &answer, sizeof(answer.ping), result);
        return;
    }
    case NET_NEIGHBOURS:
        answer.neighbours.count = arp_table(answer.neighbours.entries, NET_NEIGHBOUR_LIMIT);
        stack_reply(sender, &answer, sizeof(answer.neighbours), 0);
        return;
    }
    stack_reply(sender, &answer, sizeof(answer.header), NET_INVALID);
}
