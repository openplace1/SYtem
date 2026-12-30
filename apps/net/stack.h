#ifndef SYTEM_NET_STACK_H
#define SYTEM_NET_STACK_H
#include "client.h"
#include "runtime.h"
#include <stdbool.h>
#include <stdint.h>

/* The TCP/IP stack inside the network driver. The driver hands it frames, program requests
   and the passing time; the stack answers the programs and sends frames through nic_send. */

#define ETHER_HEADER 14u
#define ETHER_MTU 1500u
#define ETHER_FRAME_LIMIT (ETHER_HEADER + ETHER_MTU)
#define ETHER_IP 0x0800u
#define ETHER_ARP 0x0806u
#define ETHER_IP6 0x86DDu
#define IP_HEADER 20u
#define IP6_HEADER 40u
#define IP_ICMP6 58u
#define IP_ICMP 1u
#define IP_TCP 6u
#define IP_UDP 17u
#define UDP_HEADER 8u
#define TCP_HEADER 20u
#define NO_TIMER 0xFFFFFFFFu

/* Packets that wait for a neighbour's MAC (ARP, neighbour discovery): the newest few, so
   that two sent together (DNS asking for A and AAAA) both go */
#define WAITING_LIMIT 3u
typedef struct
{
    uint32_t count;
    uint32_t length[WAITING_LIMIT];
    uint8_t frames[WAITING_LIMIT][ETHER_FRAME_LIMIT];
} waiting_t;
void waiting_add(waiting_t *waiting, const uint8_t *frame, uint32_t length);
/* Sends them all to mac and empties the queue */
void waiting_send(waiting_t *waiting, const uint8_t mac[6]);

/* Written by the driver */
bool nic_send(const void *frame, uint32_t length);

/* For the driver */
void stack_start(const uint8_t mac[6]);
void stack_link(bool up);
void stack_frame(const uint8_t *frame, uint32_t length);
void stack_dropped(uint32_t frames);
void stack_request(uint32_t sender, const void *message, uint32_t size);
/* Does what is due; returns the milliseconds until the next timer, or MSG_WAIT. */
uint32_t stack_run(void);

/* The interface, set by the settings or by DHCP */
extern uint8_t stack_mac[6];
extern uint32_t stack_address;
extern uint32_t stack_netmask;
extern uint32_t stack_gateway;
void stack_configure(uint32_t address, uint32_t netmask, uint32_t gateway, const uint32_t dns[NET_DNS_SERVERS]);
/* The DNS servers in use, from NETWORK.CFG, or from DHCP and router advertisements; returns
   how many (up to STACK_DNS_LIMIT). */
#define STACK_DNS_LIMIT (2u * NET_DNS_SERVERS)
unsigned stack_dns_servers(net_ip_t addresses[STACK_DNS_LIMIT], uint16_t ports[STACK_DNS_LIMIT]);
/* Sends a reply to a program and keeps its type and id. */
void stack_reply(uint32_t sender, void *message, uint32_t size, int32_t result);
/* A number that is hard to guess, for ports, sequence numbers and DNS ids. */
uint32_t stack_random(void);
bool stack_send_frame(uint8_t *frame, const uint8_t destination[6], uint32_t length);
uint32_t stack_now(void);
/* The earlier of two timers, each given as milliseconds from now or NO_TIMER. */
uint32_t stack_sooner(uint32_t a, uint32_t b);

/* Bytes in packets are big-endian. */
uint16_t net_get16(const uint8_t *bytes);
uint32_t net_get32(const uint8_t *bytes);
void net_put16(uint8_t *bytes, uint32_t value);
void net_put32(uint8_t *bytes, uint32_t value);
uint32_t net_get_address(const uint8_t *bytes);
void net_put_address(uint8_t *bytes, uint32_t address);
/* Internet checksum: add with net_sum, finish with net_fold. */
uint32_t net_sum(const uint8_t *bytes, uint32_t length, uint32_t sum);
uint16_t net_fold(uint32_t sum);
/* The sum of the pseudo header TCP and UDP checksums cover. */
uint32_t net_pseudo_sum(uint32_t source, uint32_t destination, uint8_t protocol, uint32_t length);
bool net_equal(const void *a, const void *b, uint32_t length);

/* Addresses of both families (net_ip_t: IPv4 as ::ffff:a.b.c.d) */
net_ip_t net_ip4(uint32_t address);
bool net_ip_is4(const net_ip_t *ip);
uint32_t net_ip_get4(const net_ip_t *ip);
bool net_ip_same(const net_ip_t *a, const net_ip_t *b);
bool net_ip_none(const net_ip_t *ip);

/* Either family, chosen by the destination (inet.c). The payload of the next packet is
   written at inet_payload(destination) before inet_send. */
uint8_t *inet_payload(const net_ip_t *destination);
bool inet_send(const net_ip_t *destination, uint8_t protocol, uint32_t length);
/* From a given source address (IPv4 has only one) */
bool inet_send_from(const net_ip_t *source, const net_ip_t *destination, uint8_t protocol, uint32_t length);
/* The source address for a destination: false when there is none */
bool inet_source(const net_ip_t *destination, net_ip_t *source);
uint32_t inet_pseudo_sum(const net_ip_t *source, const net_ip_t *destination, uint8_t protocol, uint32_t length);
/* 0 when packets can go there now, with *hop the neighbour that takes them; otherwise
   NET_INVALID, NET_NO_ADDRESS or NET_UNREACHABLE */
int32_t inet_route(const net_ip_t *destination, net_ip_t *hop);
bool inet_local(const net_ip_t *address);
/* The largest TCP segment for a destination */
uint32_t inet_mss(const net_ip_t *destination);

/* ARP */
void arp_packet(const uint8_t *packet, uint32_t length);
/* Sends a frame whose type and payload are ready, once the next hop's MAC is known. */
bool arp_output(uint32_t next_hop, uint8_t *frame, uint32_t length);
uint32_t arp_run(uint32_t now);
uint32_t arp_table(net_neighbour_t *entries, uint32_t limit);
void arp_forget(void);

/* IPv4 */
void ip_packet(const uint8_t *packet, uint32_t length);
/* The payload of the next packet is written here before ip_send. */
uint8_t *ip_payload(void);
bool ip_send(uint32_t destination, uint8_t protocol, uint32_t length);
uint32_t ip_source(uint32_t destination);
/* The neighbour that carries packets for an address: itself on the local network, otherwise
   the gateway; 0 when there is none. */
uint32_t ip_next_hop(uint32_t destination);
bool ip_local(uint32_t address);
uint32_t ip_run(void);

/* IPv6 and ICMPv6 (ip6.c) */
void ip6_start(bool enabled);
void ip6_link(bool up);
void ip6_packet(const uint8_t *packet, uint32_t length);
uint8_t *ip6_payload(void);
bool ip6_send(const uint8_t destination[16], uint8_t next, uint32_t length);
/* from: one of the card's usable addresses (the checksum was made with it); 0 picks one */
bool ip6_send_from(const uint8_t *from, const uint8_t destination[16], uint8_t next, uint32_t length);
bool ip6_source(const uint8_t destination[16], uint8_t source[16]);
int32_t ip6_route(const uint8_t destination[16], uint8_t hop[16]);
bool ip6_local(const uint8_t address[16]);
bool ip6_loopback(const uint8_t address[16]);
uint32_t ip6_pseudo_sum(const uint8_t *source, const uint8_t *destination, uint8_t next, uint32_t length);
uint32_t ip6_run(uint32_t now);
int32_t icmp6_ping(uint32_t sender, const net_ping6_t *request);
void ip6_status(net_status6_t *status);
/* DNS servers the router named (RDNSS) */
unsigned ip6_dns_servers(net_ip_t *servers, unsigned limit);

/* ICMP */
void icmp_packet(uint32_t source, uint32_t destination, uint8_t ttl, const uint8_t *data, uint32_t length);
int32_t icmp_ping(uint32_t sender, const net_ping_t *request);
/* ARP found nobody for this next hop. */
void icmp_unreachable(uint32_t next_hop);
uint32_t icmp_run(uint32_t now);

/* UDP */
typedef void (*udp_receiver_t)(const net_ip_t *source, uint16_t source_port, const uint8_t *data, uint32_t length);
bool udp_listen(uint16_t port, udp_receiver_t receiver);
uint8_t *udp_payload(const net_ip_t *destination);
bool udp_send(const net_ip_t *destination, uint16_t source_port, uint16_t destination_port, uint32_t length);
void udp_packet(const net_ip_t *source, const net_ip_t *destination, const uint8_t *data, uint32_t length);

/* TCP */
void tcp_start(void);
void tcp_packet(const net_ip_t *source, const net_ip_t *destination, const uint8_t *data, uint32_t length);
void tcp_request(uint32_t sender, const void *message, uint32_t size);
/* A router or the host itself reports the packet undeliverable: header holds the first
   8 bytes of the TCP header that was sent. */
void tcp_unreachable(const net_ip_t *destination, const uint8_t *header, bool refused);
/* ARP or neighbour discovery found nobody for this next hop. */
void tcp_unreachable_hop(const net_ip_t *next_hop);
/* The address went away: connections from it end. */
void tcp_address_lost(const net_ip_t *address);
uint32_t tcp_run(uint32_t now);

/* DNS */
void dns_start(void);
/* Answers request from the cache, or asks a DNS server and answers later. */
void dns_resolve(uint32_t sender, const net_resolve_t *request, uint32_t size);
void dns_resolve6(uint32_t sender, const net_resolve6_t *request);
void dns_forget(void);
uint32_t dns_run(uint32_t now);

/* DHCP */
void dhcp_start(void);
void dhcp_stop(void);
bool dhcp_running(void);
/* Asks the server to extend the lease, keeping the address meanwhile. */
void dhcp_renew(void);
/* The cable went out: the lease is kept and nothing is sent */
void dhcp_link_lost(void);
/* The cable came back: the lease is checked with the server (INIT-REBOOT) */
void dhcp_link_back(void);
uint32_t dhcp_run(uint32_t now);
bool dhcp_bound(void);
uint32_t dhcp_server(void);
uint32_t dhcp_lease_left(uint32_t now);

#endif
