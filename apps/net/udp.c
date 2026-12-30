#include "stack.h"

#define LISTENER_LIMIT 8u

typedef struct
{
    uint16_t port;
    udp_receiver_t receiver;
} listener_t;

static listener_t listeners[LISTENER_LIMIT];

bool udp_listen(uint16_t port, udp_receiver_t receiver)
{
    for (unsigned i = 0; i < LISTENER_LIMIT; ++i)
        if (!listeners[i].receiver || listeners[i].port == port)
        {
            listeners[i] = (listener_t){.port = port, .receiver = receiver};
            return true;
        }
    return false;
}

uint8_t *udp_payload(const net_ip_t *destination)
{
    return inet_payload(destination) + UDP_HEADER;
}

/* Over IPv4 or IPv6, as the destination is. Without a source address (DHCP asking for one)
   IPv4 packets go from 0.0.0.0. */
bool udp_send(const net_ip_t *destination, uint16_t source_port, uint16_t destination_port, uint32_t length)
{
    uint8_t *header = inet_payload(destination);
    uint32_t total = UDP_HEADER + length;
    net_ip_t source;
    if (!inet_source(destination, &source) && !net_ip_is4(destination))
        return false;
    net_put16(header, source_port);
    net_put16(header + 2, destination_port);
    net_put16(header + 4, total);
    net_put16(header + 6, 0);
    uint16_t checksum = net_fold(net_sum(header, total, inet_pseudo_sum(&source, destination, IP_UDP, total)));
    net_put16(header + 6, checksum ? checksum : 0xFFFFu);
    return inet_send(destination, IP_UDP, total);
}

void udp_packet(const net_ip_t *source, const net_ip_t *destination, const uint8_t *data, uint32_t length)
{
    if (length < UDP_HEADER)
        return;
    uint32_t total = net_get16(data + 4);
    if (total < UDP_HEADER || total > length)
        return;
    /* the checksum may be left out over IPv4 only */
    bool checked = net_get16(data + 6) || !net_ip_is4(source);
    if (checked && net_fold(net_sum(data, total, inet_pseudo_sum(source, destination, IP_UDP, total))))
        return;
    uint16_t port = net_get16(data + 2);
    for (unsigned i = 0; i < LISTENER_LIMIT; ++i)
        if (listeners[i].receiver && listeners[i].port == port)
        {
            listeners[i].receiver(source, net_get16(data), data + UDP_HEADER, total - UDP_HEADER);
            return;
        }
}
