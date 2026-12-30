#include "stack.h"

/* Neighbours on the local network: the MAC of each address asked for. A frame for an address
   still being asked about waits in its entry; a newer one takes its place. */

#define ARP_TRIES 3u
#define ARP_RETRY_MS 1000u
#define ARP_LIFETIME_MS (20u * 60u * 1000u)
#define ARP_PACKET 28u
#define ARP_REQUEST 1u
#define ARP_REPLY 2u

enum
{
    FREE,
    ASKING,
    KNOWN
};

typedef struct
{
    uint32_t address;
    uint8_t mac[6];
    uint8_t state;
    uint8_t tries;
    uint32_t time; /* ASKING: the last question; KNOWN: the answer */
    waiting_t waiting;
} neighbour_t;

static neighbour_t neighbours[NET_NEIGHBOUR_LIMIT];
static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

static neighbour_t *find(uint32_t address)
{
    uint32_t now = stack_now();
    for (unsigned i = 0; i < NET_NEIGHBOUR_LIMIT; ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (entry->state == KNOWN && now - entry->time > ARP_LIFETIME_MS)
            entry->state = FREE;
        if (entry->state != FREE && entry->address == address)
            return entry;
    }
    return 0;
}

/* A free entry, or the one answered longest ago. */
static neighbour_t *take(uint32_t address)
{
    neighbour_t *chosen = 0;
    for (unsigned i = 0; i < NET_NEIGHBOUR_LIMIT && !(chosen && chosen->state == FREE); ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (!chosen || entry->state == FREE ||
            (entry->state == KNOWN && (chosen->state == ASKING || entry->time < chosen->time)))
            chosen = entry;
    }
    chosen->address = address;
    chosen->state = ASKING;
    chosen->tries = 0;
    chosen->waiting.count = 0;
    return chosen;
}

static void send_arp(uint32_t op, const uint8_t mac[6], uint32_t address)
{
    static uint8_t frame[ETHER_HEADER + ARP_PACKET];
    uint8_t *packet = frame + ETHER_HEADER;
    net_put16(frame + 12, ETHER_ARP);
    net_put16(packet, 1);
    net_put16(packet + 2, ETHER_IP);
    packet[4] = 6;
    packet[5] = 4;
    net_put16(packet + 6, op);
    memcpy(packet + 8, stack_mac, 6);
    net_put_address(packet + 14, stack_address);
    memcpy(packet + 18, op == ARP_REQUEST ? (const uint8_t *)"\0\0\0\0\0\0" : mac, 6);
    net_put_address(packet + 24, address);
    (void)stack_send_frame(frame, op == ARP_REQUEST ? broadcast : mac, sizeof(frame));
}

static void ask(neighbour_t *entry, uint32_t now)
{
    ++entry->tries;
    entry->time = now;
    send_arp(ARP_REQUEST, broadcast, entry->address);
}

bool arp_output(uint32_t next_hop, uint8_t *frame, uint32_t length)
{
    neighbour_t *entry = find(next_hop);
    if (entry && entry->state == KNOWN)
        return stack_send_frame(frame, entry->mac, length);
    if (!entry)
    {
        entry = take(next_hop);
        ask(entry, stack_now());
    }
    waiting_add(&entry->waiting, frame, length);
    return true;
}

void arp_packet(const uint8_t *packet, uint32_t length)
{
    if (length < ARP_PACKET || net_get16(packet) != 1 || net_get16(packet + 2) != ETHER_IP || packet[4] != 6 ||
        packet[5] != 4)
        return;
    uint32_t op = net_get16(packet + 6);
    const uint8_t *sender_mac = packet + 8;
    uint32_t sender = net_get_address(packet + 14);
    uint32_t target = net_get_address(packet + 24);
    bool for_us = stack_address && target == stack_address;
    if (!sender || sender_mac[0] & 1u)
        return;
    neighbour_t *entry = find(sender);
    if (!entry && for_us)
        entry = take(sender);
    if (entry)
    {
        memcpy(entry->mac, sender_mac, 6);
        entry->state = KNOWN;
        entry->time = stack_now();
        waiting_send(&entry->waiting, entry->mac);
    }
    if (op == ARP_REQUEST && for_us)
        send_arp(ARP_REPLY, sender_mac, sender);
}

uint32_t arp_run(uint32_t now)
{
    uint32_t next = NO_TIMER;
    for (unsigned i = 0; i < NET_NEIGHBOUR_LIMIT; ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (entry->state != ASKING)
            continue;
        if (now - entry->time >= ARP_RETRY_MS)
        {
            if (entry->tries >= ARP_TRIES)
            {
                entry->state = FREE;
                entry->waiting.count = 0;
                net_ip_t hop = net_ip4(entry->address);
                icmp_unreachable(entry->address);
                tcp_unreachable_hop(&hop);
                continue;
            }
            ask(entry, now);
        }
        next = stack_sooner(next, ARP_RETRY_MS - (now - entry->time));
    }
    return next;
}

uint32_t arp_table(net_neighbour_t *entries, uint32_t limit)
{
    uint32_t count = 0;
    for (unsigned i = 0; i < NET_NEIGHBOUR_LIMIT && count < limit; ++i)
    {
        const neighbour_t *entry = &neighbours[i];
        if (entry->state == FREE || !find(entry->address))
            continue;
        net_neighbour_t *out = &entries[count++];
        out->address = entry->address;
        memcpy(out->mac, entry->mac, 6);
        out->known = entry->state == KNOWN;
        out->reserved = 0;
    }
    return count;
}

void arp_forget(void)
{
    for (unsigned i = 0; i < NET_NEIGHBOUR_LIMIT; ++i)
        neighbours[i].state = FREE;
}
