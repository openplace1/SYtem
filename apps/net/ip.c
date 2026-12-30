#include "stack.h"

/* IPv4 without fragments, and ICMP echo for ping. Packets to the computer itself go through a
   small queue, so a reply is never built while its request is still being read. */

#define LOOPBACK_LIMIT 4u
#define PING_LIMIT 8u
#define PING_IDENTIFIER 0x5359u
#define ICMP_ECHO_REPLY 0u
#define ICMP_UNREACHABLE 3u
#define ICMP_ECHO 8u
#define ICMP_TIME_EXCEEDED 11u

typedef struct
{
    bool used;
    uint32_t sender;
    net_ping_t request;
    uint16_t sequence;
    uint32_t next_hop;
    uint32_t sent;
} ping_t;

static uint8_t frame[ETHER_FRAME_LIMIT];
static uint16_t identification;
static uint8_t loopback[LOOPBACK_LIMIT][ETHER_MTU];
static uint32_t loopback_length[LOOPBACK_LIMIT];
static unsigned loopback_first;
static unsigned loopback_count;
static ping_t pings[PING_LIMIT];
static uint16_t ping_sequence;

uint8_t *ip_payload(void)
{
    return frame + ETHER_HEADER + IP_HEADER;
}

bool ip_local(uint32_t address)
{
    return (address & 0xFFu) == 127u || (stack_address && address == stack_address);
}

static uint32_t subnet_broadcast(void)
{
    return stack_address | ~stack_netmask;
}

uint32_t ip_source(uint32_t destination)
{
    return (destination & 0xFFu) == 127u ? destination : stack_address;
}

uint32_t ip_next_hop(uint32_t destination)
{
    if (!stack_address)
        return 0;
    return ((destination ^ stack_address) & stack_netmask) == 0 ? destination : stack_gateway;
}

bool ip_send(uint32_t destination, uint8_t protocol, uint32_t length)
{
    static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    if (length > ETHER_MTU - IP_HEADER)
        return false;
    uint8_t *header = frame + ETHER_HEADER;
    uint32_t total = IP_HEADER + length;
    header[0] = 0x45;
    header[1] = 0;
    net_put16(header + 2, total);
    net_put16(header + 4, ++identification);
    net_put16(header + 6, 0x4000u); /* do not fragment */
    header[8] = 64;
    header[9] = protocol;
    net_put16(header + 10, 0);
    net_put_address(header + 12, ip_source(destination));
    net_put_address(header + 16, destination);
    net_put16(header + 10, net_fold(net_sum(header, IP_HEADER, 0)));
    net_put16(frame + 12, ETHER_IP);
    if (ip_local(destination))
    {
        if (loopback_count == LOOPBACK_LIMIT)
            return false;
        unsigned slot = (loopback_first + loopback_count++) % LOOPBACK_LIMIT;
        memcpy(loopback[slot], header, total);
        loopback_length[slot] = total;
        return true;
    }
    if (destination == NET_BROADCAST || (stack_address && destination == subnet_broadcast()))
        return stack_send_frame(frame, broadcast, ETHER_HEADER + total);
    uint32_t next_hop = ip_next_hop(destination);
    return next_hop && arp_output(next_hop, frame, ETHER_HEADER + total);
}

void ip_packet(const uint8_t *packet, uint32_t length)
{
    if (length < IP_HEADER || packet[0] >> 4 != 4)
        return;
    uint32_t header_length = (packet[0] & 15u) * 4u;
    uint32_t total = net_get16(packet + 2);
    if (header_length < IP_HEADER || total < header_length || total > length ||
        net_fold(net_sum(packet, header_length, 0)) || (net_get16(packet + 6) & 0x3FFFu))
        return;
    uint32_t source = net_get_address(packet + 12);
    uint32_t destination = net_get_address(packet + 16);
    /* Without an address, DHCP answers may come to the address being offered. */
    bool for_us = !stack_address || ip_local(destination) || destination == NET_BROADCAST ||
                  destination == subnet_broadcast();
    if (!for_us)
        return;
    const uint8_t *data = packet + header_length;
    uint32_t data_length = total - header_length;
    net_ip_t from = net_ip4(source), to = net_ip4(destination);
    if (packet[9] == IP_ICMP)
        icmp_packet(source, destination, packet[8], data, data_length);
    else if (packet[9] == IP_UDP)
        udp_packet(&from, &to, data, data_length);
    else if (packet[9] == IP_TCP && ip_local(destination))
        tcp_packet(&from, &to, data, data_length);
}

uint32_t ip_run(void)
{
    for (unsigned round = 0; round < 2 * LOOPBACK_LIMIT && loopback_count; ++round)
    {
        static uint8_t packet[ETHER_MTU];
        unsigned slot = loopback_first;
        uint32_t length = loopback_length[slot];
        memcpy(packet, loopback[slot], length);
        loopback_first = (loopback_first + 1u) % LOOPBACK_LIMIT;
        --loopback_count;
        ip_packet(packet, length);
    }
    return loopback_count ? 0 : NO_TIMER;
}

/* Ping */

static void finish(ping_t *ping, int32_t result, uint32_t from, uint32_t ttl)
{
    net_ping_t reply = ping->request;
    reply.header.result = result;
    reply.from = from;
    reply.ttl = ttl;
    reply.time_ms = stack_now() - ping->sent;
    (void)app_api->msg_send(ping->sender, &reply, sizeof(reply));
    ping->used = false;
}

static ping_t *find_ping(const uint8_t *echo)
{
    if (net_get16(echo + 4) != PING_IDENTIFIER)
        return 0;
    uint16_t sequence = net_get16(echo + 6);
    for (unsigned i = 0; i < PING_LIMIT; ++i)
        if (pings[i].used && pings[i].sequence == sequence)
            return &pings[i];
    return 0;
}

int32_t icmp_ping(uint32_t sender, const net_ping_t *request)
{
    if (request->size > NET_PING_DATA_LIMIT || request->timeout_ms < 100 || request->timeout_ms > 10000 ||
        !request->address || request->address == NET_BROADCAST)
        return NET_INVALID;
    if (!ip_local(request->address) && !stack_address)
        return NET_NO_ADDRESS;
    if (!ip_local(request->address) && !ip_next_hop(request->address))
        return NET_UNREACHABLE;
    ping_t *ping = 0;
    for (unsigned i = 0; i < PING_LIMIT && !ping; ++i)
        if (!pings[i].used)
            ping = &pings[i];
    if (!ping)
        return NET_BUSY;
    uint8_t *echo = ip_payload();
    uint32_t length = 8u + request->size;
    echo[0] = ICMP_ECHO;
    echo[1] = 0;
    net_put16(echo + 2, 0);
    net_put16(echo + 4, PING_IDENTIFIER);
    net_put16(echo + 6, ++ping_sequence);
    for (uint32_t i = 0; i < request->size; ++i)
        echo[8 + i] = (uint8_t)('a' + i % 23u);
    net_put16(echo + 2, net_fold(net_sum(echo, length, 0)));
    *ping = (ping_t){.used = true,
                     .sender = sender,
                     .request = *request,
                     .sequence = ping_sequence,
                     .next_hop = ip_local(request->address) ? 0 : ip_next_hop(request->address),
                     .sent = stack_now()};
    if (!ip_send(request->address, IP_ICMP, length))
    {
        ping->used = false;
        return NET_UNREACHABLE;
    }
    return 0;
}

void icmp_packet(uint32_t source, uint32_t destination, uint8_t ttl, const uint8_t *data, uint32_t length)
{
    if (length < 8 || net_fold(net_sum(data, length, 0)))
        return;
    if (data[0] == ICMP_ECHO && ip_local(destination))
    {
        uint8_t *reply = ip_payload();
        memcpy(reply, data, length);
        reply[0] = ICMP_ECHO_REPLY;
        net_put16(reply + 2, 0);
        net_put16(reply + 2, net_fold(net_sum(reply, length, 0)));
        (void)ip_send(source, IP_ICMP, length);
        return;
    }
    if (data[0] == ICMP_ECHO_REPLY)
    {
        ping_t *ping = find_ping(data);
        if (ping && ping->request.address == source)
            finish(ping, 0, source, ttl);
        return;
    }
    /* A router returns the start of the packet it could not deliver: its IP header and the
       first 8 bytes of the echo or of the TCP header. */
    if ((data[0] == ICMP_UNREACHABLE || data[0] == ICMP_TIME_EXCEEDED) && length >= 8 + IP_HEADER + 8)
    {
        const uint8_t *original = data + 8;
        uint32_t header_length = (original[0] & 15u) * 4u;
        if (header_length < IP_HEADER || length < 8 + header_length + 8)
            return;
        /* Codes 0 to 3: no route to the network or the host, or nothing there for the protocol
           or the port. A connection being opened gives up then. */
        if (original[9] == IP_TCP && data[0] == ICMP_UNREACHABLE && data[1] <= 3)
        {
            net_ip_t target = net_ip4(net_get_address(original + 16));
            tcp_unreachable(&target, original + header_length, data[1] >= 2);
        }
        if (original[9] != IP_ICMP)
            return;
        const uint8_t *echo = original + header_length;
        ping_t *ping = echo[0] == ICMP_ECHO ? find_ping(echo) : 0;
        if (ping)
            finish(ping, data[0] == ICMP_UNREACHABLE ? NET_UNREACHABLE : NET_TIMEOUT, source, ttl);
    }
}

void icmp_unreachable(uint32_t next_hop)
{
    for (unsigned i = 0; i < PING_LIMIT; ++i)
        if (pings[i].used && pings[i].next_hop == next_hop)
            finish(&pings[i], NET_UNREACHABLE, 0, 0);
}

uint32_t icmp_run(uint32_t now)
{
    uint32_t next = NO_TIMER;
    for (unsigned i = 0; i < PING_LIMIT; ++i)
    {
        ping_t *ping = &pings[i];
        if (!ping->used)
            continue;
        uint32_t waited = now - ping->sent;
        if (waited >= ping->request.timeout_ms)
            finish(ping, NET_TIMEOUT, 0, 0);
        else
            next = stack_sooner(next, ping->request.timeout_ms - waited);
    }
    return next;
}
