#ifndef SYTEM_NET_API_H
#define SYTEM_NET_API_H
#include <stdint.h>

/*
 * The network driver (ROLE=NETWORK in DRIVERS.CFG) also runs the TCP/IP stack. Programs send
 * it requests as messages, msg_send to the PID that driver_info shows, and get one reply for
 * each, with the same type and id. apps/net/client.c does this for C programs.
 *
 * IPv4 addresses are uint32_t values whose lowest byte is the first number, so they keep the
 * byte order of packets: 10.0.2.15 is NET_ADDRESS(10, 0, 2, 15).
 *
 * IPv6 came later as new requests (NET_STATUS6 and on) with net_ip_t addresses: 16 bytes in
 * the order of packets, an IPv4 address written as ::ffff:a.b.c.d. The first requests stay
 * as they were and answer IPv4 only, so programs built before keep working; a driver from
 * before answers the new ones NET_INVALID.
 */

#define NET_ADDRESS(a, b, c, d) \
    ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
#define NET_BROADCAST 0xFFFFFFFFu

#define NET_SETTINGS_PATH "/Drivers/NETWORK.CFG"
#define NET_HOSTS_PATH "/Drivers/HOSTS"
#define NET_NAME_CAPACITY 64u
#define NET_DNS_SERVERS 2u
#define NET_PING_DATA_LIMIT 1472u /* what one Ethernet frame holds after the headers */
#define NET_NEIGHBOUR_LIMIT 16u
#define NET_RESOLVE_LIMIT 4u   /* addresses in one NET_RESOLVE reply */
#define NET_TCP_DATA_LIMIT 1000u /* bytes in one NET_TCP_SEND or NET_TCP_RECEIVE */
#define NET_TCP_PROGRAM_LIMIT 8u /* connections one program may have open */
#define NET_RESOLVE6_LIMIT 8u    /* addresses in one NET_RESOLVE6 reply */
#define NET_OPEN_ADDRESSES 4u    /* addresses one NET_TCP_OPEN6 tries */
#define NET_ADDRESS6_LIMIT 4u    /* IPv6 addresses of the card in NET_STATUS6 */
#define NET_ATTEMPT_DELAY_MS 250u /* NET_TCP_OPEN6: the next address after this long */
#define NET_LISTEN_LIMIT 4u       /* listeners of all programs together */
#define NET_LISTEN_BACKLOG 4u     /* connections that wait for NET_TCP_ACCEPT, per listener */

/* Requests */
enum
{
    NET_STATUS = 1, /* net_header_t; reply: net_status_t */
    NET_RESOLVE,    /* net_resolve_t with a name or a.b.c.d; the reply has the address */
    NET_PING,       /* net_ping_t; the reply comes when the echo returns or the time is up */
    NET_RELOAD,     /* net_header_t: read NETWORK.CFG again; reply: net_status_t */
    NET_RENEW,      /* net_header_t: ask the DHCP server for the address again */
    NET_NEIGHBOURS, /* net_header_t; reply: net_neighbours_t, the ARP table */
    NET_TCP_OPEN,   /* net_tcp_open_t; the reply comes once connected and names the socket */
    NET_TCP_SEND,   /* net_tcp_data_t; the reply comes once the data is queued to send */
    NET_TCP_RECEIVE, /* net_tcp_data_t without data, size: how much fits; the reply brings
                        what arrived, size 0 once the other side has finished sending, or
                        NET_TIMEOUT when nothing came within timeout_ms */
    NET_TCP_CLOSE,  /* net_tcp_t: sends what is queued and closes; the socket is gone */
    NET_STATUS6,    /* net_header_t; reply: net_status6_t, the IPv6 side */
    NET_RESOLVE6,   /* net_resolve6_t: IPv6 (AAAA) and IPv4 (A) addresses of a name */
    NET_PING6,      /* net_ping6_t: echo over IPv6, or over IPv4 for ::ffff:a.b.c.d */
    NET_TCP_OPEN6,  /* net_tcp_open6_t: connects to the first of up to NET_OPEN_ADDRESSES
                       addresses that answers ("happy eyeballs", RFC 8305): the next attempt
                       starts NET_ATTEMPT_DELAY_MS after the last one, or at once when it
                       failed; the first connection wins and the others are dropped */
    NET_TCP_LISTEN, /* net_tcp_listen_t: connections to the port are taken from now on; the
                       reply names the listener, which NET_TCP_CLOSE ends */
    NET_TCP_ACCEPT  /* net_tcp_accept_t: the reply comes with the next connection to the
                       listener, a socket like one of NET_TCP_OPEN, or NET_TIMEOUT */
};

/* Results of replies besides 0. The client library adds NET_NO_DRIVER. */
enum
{
    NET_INVALID = -40,     /* the request makes no sense */
    NET_NO_ADDRESS = -41,  /* no address yet: the cable is out or no DHCP server answers */
    NET_UNREACHABLE = -42, /* nobody answers for the address, or a router says it is unreachable */
    NET_TIMEOUT = -43,     /* no answer in time */
    NET_NOT_FOUND = -44,   /* the name is not known */
    NET_BUSY = -45,        /* too many requests wait already */
    NET_NO_DRIVER = -46,   /* no network driver runs */
    NET_REFUSED = -47,     /* nobody accepts connections on that port */
    NET_RESET = -48,       /* the other side broke the connection off */
    NET_NO_SERVER = -49,   /* no DNS server is set */
    NET_DENIED = -50       /* the client library: the kernel keeps this program off the network
                              (an app of SYStore without Permissions=network) */
};

typedef struct
{
    uint32_t type;
    uint32_t id;    /* chosen by the program and copied into the reply */
    int32_t result; /* replies: 0 or a NET_* error */
} net_header_t;

enum
{
    NET_STATE_NO_LINK,    /* the cable is out */
    NET_STATE_NO_ADDRESS, /* waiting for the DHCP server */
    NET_STATE_READY
};

typedef struct
{
    net_header_t header;
    uint8_t mac[6];
    uint8_t link; /* 1 while the cable is in */
    uint8_t dhcp; /* 1 when the addresses come from a DHCP server */
    uint32_t state;
    uint32_t address;
    uint32_t netmask;
    uint32_t gateway;
    uint32_t dns[NET_DNS_SERVERS]; /* 0 where there is none */
    uint16_t dns_port[NET_DNS_SERVERS];
    uint32_t dhcp_server;
    uint32_t lease_seconds; /* left of the DHCP lease */
    uint32_t received;      /* frames */
    uint32_t sent;
    uint32_t received_bytes;
    uint32_t sent_bytes;
    uint32_t dropped; /* frames with errors, or no room for them */
} net_status_t;

typedef struct
{
    net_header_t header;
    uint32_t address; /* reply: the first address */
    char name[NET_NAME_CAPACITY];
    /* Added with DNS: a request of the whole structure also gets every address and the name
       the DNS server gave for an alias; the reply has the size of the request. */
    uint32_t count;
    uint32_t addresses[NET_RESOLVE_LIMIT];
    char canonical[NET_NAME_CAPACITY];
} net_resolve_t;

#define NET_RESOLVE_FIRST_SIZE __builtin_offsetof(net_resolve_t, count)

typedef struct
{
    net_header_t header;
    uint32_t address;
    uint32_t size;       /* bytes of data in the echo, up to NET_PING_DATA_LIMIT */
    uint32_t timeout_ms; /* 100 to 10000 */
    uint32_t sequence;   /* the program's own number, copied into the reply */
    uint32_t time_ms;    /* reply: how long the answer took */
    uint32_t ttl;        /* reply: time to live of the answer */
    uint32_t from;       /* reply: who answered, the address or a router reporting a problem */
} net_ping_t;

typedef struct
{
    uint32_t address;
    uint8_t mac[6];
    uint8_t known; /* 0 while the question waits for an answer */
    uint8_t reserved;
} net_neighbour_t;

typedef struct
{
    net_header_t header;
    uint32_t count;
    net_neighbour_t entries[NET_NEIGHBOUR_LIMIT];
} net_neighbours_t;

/* TCP connections belong to the program that opened them. */
typedef struct
{
    net_header_t header;
    uint32_t address;
    uint32_t port;
    uint32_t timeout_ms; /* to connect: 1000 to 60000 */
    uint32_t socket;     /* reply */
} net_tcp_open_t;

typedef struct
{
    net_header_t header;
    uint32_t socket;
    uint32_t size;       /* bytes in data; NET_TCP_RECEIVE: how many may come back */
    uint32_t timeout_ms; /* NET_TCP_RECEIVE: 0 waits for data without a limit; up to 600000 */
    uint8_t data[NET_TCP_DATA_LIMIT];
} net_tcp_data_t;

#define NET_TCP_DATA_HEADER __builtin_offsetof(net_tcp_data_t, data)

typedef struct
{
    net_header_t header;
    uint32_t socket;
} net_tcp_t;

/* IPv6, and IPv4 as ::ffff:a.b.c.d */
typedef struct
{
    uint8_t bytes[16];
} net_ip_t;

enum
{
    NET_ADDRESS6_TENTATIVE, /* duplicate address detection still runs */
    NET_ADDRESS6_PREFERRED,
    NET_ADDRESS6_DEPRECATED, /* still works, not used for new connections */
    NET_ADDRESS6_DUPLICATE   /* another computer has it: not used */
};

typedef struct
{
    net_ip_t address;
    uint8_t prefix_bits;
    uint8_t state;     /* NET_ADDRESS6_* */
    uint8_t automatic; /* 1: made from a router advertisement (SLAAC) */
    uint8_t reserved;
    uint32_t valid_seconds; /* 0xFFFFFFFF: forever */
} net_address6_t;

typedef struct
{
    net_header_t header;
    uint32_t enabled; /* 0: IPV6=OFF in NETWORK.CFG */
    uint32_t count;
    net_address6_t addresses[NET_ADDRESS6_LIMIT]; /* the link-local one first */
    net_ip_t router;              /* :: when there is none */
    uint32_t router_seconds;      /* left of the router's lifetime */
    net_ip_t dns[NET_DNS_SERVERS]; /* from the router (RDNSS) or NETWORK.CFG; :: where none */
    uint16_t dns_port[NET_DNS_SERVERS];
    uint32_t received; /* IPv6 packets */
    uint32_t sent;
} net_status6_t;

typedef struct
{
    net_header_t header;
    char name[NET_NAME_CAPACITY]; /* a name, a.b.c.d, or an IPv6 address */
    uint32_t count;               /* reply: AAAA addresses first, then A */
    net_ip_t addresses[NET_RESOLVE6_LIMIT];
    char canonical[NET_NAME_CAPACITY];
} net_resolve6_t;

typedef struct
{
    net_header_t header;
    net_ip_t address;
    uint32_t size;       /* up to NET_PING_DATA_LIMIT */
    uint32_t timeout_ms; /* 100 to 10000 */
    uint32_t sequence;
    uint32_t time_ms; /* reply */
    uint32_t ttl;     /* reply: hop limit or time to live of the answer */
    net_ip_t from;    /* reply */
} net_ping6_t;

typedef struct
{
    net_header_t header;
    uint32_t count; /* 1 to NET_OPEN_ADDRESSES */
    net_ip_t addresses[NET_OPEN_ADDRESSES];
    uint32_t port;
    uint32_t timeout_ms; /* all attempts together: 1000 to 60000 */
    uint32_t socket;     /* reply */
    net_ip_t connected;  /* reply: the address that answered */
} net_tcp_open6_t;

/* Listening (NET_TCP_LISTEN): one program per port. NET_LISTEN_NEARBY takes only computers of
   the local network, the ones reached without a router; the others get no answer. */
#define NET_LISTEN_NEARBY 1u

typedef struct
{
    net_header_t header;
    uint32_t port;
    uint32_t flags;    /* NET_LISTEN_* */
    uint32_t listener; /* reply */
} net_tcp_listen_t;

typedef struct
{
    net_header_t header;
    uint32_t listener;
    uint32_t timeout_ms; /* 0 waits without a limit; up to 600000 */
    uint32_t socket;     /* reply */
    uint32_t port;       /* reply: the other side's port */
    net_ip_t remote;     /* reply: the other side's address */
} net_tcp_accept_t;

#endif
