#include "client.h"
#include "runtime.h"

int32_t net_driver(void)
{
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.role == DRIVER_ROLE_NETWORK && info.pid)
            return (int32_t)info.pid;
    return NET_NO_DRIVER;
}

void (*net_other_message)(uint32_t sender, const void *data, uint32_t size);

int32_t net_call(void *request, uint32_t size, void *reply, uint32_t capacity, uint32_t timeout_ms)
{
    static uint32_t last_id;
    int32_t pid = net_driver();
    if (pid < 0)
        return pid;
    net_header_t *header = request;
    uint32_t id = ++last_id;
    uint32_t type = header->type;
    header->id = id;
    header->result = 0;
    int32_t sent = app_api->msg_send((uint32_t)pid, request, size);
    if (sent < 0)
        return sent == PROCESS_BUSY ? NET_BUSY : sent == PROCESS_DENIED ? NET_DENIED : NET_NO_DRIVER;
    uint32_t start = app_api->milliseconds();
    for (;;)
    {
        uint32_t waited = app_api->milliseconds() - start;
        if (waited >= timeout_ms)
            return NET_TIMEOUT;
        uint32_t sender = 0;
        int32_t got = app_api->msg_receive(reply, capacity, &sender, timeout_ms - waited);
        if (got < 0)
            return got;
        const net_header_t *answer = reply;
        if (got >= (int32_t)sizeof(net_header_t) && sender == (uint32_t)pid && answer->id == id &&
            answer->type == type)
            return answer->result < 0 ? answer->result : got;
        if (net_other_message && got > 0)
            net_other_message(sender, reply, (uint32_t)got);
    }
}

/* The driver answers on its own within these times; a little more covers the trip. */
#define RESOLVE_WAIT_MS 10000u
#define SEND_WAIT_MS 180000u
#define REPLY_MARGIN_MS 2000u

int32_t net_resolve(const char *name, net_resolve_t *answer)
{
    memset(answer, 0, sizeof(*answer));
    answer->header.type = NET_RESOLVE;
    unsigned length = 0;
    for (; name[length] && length + 1 < NET_NAME_CAPACITY; ++length)
        answer->name[length] = name[length];
    if (name[length])
        return NET_NOT_FOUND;
    int32_t got = net_call(answer, sizeof(*answer), answer, sizeof(*answer), RESOLVE_WAIT_MS);
    return got < 0 ? got : got == (int32_t)sizeof(*answer) && answer->count ? 0 : NET_INVALID;
}

int32_t net_tcp_open(uint32_t address, uint16_t port, uint32_t timeout_ms, uint32_t *socket)
{
    net_tcp_open_t open = {.header.type = NET_TCP_OPEN, .address = address, .port = port, .timeout_ms = timeout_ms};
    int32_t got = net_call(&open, sizeof(open), &open, sizeof(open), timeout_ms + REPLY_MARGIN_MS);
    if (got < 0)
        return got;
    if (got != (int32_t)sizeof(open) || !open.socket)
        return NET_INVALID;
    *socket = open.socket;
    return 0;
}

int32_t net_tcp_send(uint32_t socket, const void *data, uint32_t size)
{
    static net_tcp_data_t message;
    const uint8_t *bytes = data;
    while (size)
    {
        uint32_t part = size < NET_TCP_DATA_LIMIT ? size : NET_TCP_DATA_LIMIT;
        message.header.type = NET_TCP_SEND;
        message.socket = socket;
        message.size = part;
        message.timeout_ms = 0;
        memcpy(message.data, bytes, part);
        int32_t got = net_call(&message, NET_TCP_DATA_HEADER + part, &message, sizeof(message), SEND_WAIT_MS);
        if (got < 0)
            return got;
        bytes += part;
        size -= part;
    }
    return 0;
}

int32_t net_tcp_receive(uint32_t socket, void *buffer, uint32_t capacity, uint32_t timeout_ms)
{
    static net_tcp_data_t message;
    message.header.type = NET_TCP_RECEIVE;
    message.socket = socket;
    message.size = capacity < NET_TCP_DATA_LIMIT ? capacity : NET_TCP_DATA_LIMIT;
    message.timeout_ms = timeout_ms;
    int32_t got = net_call(&message, NET_TCP_DATA_HEADER, &message, sizeof(message),
                           timeout_ms ? timeout_ms + REPLY_MARGIN_MS : MSG_WAIT);
    if (got < 0)
        return got;
    if (got < (int32_t)NET_TCP_DATA_HEADER || message.size > capacity || (uint32_t)got != NET_TCP_DATA_HEADER + message.size)
        return NET_INVALID;
    memcpy(buffer, message.data, message.size);
    return (int32_t)message.size;
}

int32_t net_tcp_listen(uint16_t port, uint32_t flags, uint32_t *listener)
{
    net_tcp_listen_t listen = {.header.type = NET_TCP_LISTEN, .port = port, .flags = flags};
    int32_t got = net_call(&listen, sizeof(listen), &listen, sizeof(listen), REPLY_MARGIN_MS);
    if (got < 0)
        return got;
    if (got != (int32_t)sizeof(listen) || !listen.listener)
        return NET_INVALID;
    *listener = listen.listener;
    return 0;
}

int32_t net_tcp_accept(uint32_t listener, uint32_t timeout_ms, uint32_t *socket, net_ip_t *remote, uint16_t *port)
{
    net_tcp_accept_t accept = {.header.type = NET_TCP_ACCEPT, .listener = listener, .timeout_ms = timeout_ms};
    int32_t got = net_call(&accept, sizeof(accept), &accept, sizeof(accept),
                           timeout_ms ? timeout_ms + REPLY_MARGIN_MS : MSG_WAIT);
    if (got < 0)
        return got;
    if (got != (int32_t)sizeof(accept) || !accept.socket)
        return NET_INVALID;
    *socket = accept.socket;
    if (remote)
        *remote = accept.remote;
    if (port)
        *port = (uint16_t)accept.port;
    return 0;
}

void net_tcp_close(uint32_t socket)
{
    net_tcp_t close = {.header.type = NET_TCP_CLOSE, .socket = socket};
    (void)net_call(&close, sizeof(close), &close, sizeof(close), REPLY_MARGIN_MS);
}

const char *net_error(int32_t code)
{
    switch (code)
    {
    case NET_INVALID:
        return "the network driver refused the request";
    case NET_NO_ADDRESS:
        return "no network address yet; the cable is out, or no DHCP server or router answers";
    case NET_UNREACHABLE:
        return "the host is unreachable";
    case NET_TIMEOUT:
        return "no answer in time";
    case NET_NOT_FOUND:
        return "unknown host";
    case NET_BUSY:
        return "the network driver is busy";
    case NET_NO_DRIVER:
        return "no network driver runs; type driver to see the drivers";
    case NET_REFUSED:
        return "the connection was refused";
    case NET_RESET:
        return "the connection was reset";
    case NET_NO_SERVER:
        return "no DNS server is set; type net to see the settings";
    case NET_DENIED:
        return "this program may not use the network (its SYStore permissions)";
    default:
        return "network error";
    }
}

bool net_parse_address(const char **text, uint32_t *address)
{
    const char *c = *text;
    uint32_t value = 0;
    for (unsigned part = 0; part < 4; ++part)
    {
        if (part && *c++ != '.')
            return false;
        uint32_t number = 0;
        unsigned digits = 0;
        for (; *c >= '0' && *c <= '9' && digits < 4; ++c, ++digits)
            number = number * 10u + (uint32_t)(*c - '0');
        if (!digits || digits > 3 || number > 255)
            return false;
        value |= number << (8 * part);
    }
    *text = c;
    *address = value;
    return true;
}

void net_format_address(uint32_t address, char text[16])
{
    unsigned length = 0;
    for (unsigned part = 0; part < 4; ++part)
    {
        uint32_t number = address >> (8 * part) & 255u;
        if (part)
            text[length++] = '.';
        if (number >= 100)
            text[length++] = (char)('0' + number / 100);
        if (number >= 10)
            text[length++] = (char)('0' + number / 10 % 10);
        text[length++] = (char)('0' + number % 10);
    }
    text[length] = '\0';
}

void net_format_mac(const uint8_t mac[6], char text[18])
{
    for (unsigned i = 0; i < 6; ++i)
    {
        text[i * 3] = "0123456789abcdef"[mac[i] >> 4];
        text[i * 3 + 1] = "0123456789abcdef"[mac[i] & 15];
        text[i * 3 + 2] = i < 5 ? ':' : '\0';
    }
}

unsigned net_mask_bits(uint32_t netmask)
{
    unsigned bits = 0;
    for (; netmask; netmask &= netmask - 1)
        ++bits;
    return bits;
}

/* The mask is written byte by byte, first byte lowest, like every address here. */
uint32_t net_bits_mask(unsigned bits)
{
    uint32_t mask = 0;
    for (unsigned bit = 0; bit < bits && bit < 32; ++bit)
        mask |= 1u << (bit / 8 * 8 + 7 - bit % 8);
    return mask;
}

/* ---- IPv6 (API: NET_STATUS6 and on) ---- */

static const uint8_t mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};

net_ip_t net_ip_from4(uint32_t address)
{
    net_ip_t ip;
    memcpy(ip.bytes, mapped_prefix, 12);
    for (unsigned i = 0; i < 4; ++i)
        ip.bytes[12 + i] = (uint8_t)(address >> (8 * i));
    return ip;
}

bool net_ip_v4(const net_ip_t *ip, uint32_t *address)
{
    for (unsigned i = 0; i < 12; ++i)
        if (ip->bytes[i] != mapped_prefix[i])
            return false;
    if (address)
        *address = (uint32_t)ip->bytes[12] | (uint32_t)ip->bytes[13] << 8 | (uint32_t)ip->bytes[14] << 16 |
                   (uint32_t)ip->bytes[15] << 24;
    return true;
}

bool net_ip_empty(const net_ip_t *ip)
{
    for (unsigned i = 0; i < 16; ++i)
        if (ip->bytes[i])
            return false;
    return true;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Eight groups of up to four hex digits, one "::" for a run of zero groups, the last two
   groups also as a.b.c.d. */
static bool parse_ip6(const char **text, net_ip_t *ip)
{
    const char *c = *text;
    uint16_t groups[8];
    int gap = -1;
    unsigned count = 0;
    if (c[0] == ':' && c[1] == ':')
    {
        gap = 0;
        c += 2;
    }
    while (count < 8)
    {
        /* an IPv4 address at the end */
        const char *dotted = c;
        uint32_t v4;
        if (count <= 6 && net_parse_address(&dotted, &v4) && (gap >= 0 ? count <= 6 : count == 6))
        {
            groups[count++] = (uint16_t)((v4 & 0xFFu) << 8 | (v4 >> 8 & 0xFFu));
            groups[count++] = (uint16_t)((v4 >> 16 & 0xFFu) << 8 | (v4 >> 24));
            c = dotted;
            break;
        }
        unsigned digits = 0;
        uint32_t value = 0;
        for (; hex_digit(*c) >= 0 && digits < 5; ++c, ++digits)
            value = value << 4 | (uint32_t)hex_digit(*c);
        if (!digits)
        {
            if (gap == (int)count && count)
                break; /* "a::" ends there */
            if (!count && gap == 0)
                break; /* "::" alone */
            return false;
        }
        if (digits > 4)
            return false;
        groups[count++] = (uint16_t)value;
        if (c[0] == ':' && c[1] == ':')
        {
            if (gap >= 0)
                return false;
            gap = (int)count;
            c += 2;
        }
        else if (c[0] == ':' && hex_digit(c[1]) >= 0)
            ++c;
        else
            break;
    }
    if ((gap < 0 && count != 8) || (gap >= 0 && count > 7))
        return false;
    unsigned zeros = 8u - count;
    unsigned out = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        if (gap == (int)i)
            for (unsigned z = 0; z < zeros; ++z)
                ip->bytes[out++] = 0, ip->bytes[out++] = 0;
        ip->bytes[out++] = (uint8_t)(groups[i] >> 8);
        ip->bytes[out++] = (uint8_t)groups[i];
    }
    if (gap == (int)count)
        for (unsigned z = 0; z < zeros; ++z)
            ip->bytes[out++] = 0, ip->bytes[out++] = 0;
    *text = c;
    return out == 16;
}

bool net_parse_ip(const char **text, net_ip_t *ip)
{
    const char *c = *text;
    uint32_t v4;
    bool bracket = *c == '[';
    if (bracket)
        ++c;
    const char *dotted = c;
    if (!bracket && net_parse_address(&dotted, &v4) && *dotted != '.' && hex_digit(*dotted) < 0)
    {
        *ip = net_ip_from4(v4);
        *text = dotted;
        return true;
    }
    if (!parse_ip6(&c, ip) || (bracket && *c++ != ']'))
        return false;
    *text = c;
    return true;
}

/* RFC 5952: lowercase, no leading zeros, the longest run of two or more zero groups as "::" */
void net_format_ip(const net_ip_t *ip, char text[NET_IP_TEXT])
{
    uint32_t v4;
    if (net_ip_v4(ip, &v4))
    {
        net_format_address(v4, text);
        return;
    }
    uint16_t groups[8];
    for (unsigned i = 0; i < 8; ++i)
        groups[i] = (uint16_t)(ip->bytes[2 * i] << 8 | ip->bytes[2 * i + 1]);
    int best = -1, best_length = 1;
    for (int i = 0; i < 8;)
    {
        int j = i;
        while (j < 8 && !groups[j])
            ++j;
        if (j - i > best_length)
        {
            best = i;
            best_length = j - i;
        }
        i = j > i ? j : i + 1;
    }
    unsigned length = 0;
    for (int i = 0; i < 8; ++i)
    {
        if (i == best)
        {
            text[length++] = ':';
            if (i == 0)
                text[length++] = ':';
            i += best_length - 1;
            continue;
        }
        bool started = false;
        for (int shift = 12; shift >= 0; shift -= 4)
        {
            unsigned digit = groups[i] >> shift & 15u;
            if (digit || started || !shift)
            {
                text[length++] = "0123456789abcdef"[digit];
                started = true;
            }
        }
        if (i < 7)
            text[length++] = ':';
    }
    text[length] = '\0';
}

int32_t net_resolve6(const char *name, net_resolve6_t *answer)
{
    memset(answer, 0, sizeof(*answer));
    answer->header.type = NET_RESOLVE6;
    unsigned length = 0;
    for (; name[length] && length + 1 < NET_NAME_CAPACITY; ++length)
        answer->name[length] = name[length];
    if (name[length])
        return NET_NOT_FOUND;
    int32_t got = net_call(answer, sizeof(*answer), answer, sizeof(*answer), RESOLVE_WAIT_MS);
    if (got == NET_INVALID)
    {
        /* a driver from before IPv6 */
        static net_resolve_t old;
        int32_t result = net_resolve(name, &old);
        if (result)
            return result;
        answer->count = old.count < NET_RESOLVE6_LIMIT ? old.count : NET_RESOLVE6_LIMIT;
        for (uint32_t i = 0; i < answer->count; ++i)
            answer->addresses[i] = net_ip_from4(old.addresses[i]);
        memcpy(answer->canonical, old.canonical, NET_NAME_CAPACITY);
        return 0;
    }
    return got < 0 ? got : got == (int32_t)sizeof(*answer) && answer->count ? 0 : NET_INVALID;
}

int32_t net_tcp_open6(const net_ip_t *addresses, uint32_t count, uint16_t port, uint32_t timeout_ms,
                      uint32_t *socket, net_ip_t *connected)
{
    static net_tcp_open6_t open;
    if (!count || count > NET_OPEN_ADDRESSES)
        return NET_INVALID;
    memset(&open, 0, sizeof(open));
    open.header.type = NET_TCP_OPEN6;
    open.count = count;
    memcpy(open.addresses, addresses, count * sizeof(net_ip_t));
    open.port = port;
    open.timeout_ms = timeout_ms;
    int32_t got = net_call(&open, sizeof(open), &open, sizeof(open), timeout_ms + REPLY_MARGIN_MS);
    if (got == NET_INVALID)
    {
        /* a driver from before IPv6: its IPv4 addresses one after another */
        int32_t result = NET_UNREACHABLE;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t v4;
            if (!net_ip_v4(&addresses[i], &v4))
                continue;
            result = net_tcp_open(v4, port, timeout_ms, socket);
            if (!result)
            {
                if (connected)
                    *connected = addresses[i];
                return 0;
            }
        }
        return result;
    }
    if (got < 0)
        return got;
    if (got != (int32_t)sizeof(open) || !open.socket)
        return NET_INVALID;
    *socket = open.socket;
    if (connected)
        *connected = open.connected;
    return 0;
}

/* RFC 8305: IPv6 and IPv4 addresses taken in turn, IPv6 first */
uint32_t net_order_addresses(const net_ip_t *in, uint32_t count, net_ip_t *out, uint32_t limit)
{
    uint32_t taken = 0, six = 0, four = 0;
    while (taken < limit)
    {
        bool added = false;
        for (; six < count; ++six)
            if (!net_ip_v4(&in[six], 0))
            {
                out[taken++] = in[six++];
                added = true;
                break;
            }
        for (; four < count && taken < limit; ++four)
            if (net_ip_v4(&in[four], 0))
            {
                out[taken++] = in[four++];
                added = true;
                break;
            }
        if (!added)
            break;
    }
    return taken;
}

int32_t net_tcp_connect(const char *name, uint16_t port, uint32_t timeout_ms, uint32_t *socket, net_ip_t *connected)
{
    static net_resolve6_t answer;
    net_ip_t ordered[NET_OPEN_ADDRESSES];
    const char *text = name;
    net_ip_t literal;
    if (net_parse_ip(&text, &literal) && !*text)
        return net_tcp_open6(&literal, 1, port, timeout_ms, socket, connected);
    int32_t result = net_resolve6(name, &answer);
    if (result)
        return result;
    uint32_t count = net_order_addresses(answer.addresses, answer.count, ordered, NET_OPEN_ADDRESSES);
    return net_tcp_open6(ordered, count, port, timeout_ms, socket, connected);
}
