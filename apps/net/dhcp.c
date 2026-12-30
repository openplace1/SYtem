#include "stack.h"

/* DHCP client (RFC 2131): asks for an address (DISCOVER), takes the first offer (REQUEST,
   ACK), renews the lease from the server at T1 (RENEWING, sent to the server) and from any
   server at T2 (REBINDING, broadcast), and gives the address up when the lease ends. T1 and
   T2 come from the server (options 58 and 59) or are half and seven eighths of the lease.

   While the cable is out the lease is kept and nothing is sent. When it comes back the client
   asks whether the address is still right (INIT-REBOOT: a broadcast REQUEST for it): an ACK
   keeps it, a NAK starts over, and silence keeps it for the rest of the lease, as RFC 2131
   3.2 allows; the computer may have been plugged into another network meanwhile. */

#define CLIENT_PORT 68u
#define SERVER_PORT 67u
#define MAGIC 0x63825363u
/* 236 bytes and 312 of options: the size servers expect, QEMU among them. */
#define MESSAGE_SIZE 548u
#define OPTIONS 240u
#define FIRST_RETRY_MS 2000u
#define LAST_RETRY_MS 16000u
#define REQUEST_TRIES 4u
#define REBOOT_TRIES 3u
/* while renewing and rebinding: half the time left, but not more often than this */
#define RENEW_RETRY_MIN_MS 10000u
/* Leases are counted in milliseconds, so longer ones are cut to a week. */
#define LEASE_LIMIT_S (7u * 24u * 3600u)

enum
{
    IDLE,
    SELECTING,
    REQUESTING,
    BOUND,
    RENEWING,
    REBINDING,
    REBOOTING,
    WAITING_LINK /* bound, the cable is out */
};

enum
{
    DISCOVER = 1,
    OFFER,
    REQUEST,
    DECLINE,
    ACK,
    NAK
};

static uint32_t state;
static uint32_t transaction;
static uint32_t offered;
static uint32_t server;
static uint32_t lease_s, t1_s, t2_s;
static uint32_t bound_at;
static uint32_t next_at;
static uint32_t retry_ms;
static uint32_t tries;

static bool holding(void)
{
    return state == BOUND || state == RENEWING || state == REBINDING || state == REBOOTING || state == WAITING_LINK;
}

static void send_message(uint8_t type)
{
    net_ip_t broadcast = net_ip4(NET_BROADCAST);
    uint8_t *message = udp_payload(&broadcast);
    memset(message, 0, MESSAGE_SIZE);
    message[0] = 1; /* request */
    message[1] = 1; /* Ethernet */
    message[2] = 6;
    net_put32(message + 4, transaction);
    net_put16(message + 10, 0x8000u); /* answer by broadcast: there may be no address to answer to */
    /* ciaddr only while the address is surely ours (RFC 2131 table 5) */
    if (state == RENEWING || state == REBINDING)
        net_put_address(message + 12, stack_address);
    memcpy(message + 28, stack_mac, 6);
    net_put32(message + 236, MAGIC);
    uint8_t *option = message + OPTIONS;
    *option++ = 53;
    *option++ = 1;
    *option++ = type;
    if (state == REQUESTING || state == REBOOTING)
    {
        *option++ = 50; /* the address asked for */
        *option++ = 4;
        net_put_address(option, offered);
        option += 4;
    }
    if (state == REQUESTING)
    {
        *option++ = 54; /* the server chosen */
        *option++ = 4;
        net_put_address(option, server);
        option += 4;
    }
    static const uint8_t wanted[] = {55, 6, 1, 3, 6, 51, 58, 59};
    memcpy(option, wanted, sizeof(wanted));
    option += sizeof(wanted);
    *option = 255;
    net_ip_t to = net_ip4(state == RENEWING ? server : NET_BROADCAST);
    (void)udp_send(&to, CLIENT_PORT, SERVER_PORT, MESSAGE_SIZE);
}

static void schedule(uint32_t now, uint32_t delay)
{
    next_at = now + delay;
}

static void select_again(uint32_t now)
{
    state = SELECTING;
    transaction = stack_random();
    retry_ms = FIRST_RETRY_MS;
    send_message(DISCOVER);
    schedule(now, retry_ms);
}

static void give_up_lease(uint32_t now)
{
    stack_configure(0, 0, 0, 0);
    select_again(now);
}

static void receive(const net_ip_t *source, uint16_t source_port, const uint8_t *data, uint32_t length);

void dhcp_start(void)
{
    (void)udp_listen(CLIENT_PORT, receive);
    stack_configure(0, 0, 0, 0);
    select_again(stack_now());
}

void dhcp_stop(void)
{
    state = IDLE;
}

bool dhcp_running(void)
{
    return state != IDLE;
}

/* The cable went out: the lease is kept, nothing is sent until it is back. */
void dhcp_link_lost(void)
{
    if (holding())
        state = WAITING_LINK;
    else if (state != IDLE)
        state = IDLE;
}

void dhcp_link_back(void)
{
    uint32_t now = stack_now();
    if (state != WAITING_LINK)
    {
        dhcp_start();
        return;
    }
    if ((now - bound_at) / 1000u >= lease_s)
    {
        give_up_lease(now);
        return;
    }
    state = REBOOTING;
    offered = stack_address;
    transaction = stack_random();
    tries = 1;
    send_message(REQUEST);
    schedule(now, FIRST_RETRY_MS);
}

void dhcp_renew(void)
{
    if (!dhcp_bound())
    {
        dhcp_start();
        return;
    }
    uint32_t now = stack_now();
    state = RENEWING;
    transaction = stack_random();
    send_message(REQUEST);
    schedule(now, FIRST_RETRY_MS);
}

bool dhcp_bound(void)
{
    return holding();
}

uint32_t dhcp_server(void)
{
    return dhcp_bound() ? server : 0;
}

uint32_t dhcp_lease_left(uint32_t now)
{
    uint32_t used = (now - bound_at) / 1000u;
    return dhcp_bound() && used < lease_s ? lease_s - used : 0;
}

/* The moment of T1, T2 or the end of the lease, from the time it was bound */
static uint32_t at_seconds(uint32_t seconds)
{
    return bound_at + seconds * 1000u;
}

/* Half of the time to the next limit, at least RENEW_RETRY_MIN_MS, not past the limit */
static void retry_until(uint32_t now, uint32_t limit)
{
    uint32_t left = limit - now;
    uint32_t wait = left / 2u > RENEW_RETRY_MIN_MS ? left / 2u : RENEW_RETRY_MIN_MS;
    schedule(now, wait < left ? wait : left);
}

static void bind(uint32_t now, uint32_t address, uint32_t netmask, uint32_t router, uint32_t lease, uint32_t t1,
                 uint32_t t2, const uint32_t dns[NET_DNS_SERVERS])
{
    lease_s = lease && lease < LEASE_LIMIT_S ? lease : LEASE_LIMIT_S;
    t2_s = t2 && t2 < lease_s ? t2 : lease_s / 8u * 7u;
    t1_s = t1 && t1 < t2_s ? t1 : lease_s / 2u;
    if (t1_s >= t2_s)
        t1_s = t2_s / 2u;
    bound_at = now;
    state = BOUND;
    stack_configure(address, netmask ? netmask : net_bits_mask(24), router, dns);
    schedule(now, t1_s * 1000u);
}

static void receive(const net_ip_t *source, uint16_t source_port, const uint8_t *data, uint32_t length)
{
    if (!net_ip_is4(source))
        return;
    if (state == IDLE || state == BOUND || state == WAITING_LINK || source_port != SERVER_PORT ||
        length < OPTIONS || data[0] != 2 || net_get32(data + 4) != transaction ||
        net_get32(data + 236) != MAGIC || !net_equal(data + 28, stack_mac, 6))
        return;
    uint32_t type = 0, server_id = 0, netmask = 0, router = 0, lease = 0, t1 = 0, t2 = 0;
    uint32_t dns[NET_DNS_SERVERS] = {0};
    for (uint32_t at = OPTIONS; at < length && data[at] != 255;)
    {
        uint8_t code = data[at];
        if (code == 0)
        {
            ++at;
            continue;
        }
        if (at + 2 > length || at + 2u + data[at + 1] > length)
            break;
        const uint8_t *value = data + at + 2;
        uint8_t size = data[at + 1];
        if (code == 53 && size >= 1)
            type = value[0];
        else if (code == 54 && size >= 4)
            server_id = net_get_address(value);
        else if (code == 1 && size >= 4)
            netmask = net_get_address(value);
        else if (code == 3 && size >= 4)
            router = net_get_address(value);
        else if (code == 51 && size >= 4)
            lease = net_get32(value);
        else if (code == 58 && size >= 4)
            t1 = net_get32(value);
        else if (code == 59 && size >= 4)
            t2 = net_get32(value);
        else if (code == 6)
            for (unsigned i = 0; i < NET_DNS_SERVERS && size >= 4u * (i + 1); ++i)
                dns[i] = net_get_address(value + 4 * i);
        at += 2u + size;
    }
    uint32_t address = net_get_address(data + 16);
    uint32_t now = stack_now();
    if (state == SELECTING && type == OFFER && address && server_id)
    {
        offered = address;
        server = server_id;
        state = REQUESTING;
        tries = 1;
        send_message(REQUEST);
        schedule(now, FIRST_RETRY_MS);
    }
    else if (state != SELECTING && type == ACK && address)
    {
        /* renewing and rebinding keep the address they asked about */
        if ((state == RENEWING || state == REBINDING || state == REBOOTING) && address != stack_address)
            return;
        if (server_id)
            server = server_id;
        bind(now, address, netmask, router, lease, t1, t2, dns);
    }
    else if (state != SELECTING && type == NAK)
        give_up_lease(now);
}

uint32_t dhcp_run(uint32_t now)
{
    if (state == IDLE || state == WAITING_LINK)
    {
        /* a lease that ends while the cable is out is gone */
        if (state == WAITING_LINK && (int32_t)(now - at_seconds(lease_s)) >= 0)
        {
            stack_configure(0, 0, 0, 0);
            state = IDLE;
        }
        return state == WAITING_LINK ? at_seconds(lease_s) - now : NO_TIMER;
    }
    if ((int32_t)(next_at - now) > 0)
        return next_at - now;
    switch (state)
    {
    case SELECTING:
        retry_ms = retry_ms * 2u > LAST_RETRY_MS ? LAST_RETRY_MS : retry_ms * 2u;
        send_message(DISCOVER);
        schedule(now, retry_ms);
        break;
    case REQUESTING:
        if (++tries > REQUEST_TRIES)
            select_again(now);
        else
        {
            send_message(REQUEST);
            schedule(now, FIRST_RETRY_MS);
        }
        break;
    case REBOOTING:
        if ((int32_t)(now - at_seconds(lease_s)) >= 0)
            give_up_lease(now);
        else if (++tries > REBOOT_TRIES)
        {
            /* nobody answered: the lease is used to its end, renewed as usual */
            state = BOUND;
            uint32_t t1_at = at_seconds(t1_s);
            schedule(now, (int32_t)(t1_at - now) > 0 ? t1_at - now : 0);
        }
        else
        {
            send_message(REQUEST);
            schedule(now, FIRST_RETRY_MS);
        }
        break;
    case BOUND:
    case RENEWING:
    case REBINDING:
        if ((int32_t)(now - at_seconds(lease_s)) >= 0)
        {
            give_up_lease(now);
            break;
        }
        if ((int32_t)(now - at_seconds(t2_s)) >= 0)
        {
            if (state != REBINDING)
                transaction = stack_random();
            state = REBINDING;
            send_message(REQUEST);
            retry_until(now, at_seconds(lease_s));
        }
        else
        {
            if (state != RENEWING)
                transaction = stack_random();
            state = RENEWING;
            send_message(REQUEST);
            retry_until(now, at_seconds(t2_s));
        }
        break;
    }
    return (int32_t)(next_at - now) > 0 ? next_at - now : 0;
}
