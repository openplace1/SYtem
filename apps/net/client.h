#ifndef SYTEM_NET_CLIENT_H
#define SYTEM_NET_CLIENT_H
#include "net_api.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* For programs: the network driver's PID, or NET_NO_DRIVER. */
int32_t net_driver(void);
/* Sends a request (net_api.h) and waits for its reply: returns the reply's size or a NET_*
   error, also when the reply carries one. Other messages that come meanwhile go to
   net_other_message, or are dropped while it is NULL. */
int32_t net_call(void *request, uint32_t size, void *reply, uint32_t capacity, uint32_t timeout_ms);
/* A window program that waits on the network keeps its keys and clicks with this: it gets each
   message that is not the driver's answer (to be handled after the call, not inside it). */
extern void (*net_other_message)(uint32_t sender, const void *data, uint32_t size);
const char *net_error(int32_t code);

/* Finds the address of a name: a.b.c.d, a name in HOSTS, or one the DNS servers know. The
   answer also lists every address and the real name behind an alias. */
int32_t net_resolve(const char *name, net_resolve_t *answer);

/* TCP connections. Each call waits for the driver: open returns 0 and the socket, send 0 once
   all of the data is on its way, receive the bytes stored, 0 once the other side has finished
   sending, or NET_TIMEOUT when nothing came within timeout_ms (0: no limit). Errors are NET_*
   codes; a socket that failed must still be closed. */
int32_t net_tcp_open(uint32_t address, uint16_t port, uint32_t timeout_ms, uint32_t *socket);
int32_t net_tcp_send(uint32_t socket, const void *data, uint32_t size);
int32_t net_tcp_receive(uint32_t socket, void *buffer, uint32_t capacity, uint32_t timeout_ms);
void net_tcp_close(uint32_t socket);
/* Listening: listen takes connections to port from now on (flags NET_LISTEN_*; one program per
   port), accept waits for the next one (0: no limit) and gives its socket, which is used and
   closed like one of open, with the other side's address and port (both may be 0). The
   listener ends with net_tcp_close or with the program. */
int32_t net_tcp_listen(uint16_t port, uint32_t flags, uint32_t *listener);
int32_t net_tcp_accept(uint32_t listener, uint32_t timeout_ms, uint32_t *socket, net_ip_t *remote, uint16_t *port);

/* Text of addresses, shared with the stack. A parse moves *text past what it read. */
bool net_parse_address(const char **text, uint32_t *address);
void net_format_address(uint32_t address, char text[16]);
void net_format_mac(const uint8_t mac[6], char text[18]);
/* Bits set in a netmask: 24 for 255.255.255.0. */
unsigned net_mask_bits(uint32_t netmask);
uint32_t net_bits_mask(unsigned bits);

/* IPv6 (net_api.h: NET_STATUS6 and on). Addresses of both families are net_ip_t, IPv4 as
   ::ffff:a.b.c.d. A parse takes a.b.c.d, an IPv6 address, or one in brackets, and moves
   *text past it. Each call falls back on the IPv4 requests when the driver is older. */
#define NET_IP_TEXT 46u
net_ip_t net_ip_from4(uint32_t address);
/* true for ::ffff:a.b.c.d, with the address in *address (may be 0) */
bool net_ip_v4(const net_ip_t *ip, uint32_t *address);
/* :: (no address) */
bool net_ip_empty(const net_ip_t *ip);
bool net_parse_ip(const char **text, net_ip_t *ip);
void net_format_ip(const net_ip_t *ip, char text[NET_IP_TEXT]);
int32_t net_resolve6(const char *name, net_resolve6_t *answer);
/* Up to NET_OPEN_ADDRESSES tried by the driver one after another, 250 ms apart ("happy
   eyeballs"); *connected gets the one that answered (may be 0). */
int32_t net_tcp_open6(const net_ip_t *addresses, uint32_t count, uint16_t port, uint32_t timeout_ms,
                      uint32_t *socket, net_ip_t *connected);
/* IPv6 and IPv4 addresses in turn, IPv6 first (RFC 8305); returns how many fit in out */
uint32_t net_order_addresses(const net_ip_t *in, uint32_t count, net_ip_t *out, uint32_t limit);
/* A name or an address: resolves it and connects to the first of its addresses that answers */
int32_t net_tcp_connect(const char *name, uint16_t port, uint32_t timeout_ms, uint32_t *socket, net_ip_t *connected);

void *memcpy(void *target, const void *source, size_t count);
void *memmove(void *target, const void *source, size_t count);
void *memset(void *target, int value, size_t count);

#endif
