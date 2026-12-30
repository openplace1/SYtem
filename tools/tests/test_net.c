/* Host test of the network driver's TCP/IP stack (apps/net), built with the host compiler and
   run by make check. The stack runs as it does in the driver, but its clock, the card and
   the programs are this file: frames it sends are looked at here, and the network's answers
   (a DHCP server, a router, a DNS server, other computers) are made here. The clock is
   simulated, so a DHCP lease of ten minutes takes no time.

   Covered: DHCP with T1/T2 from the server, renewing, rebinding and the end of the lease;
   the cable out and back (INIT-REBOOT); IPv6 link-local and SLAAC addresses with duplicate
   address detection; router advertisements with RDNSS; neighbour discovery; ICMPv6 echo
   both ways; AAAA and A lookups; TCP over IPv6 and IPv4 with "happy eyeballs"; parsing and
   writing of addresses; and packets that are broken on purpose. */

#include "net/settings.h"
#include "net/stack.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;

#define CHECK(condition, text)                                                    \
    do                                                                            \
    {                                                                             \
        ++checks;                                                                 \
        if (!(condition))                                                         \
        {                                                                         \
            ++failures;                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, text);                 \
        }                                                                         \
    } while (0)

/* ---- The fake system ---- */

static uint32_t clock_ms = 1000;
static uint32_t random_state = 12345;
static char printed[8192];
static uint32_t printed_length;
static uint8_t heap[2u << 20 << 2]; /* the TCP buffers */
static uintptr_t heap_end;
static const char *settings_text = "";

typedef struct
{
    bool got;
    uint32_t size;
    uint8_t data[2048];
} reply_t;

#define PROGRAM 7u /* the PID of the program that asks */
static reply_t reply;

static uint32_t fake_milliseconds(void)
{
    return clock_ms;
}

static bool fake_random(void *buffer, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
    {
        random_state = random_state * 1103515245u + 12345u;
        ((uint8_t *)buffer)[i] = (uint8_t)(random_state >> 16);
    }
    return true;
}

static void fake_print(const char *text)
{
    while (*text && printed_length + 1 < sizeof(printed))
        printed[printed_length++] = *text++;
    printed[printed_length] = '\0';
}

static void fake_putc(char c)
{
    char text[2] = {c, 0};
    fake_print(text);
}

static int32_t fake_msg_send(uint32_t pid, const void *data, uint32_t size)
{
    if (pid != PROGRAM || size > sizeof(reply.data))
        return -1;
    reply.got = true;
    reply.size = size;
    memcpy(reply.data, data, size);
    return 0;
}

static bool fake_process_stats(uint32_t pid, process_stats_t *stats)
{
    (void)stats;
    return pid == PROGRAM;
}

static uintptr_t fake_brk(uintptr_t end)
{
    if (!heap_end)
        heap_end = (uintptr_t)heap;
    if (end && end >= (uintptr_t)heap && end <= (uintptr_t)heap + sizeof(heap))
        heap_end = end;
    return heap_end;
}

static fat32_result_t fake_read_file(const char *path, uint8_t *buffer, uint32_t capacity, uint32_t *size)
{
    if (strcmp(path, NET_SETTINGS_PATH))
        return FAT32_NOT_FOUND;
    uint32_t length = (uint32_t)strlen(settings_text);
    if (length > capacity)
        length = capacity;
    memcpy(buffer, settings_text, length);
    *size = length;
    return FAT32_OK;
}

static app_api_t fake_api;
const app_api_t *app_api = &fake_api;

/* ---- The network side ---- */

static const uint8_t own_mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
static const uint8_t router_mac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x02};
static const uint8_t peer_mac[6] = {0x52, 0x55, 0x0a, 0x00, 0x02, 0x09};
static const uint8_t link_local[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0x50, 0x54, 0x00, 0xff, 0xfe, 0x12, 0x34, 0x56};
static const uint8_t global[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0x50, 0x54, 0x00, 0xff, 0xfe, 0x12, 0x34, 0x56};
static const uint8_t router_ll[16] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const uint8_t peer6[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
static const uint8_t far6[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x99};
static const uint8_t dns6[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};
static const uint8_t unspecified[16];
#define SERVER NET_ADDRESS(10, 0, 2, 2)
#define OWN NET_ADDRESS(10, 0, 2, 15)
#define DNS4 NET_ADDRESS(10, 0, 2, 3)

typedef struct
{
    uint32_t at;
    uint32_t length;
    bool taken; /* returned by next_sent already */
    uint8_t data[ETHER_FRAME_LIMIT];
} frame_t;

#define LOG_LIMIT 512u
static frame_t sent[LOG_LIMIT];
static unsigned sent_count, sent_seen;
static frame_t incoming[16];
static unsigned incoming_count;
static bool answer_arp = true;
static bool answer_neighbours = true;

static void deliver(const uint8_t *frame, uint32_t length)
{
    if (incoming_count < 16)
    {
        incoming[incoming_count].length = length;
        memcpy(incoming[incoming_count++].data, frame, length);
    }
}

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) << 16 | get16(p + 2);
}

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v >> 16);
    put16(p + 2, v);
}

static uint32_t sum16(const uint8_t *data, uint32_t length, uint32_t sum)
{
    for (uint32_t i = 0; i + 1 < length; i += 2)
        sum += get16(data + i);
    if (length & 1u)
        sum += (uint32_t)data[length - 1] << 8;
    return sum;
}

static uint16_t fold(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint32_t pseudo6(const uint8_t *source, const uint8_t *destination, uint8_t next, uint32_t length)
{
    uint8_t p[40] = {0};
    memcpy(p, source, 16);
    memcpy(p + 16, destination, 16);
    put32(p + 32, length);
    p[39] = next;
    return sum16(p, 40, 0);
}

static uint32_t pseudo4(uint32_t source, uint32_t destination, uint8_t protocol, uint32_t length)
{
    uint8_t p[12];
    memcpy(p, &source, 4);
    memcpy(p + 4, &destination, 4);
    p[8] = 0;
    p[9] = protocol;
    put16(p + 10, length);
    return sum16(p, 12, 0);
}

/* The stack's frames: the network answers ARP and neighbour solicitations for others */
bool nic_send(const void *frame, uint32_t length)
{
    const uint8_t *f = frame;
    if (sent_count < LOG_LIMIT)
    {
        sent[sent_count].at = clock_ms;
        sent[sent_count].taken = false;
        sent[sent_count].length = length;
        memcpy(sent[sent_count++].data, frame, length);
    }
    if (answer_arp && get16(f + 12) == ETHER_ARP && get16(f + 20) == 1)
    {
        uint8_t a[42];
        memcpy(a, own_mac, 6);
        memcpy(a + 6, router_mac, 6);
        put16(a + 12, ETHER_ARP);
        memcpy(a + 14, f + 14, 6);
        put16(a + 20, 2);
        memcpy(a + 22, router_mac, 6);
        memcpy(a + 28, f + 38, 4);
        memcpy(a + 32, own_mac, 6);
        memcpy(a + 38, f + 28, 4);
        uint32_t asked;
        memcpy(&asked, f + 38, 4);
        if (asked != OWN)
            deliver(a, sizeof(a));
    }
    if (answer_neighbours && get16(f + 12) == ETHER_IP6 && length >= 14 + 40 + 24 && f[20] == IP_ICMP6 &&
        f[54] == 135 && memcmp(f + 22, unspecified, 16))
    {
        /* a neighbour advertisement for the target, from the target */
        const uint8_t *target = f + 54 + 8;
        uint8_t a[14 + 40 + 32];
        memset(a, 0, sizeof(a));
        memcpy(a, own_mac, 6);
        memcpy(a + 6, peer_mac, 6);
        put16(a + 12, ETHER_IP6);
        a[14] = 0x60;
        put16(a + 18, 32);
        a[20] = IP_ICMP6;
        a[21] = 255;
        memcpy(a + 22, target, 16);
        memcpy(a + 38, f + 22, 16);
        uint8_t *m = a + 54;
        m[0] = 136;
        put32(m + 4, 0x60000000u);
        memcpy(m + 8, target, 16);
        m[24] = 2;
        m[25] = 1;
        memcpy(m + 26, peer_mac, 6);
        put16(m + 2, fold(sum16(m, 32, pseudo6(target, f + 22, IP_ICMP6, 32))));
        deliver(a, sizeof(a));
    }
    return true;
}

static void step(void)
{
    for (unsigned round = 0; round < 8 && incoming_count; ++round)
    {
        static frame_t taken[16];
        unsigned count = incoming_count;
        memcpy(taken, incoming, sizeof(frame_t) * count);
        incoming_count = 0;
        for (unsigned i = 0; i < count; ++i)
            stack_frame(taken[i].data, taken[i].length);
        (void)stack_run();
    }
    (void)stack_run();
}

/* Runs the stack for ms milliseconds in steps of 5 */
static void pass(uint32_t ms)
{
    step();
    for (uint32_t t = 0; t < ms; t += 5)
    {
        clock_ms += 5;
        step();
    }
}

/* The first frame sent since forget_sent that matches and was not returned before, or 0 */
typedef bool (*match_t)(const frame_t *frame);

static const frame_t *next_sent(match_t match)
{
    for (unsigned i = sent_seen; i < sent_count; ++i)
        if (!sent[i].taken && match(&sent[i]))
        {
            sent[i].taken = true;
            return &sent[i];
        }
    return 0;
}

/* frames before this one are forgotten too; the log starts again when it is full */

static void forget_sent(void)
{
    if (sent_count > LOG_LIMIT - 64)
        sent_count = 0;
    sent_seen = sent_count;
}

static uint32_t bound_at; /* when the last ACK came in */

/* ---- IPv4 frames ---- */

static bool is_udp4(const frame_t *f, uint16_t port)
{
    return f->length >= 42 && get16(f->data + 12) == ETHER_IP && f->data[23] == IP_UDP &&
           get16(f->data + 14 + 20 + 2) == port;
}

static bool is_dhcp(const frame_t *f)
{
    return is_udp4(f, 67);
}

static bool is_dns4(const frame_t *f)
{
    return is_udp4(f, 53);
}

static bool is_tcp4(const frame_t *f)
{
    return f->length >= 54 && get16(f->data + 12) == ETHER_IP && f->data[23] == IP_TCP;
}

static uint32_t destination4(const frame_t *f)
{
    uint32_t a;
    memcpy(&a, f->data + 30, 4);
    return a;
}

static void inject4(uint32_t source, uint32_t destination, uint8_t protocol, const uint8_t *payload, uint32_t length,
                    int checksum_at)
{
    static uint8_t f[ETHER_FRAME_LIMIT];
    memset(f, 0, 34);
    memcpy(f, own_mac, 6);
    memcpy(f + 6, router_mac, 6);
    put16(f + 12, ETHER_IP);
    uint8_t *ip = f + 14;
    ip[0] = 0x45;
    put16(ip + 2, 20 + length);
    ip[8] = 64;
    ip[9] = protocol;
    memcpy(ip + 12, &source, 4);
    memcpy(ip + 16, &destination, 4);
    put16(ip + 10, fold(sum16(ip, 20, 0)));
    memcpy(ip + 20, payload, length);
    if (checksum_at >= 0)
    {
        put16(ip + 20 + checksum_at, 0);
        put16(ip + 20 + checksum_at, fold(sum16(ip + 20, length, pseudo4(source, destination, protocol, length))));
    }
    deliver(f, 34 + length);
}

/* A DHCP answer from SERVER to the transaction of the request */
static void dhcp_answer(const frame_t *request, uint8_t type, uint32_t address, uint32_t lease, uint32_t t1, uint32_t t2)
{
    static uint8_t m[8 + 548];
    memset(m, 0, sizeof(m));
    put16(m, 67);
    put16(m + 2, 68);
    put16(m + 4, sizeof(m));
    uint8_t *d = m + 8;
    const uint8_t *asked = request->data + 42;
    d[0] = 2;
    d[1] = 1;
    d[2] = 6;
    memcpy(d + 4, asked + 4, 4);
    memcpy(d + 16, &address, 4);
    memcpy(d + 28, own_mac, 6);
    put32(d + 236, 0x63825363u);
    uint8_t *o = d + 240;
    uint32_t server = SERVER, mask = NET_ADDRESS(255, 255, 255, 0), dns = DNS4;
    *o++ = 53, *o++ = 1, *o++ = type;
    *o++ = 54, *o++ = 4, memcpy(o, &server, 4), o += 4;
    *o++ = 1, *o++ = 4, memcpy(o, &mask, 4), o += 4;
    *o++ = 3, *o++ = 4, memcpy(o, &server, 4), o += 4;
    *o++ = 6, *o++ = 4, memcpy(o, &dns, 4), o += 4;
    if (lease)
        *o++ = 51, *o++ = 4, put32(o, lease), o += 4;
    if (t1)
        *o++ = 58, *o++ = 4, put32(o, t1), o += 4;
    if (t2)
        *o++ = 59, *o++ = 4, put32(o, t2), o += 4;
    *o = 255;
    inject4(SERVER, NET_BROADCAST, IP_UDP, m, sizeof(m), -1);
}

static uint8_t dhcp_type(const frame_t *f)
{
    const uint8_t *o = f->data + 42 + 240;
    for (uint32_t at = 0; at + 2 < f->length - 42 - 240 && o[at] != 255;)
    {
        if (o[at] == 0)
        {
            ++at;
            continue;
        }
        if (o[at] == 53)
            return o[at + 2];
        at += 2u + o[at + 1];
    }
    return 0;
}

static bool dhcp_option(const frame_t *f, uint8_t code)
{
    const uint8_t *o = f->data + 42 + 240;
    for (uint32_t at = 0; at + 2 < f->length - 42 - 240 && o[at] != 255;)
    {
        if (o[at] == 0)
        {
            ++at;
            continue;
        }
        if (o[at] == code)
            return true;
        at += 2u + o[at + 1];
    }
    return false;
}

static uint32_t ciaddr(const frame_t *f)
{
    uint32_t a;
    memcpy(&a, f->data + 42 + 12, 4);
    return a;
}

/* ---- IPv6 frames ---- */

static bool is_ip6(const frame_t *f)
{
    return f->length >= 54 && get16(f->data + 12) == ETHER_IP6;
}

static bool checksum6_ok(const frame_t *f)
{
    uint32_t length = get16(f->data + 18);
    const uint8_t *p = f->data + 54;
    uint8_t next = f->data[20];
    if (next == 0) /* hop-by-hop options (MLD) */
    {
        next = p[0];
        uint32_t size = (p[1] + 1u) * 8u;
        p += size;
        length -= size;
    }
    return fold(sum16(p, length, pseudo6(f->data + 22, f->data + 38, next, length))) == 0;
}

static const uint8_t *icmp6(const frame_t *f, uint8_t type)
{
    if (!is_ip6(f) || f->data[20] != IP_ICMP6 || f->data[54] != type)
        return 0;
    return f->data + 54;
}

static bool is_ns(const frame_t *f)
{
    return icmp6(f, 135) != 0;
}

static bool is_na(const frame_t *f)
{
    return icmp6(f, 136) != 0;
}

static bool is_rs(const frame_t *f)
{
    return icmp6(f, 133) != 0;
}

static bool is_echo6(const frame_t *f)
{
    return icmp6(f, 128) != 0;
}

static bool is_echo_reply6(const frame_t *f)
{
    return icmp6(f, 129) != 0;
}

static bool is_mld(const frame_t *f)
{
    return is_ip6(f) && f->data[20] == 0 && f->data[54] == IP_ICMP6 && f->data[62] == 143;
}

static bool is_tcp6(const frame_t *f)
{
    return is_ip6(f) && f->data[20] == IP_TCP;
}

static bool is_dns6(const frame_t *f)
{
    return is_ip6(f) && f->data[20] == IP_UDP && get16(f->data + 54 + 2) == 53;
}

static bool is_tcp(const frame_t *f)
{
    return is_tcp4(f) || is_tcp6(f);
}

static void inject6(const uint8_t *source, const uint8_t *destination, uint8_t next, uint8_t hops,
                    const uint8_t *payload, uint32_t length, int checksum_at)
{
    static uint8_t f[ETHER_FRAME_LIMIT];
    memset(f, 0, 54);
    memcpy(f, own_mac, 6);
    memcpy(f + 6, router_mac, 6);
    put16(f + 12, ETHER_IP6);
    f[14] = 0x60;
    put16(f + 18, length);
    f[20] = next;
    f[21] = hops;
    memcpy(f + 22, source, 16);
    memcpy(f + 38, destination, 16);
    memcpy(f + 54, payload, length);
    if (checksum_at >= 0)
    {
        put16(f + 54 + checksum_at, 0);
        put16(f + 54 + checksum_at, fold(sum16(f + 54, length, pseudo6(source, destination, next, length))));
    }
    deliver(f, 54 + length);
}

static void router_advert(uint32_t valid, uint32_t preferred, uint16_t lifetime, uint8_t hops, bool rdnss)
{
    uint8_t m[16 + 8 + 32 + 24];
    uint32_t length = 16 + 8 + 32;
    memset(m, 0, sizeof(m));
    m[0] = 134;
    m[4] = 64;
    put16(m + 6, lifetime);
    m[16] = 1; /* source link-layer address */
    m[17] = 1;
    memcpy(m + 18, router_mac, 6);
    uint8_t *p = m + 24; /* prefix fec0::/64, on-link and autonomous */
    p[0] = 3;
    p[1] = 4;
    p[2] = 64;
    p[3] = 0xC0;
    put32(p + 4, valid);
    put32(p + 8, preferred);
    memcpy(p + 16, peer6, 8);
    if (rdnss)
    {
        uint8_t *r = m + 56;
        r[0] = 25;
        r[1] = 3;
        put32(r + 4, 600);
        memcpy(r + 8, dns6, 16);
        length += 24;
    }
    static const uint8_t all_nodes[16] = {0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    inject6(router_ll, all_nodes, IP_ICMP6, hops, m, length, 2);
}

static void request(const void *message, uint32_t size)
{
    reply.got = false;
    stack_request(PROGRAM, message, size);
}

static net_status6_t status6(void)
{
    net_header_t asked = {.type = NET_STATUS6};
    request(&asked, sizeof(asked));
    net_status6_t status;
    memset(&status, 0, sizeof(status));
    if (reply.got && reply.size == sizeof(status))
        memcpy(&status, reply.data, sizeof(status));
    return status;
}

static const net_address6_t *find6(const net_status6_t *status, const uint8_t *address)
{
    for (uint32_t i = 0; i < status->count; ++i)
        if (!memcmp(status->addresses[i].address.bytes, address, 16))
            return &status->addresses[i];
    return 0;
}

/* ---- Tests ---- */

static void test_addresses(void)
{
    static const struct
    {
        const char *text, *written;
    } good[] = {
        {"::", "::"},
        {"::1", "::1"},
        {"fec0::2", "fec0::2"},
        {"FE80:0000:0000:0000:5054:00FF:FE12:3456", "fe80::5054:ff:fe12:3456"},
        {"2001:db8:0:0:1:0:0:1", "2001:db8::1:0:0:1"},
        {"2001:db8::", "2001:db8::"},
        {"1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8"},
        {"1:0:3:4:5:6:7:8", "1:0:3:4:5:6:7:8"},
        {"::ffff:10.0.2.15", "10.0.2.15"},
        {"64:ff9b::192.0.2.33", "64:ff9b::c000:221"},
        {"[fec0::3]", "fec0::3"},
        {"10.0.2.2", "10.0.2.2"},
    };
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); ++i)
    {
        net_ip_t ip;
        const char *text = good[i].text;
        char written[NET_IP_TEXT];
        bool parsed = net_parse_ip(&text, &ip) && !*text;
        CHECK(parsed, good[i].text);
        if (!parsed)
            continue;
        net_format_ip(&ip, written);
        if (strcmp(written, good[i].written))
            printf("  %s written as %s\n", good[i].text, written);
        CHECK(!strcmp(written, good[i].written), "written the short way (RFC 5952)");
    }
    static const char *const bad[] = {":::",      "1::2::3",   "12345::",  "1:2:3:4:5:6:7:8:9",
                                      "[::1",     "1:2:3:4:5:6:7", "fe80::1%eth0", ":1::",
                                      "1:2:3:4:5:6:7:8::", "::ffff:10.0.2", "g::1", "[10.0.2.2]"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        net_ip_t ip;
        const char *text = bad[i];
        bool parsed = net_parse_ip(&text, &ip) && !*text;
        if (parsed)
            printf("  accepted %s\n", bad[i]);
        CHECK(!parsed, "a broken address is refused");
    }
    /* an IPv4 address with a port stays IPv4: the port is what follows */
    net_ip_t ip;
    const char *text = "10.0.2.3:5353";
    uint32_t v4 = 0;
    CHECK(net_parse_ip(&text, &ip) && net_ip_v4(&ip, &v4) && v4 == DNS4 && !strcmp(text, ":5353"),
          "a.b.c.d:port parses as IPv4 and stops at the port");
    CHECK(net_valid_dns("10.0.2.3,[fec0::3]:5353"), "DNS settings take [IPv6]:port");
    CHECK(net_valid_dns("fec0::3"), "DNS settings take IPv6 without a port");
    CHECK(!net_valid_dns("fec0::3:5353x"), "a stray character is refused");
    CHECK(!net_valid_dns("::"), "the unspecified address is no server");
    /* happy eyeballs order: IPv6 and IPv4 in turn, IPv6 first */
    net_ip_t in[4], out[4];
    in[0] = net_ip_from4(1);
    in[1] = net_ip_from4(2);
    memcpy(in[2].bytes, peer6, 16);
    memcpy(in[3].bytes, far6, 16);
    uint32_t count = net_order_addresses(in, 4, out, 4);
    CHECK(count == 4 && !memcmp(out[0].bytes, peer6, 16) && net_ip_v4(&out[1], &v4) && v4 == 1 &&
              !memcmp(out[2].bytes, far6, 16) && net_ip_v4(&out[3], &v4) && v4 == 2,
          "addresses are ordered IPv6, IPv4, IPv6, IPv4");
}

static const frame_t *bind_lease(uint32_t lease, uint32_t t1, uint32_t t2)
{
    const frame_t *discover = next_sent(is_dhcp);
    CHECK(discover && dhcp_type(discover) == 1, "DHCP asks with DISCOVER");
    if (!discover)
        return 0;
    dhcp_answer(discover, 2, OWN, lease, t1, t2);
    pass(10);
    const frame_t *asked = next_sent(is_dhcp);
    CHECK(asked && dhcp_type(asked) == 3 && dhcp_option(asked, 50) && dhcp_option(asked, 54),
          "the offer is taken with a REQUEST naming the address and the server");
    if (!asked)
        return 0;
    dhcp_answer(asked, 5, OWN, lease, t1, t2);
    bound_at = clock_ms;
    pass(10);
    CHECK(stack_address == OWN, "the ACK gives the address");
    return asked;
}

static void test_dhcp(void)
{
    uint32_t start = clock_ms;
    if (!bind_lease(600, 100, 400))
        return;
    uint32_t bound = bound_at;
    (void)start;
    forget_sent();
    pass(100000 - (clock_ms - bound) - 50);
    CHECK(!next_sent(is_dhcp), "nothing is sent before T1");
    pass(100);
    const frame_t *renew = next_sent(is_dhcp);
    CHECK(renew && destination4(renew) == SERVER && ciaddr(renew) == OWN && !dhcp_option(renew, 54),
          "at T1 (option 58) the lease is renewed from the server itself");
    if (renew)
        CHECK(renew->at - bound >= 100000 && renew->at - bound < 100100, "T1 is the server's, not half the lease");
    /* no answer: again after half of the time to T2 (150 s), not sooner */
    pass(149000);
    CHECK(!next_sent(is_dhcp), "renewing waits half the time left to T2");
    pass(1500);
    renew = next_sent(is_dhcp);
    CHECK(renew && destination4(renew) == SERVER, "renewing asks the server again");
    /* T2 (option 59): any server, by broadcast */
    pass(400000 - (clock_ms - bound) + 100);
    const frame_t *rebind = 0, *f;
    while ((f = next_sent(is_dhcp)))
        rebind = f;
    CHECK(rebind && destination4(rebind) == NET_BROADCAST && ciaddr(rebind) == OWN && rebind->at - bound >= 400000,
          "at T2 the lease is asked of any server by broadcast (REBINDING)");
    CHECK(stack_address == OWN, "the address is kept until the lease ends");
    /* the end of the lease: the address goes, DISCOVER starts over */
    pass(600000 - (clock_ms - bound) - 200);
    CHECK(stack_address == OWN, "the address lasts the whole lease");
    unsigned rebinds = 0;
    while ((f = next_sent(is_dhcp)))
        rebinds += dhcp_type(f) == 3 && destination4(f) == NET_BROADCAST;
    CHECK(rebinds >= 3 && rebinds <= 8, "rebinding tries again a few times, not every second");
    pass(400);
    CHECK(stack_address == 0, "the address is given up when the lease ends");
    f = next_sent(is_dhcp);
    CHECK(f && dhcp_type(f) == 1, "and DHCP starts over with DISCOVER");
    if (f)
        ((frame_t *)f)->taken = false; /* bind_lease answers it */
    /* a renewal answered by ACK keeps the address and starts the lease again */
    if (!bind_lease(600, 0, 0))
        return;
    bound = bound_at;
    pass(300000 + 100);
    renew = next_sent(is_dhcp);
    CHECK(renew && renew->at - bound >= 300000 && renew->at - bound < 300200,
          "without options 58 and 59 T1 is half the lease");
    if (renew)
        dhcp_answer(renew, 5, OWN, 600, 0, 0);
    pass(10);
    pass(299000);
    CHECK(!next_sent(is_dhcp) && stack_address == OWN, "the renewed lease starts again");
}

static void test_link_loss(void)
{
    forget_sent();
    /* the cable goes out: the lease stays, nothing is sent */
    stack_link(false);
    pass(20000);
    CHECK(!next_sent(is_dhcp), "nothing is asked while the cable is out");
    CHECK(stack_address == OWN, "the address stays while the cable is out");
    CHECK(strstr(printed, "NET: link down.") != 0, "the link going down is printed");
    stack_link(true);
    pass(10);
    const frame_t *reboot = next_sent(is_dhcp);
    CHECK(reboot && dhcp_type(reboot) == 3 && destination4(reboot) == NET_BROADCAST && ciaddr(reboot) == 0 &&
              dhcp_option(reboot, 50) && !dhcp_option(reboot, 54),
          "the cable back: INIT-REBOOT asks whether the address is still right");
    CHECK(strstr(printed, "NET: link up.") != 0, "the link coming back is printed");
    if (!reboot)
        return;
    /* another network: the server says no */
    dhcp_answer(reboot, 6, 0, 0, 0, 0);
    pass(10);
    CHECK(stack_address == 0, "a NAK takes the address away");
    if (!bind_lease(600, 0, 0))
        return;
    /* nobody answers INIT-REBOOT: the lease is used to its end */
    stack_link(false);
    pass(1000);
    stack_link(true);
    pass(10000);
    unsigned asked = 0;
    const frame_t *f;
    while ((f = next_sent(is_dhcp)))
        asked += dhcp_type(f) == 3;
    CHECK(asked == 3 && stack_address == OWN, "an unanswered INIT-REBOOT keeps the lease after three tries");
    /* the lease ends while the cable is out: it is gone */
    stack_link(false);
    pass(600000);
    CHECK(stack_address == 0, "a lease that ends while the cable is out is gone");
    stack_link(true);
    pass(10);
    f = next_sent(is_dhcp);
    CHECK(f && dhcp_type(f) == 1, "with the cable back DHCP starts with DISCOVER");
    if (f)
        ((frame_t *)f)->taken = false;
    bind_lease(86400, 0, 0);
}

static void test_ipv6(void)
{
    /* the link-local address is checked (DAD) when the link comes up */
    forget_sent();
    stack_link(false);
    pass(10);
    answer_neighbours = false;
    stack_link(true);
    pass(10);
    const frame_t *reboot = next_sent(is_dhcp);
    CHECK(reboot && dhcp_type(reboot) == 3, "the lease is checked again (INIT-REBOOT)");
    if (reboot)
        dhcp_answer(reboot, 5, OWN, 86400, 0, 0);
    pass(10);
    CHECK(stack_address == OWN, "and kept after the ACK");
    const frame_t *mld = next_sent(is_mld);
    CHECK(mld && checksum6_ok(mld), "MLDv2 joins the solicited-node group");
    const frame_t *dad = 0, *f;
    while ((f = next_sent(is_ns)))
        if (!memcmp(f->data + 22, unspecified, 16) && !memcmp(f->data + 54 + 8, link_local, 16))
            dad = f;
    CHECK(dad != 0, "duplicate address detection asks from :: for the link-local address");
    if (dad)
    {
        static const uint8_t group[16] = {0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff, 0x12, 0x34, 0x56};
        CHECK(!memcmp(dad->data + 38, group, 16) && dad->data[0] == 0x33 && dad->data[2] == 0xff &&
                  dad->data[21] == 255 && checksum6_ok(dad),
              "to its solicited-node group, hop limit 255, with a right checksum");
    }
    net_status6_t s = status6();
    const net_address6_t *a = find6(&s, link_local);
    CHECK(s.enabled && a && a->state == NET_ADDRESS6_TENTATIVE, "the address is tentative while it is checked");
    pass(1100);
    s = status6();
    a = find6(&s, link_local);
    CHECK(a && a->state == NET_ADDRESS6_PREFERRED && !a->automatic, "after a second it is used");
    f = next_sent(is_rs);
    CHECK(f && !memcmp(f->data + 22, link_local, 16) && checksum6_ok(f), "then routers are asked (RS)");

    /* a router advertisement with a hop limit below 255 came from elsewhere */
    router_advert(3600, 1800, 1800, 64, true);
    pass(10);
    s = status6();
    CHECK(s.count == 1, "an advertisement that crossed a router is ignored");

    router_advert(3600, 1800, 1800, 255, true);
    pass(10);
    s = status6();
    a = find6(&s, global);
    CHECK(a && a->state == NET_ADDRESS6_TENTATIVE && a->automatic, "SLAAC makes fec0::EUI-64 from the prefix");
    CHECK(!memcmp(s.router.bytes, router_ll, 16) && s.router_seconds > 1790, "the router is kept with its lifetime");
    CHECK(!memcmp(s.dns[0].bytes, dns6, 16), "RDNSS gives the DNS server");
    pass(1100);
    s = status6();
    a = find6(&s, global);
    CHECK(a && a->state == NET_ADDRESS6_PREFERRED && a->valid_seconds > 3590 && a->valid_seconds <= 3600,
          "the global address is used with its valid lifetime");
    /* a forged short lifetime does not take the address away (RFC 4862 5.5.3 e) */
    router_advert(5, 5, 1800, 255, false);
    pass(6000);
    s = status6();
    a = find6(&s, global);
    CHECK(a && a->valid_seconds > 3000, "a short valid lifetime from an advertisement is not taken");
    CHECK(a && a->state == NET_ADDRESS6_DEPRECATED, "the preferred lifetime is: the address is deprecated");
    router_advert(3600, 1800, 1800, 255, true);
    pass(10);
    s = status6();
    a = find6(&s, global);
    CHECK(a && a->state == NET_ADDRESS6_PREFERRED, "a new advertisement makes it preferred again");

    /* neighbour solicitation for the address: answered with the MAC */
    forget_sent();
    uint8_t ns[32] = {135};
    memcpy(ns + 8, global, 16);
    ns[24] = 1;
    ns[25] = 1;
    memcpy(ns + 26, peer_mac, 6);
    static const uint8_t global_group[16] = {0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0xff, 0x12, 0x34, 0x56};
    inject6(peer6, global_group, IP_ICMP6, 255, ns, 32, 2);
    pass(10);
    f = next_sent(is_na);
    CHECK(f && !memcmp(f->data + 54 + 8, global, 16) && !memcmp(f->data + 54 + 26, own_mac, 6) &&
              (f->data[54 + 4] & 0x40) && !memcmp(f->data, peer_mac, 6) && checksum6_ok(f),
          "a neighbour solicitation is answered, solicited, to the asker's MAC");
    /* a bad checksum is not */
    ns[2] ^= 0xff;
    inject6(peer6, global_group, IP_ICMP6, 255, ns, 32, -1);
    pass(10);
    CHECK(!next_sent(is_na), "a solicitation with a bad checksum is ignored");

    /* echo request: an echo reply from the address asked */
    uint8_t echo[16] = {128, 0, 0, 0, 0x12, 0x34, 0, 1, 'h', 'e', 'l', 'l', 'o', '6', '!', '!'};
    inject6(peer6, global, IP_ICMP6, 64, echo, 16, 2);
    pass(10);
    f = next_sent(is_echo_reply6);
    CHECK(f && !memcmp(f->data + 22, global, 16) && !memcmp(f->data + 38, peer6, 16) &&
              !memcmp(f->data + 54 + 8, "hello6!!", 8) && checksum6_ok(f),
          "an echo request is answered");
    /* echo to all nodes is not */
    static const uint8_t all_nodes[16] = {0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    inject6(peer6, all_nodes, IP_ICMP6, 64, echo, 16, 2);
    pass(10);
    CHECK(!next_sent(is_echo_reply6), "an echo to all nodes is not answered");

    /* ping6 to an on-link neighbour */
    answer_neighbours = true;
    net_ping6_t ping = {.header = {.type = NET_PING6, .id = 5}, .size = 56, .timeout_ms = 2000, .sequence = 1};
    memcpy(ping.address.bytes, peer6, 16);
    request(&ping, sizeof(ping));
    CHECK(!reply.got, "ping6 waits for the answer");
    pass(10);
    f = next_sent(is_echo6);
    CHECK(f && !memcmp(f->data + 38, peer6, 16) && !memcmp(f->data, peer_mac, 6) && checksum6_ok(f),
          "after neighbour discovery the echo goes to the neighbour's MAC");
    if (f)
    {
        uint8_t answer[64];
        uint32_t length = get16(f->data + 18);
        memcpy(answer, f->data + 54, length);
        answer[0] = 129;
        clock_ms += 3;
        inject6(peer6, global, IP_ICMP6, 61, answer, length, 2);
        pass(5);
        net_ping6_t got;
        memcpy(&got, reply.data, sizeof(got));
        CHECK(reply.got && got.header.result == 0 && got.header.id == 5 && got.ttl == 61 &&
                  !memcmp(got.from.bytes, peer6, 16),
              "the echo reply answers ping6 with the hop limit");
    }
    /* nobody answers neighbour discovery: unreachable after three tries */
    answer_neighbours = false;
    static const uint8_t absent[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x44};
    memcpy(ping.address.bytes, absent, 16);
    ping.timeout_ms = 5000;
    request(&ping, sizeof(ping));
    pass(3500);
    unsigned asked = 0;
    while ((f = next_sent(is_ns)))
        asked += !memcmp(f->data + 54 + 8, absent, 16);
    net_ping6_t got;
    memcpy(&got, reply.data, sizeof(got));
    CHECK(reply.got && got.header.result == NET_UNREACHABLE && asked == 3,
          "an address nobody answers for is unreachable after three solicitations");
    /* a far address goes through the router */
    answer_neighbours = true;
    memcpy(ping.address.bytes, far6, 16);
    request(&ping, sizeof(ping));
    pass(20);
    f = next_sent(is_echo6);
    CHECK(f && !memcmp(f->data + 38, far6, 16) && !memcmp(f->data, router_mac, 6),
          "an address off the link goes to the router's MAC");
    pass(2100);
    /* invalid requests */
    memcpy(ping.address.bytes, unspecified, 16);
    request(&ping, sizeof(ping));
    memcpy(&got, reply.data, sizeof(got));
    CHECK(reply.got && got.header.result == NET_INVALID, "ping6 to :: is refused");
    ping.address = net_ip_from4(SERVER);
    request(&ping, sizeof(ping));
    memcpy(&got, reply.data, sizeof(got));
    CHECK(reply.got && got.header.result == NET_INVALID, "ping6 takes no IPv4 address");
    request(&ping, sizeof(ping) - 4);
    CHECK(reply.got && ((net_header_t *)reply.data)->result == NET_INVALID, "a short ping6 request is refused");

    /* duplicate address detection that finds the address taken */
    uint8_t na[32] = {136};
    put32(na + 4, 0x20000000u);
    static const uint8_t other_prefix[8] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 1};
    uint8_t taken[16];
    memcpy(taken, other_prefix, 8);
    memcpy(taken + 8, global + 8, 8);
    memcpy(na + 8, taken, 16);
    na[24] = 2;
    na[25] = 1;
    memcpy(na + 26, peer_mac, 6);
    uint8_t ra[56] = {134};
    ra[4] = 64;
    put16(ra + 6, 1800);
    uint8_t *p = ra + 16;
    p[0] = 3;
    p[1] = 4;
    p[2] = 64;
    p[3] = 0xC0;
    put32(p + 4, 3600);
    put32(p + 8, 1800);
    memcpy(p + 16, other_prefix, 8);
    inject6(router_ll, all_nodes, IP_ICMP6, 255, ra, 48, 2);
    pass(100);
    inject6(taken, all_nodes, IP_ICMP6, 255, na, 32, 2);
    pass(1500);
    s = status6();
    a = find6(&s, taken);
    CHECK(a && a->state == NET_ADDRESS6_DUPLICATE, "an advertisement for a tentative address marks it duplicate");
    CHECK(strstr(printed, "in use by another computer") != 0, "the duplicate is printed");
}

static void test_broken(void)
{
    /* nothing here may crash or be answered */
    forget_sent();
    uint8_t junk[64];
    memset(junk, 0xA5, sizeof(junk));
    static const uint8_t all_nodes[16] = {0xff, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    /* a router advertisement with an option of length 0 */
    uint8_t ra[24] = {134};
    put16(ra + 6, 1800);
    ra[16] = 3;
    ra[17] = 0;
    inject6(router_ll, all_nodes, IP_ICMP6, 255, ra, 24, 2);
    /* a payload length beyond the frame */
    static uint8_t f[ETHER_FRAME_LIMIT];
    memset(f, 0, 54);
    memcpy(f, own_mac, 6);
    put16(f + 12, ETHER_IP6);
    f[14] = 0x60;
    put16(f + 18, 1400);
    f[20] = IP_ICMP6;
    memcpy(f + 22, peer6, 16);
    memcpy(f + 38, global, 16);
    deliver(f, 60);
    /* a frame shorter than the header */
    deliver(f, 30);
    /* extension headers that point past the end */
    uint8_t hop[8] = {0, 200};
    inject6(peer6, global, 0, 64, hop, 8, -1);
    /* a neighbour solicitation for a multicast target */
    uint8_t ns[24] = {135};
    memcpy(ns + 8, all_nodes, 16);
    inject6(peer6, all_nodes, IP_ICMP6, 255, ns, 24, 2);
    /* ICMPv6 errors too short to hold the packet they are about */
    uint8_t error[12] = {1, 4};
    inject6(peer6, global, IP_ICMP6, 64, error, 12, 2);
    /* a packet from ::1 over the cable */
    static const uint8_t loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint8_t echo[8] = {128};
    inject6(loopback, global, IP_ICMP6, 64, echo, 8, 2);
    /* junk with random bytes as every protocol */
    for (unsigned next = 0; next < 64; ++next)
        inject6(peer6, global, (uint8_t)next, 64, junk, sizeof(junk), -1);
    pass(10);
    const frame_t *sent_frame = next_sent(is_echo_reply6);
    CHECK(!sent_frame, "broken packets get no answer");
    CHECK(true, "broken packets do not crash the stack");
}

static int32_t result_of(void)
{
    return reply.got ? ((net_header_t *)reply.data)->result : 1;
}

static void dns_answer(const frame_t *query, bool six, uint16_t type, const uint8_t *data, uint32_t length)
{
    const uint8_t *udp = query->data + 14 + (six ? 40 : 20);
    uint32_t size = get16(udp + 4) - 8;
    static uint8_t m[512];
    memset(m, 0, sizeof(m));
    put16(m, 53);
    memcpy(m + 2, udp, 2);
    uint8_t *d = m + 8;
    memcpy(d, udp + 8, size);
    put16(d + 2, 0x8180);
    put16(d + 6, length ? 1 : 0);
    uint32_t at = size;
    if (length)
    {
        put16(d + at, 0xC00C);
        put16(d + at + 2, type);
        put16(d + at + 4, 1);
        put32(d + at + 6, 300);
        put16(d + at + 10, length);
        memcpy(d + at + 12, data, length);
        at += 12 + length;
    }
    put16(m + 4, 8 + at);
    if (six)
        inject6(query->data + 38, query->data + 22, IP_UDP, 64, m, 8 + at, 6);
    else
        inject4(DNS4, OWN, IP_UDP, m, 8 + at, 6);
}

static uint16_t query_type(const frame_t *query, bool six)
{
    const uint8_t *d = query->data + 14 + (six ? 40 : 20) + 8;
    uint32_t at = 12;
    while (d[at])
        at += 1u + d[at];
    return (uint16_t)get16(d + at + 1);
}

static void test_dns(void)
{
    forget_sent();
    net_resolve6_t ask;
    memset(&ask, 0, sizeof(ask));
    ask.header = (net_header_t){.type = NET_RESOLVE6, .id = 9};
    strcpy(ask.name, "both.example");
    request(&ask, sizeof(ask));
    pass(10);
    const frame_t *q1 = next_sent(is_dns4), *q2 = next_sent(is_dns4);
    CHECK(q1 && q2, "NET_RESOLVE6 asks the DHCP server's DNS for AAAA and A at once");
    if (!q1 || !q2)
        return;
    const frame_t *aaaa = query_type(q1, false) == 28 ? q1 : q2;
    const frame_t *a = aaaa == q1 ? q2 : q1;
    CHECK(query_type(aaaa, false) == 28 && query_type(a, false) == 1, "one AAAA query and one A query");
    uint32_t four = SERVER;
    dns_answer(a, false, 1, (const uint8_t *)&four, 4);
    pass(10);
    CHECK(!reply.got, "the answer waits for both");
    dns_answer(aaaa, false, 28, peer6, 16);
    pass(10);
    net_resolve6_t got;
    memcpy(&got, reply.data, sizeof(got));
    uint32_t v4 = 0;
    CHECK(reply.got && got.header.result == 0 && got.count == 2 && !memcmp(got.addresses[0].bytes, peer6, 16) &&
              net_ip_v4(&got.addresses[1], &v4) && v4 == SERVER,
          "the reply has the IPv6 address first, then the IPv4 one");
    /* from the cache now, for the IPv4 request too */
    net_resolve_t old;
    memset(&old, 0, sizeof(old));
    old.header = (net_header_t){.type = NET_RESOLVE, .id = 10};
    strcpy(old.name, "both.example");
    request(&old, sizeof(old));
    memcpy(&old, reply.data, sizeof(old));
    CHECK(reply.got && old.header.result == 0 && old.count == 1 && old.address == SERVER,
          "NET_RESOLVE still answers IPv4 only, from the cache");
    /* a name with AAAA only: not found for IPv4 */
    forget_sent();
    strcpy(ask.name, "six.example");
    request(&ask, sizeof(ask));
    pass(10);
    q1 = next_sent(is_dns4);
    q2 = next_sent(is_dns4);
    if (q1 && q2)
    {
        aaaa = query_type(q1, false) == 28 ? q1 : q2;
        a = aaaa == q1 ? q2 : q1;
        dns_answer(a, false, 1, 0, 0);
        dns_answer(aaaa, false, 28, far6, 16);
        pass(10);
        memcpy(&got, reply.data, sizeof(got));
        CHECK(reply.got && got.header.result == 0 && got.count == 1 && !memcmp(got.addresses[0].bytes, far6, 16),
              "a name with only AAAA resolves for NET_RESOLVE6");
        strcpy(old.name, "six.example");
        request(&old, sizeof(old));
        CHECK(result_of() == NET_NOT_FOUND, "and is not found for the IPv4 request");
    }
    /* an AAAA query nobody answers does not stop the A answer */
    forget_sent();
    strcpy(ask.name, "slow.example");
    request(&ask, sizeof(ask));
    pass(10);
    q1 = next_sent(is_dns4);
    q2 = next_sent(is_dns4);
    if (q1 && q2)
    {
        a = query_type(q1, false) == 1 ? q1 : q2;
        dns_answer(a, false, 1, (const uint8_t *)&four, 4);
        pass(9000);
        memcpy(&got, reply.data, sizeof(got));
        CHECK(reply.got && got.header.result == 0 && got.count == 1, "the A answer is used when AAAA never comes");
    }
    /* DNS over IPv6: a server from NETWORK.CFG in brackets with a port */
    settings_text = "DNS=[fec0::3]:5353\nIPV6=ON\n";
    net_header_t reload = {.type = NET_RELOAD};
    request(&reload, sizeof(reload));
    pass(10);
    net_status6_t s = status6();
    CHECK(!memcmp(s.dns[0].bytes, dns6, 16) && s.dns_port[0] == 5353, "NET_STATUS6 shows the IPv6 DNS server");
    forget_sent();
    strcpy(ask.name, "over6.example");
    request(&ask, sizeof(ask));
    pass(10);
    const frame_t *f = 0, *g;
    unsigned count = 0;
    while ((g = next_sent(is_ip6)))
        if (g->data[20] == IP_UDP && get16(g->data + 54 + 2) == 5353)
        {
            f = g;
            ++count;
        }
    CHECK(count == 2 && f && !memcmp(f->data + 38, dns6, 16) && !memcmp(f->data + 22, global, 16) && checksum6_ok(f),
          "the queries go over IPv6 to [fec0::3]:5353 with right UDP checksums");
    reply.got = false;
    pass(7000);
    CHECK(!reply.got, "a silent server is asked again for a while");
    pass(2000);
    CHECK(result_of() == NET_TIMEOUT, "then NET_TIMEOUT");
    settings_text = "";
    request(&reload, sizeof(reload));
    pass(10);
    (void)is_dns6;
}

static const uint8_t *tcp_of(const frame_t *f)
{
    return f->data + 14 + (is_tcp6(f) ? 40 : 20);
}

/* Answers a SYN with SYN-ACK (or RST) as the computer it was sent to */
static void answer_syn(const frame_t *syn, uint8_t flags)
{
    const uint8_t *t = tcp_of(syn);
    uint8_t m[24] = {0};
    memcpy(m, t + 2, 2);
    memcpy(m + 2, t, 2);
    put32(m + 4, 777000);
    put32(m + 8, get32(t + 4) + 1);
    m[12] = 6 << 4;
    m[13] = flags;
    put16(m + 14, 65535);
    m[20] = 2;
    m[21] = 4;
    put16(m + 22, 1400);
    uint32_t length = flags & 2u ? 24 : 20;
    if (!(flags & 2u))
        m[12] = 5 << 4;
    if (is_tcp6(syn))
        inject6(syn->data + 38, syn->data + 22, IP_TCP, 64, m, length, 16);
    else
    {
        uint32_t from, to;
        memcpy(&from, syn->data + 30, 4);
        memcpy(&to, syn->data + 26, 4);
        inject4(from, to, IP_TCP, m, length, 16);
    }
}

static bool is_syn(const frame_t *f)
{
    return is_tcp(f) && (tcp_of(f)[13] & 0x12u) == 0x02u;
}

static net_tcp_open6_t open6(const net_ip_t *addresses, uint32_t count, uint32_t id)
{
    net_tcp_open6_t open;
    memset(&open, 0, sizeof(open));
    open.header = (net_header_t){.type = NET_TCP_OPEN6, .id = id};
    open.count = count;
    memcpy(open.addresses, addresses, count * sizeof(net_ip_t));
    open.port = 80;
    open.timeout_ms = 10000;
    return open;
}

static void close_socket(uint32_t socket)
{
    net_tcp_t close = {.header = {.type = NET_TCP_CLOSE}, .socket = socket};
    request(&close, sizeof(close));
    pass(3000);
}

static void test_tcp(void)
{
    net_ip_t both[2];
    memcpy(both[0].bytes, peer6, 16);
    both[1] = net_ip_from4(SERVER);

    /* IPv6 answers: it is used, IPv4 is never tried */
    forget_sent();
    net_tcp_open6_t open = open6(both, 2, 1);
    request(&open, sizeof(open));
    pass(5);
    const frame_t *syn = next_sent(is_syn);
    CHECK(syn && is_tcp6(syn) && checksum6_ok(syn), "the first SYN goes to the IPv6 address");
    if (syn)
    {
        const uint8_t *t = tcp_of(syn);
        CHECK(t[20] == 2 && get16(t + 22) == 1440, "over IPv6 the MSS is 1440");
        answer_syn(syn, 0x12);
    }
    pass(400);
    net_tcp_open6_t got;
    memcpy(&got, reply.data, sizeof(got));
    CHECK(reply.got && got.header.result == 0 && got.socket && !memcmp(got.connected.bytes, peer6, 16),
          "connected over IPv6");
    const frame_t *f;
    bool tried4 = false;
    while ((f = next_sent(is_syn)))
        tried4 = tried4 || is_tcp4(f);
    CHECK(!tried4, "IPv4 was not tried");
    if (reply.got && got.socket)
    {
        /* data over IPv6 */
        static net_tcp_data_t data;
        memset(&data, 0, sizeof(data));
        data.header.type = NET_TCP_SEND;
        data.socket = got.socket;
        data.size = 5;
        memcpy(data.data, "GET /", 5);
        request(&data, NET_TCP_DATA_HEADER + 5);
        pass(5);
        bool seen = false;
        while ((f = next_sent(is_tcp6)))
            seen = seen || (get16(f->data + 18) == 25 && !memcmp(tcp_of(f) + 20, "GET /", 5) && checksum6_ok(f));
        CHECK(seen, "data goes out over IPv6 with a right checksum");
        close_socket(got.socket);
    }

    /* IPv6 stays silent: IPv4 starts 250 ms later and wins */
    forget_sent();
    open = open6(both, 2, 2);
    request(&open, sizeof(open));
    pass(5);
    const frame_t *syn6 = next_sent(is_syn);
    pass(200);
    CHECK(!next_sent(is_syn), "the IPv4 attempt waits 250 ms");
    pass(100);
    const frame_t *syn4 = next_sent(is_syn);
    CHECK(syn6 && is_tcp6(syn6) && syn4 && is_tcp4(syn4) && syn4->at - syn6->at >= 250 && syn4->at - syn6->at < 260,
          "then the IPv4 SYN goes (RFC 8305 connection attempt delay)");
    if (syn4)
        answer_syn(syn4, 0x12);
    pass(10);
    memcpy(&got, reply.data, sizeof(got));
    uint32_t v4 = 0;
    CHECK(reply.got && got.header.result == 0 && net_ip_v4(&got.connected, &v4) && v4 == SERVER,
          "the IPv4 connection wins");
    /* the IPv6 answer that comes late is reset: that attempt is gone */
    if (syn6)
    {
        forget_sent();
        answer_syn(syn6, 0x12);
        pass(10);
        f = next_sent(is_tcp6);
        CHECK(f && (tcp_of(f)[13] & 0x04u), "the late IPv6 SYN-ACK is answered with RST");
    }
    if (reply.got && got.socket)
        close_socket(got.socket);

    /* IPv6 refused (RST): IPv4 starts at once, without waiting */
    forget_sent();
    open = open6(both, 2, 3);
    request(&open, sizeof(open));
    pass(5);
    syn6 = next_sent(is_syn);
    if (syn6)
        answer_syn(syn6, 0x14);
    pass(10);
    syn4 = next_sent(is_syn);
    CHECK(syn6 && syn4 && is_tcp4(syn4) && syn4->at - syn6->at < 50, "a refused IPv6 attempt starts IPv4 at once");
    if (syn4)
        answer_syn(syn4, 0x14);
    pass(10);
    CHECK(result_of() == NET_REFUSED, "all refused: NET_REFUSED");

    /* nothing answers: the timeout of the whole request */
    forget_sent();
    open = open6(both, 2, 4);
    open.timeout_ms = 2000;
    request(&open, sizeof(open));
    pass(1900);
    CHECK(!reply.got, "still trying within the time");
    pass(200);
    CHECK(result_of() == NET_TIMEOUT, "NET_TIMEOUT when no address answers in time");

    /* invalid requests */
    open = open6(both, 0, 5);
    request(&open, sizeof(open));
    CHECK(result_of() == NET_INVALID, "no addresses: refused");
    open = open6(both, 2, 6);
    open.count = 5;
    request(&open, sizeof(open));
    CHECK(result_of() == NET_INVALID, "more than four addresses: refused");
    net_ip_t none[1];
    memset(none, 0, sizeof(none));
    open = open6(none, 1, 7);
    request(&open, sizeof(open));
    CHECK(result_of() == NET_INVALID, "the address :: is refused");
    open = open6(both, 2, 8);
    request(&open, sizeof(open) - 1);
    CHECK(result_of() == NET_INVALID, "a request of the wrong size is refused");
    open = open6(both, 2, 9);
    open.port = 70000;
    request(&open, sizeof(open));
    CHECK(result_of() == NET_INVALID, "a port above 65535 is refused");

    /* the old request still connects over IPv4 */
    forget_sent();
    net_tcp_open_t old = {.header = {.type = NET_TCP_OPEN, .id = 11}, .address = SERVER, .port = 80, .timeout_ms = 5000};
    request(&old, sizeof(old));
    pass(5);
    syn4 = next_sent(is_syn);
    CHECK(syn4 && is_tcp4(syn4), "NET_TCP_OPEN sends an IPv4 SYN");
    if (syn4)
    {
        CHECK(get16(tcp_of(syn4) + 22) == 1460, "over IPv4 the MSS stays 1460");
        answer_syn(syn4, 0x12);
    }
    pass(10);
    net_tcp_open_t old_reply;
    memcpy(&old_reply, reply.data, sizeof(old_reply));
    CHECK(reply.got && reply.size == sizeof(old_reply) && old_reply.header.result == 0 && old_reply.socket &&
              old_reply.address == SERVER,
          "and answers in the old form");
    if (old_reply.socket)
        close_socket(old_reply.socket);

    /* IPV6=OFF: no IPv6 addresses, an IPv6-only request fails, IPv4 still works */
    settings_text = "IPV6=OFF\n";
    net_header_t reload = {.type = NET_RELOAD};
    request(&reload, sizeof(reload));
    pass(10);
    net_status6_t s = status6();
    CHECK(!s.enabled && s.count == 0, "IPV6=OFF leaves no IPv6 addresses");
    open = open6(both, 1, 12);
    request(&open, sizeof(open));
    pass(10);
    CHECK(result_of() == NET_UNREACHABLE || result_of() == NET_INVALID, "an IPv6 address cannot be reached then");
    settings_text = "";
    request(&reload, sizeof(reload));
    pass(1100);
    s = status6();
    CHECK(s.enabled && s.count >= 1, "IPV6=ON again gives the link-local address back");
}

/* A TCP segment from another computer to the stack's own IPv4 address */
static void segment4(uint32_t from, uint16_t from_port, uint16_t to_port, uint32_t seq, uint32_t ack, uint8_t flags,
                     const char *data)
{
    uint8_t m[24 + 64] = {0};
    uint32_t header = flags & 0x02u ? 24u : 20u;
    uint32_t length = data ? (uint32_t)strlen(data) : 0;
    put16(m, from_port);
    put16(m + 2, to_port);
    put32(m + 4, seq);
    put32(m + 8, ack);
    m[12] = (uint8_t)(header / 4u << 4);
    m[13] = flags;
    put16(m + 14, 65535);
    if (header == 24u)
    {
        m[20] = 2;
        m[21] = 4;
        put16(m + 22, 1200);
    }
    if (length)
        memcpy(m + header, data, length);
    inject4(from, OWN, IP_TCP, m, header + length, 16);
}

static uint16_t listen_port;
static bool to_listener(const frame_t *f)
{
    return is_tcp4(f) && get16(tcp_of(f)) == listen_port;
}

static int32_t accept_now(uint32_t listener, uint32_t timeout_ms, net_tcp_accept_t *got)
{
    net_tcp_accept_t accept = {.header = {.type = NET_TCP_ACCEPT, .id = 31}, .listener = listener, .timeout_ms = timeout_ms};
    request(&accept, sizeof(accept));
    pass(10);
    memset(got, 0, sizeof(*got));
    if (reply.got && reply.size == sizeof(*got))
        memcpy(got, reply.data, sizeof(*got));
    return result_of();
}

static void test_listen(void)
{
    listen_port = 7070;
    net_tcp_listen_t listen = {.header = {.type = NET_TCP_LISTEN, .id = 30}, .port = 7070, .flags = NET_LISTEN_NEARBY};
    request(&listen, sizeof(listen));
    net_tcp_listen_t listened;
    memcpy(&listened, reply.data, sizeof(listened));
    CHECK(result_of() == 0 && reply.size == sizeof(listened) && listened.listener, "NET_TCP_LISTEN takes port 7070");
    uint32_t listener = listened.listener;
    request(&listen, sizeof(listen));
    CHECK(result_of() == NET_BUSY, "a second listener of the same port is refused");
    net_tcp_listen_t odd = listen;
    odd.flags = 8;
    odd.port = 7071;
    request(&odd, sizeof(odd));
    CHECK(result_of() == NET_INVALID, "unknown flags are refused");

    /* a computer of the local network connects */
    forget_sent();
    segment4(SERVER, 40000, 7070, 5000, 0, 0x02, 0);
    pass(10);
    const frame_t *f = next_sent(to_listener);
    CHECK(f && (tcp_of(f)[13] & 0x3Fu) == 0x12u && get32(tcp_of(f) + 8) == 5001 && destination4(f) == SERVER,
          "a SYN to the listener is answered with SYN-ACK");
    uint32_t iss = f ? get32(tcp_of(f) + 4) : 0;
    CHECK(f && get16(tcp_of(f) + 22) == 1460, "the SYN-ACK offers the MSS of the card");
    net_tcp_accept_t got;
    CHECK(accept_now(listener, 0, &got) == 1, "accept waits while the handshake has not ended");
    segment4(SERVER, 40000, 7070, 5001, iss + 1, 0x18, "hello");
    pass(10);
    memset(&got, 0, sizeof(got));
    if (reply.got && reply.size == sizeof(got))
        memcpy(&got, reply.data, sizeof(got));
    uint32_t remote = 0;
    CHECK(result_of() == 0 && got.socket && got.port == 40000 && net_ip_v4(&got.remote, &remote) && remote == SERVER,
          "the acknowledgement makes the connection and accept gives it with the other side");
    static net_tcp_data_t data;
    memset(&data, 0, sizeof(data));
    data.header = (net_header_t){.type = NET_TCP_RECEIVE, .id = 32};
    data.socket = got.socket;
    data.size = 100;
    data.timeout_ms = 1000;
    request(&data, NET_TCP_DATA_HEADER);
    pass(10);
    net_tcp_data_t *received = (net_tcp_data_t *)reply.data;
    CHECK(result_of() == 0 && received->size == 5 && !memcmp(received->data, "hello", 5),
          "the data that came with the acknowledgement is read");
    forget_sent();
    data.header = (net_header_t){.type = NET_TCP_SEND, .id = 33};
    data.size = 5;
    memcpy(data.data, "world", 5);
    request(&data, NET_TCP_DATA_HEADER + 5);
    pass(10);
    f = next_sent(to_listener);
    CHECK(f && !memcmp(tcp_of(f) + 20, "world", 5) && get32(tcp_of(f) + 4) == iss + 1 && get32(tcp_of(f) + 8) == 5006,
          "an answer goes back on the accepted connection");
    close_socket(got.socket);

    /* a computer behind the router gets no answer at all (NET_LISTEN_NEARBY) */
    forget_sent();
    segment4(NET_ADDRESS(93, 184, 216, 34), 40001, 7070, 9000, 0, 0x02, 0);
    pass(10);
    CHECK(!next_sent(to_listener), "a SYN from behind the router goes unanswered");
    CHECK(accept_now(listener, 300, &got) == 1, "nothing to accept from it");
    pass(400);
    CHECK(result_of() == NET_TIMEOUT, "accept ends with NET_TIMEOUT after its time");

    /* the SYN-ACK goes again when the other side does not answer; the handshake ends after 20 s */
    forget_sent();
    segment4(SERVER, 40002, 7070, 7000, 0, 0x02, 0);
    pass(10);
    CHECK(next_sent(to_listener) != 0, "SYN-ACK");
    pass(1100);
    f = next_sent(to_listener);
    CHECK(f && (tcp_of(f)[13] & 0x12u) == 0x12u, "and again after a second");
    uint32_t iss2 = f ? get32(tcp_of(f) + 4) : 0;
    forget_sent();
    segment4(SERVER, 40002, 7070, 7001, iss2 + 77u, 0x10, 0);
    pass(10);
    f = next_sent(to_listener);
    CHECK(f && (tcp_of(f)[13] & 0x04u) && get32(tcp_of(f) + 4) == iss2 + 77u,
          "an acknowledgement of something never sent gets RST");
    CHECK(accept_now(listener, 100, &got) == 1, "and makes no connection");
    pass(200);
    pass(21000);
    forget_sent();
    segment4(SERVER, 40002, 7070, 7001, 1, 0x10, 0);
    pass(10);
    f = next_sent(to_listener);
    CHECK(f && (tcp_of(f)[13] & 0x04u), "a handshake that was not ended is gone after 20 s");

    /* four connections wait for accept; a fifth SYN is not answered until one is taken */
    forget_sent();
    uint32_t isses[5] = {0};
    for (uint16_t i = 0; i < 5; ++i)
    {
        segment4(SERVER, (uint16_t)(41000 + i), 7070, 100u * i, 0, 0x02, 0);
        pass(10);
        f = next_sent(to_listener);
        isses[i] = f ? get32(tcp_of(f) + 4) : 0;
        if (f && i < 4)
            segment4(SERVER, (uint16_t)(41000 + i), 7070, 100u * i + 1u, isses[i] + 1u, 0x10, 0);
        pass(10);
        if (i == 4)
            CHECK(!f, "the fifth waiting connection is not answered");
    }
    CHECK(accept_now(listener, 1000, &got) == 0 && got.port == 41000, "the oldest one is accepted first");
    uint32_t first = got.socket;

    /* the listener closes: the connections nobody took are reset, the port is closed */
    forget_sent();
    net_tcp_t close = {.header = {.type = NET_TCP_CLOSE}, .socket = listener};
    request(&close, sizeof(close));
    pass(10);
    CHECK(result_of() == 0, "the listener closes");
    unsigned resets = 0;
    while ((f = next_sent(to_listener)))
        resets += (tcp_of(f)[13] & 0x04u) != 0;
    CHECK(resets == 3, "the three connections that waited are reset");
    request(&close, sizeof(close));
    CHECK(result_of() == NET_INVALID, "the closed listener is gone");
    forget_sent();
    segment4(SERVER, 42000, 7070, 1, 0, 0x02, 0);
    pass(10);
    f = next_sent(to_listener);
    CHECK(f && (tcp_of(f)[13] & 0x04u), "a SYN to the closed port gets RST");
    close_socket(first);
}

int main(void)
{
    fake_api.version = 16;
    fake_api.milliseconds = fake_milliseconds;
    fake_api.random = fake_random;
    fake_api.print = fake_print;
    fake_api.putc = fake_putc;
    fake_api.msg_send = fake_msg_send;
    fake_api.process_stats = fake_process_stats;
    fake_api.brk = fake_brk;
    fake_api.read_file = fake_read_file;

    test_addresses();
    stack_start(own_mac);
    stack_link(true);
    pass(10);
    test_dhcp();
    test_link_loss();
    test_ipv6();
    test_broken();
    test_dns();
    test_tcp();
    test_listen();
    printf("test_net: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
