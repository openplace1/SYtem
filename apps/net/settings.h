#ifndef SYTEM_NET_SETTINGS_H
#define SYTEM_NET_SETTINGS_H
#include "runtime.h"
#include <stdbool.h>

/* The lines of /Drivers/NETWORK.CFG that net and Setup change. The kernel lets only net typed
   at the system shell prompt and /GUI/Apps/Setup.bin write the file; NET_RELOAD makes the
   driver read it again. */

#define NET_SETTING_CAPACITY 112u /* two IPv6 DNS servers with ports */

typedef struct
{
    bool dhcp;                          /* MODE is not STATIC */
    char address[NET_SETTING_CAPACITY]; /* ADDRESS, such as 10.0.2.20/24 */
    char gateway[NET_SETTING_CAPACITY]; /* GATEWAY */
    char dns[NET_SETTING_CAPACITY];     /* DNS; empty when the DHCP server names them */
} net_settings_text_t;

/* Reads the file as the driver does; missing lines stay empty. */
void net_settings_read(net_settings_text_t *settings);
/* ADDRESS: a.b.c.d/bits with 1 to 30 bits. GATEWAY: a.b.c.d. DNS: one or two a.b.c.d or
   IPv6 addresses, each with an optional :port (IPv6 then in brackets: [fec0::3]:53), joined
   by a comma. */
bool net_valid_address_bits(const char *text);
bool net_valid_gateway(const char *text);
bool net_valid_dns(const char *text);
/* Keeps every line except those that set one of keys (a list ending with 0), then adds the
   lines of added. FAT32_PERMISSION: this program may not change the settings. */
fat32_result_t net_settings_rewrite(const char *const *keys, const char *added);

#endif
