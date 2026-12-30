#include "stack.h"

/* Both families behind one set of calls: UDP and TCP give a net_ip_t and these pick IPv4
   (::ffff:a.b.c.d) or IPv6. */

static const uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};

net_ip_t net_ip4(uint32_t address)
{
    net_ip_t ip;
    memcpy(ip.bytes, mapped, 12);
    net_put_address(ip.bytes + 12, address);
    return ip;
}

bool net_ip_is4(const net_ip_t *ip)
{
    return net_equal(ip->bytes, mapped, 12);
}

uint32_t net_ip_get4(const net_ip_t *ip)
{
    return net_get_address(ip->bytes + 12);
}

bool net_ip_same(const net_ip_t *a, const net_ip_t *b)
{
    return net_equal(a->bytes, b->bytes, 16);
}

bool net_ip_none(const net_ip_t *ip)
{
    static const uint8_t zero[16];
    return net_equal(ip->bytes, zero, 16) || (net_ip_is4(ip) && !net_ip_get4(ip));
}

uint8_t *inet_payload(const net_ip_t *destination)
{
    return net_ip_is4(destination) ? ip_payload() : ip6_payload();
}

bool inet_send(const net_ip_t *destination, uint8_t protocol, uint32_t length)
{
    return net_ip_is4(destination) ? ip_send(net_ip_get4(destination), protocol, length)
                                   : ip6_send(destination->bytes, protocol, length);
}

bool inet_send_from(const net_ip_t *source, const net_ip_t *destination, uint8_t protocol, uint32_t length)
{
    return net_ip_is4(destination) ? ip_send(net_ip_get4(destination), protocol, length)
                                   : ip6_send_from(source->bytes, destination->bytes, protocol, length);
}

bool inet_source(const net_ip_t *destination, net_ip_t *source)
{
    if (!net_ip_is4(destination))
        return ip6_source(destination->bytes, source->bytes);
    uint32_t address = ip_source(net_ip_get4(destination));
    *source = net_ip4(address);
    return address != 0;
}

uint32_t inet_pseudo_sum(const net_ip_t *source, const net_ip_t *destination, uint8_t protocol, uint32_t length)
{
    if (net_ip_is4(destination))
        return net_pseudo_sum(net_ip_get4(source), net_ip_get4(destination), protocol, length);
    return ip6_pseudo_sum(source->bytes, destination->bytes, protocol, length);
}

int32_t inet_route(const net_ip_t *destination, net_ip_t *hop)
{
    if (!net_ip_is4(destination))
        return ip6_route(destination->bytes, hop->bytes);
    uint32_t address = net_ip_get4(destination);
    if (!address || address == NET_BROADCAST)
        return NET_INVALID;
    if (ip_local(address))
    {
        *hop = net_ip4(0);
        return 0;
    }
    if (!stack_address)
        return NET_NO_ADDRESS;
    uint32_t next = ip_next_hop(address);
    if (!next)
        return NET_UNREACHABLE;
    *hop = net_ip4(next);
    return 0;
}

bool inet_local(const net_ip_t *address)
{
    return net_ip_is4(address) ? ip_local(net_ip_get4(address)) : ip6_local(address->bytes);
}

uint32_t inet_mss(const net_ip_t *destination)
{
    return ETHER_MTU - (net_ip_is4(destination) ? IP_HEADER : IP6_HEADER) - TCP_HEADER;
}
