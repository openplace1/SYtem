#include "stack.h"

/* IPv6 without fragments (RFC 8200) and ICMPv6 (RFC 4443): echo for ping, and the errors that
   end a connection being opened. Neighbour discovery (RFC 4861) finds the MAC of each address,
   answers for the card's own and takes routers, prefixes and DNS servers (RFC 8106) from
   router advertisements; addresses come from the prefixes by SLAAC (RFC 4862) with an
   interface identifier made from the MAC (EUI-64), each checked first by duplicate address
   detection. The card joins the solicited-node groups of its addresses with MLDv2 reports
   (RFC 3810), so switches that watch them pass neighbour solicitations on. */

#define ICMP6_UNREACHABLE 1u
#define ICMP6_TOO_BIG 2u
#define ICMP6_TIME_EXCEEDED 3u
#define ICMP6_ECHO 128u
#define ICMP6_ECHO_REPLY 129u
#define ICMP6_MLD2_REPORT 143u
#define ND_ROUTER_SOLICIT 133u
#define ND_ROUTER_ADVERT 134u
#define ND_NEIGHBOUR_SOLICIT 135u
#define ND_NEIGHBOUR_ADVERT 136u
#define OPTION_SOURCE_MAC 1u
#define OPTION_TARGET_MAC 2u
#define OPTION_PREFIX 3u
#define OPTION_MTU 5u
#define OPTION_RDNSS 25u
#define NEXT_HOP_BY_HOP 0u
#define NEXT_DESTINATION 60u
#define NEXT_NONE 59u

#define HOP_LIMIT 64u
#define ND_HOP_LIMIT 255u
#define RETRANS_MS 1000u
#define SOLICIT_TRIES 3u
#define ROUTER_SOLICITS 3u
#define ROUTER_SOLICIT_MS 4000u
#define REACHABLE_MS (10u * 60u * 1000u)
#define NEIGHBOUR_LIMIT 16u
#define PREFIX_LIMIT 4u
#define LOOPBACK_LIMIT 4u
#define PING_LIMIT 8u
#define PING_IDENTIFIER 0x5336u
#define FOREVER 0xFFFFFFFFu
#define LIFETIME_LIMIT_S (7u * 24u * 3600u) /* timers count milliseconds in 32 bits */

enum
{
    FREE,
    ASKING,
    KNOWN
};

typedef struct
{
    uint8_t address[16];
    uint8_t mac[6];
    uint8_t state;
    uint8_t tries;
    uint32_t time;
    waiting_t waiting;
} neighbour_t;

typedef struct
{
    bool used;
    uint8_t address[16];
    uint8_t bits;
    uint8_t state; /* NET_ADDRESS6_* */
    bool automatic;
    bool reported; /* MLD report for its group sent */
    uint32_t dad_at;
    uint32_t valid_until;     /* stack_now() based; FOREVER for the link-local one */
    uint32_t preferred_until;
} address_t;

typedef struct
{
    bool used;
    uint8_t prefix[16];
    uint8_t bits;
    uint32_t until;
} prefix_t;

typedef struct
{
    bool used;
    uint32_t sender;
    net_ping6_t request;
    uint16_t sequence;
    uint8_t next_hop[16];
    uint32_t sent;
} ping_t;

static bool enabled;
static bool link_up;
static uint8_t frame[ETHER_FRAME_LIMIT];
static address_t addresses[NET_ADDRESS6_LIMIT];
static prefix_t prefixes[PREFIX_LIMIT];
static neighbour_t neighbours[NEIGHBOUR_LIMIT];
static uint8_t router[16];
static uint32_t router_until;
static bool router_known;
static uint8_t dns[NET_DNS_SERVERS][16];
static uint32_t dns_until[NET_DNS_SERVERS];
static uint32_t solicits_left;
static uint32_t next_solicit;
static uint8_t loopback[LOOPBACK_LIMIT][ETHER_MTU];
static uint32_t loopback_length[LOOPBACK_LIMIT];
static unsigned loopback_first, loopback_count;
static ping_t pings[PING_LIMIT];
static uint16_t ping_sequence;
static uint32_t packets_in, packets_out;

static const uint8_t all_nodes[16] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
static const uint8_t all_routers[16] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const uint8_t mld_routers[16] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x16};
static const uint8_t unspecified[16];

/* ---- Addresses ---- */

static bool same(const uint8_t *a, const uint8_t *b)
{
    return net_equal(a, b, 16);
}

static bool zero(const uint8_t *a)
{
    return same(a, unspecified);
}

bool ip6_loopback(const uint8_t address[16])
{
    static const uint8_t one[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    return same(address, one);
}

static bool link_local(const uint8_t *address)
{
    return address[0] == 0xFE && (address[1] & 0xC0u) == 0x80u;
}

static bool multicast(const uint8_t *address)
{
    return address[0] == 0xFF;
}

static bool in_prefix(const uint8_t *address, const uint8_t *prefix, unsigned bits)
{
    for (unsigned i = 0; i < bits / 8u; ++i)
        if (address[i] != prefix[i])
            return false;
    unsigned rest = bits % 8u;
    return !rest || ((address[bits / 8u] ^ prefix[bits / 8u]) & (uint8_t)(0xFFu << (8u - rest))) == 0;
}

/* ff02::1:ffXX:XXXX for the last three bytes of an address */
static void solicited_node(const uint8_t *address, uint8_t group[16])
{
    static const uint8_t start[13] = {0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xFF};
    memcpy(group, start, 13);
    memcpy(group + 13, address + 13, 3);
}

static void multicast_mac(const uint8_t *group, uint8_t mac[6])
{
    mac[0] = 0x33;
    mac[1] = 0x33;
    memcpy(mac + 2, group + 12, 4);
}

/* Modified EUI-64 from the MAC: the universal/local bit flipped, ff:fe in the middle */
static void interface_id(uint8_t *last8)
{
    last8[0] = (uint8_t)(stack_mac[0] ^ 0x02u);
    last8[1] = stack_mac[1];
    last8[2] = stack_mac[2];
    last8[3] = 0xFF;
    last8[4] = 0xFE;
    last8[5] = stack_mac[3];
    last8[6] = stack_mac[4];
    last8[7] = stack_mac[5];
}

static address_t *own_address(const uint8_t *address)
{
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        if (addresses[i].used && same(addresses[i].address, address))
            return &addresses[i];
    return 0;
}

static bool usable(const address_t *a)
{
    return a->used && (a->state == NET_ADDRESS6_PREFERRED || a->state == NET_ADDRESS6_DEPRECATED);
}

bool ip6_local(const uint8_t address[16])
{
    const address_t *own = own_address(address);
    return ip6_loopback(address) || (own && usable(own));
}

/* Packets for the card: its addresses (also while tentative, for detection), all nodes and
   the solicited-node groups of its addresses */
static bool for_us(const uint8_t *destination)
{
    if (own_address(destination) || same(destination, all_nodes))
        return true;
    if (!multicast(destination))
        return false;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
    {
        uint8_t group[16];
        if (!addresses[i].used)
            continue;
        solicited_node(addresses[i].address, group);
        if (same(group, destination))
            return true;
    }
    return false;
}

/* The source for a destination (RFC 6724, short): link-local for link-local and multicast
   destinations, otherwise a preferred address, a deprecated one if that is all. */
bool ip6_source(const uint8_t destination[16], uint8_t source[16])
{
    if (ip6_loopback(destination))
    {
        memcpy(source, destination, 16);
        return true;
    }
    const address_t *found = 0;
    bool local = link_local(destination) || multicast(destination);
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
    {
        const address_t *a = &addresses[i];
        if (!usable(a) || link_local(a->address) != local)
            continue;
        if (!found || (found->state == NET_ADDRESS6_DEPRECATED && a->state == NET_ADDRESS6_PREFERRED))
            found = a;
    }
    if (!found)
        return false;
    memcpy(source, found->address, 16);
    return true;
}

static bool on_link(const uint8_t *destination)
{
    if (link_local(destination) || multicast(destination))
        return true;
    uint32_t now = stack_now();
    for (unsigned i = 0; i < PREFIX_LIMIT; ++i)
        if (prefixes[i].used && (int32_t)(prefixes[i].until - now) > 0 &&
            in_prefix(destination, prefixes[i].prefix, prefixes[i].bits))
            return true;
    return false;
}

int32_t ip6_route(const uint8_t destination[16], uint8_t hop[16])
{
    uint8_t source[16];
    if (zero(destination))
        return NET_INVALID;
    if (!enabled)
        return NET_UNREACHABLE; /* IPV6=OFF */
    if (ip6_local(destination))
    {
        memcpy(hop, destination, 16);
        return 0;
    }
    if (!ip6_source(destination, source))
        return NET_NO_ADDRESS;
    if (on_link(destination))
    {
        memcpy(hop, destination, 16);
        return 0;
    }
    if (!router_known || (int32_t)(router_until - stack_now()) <= 0)
        return NET_UNREACHABLE;
    memcpy(hop, router, 16);
    return 0;
}

/* ---- Sending ---- */

uint8_t *ip6_payload(void)
{
    return frame + ETHER_HEADER + IP6_HEADER;
}

uint32_t ip6_pseudo_sum(const uint8_t *source, const uint8_t *destination, uint8_t next, uint32_t length)
{
    uint8_t pseudo[40];
    memcpy(pseudo, source, 16);
    memcpy(pseudo + 16, destination, 16);
    net_put32(pseudo + 32, length);
    pseudo[36] = pseudo[37] = pseudo[38] = 0;
    pseudo[39] = next;
    return net_sum(pseudo, sizeof(pseudo), 0);
}

static neighbour_t *find_neighbour(const uint8_t *address)
{
    uint32_t now = stack_now();
    for (unsigned i = 0; i < NEIGHBOUR_LIMIT; ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (entry->state == KNOWN && now - entry->time > REACHABLE_MS)
            entry->state = FREE;
        if (entry->state != FREE && same(entry->address, address))
            return entry;
    }
    return 0;
}

static neighbour_t *take_neighbour(const uint8_t *address)
{
    neighbour_t *chosen = 0;
    for (unsigned i = 0; i < NEIGHBOUR_LIMIT && !(chosen && chosen->state == FREE); ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (!chosen || entry->state == FREE ||
            (entry->state == KNOWN && (chosen->state == ASKING || entry->time < chosen->time)))
            chosen = entry;
    }
    memcpy(chosen->address, address, 16);
    chosen->state = ASKING;
    chosen->tries = 0;
    chosen->waiting.count = 0;
    return chosen;
}

/* Writes the IPv6 header in front of the payload of frame and sends it to mac. */
static bool send_to(uint8_t *buffer, const uint8_t *source, const uint8_t *destination, uint8_t next,
                    uint8_t hops, uint32_t length, const uint8_t mac[6])
{
    uint8_t *header = buffer + ETHER_HEADER;
    header[0] = 0x60;
    header[1] = header[2] = header[3] = 0;
    net_put16(header + 4, length);
    header[6] = next;
    header[7] = hops;
    memcpy(header + 8, source, 16);
    memcpy(header + 24, destination, 16);
    net_put16(buffer + 12, ETHER_IP6);
    ++packets_out;
    return stack_send_frame(buffer, mac, ETHER_HEADER + IP6_HEADER + length);
}

static void neighbour_solicit(const uint8_t *target, const uint8_t *source)
{
    static uint8_t packet[ETHER_HEADER + IP6_HEADER + 32];
    uint8_t *message = packet + ETHER_HEADER + IP6_HEADER;
    uint8_t group[16], mac[6];
    solicited_node(target, group);
    multicast_mac(group, mac);
    message[0] = ND_NEIGHBOUR_SOLICIT;
    message[1] = 0;
    net_put16(message + 2, 0);
    net_put32(message + 4, 0);
    memcpy(message + 8, target, 16);
    uint32_t length = 24;
    if (!zero(source)) /* detection asks from :: and without its MAC */
    {
        message[24] = OPTION_SOURCE_MAC;
        message[25] = 1;
        memcpy(message + 26, stack_mac, 6);
        length = 32;
    }
    net_put16(message + 2, net_fold(net_sum(message, length, ip6_pseudo_sum(source, group, IP_ICMP6, length))));
    (void)send_to(packet, source, group, IP_ICMP6, ND_HOP_LIMIT, length, mac);
}

static void ask_neighbour(neighbour_t *entry, uint32_t now)
{
    uint8_t source[16];
    ++entry->tries;
    entry->time = now;
    if (ip6_source(entry->address, source))
        neighbour_solicit(entry->address, source);
}

static void loop_back(const uint8_t *packet, uint32_t length)
{
    if (loopback_count == LOOPBACK_LIMIT)
        return;
    unsigned slot = (loopback_first + loopback_count++) % LOOPBACK_LIMIT;
    memcpy(loopback[slot], packet, length);
    loopback_length[slot] = length;
}

bool ip6_send(const uint8_t destination[16], uint8_t next, uint32_t length)
{
    return ip6_send_from(0, destination, next, length);
}

bool ip6_send_from(const uint8_t *from, const uint8_t destination[16], uint8_t next, uint32_t length)
{
    if (length > ETHER_MTU - IP6_HEADER)
        return false;
    uint8_t hop[16], source[16], mac[6];
    if (ip6_route(destination, hop) || !ip6_source(destination, source))
        return false;
    if (from)
    {
        if (!ip6_local(from))
            return false;
        memcpy(source, from, 16);
    }
    if (ip6_local(destination))
    {
        uint8_t *header = frame + ETHER_HEADER;
        header[0] = 0x60;
        header[1] = header[2] = header[3] = 0;
        net_put16(header + 4, length);
        header[6] = next;
        header[7] = HOP_LIMIT;
        memcpy(header + 8, source, 16);
        memcpy(header + 24, destination, 16);
        loop_back(header, IP6_HEADER + length);
        return true;
    }
    if (multicast(destination))
    {
        multicast_mac(destination, mac);
        return send_to(frame, source, destination, next, HOP_LIMIT, length, mac);
    }
    neighbour_t *entry = find_neighbour(hop);
    if (entry && entry->state == KNOWN)
        return send_to(frame, source, destination, next, HOP_LIMIT, length, entry->mac);
    /* waits in the entry for the answer; a newer packet takes its place */
    uint8_t *header = frame + ETHER_HEADER;
    header[0] = 0x60;
    header[1] = header[2] = header[3] = 0;
    net_put16(header + 4, length);
    header[6] = next;
    header[7] = HOP_LIMIT;
    memcpy(header + 8, source, 16);
    memcpy(header + 24, destination, 16);
    net_put16(frame + 12, ETHER_IP6);
    if (!entry)
    {
        entry = take_neighbour(hop);
        ask_neighbour(entry, stack_now());
    }
    waiting_add(&entry->waiting, frame, ETHER_HEADER + IP6_HEADER + length);
    ++packets_out;
    return true;
}

/* ---- Neighbour discovery ---- */

static void learn(const uint8_t *address, const uint8_t *mac, bool create)
{
    if (zero(address) || multicast(address) || (mac[0] & 1u))
        return;
    neighbour_t *entry = find_neighbour(address);
    if (!entry && !create)
        return;
    if (!entry)
        entry = take_neighbour(address);
    memcpy(entry->mac, mac, 6);
    entry->state = KNOWN;
    entry->time = stack_now();
    waiting_send(&entry->waiting, entry->mac); /* counted as sent when they were queued */
}

static void neighbour_advert(const uint8_t *target, const uint8_t *to, bool solicited)
{
    static uint8_t packet[ETHER_HEADER + IP6_HEADER + 32];
    uint8_t *message = packet + ETHER_HEADER + IP6_HEADER;
    uint8_t mac[6];
    const uint8_t *destination = zero(to) ? all_nodes : to;
    message[0] = ND_NEIGHBOUR_ADVERT;
    message[1] = 0;
    net_put16(message + 2, 0);
    net_put32(message + 4, (solicited && !zero(to) ? 0x40000000u : 0) | 0x20000000u); /* S, O */
    memcpy(message + 8, target, 16);
    message[24] = OPTION_TARGET_MAC;
    message[25] = 1;
    memcpy(message + 26, stack_mac, 6);
    net_put16(message + 2, net_fold(net_sum(message, 32, ip6_pseudo_sum(target, destination, IP_ICMP6, 32))));
    if (multicast(destination))
        multicast_mac(destination, mac);
    else
    {
        neighbour_t *entry = find_neighbour(destination);
        if (!entry || entry->state != KNOWN)
            return;
        memcpy(mac, entry->mac, 6);
    }
    (void)send_to(packet, target, destination, IP_ICMP6, ND_HOP_LIMIT, 32, mac);
}

static void router_solicit(void)
{
    static uint8_t packet[ETHER_HEADER + IP6_HEADER + 16];
    uint8_t *message = packet + ETHER_HEADER + IP6_HEADER;
    uint8_t source[16], mac[6];
    if (!ip6_source(all_routers, source))
        return;
    message[0] = ND_ROUTER_SOLICIT;
    message[1] = 0;
    net_put16(message + 2, 0);
    net_put32(message + 4, 0);
    message[8] = OPTION_SOURCE_MAC;
    message[9] = 1;
    memcpy(message + 10, stack_mac, 6);
    net_put16(message + 2, net_fold(net_sum(message, 16, ip6_pseudo_sum(source, all_routers, IP_ICMP6, 16))));
    multicast_mac(all_routers, mac);
    (void)send_to(packet, source, all_routers, IP_ICMP6, ND_HOP_LIMIT, 16, mac);
}

/* MLDv2: "include nothing but these" for the solicited-node groups of the addresses, sent
   with the hop-by-hop router alert option to the MLDv2 routers group. Sent from :: while no
   link-local address is ready, as RFC 3810 allows for detection. */
static void mld_report(void)
{
    static uint8_t packet[ETHER_HEADER + IP6_HEADER + 8 + 8 + 20 * NET_ADDRESS6_LIMIT];
    uint8_t *options = packet + ETHER_HEADER + IP6_HEADER;
    uint8_t *message = options + 8;
    uint8_t source[16], mac[6];
    if (!ip6_source(mld_routers, source))
        memset(source, 0, 16);
    options[0] = IP_ICMP6; /* next header */
    options[1] = 0;        /* 8 bytes */
    options[2] = 5;        /* router alert */
    options[3] = 2;
    options[4] = options[5] = 0; /* MLD */
    options[6] = 1;              /* PadN of 0 */
    options[7] = 0;
    message[0] = ICMP6_MLD2_REPORT;
    message[1] = 0;
    net_put16(message + 2, 0);
    net_put16(message + 4, 0);
    unsigned records = 0;
    uint32_t length = 8;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
    {
        if (!addresses[i].used || addresses[i].state == NET_ADDRESS6_DUPLICATE)
            continue;
        uint8_t *record = message + length;
        record[0] = 4; /* CHANGE_TO_EXCLUDE: join, no sources excluded */
        record[1] = 0;
        net_put16(record + 2, 0);
        solicited_node(addresses[i].address, record + 4);
        length += 20;
        ++records;
        addresses[i].reported = true;
    }
    if (!records)
        return;
    net_put16(message + 6, records);
    net_put16(message + 2, net_fold(net_sum(message, length, ip6_pseudo_sum(source, mld_routers, IP_ICMP6, length))));
    multicast_mac(mld_routers, mac);
    (void)send_to(packet, source, mld_routers, NEXT_HOP_BY_HOP, 1, 8 + length, mac);
}

static void start_detection(address_t *a, uint32_t now)
{
    a->state = NET_ADDRESS6_TENTATIVE;
    a->dad_at = now + RETRANS_MS;
    a->reported = false;
    mld_report();
    neighbour_solicit(a->address, unspecified);
}

static address_t *add_address(const uint8_t *address, uint8_t bits, bool automatic, uint32_t now)
{
    address_t *a = own_address(address);
    if (a)
        return a;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        if (!addresses[i].used)
        {
            a = &addresses[i];
            *a = (address_t){.used = true, .bits = bits, .automatic = automatic,
                             .valid_until = FOREVER, .preferred_until = FOREVER};
            memcpy(a->address, address, 16);
            start_detection(a, now);
            return a;
        }
    return 0;
}

static void address_gone(address_t *a)
{
    net_ip_t old;
    memcpy(old.bytes, a->address, 16);
    a->used = false;
    tcp_address_lost(&old);
}

/* Detection found the address taken: it is not used, and connections from it end */
static void duplicate(address_t *a)
{
    net_ip_t old;
    memcpy(old.bytes, a->address, 16);
    a->state = NET_ADDRESS6_DUPLICATE;
    tcp_address_lost(&old);
    app_api->print("NET: an IPv6 address is in use by another computer; it is not used.\n");
}

static uint32_t seconds_until(uint32_t now, uint32_t seconds)
{
    if (seconds == FOREVER)
        return FOREVER;
    if (seconds > LIFETIME_LIMIT_S)
        seconds = LIFETIME_LIMIT_S;
    uint32_t until = now + seconds * 1000u;
    return until == FOREVER ? FOREVER - 1u : until;
}

static void take_prefix(const uint8_t *option, uint32_t now)
{
    uint8_t bits = option[2];
    uint8_t flags = option[3];
    uint32_t valid = net_get32(option + 4);
    uint32_t preferred = net_get32(option + 8);
    const uint8_t *prefix = option + 16;
    if (link_local(prefix) || multicast(prefix) || bits > 128 || preferred > valid)
        return;
    if (flags & 0x80u) /* on-link */
    {
        prefix_t *slot = 0;
        for (unsigned i = 0; i < PREFIX_LIMIT && !slot; ++i)
            if (prefixes[i].used && prefixes[i].bits == bits && in_prefix(prefix, prefixes[i].prefix, bits))
                slot = &prefixes[i];
        for (unsigned i = 0; i < PREFIX_LIMIT && !slot; ++i)
            if (!prefixes[i].used || (int32_t)(prefixes[i].until - now) <= 0)
                slot = &prefixes[i];
        if (slot)
        {
            *slot = (prefix_t){.used = valid != 0, .bits = bits, .until = seconds_until(now, valid)};
            memcpy(slot->prefix, prefix, 16);
        }
    }
    if (!(flags & 0x40u) || bits != 64) /* autonomous, with room for the identifier */
        return;
    uint8_t address[16];
    memcpy(address, prefix, 8);
    interface_id(address + 8);
    address_t *a = own_address(address);
    bool fresh = !a;
    if (!a && valid)
        a = add_address(address, bits, true, now);
    if (!a || !a->automatic)
        return;
    if (fresh)
    {
        a->valid_until = seconds_until(now, valid);
        a->preferred_until = seconds_until(now, preferred);
        return;
    }
    /* RFC 4862 5.5.3 e: a short valid lifetime from an advertisement cuts an address to two
       hours at least, so a forged one cannot take it away at once */
    uint32_t left = a->valid_until == FOREVER ? FOREVER : (a->valid_until - now) / 1000u;
    if (valid > 7200u || valid > left)
        a->valid_until = seconds_until(now, valid);
    else if (left > 7200u)
        a->valid_until = seconds_until(now, 7200u);
    a->preferred_until = seconds_until(now, preferred);
    if (a->state == NET_ADDRESS6_DEPRECATED && preferred)
        a->state = NET_ADDRESS6_PREFERRED;
}

static void router_advert(const uint8_t *source, const uint8_t *message, uint32_t length, uint32_t now)
{
    if (!link_local(source) || length < 16)
        return;
    uint32_t lifetime = net_get16(message + 6);
    for (uint32_t at = 16; at + 2 <= length;)
    {
        const uint8_t *option = message + at;
        uint32_t size = option[1] * 8u;
        if (!size || at + size > length)
            return;
        if (option[0] == OPTION_SOURCE_MAC && size >= 8)
            learn(source, option + 2, true);
        else if (option[0] == OPTION_PREFIX && size == 32)
            take_prefix(option, now);
        else if (option[0] == OPTION_RDNSS && size >= 24)
        {
            uint32_t seconds = net_get32(option + 4);
            for (unsigned i = 0; i < NET_DNS_SERVERS && 8u + 16u * (i + 1u) <= size; ++i)
            {
                memcpy(dns[i], option + 8 + 16 * i, 16);
                dns_until[i] = seconds ? seconds_until(now, seconds) : now;
            }
            dns_forget();
        }
        at += size;
    }
    if (lifetime)
    {
        memcpy(router, source, 16);
        router_until = now + lifetime * 1000u;
        router_known = true;
    }
    else if (router_known && same(router, source))
        router_known = false;
    solicits_left = 0;
}

static const uint8_t *find_option(const uint8_t *message, uint32_t length, uint32_t start, uint8_t type)
{
    for (uint32_t at = start; at + 2 <= length;)
    {
        uint32_t size = message[at + 1] * 8u;
        if (!size || at + size > length)
            return 0;
        if (message[at] == type && size >= 8)
            return message + at + 2;
        at += size;
    }
    return 0;
}

static void neighbour_message(const uint8_t *source, const uint8_t *message, uint32_t length)
{
    if (length < 24 || multicast(message + 8))
        return;
    const uint8_t *target = message + 8;
    address_t *own = own_address(target);
    if (message[0] == ND_NEIGHBOUR_SOLICIT)
    {
        if (!own)
            return;
        if (own->state == NET_ADDRESS6_TENTATIVE)
        {
            /* another computer checks the same address: neither may use it */
            if (zero(source))
                duplicate(own);
            return;
        }
        if (!usable(own))
            return;
        const uint8_t *mac = find_option(message, length, 24, OPTION_SOURCE_MAC);
        if (zero(source))
        {
            neighbour_advert(target, all_nodes, false);
            return;
        }
        if (!mac)
            return;
        learn(source, mac, true);
        neighbour_advert(target, source, true);
        return;
    }
    /* advertisement */
    if (own)
    {
        if (own->state == NET_ADDRESS6_TENTATIVE)
            duplicate(own);
        return;
    }
    const uint8_t *mac = find_option(message, length, 24, OPTION_TARGET_MAC);
    if (mac)
        learn(target, mac, false);
}

/* ---- Ping ---- */

static void finish(ping_t *ping, int32_t result, const uint8_t *from, uint32_t hops)
{
    net_ping6_t reply = ping->request;
    reply.header.result = result;
    memset(&reply.from, 0, sizeof(reply.from));
    if (from)
        memcpy(reply.from.bytes, from, 16);
    reply.ttl = hops;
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

int32_t icmp6_ping(uint32_t sender, const net_ping6_t *request)
{
    const uint8_t *address = request->address.bytes;
    if (request->size > ETHER_MTU - IP6_HEADER - 8u || request->timeout_ms < 100 ||
        request->timeout_ms > 10000 || zero(address) || net_ip_is4(&request->address))
        return NET_INVALID;
    uint8_t hop[16], source[16];
    int32_t route = ip6_route(address, hop);
    if (route)
        return route;
    if (!ip6_source(address, source))
        return NET_NO_ADDRESS;
    ping_t *ping = 0;
    for (unsigned i = 0; i < PING_LIMIT && !ping; ++i)
        if (!pings[i].used)
            ping = &pings[i];
    if (!ping)
        return NET_BUSY;
    uint8_t *echo = ip6_payload();
    uint32_t length = 8u + request->size;
    echo[0] = ICMP6_ECHO;
    echo[1] = 0;
    net_put16(echo + 2, 0);
    net_put16(echo + 4, PING_IDENTIFIER);
    net_put16(echo + 6, ++ping_sequence);
    for (uint32_t i = 0; i < request->size; ++i)
        echo[8 + i] = (uint8_t)('a' + i % 23u);
    net_put16(echo + 2, net_fold(net_sum(echo, length, ip6_pseudo_sum(source, address, IP_ICMP6, length))));
    *ping = (ping_t){.used = true, .sender = sender, .request = *request, .sequence = ping_sequence, .sent = stack_now()};
    memcpy(ping->next_hop, hop, 16);
    if (!ip6_send(address, IP_ICMP6, length))
    {
        ping->used = false;
        return NET_UNREACHABLE;
    }
    return 0;
}

static void icmp6_packet(const uint8_t *source, const uint8_t *destination, uint8_t hops, const uint8_t *data,
                         uint32_t length, uint32_t now)
{
    if (length < 8 || net_fold(net_sum(data, length, ip6_pseudo_sum(source, destination, IP_ICMP6, length))))
        return;
    uint8_t type = data[0];
    if (type == ND_ROUTER_ADVERT || type == ND_NEIGHBOUR_SOLICIT || type == ND_NEIGHBOUR_ADVERT)
    {
        /* only from the link itself (RFC 4861 7.1) */
        if (hops != ND_HOP_LIMIT || data[1] != 0)
            return;
        if (type == ND_ROUTER_ADVERT)
            router_advert(source, data, length, now);
        else
            neighbour_message(source, data, length);
        return;
    }
    if (type == ICMP6_ECHO && (ip6_local(destination) || same(destination, all_nodes)))
    {
        if (multicast(destination))
            return; /* nobody needs every computer on the network to answer */
        uint8_t *reply = ip6_payload();
        memcpy(reply, data, length);
        reply[0] = ICMP6_ECHO_REPLY;
        net_put16(reply + 2, 0);
        net_put16(reply + 2, net_fold(net_sum(reply, length, ip6_pseudo_sum(destination, source, IP_ICMP6, length))));
        (void)ip6_send_from(destination, source, IP_ICMP6, length);
        return;
    }
    if (type == ICMP6_ECHO_REPLY)
    {
        ping_t *ping = find_ping(data);
        if (ping && same(ping->request.address.bytes, source))
            finish(ping, 0, source, hops);
        return;
    }
    /* errors carry as much of the packet that could not be delivered as fits */
    if ((type == ICMP6_UNREACHABLE || type == ICMP6_TIME_EXCEEDED) && length >= 8 + IP6_HEADER + 8)
    {
        const uint8_t *original = data + 8;
        const uint8_t *inner = original + IP6_HEADER;
        net_ip_t target;
        memcpy(target.bytes, original + 24, 16);
        /* codes: 0 no route, 1 forbidden, 3 address unreachable, 4 port unreachable */
        if (original[6] == IP_TCP && type == ICMP6_UNREACHABLE)
            tcp_unreachable(&target, inner, data[1] == 4 || data[1] == 1);
        if (original[6] == IP_ICMP6 && inner[0] == ICMP6_ECHO)
        {
            ping_t *ping = find_ping(inner);
            if (ping)
                finish(ping, type == ICMP6_UNREACHABLE ? NET_UNREACHABLE : NET_TIMEOUT, source, hops);
        }
    }
}

/* ---- Packets ---- */

/* looped: sent by the card to itself, so ::1 may be the source */
static void receive(const uint8_t *packet, uint32_t length, bool looped)
{
    if (!enabled || length < IP6_HEADER || packet[0] >> 4 != 6)
        return;
    uint32_t payload = net_get16(packet + 4);
    if (IP6_HEADER + payload > length)
        return;
    const uint8_t *source = packet + 8;
    const uint8_t *destination = packet + 24;
    if (multicast(source) || (!looped && (ip6_loopback(source) || ip6_loopback(destination))) ||
        (!for_us(destination) && !(looped && ip6_loopback(destination))))
        return;
    ++packets_in;
    uint8_t next = packet[6];
    const uint8_t *data = packet + IP6_HEADER;
    uint32_t data_length = payload;
    /* options for every hop or for the destination are skipped; routing headers and
       fragments are not taken */
    for (unsigned headers = 0; headers < 4 && (next == NEXT_HOP_BY_HOP || next == NEXT_DESTINATION); ++headers)
    {
        if (data_length < 8)
            return;
        uint32_t size = (data[1] + 1u) * 8u;
        if (size > data_length)
            return;
        next = data[0];
        data += size;
        data_length -= size;
    }
    uint32_t now = stack_now();
    net_ip_t from, to;
    memcpy(from.bytes, source, 16);
    memcpy(to.bytes, destination, 16);
    if (next == IP_ICMP6)
        icmp6_packet(source, destination, packet[7], data, data_length, now);
    else if (next == IP_UDP && !multicast(destination))
        udp_packet(&from, &to, data, data_length);
    else if (next == IP_TCP && ip6_local(destination))
        tcp_packet(&from, &to, data, data_length);
}

void ip6_packet(const uint8_t *packet, uint32_t length)
{
    receive(packet, length, false);
}

/* ---- Start, link and time ---- */

static void restart(void)
{
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        if (addresses[i].used)
            address_gone(&addresses[i]);
    memset(prefixes, 0, sizeof(prefixes));
    memset(dns, 0, sizeof(dns));
    for (unsigned i = 0; i < NEIGHBOUR_LIMIT; ++i)
        neighbours[i].state = FREE;
    router_known = false;
    solicits_left = 0;
    if (!enabled || !link_up)
        return;
    uint8_t local[16] = {0xFE, 0x80};
    interface_id(local + 8);
    (void)add_address(local, 64, false, stack_now());
}

void ip6_start(bool on)
{
    bool running = false;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        running = running || addresses[i].used;
    if (on == enabled && (running || !link_up))
        return;
    enabled = on;
    restart();
}

/* While the cable is out the addresses stay. When it comes back each one is checked again
   (RFC 4862 5.4: it may be another network now) and routers are asked again. */
void ip6_link(bool up)
{
    if (up == link_up)
        return;
    link_up = up;
    bool any = false;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        any = any || addresses[i].used;
    if (!up || !enabled)
        return;
    if (!any)
    {
        restart();
        return;
    }
    uint32_t now = stack_now();
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
        if (addresses[i].used && addresses[i].state != NET_ADDRESS6_DUPLICATE)
            start_detection(&addresses[i], now);
}

unsigned ip6_dns_servers(net_ip_t *servers, unsigned limit)
{
    uint32_t now = stack_now();
    unsigned count = 0;
    for (unsigned i = 0; i < NET_DNS_SERVERS && count < limit; ++i)
        if (!zero(dns[i]) && (int32_t)(dns_until[i] - now) > 0)
            memcpy(servers[count++].bytes, dns[i], 16);
    return count;
}

uint32_t ip6_run(uint32_t now)
{
    uint32_t next = NO_TIMER;
    for (unsigned round = 0; round < 2 * LOOPBACK_LIMIT && loopback_count; ++round)
    {
        static uint8_t packet[ETHER_MTU];
        unsigned slot = loopback_first;
        uint32_t length = loopback_length[slot];
        memcpy(packet, loopback[slot], length);
        loopback_first = (loopback_first + 1u) % LOOPBACK_LIMIT;
        --loopback_count;
        receive(packet, length, true);
    }
    if (loopback_count)
        next = 0;
    if (!enabled)
        return next;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
    {
        address_t *a = &addresses[i];
        if (!a->used)
            continue;
        if (a->state == NET_ADDRESS6_TENTATIVE)
        {
            if ((int32_t)(now - a->dad_at) >= 0)
            {
                a->state = NET_ADDRESS6_PREFERRED;
                if (!a->automatic) /* the link-local address is ready: routers are asked */
                {
                    solicits_left = ROUTER_SOLICITS;
                    next_solicit = now;
                }
            }
            else
                next = stack_sooner(next, a->dad_at - now);
            continue;
        }
        if (a->valid_until != FOREVER && (int32_t)(now - a->valid_until) >= 0)
        {
            address_gone(a);
            continue;
        }
        if (a->state == NET_ADDRESS6_PREFERRED && a->preferred_until != FOREVER &&
            (int32_t)(now - a->preferred_until) >= 0)
            a->state = NET_ADDRESS6_DEPRECATED;
        if (a->valid_until != FOREVER)
            next = stack_sooner(next, a->valid_until - now);
        if (a->state == NET_ADDRESS6_PREFERRED && a->preferred_until != FOREVER)
            next = stack_sooner(next, a->preferred_until - now);
    }
    if (solicits_left && link_up)
    {
        if ((int32_t)(now - next_solicit) >= 0)
        {
            router_solicit();
            --solicits_left;
            next_solicit = now + ROUTER_SOLICIT_MS;
        }
        if (solicits_left)
            next = stack_sooner(next, next_solicit - now);
    }
    for (unsigned i = 0; i < NEIGHBOUR_LIMIT; ++i)
    {
        neighbour_t *entry = &neighbours[i];
        if (entry->state != ASKING)
            continue;
        if (now - entry->time >= RETRANS_MS)
        {
            if (entry->tries >= SOLICIT_TRIES)
            {
                net_ip_t hop;
                memcpy(hop.bytes, entry->address, 16);
                entry->state = FREE;
                entry->waiting.count = 0;
                for (unsigned p = 0; p < PING_LIMIT; ++p)
                    if (pings[p].used && same(pings[p].next_hop, entry->address))
                        finish(&pings[p], NET_UNREACHABLE, 0, 0);
                tcp_unreachable_hop(&hop);
                continue;
            }
            ask_neighbour(entry, now);
        }
        next = stack_sooner(next, RETRANS_MS - (now - entry->time));
    }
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

void ip6_status(net_status6_t *status)
{
    uint32_t now = stack_now();
    status->enabled = enabled;
    status->count = 0;
    for (unsigned i = 0; i < NET_ADDRESS6_LIMIT; ++i)
    {
        const address_t *a = &addresses[i];
        if (!a->used)
            continue;
        net_address6_t *out = &status->addresses[status->count++];
        memcpy(out->address.bytes, a->address, 16);
        out->prefix_bits = a->bits;
        out->state = a->state;
        out->automatic = a->automatic;
        out->valid_seconds = a->valid_until == FOREVER ? FOREVER : (a->valid_until - now) / 1000u;
    }
    memset(&status->router, 0, sizeof(status->router));
    status->router_seconds = 0;
    if (router_known && (int32_t)(router_until - now) > 0)
    {
        memcpy(status->router.bytes, router, 16);
        status->router_seconds = (router_until - now) / 1000u;
    }
    status->received = packets_in;
    status->sent = packets_out;
}
