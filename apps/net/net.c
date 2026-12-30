#include "runtime.h"
#include "net/client.h"
#include "net/settings.h"

/* net: the network driver's state, the neighbours it knows and its settings. Changes go to
   /Drivers/NETWORK.CFG, which the kernel lets only net typed at the system shell prompt and
   Setup write; the driver then reads it again. */

#define WORD_LIMIT 6u

/* The kernel prints up to 255 characters at once. */
static void print(const char *text)
{
    char part[128];
    while (*text)
    {
        unsigned length = 0;
        for (; text[length] && length + 1 < sizeof(part); ++length)
            part[length] = text[length];
        part[length] = '\0';
        app_api->print(part);
        text += length;
    }
}

static void print_number(uint32_t value)
{
    char digits[12];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count)
        app_api->putc(digits[--count]);
}

static void print_address(uint32_t address)
{
    char text[16];
    net_format_address(address, text);
    print(text);
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int failed(int32_t code)
{
    print("net: ");
    print(net_error(code));
    print(".\n");
    return 1;
}

static void print_dns(const net_status_t *status)
{
    if (!status->dns[0])
    {
        print("none");
        return;
    }
    for (unsigned i = 0; i < NET_DNS_SERVERS && status->dns[i]; ++i)
    {
        if (i)
            print(", ");
        print_address(status->dns[i]);
        if (status->dns_port[i] != 53)
        {
            app_api->putc(':');
            print_number(status->dns_port[i]);
        }
    }
}

static void print_status(const net_status_t *status)
{
    driver_info_t driver = {0};
    for (uint32_t i = 0; app_api->driver_info(i, &driver); ++i)
        if (driver.role == DRIVER_ROLE_NETWORK && driver.pid)
            break;
    char mac[18];
    net_format_mac(status->mac, mac);
    print("Card      ");
    print(driver.name);
    print(" (");
    print(driver.path);
    print(status->link ? "), link up, MAC " : "), link down, MAC ");
    print(mac);
    print("\nAddress   ");
    if (status->state == NET_STATE_NO_LINK)
        print("none: the cable is out");
    else if (status->state == NET_STATE_NO_ADDRESS)
        print("none yet: asking a DHCP server");
    else
    {
        print_address(status->address);
        app_api->putc('/');
        print_number(net_mask_bits(status->netmask));
        if (!status->dhcp)
            print(", fixed");
        else if (status->dhcp_server)
        {
            print(" from DHCP server ");
            print_address(status->dhcp_server);
            print(", ");
            print_number(status->lease_seconds);
            print(" s left");
        }
    }
    print("\nGateway   ");
    if (status->gateway)
        print_address(status->gateway);
    else
        print("none");
    print("\nDNS       ");
    print_dns(status);
    print("\nTraffic   ");
    print_number(status->received);
    print(" frames in (");
    print_number(status->received_bytes);
    print(" bytes), ");
    print_number(status->sent);
    print(" out (");
    print_number(status->sent_bytes);
    print(" bytes), ");
    print_number(status->dropped);
    print(" dropped\n");
}

static void print_ip(const net_ip_t *ip)
{
    char text[NET_IP_TEXT];
    net_format_ip(ip, text);
    print(text);
}

/* The IPv6 part: nothing from a driver that has none */
static void print_status6(void)
{
    static net_status6_t six;
    memset(&six, 0, sizeof(six));
    six.header.type = NET_STATUS6;
    if (net_call(&six, sizeof(net_header_t), &six, sizeof(six), 3000) != (int32_t)sizeof(six))
        return;
    print("IPv6      ");
    if (!six.enabled)
    {
        print("off (IPV6=OFF in " NET_SETTINGS_PATH ")\n");
        return;
    }
    if (!six.count)
        print("none: the cable is out");
    for (uint32_t i = 0; i < six.count && i < NET_ADDRESS6_LIMIT; ++i)
    {
        const net_address6_t *a = &six.addresses[i];
        if (i)
            print("\n          ");
        print_ip(&a->address);
        app_api->putc('/');
        print_number(a->prefix_bits);
        if (a->state == NET_ADDRESS6_TENTATIVE)
            print(", being checked");
        else if (a->state == NET_ADDRESS6_DUPLICATE)
            print(", in use by another computer: not used");
        else if (a->state == NET_ADDRESS6_DEPRECATED)
            print(", deprecated");
        if (!a->automatic)
            print(", link-local");
        else if (a->valid_seconds != 0xFFFFFFFFu)
        {
            print(", from the router, ");
            print_number(a->valid_seconds);
            print(" s left");
        }
    }
    print("\nRouter6   ");
    if (!net_ip_empty(&six.router))
    {
        print_ip(&six.router);
        print(", ");
        print_number(six.router_seconds);
        print(" s left");
    }
    else
        print("none");
    print("\nDNS6      ");
    if (net_ip_empty(&six.dns[0]))
        print("none");
    for (unsigned i = 0; i < NET_DNS_SERVERS && !net_ip_empty(&six.dns[i]); ++i)
    {
        if (i)
            print(", ");
        if (six.dns_port[i] != 53)
            app_api->putc('[');
        print_ip(&six.dns[i]);
        if (six.dns_port[i] != 53)
        {
            print("]:");
            print_number(six.dns_port[i]);
        }
    }
    print("\nTraffic6  ");
    print_number(six.received);
    print(" packets in, ");
    print_number(six.sent);
    print(" out\n");
}

static int32_t status(net_status_t *status, uint32_t type)
{
    status->header.type = type;
    return net_call(status, sizeof(net_header_t), status, sizeof(*status), 3000);
}

static int show_neighbours(void)
{
    static net_neighbours_t table;
    table.header.type = NET_NEIGHBOURS;
    int32_t got = net_call(&table, sizeof(net_header_t), &table, sizeof(table), 3000);
    if (got < 0)
        return failed(got);
    print("ADDRESS          MAC\n");
    for (uint32_t i = 0; i < table.count && i < NET_NEIGHBOUR_LIMIT; ++i)
    {
        char address[16];
        char mac[18];
        net_format_address(table.entries[i].address, address);
        print(address);
        for (unsigned width = 0; width < 17; ++width)
            if (width >= 15 || !address[width])
                app_api->putc(' ');
        net_format_mac(table.entries[i].mac, mac);
        print(table.entries[i].known ? mac : "(asking)");
        app_api->putc('\n');
    }
    if (!table.count)
        print("(none)\n");
    return 0;
}

/* Saves the settings as net_settings_rewrite does and says why when it cannot. */
static bool rewrite(const char *const *keys, const char *added)
{
    fat32_result_t result = net_settings_rewrite(keys, added);
    if (result == FAT32_PERMISSION)
        print("Network settings change only when net is typed at the system shell prompt.\n"
              "The Internet page of Setup on the desktop changes them too.\n");
    else if (result != FAT32_OK)
        print("net: cannot save " NET_SETTINGS_PATH ".\n");
    return result == FAT32_OK;
}

/* A DHCP server gets a few seconds to answer. */
static int show_when_ready(net_status_t *now)
{
    int32_t got;
    for (unsigned i = 0; i < 20 && now->dhcp && now->state == NET_STATE_NO_ADDRESS; ++i)
    {
        app_api->sleep(250);
        if ((got = status(now, NET_STATUS)) < 0)
            return failed(got);
    }
    print_status(now);
    print_status6();
    return 0;
}

/* The server answers a renewal with a longer lease; without a lease the address is asked for
   again. */
static int wait_for_renewal(uint32_t lease_before)
{
    static net_status_t now;
    for (unsigned i = 0; i < 20; ++i)
    {
        int32_t got = status(&now, NET_STATUS);
        if (got < 0)
            return failed(got);
        if (now.state != NET_STATE_READY || now.lease_seconds > lease_before)
            break;
        app_api->sleep(100);
    }
    return show_when_ready(&now);
}

/* The driver reads the settings again. */
static int reload(void)
{
    static net_status_t now;
    int32_t got = status(&now, NET_RELOAD);
    return got < 0 ? failed(got) : show_when_ready(&now);
}

static void append(char *line, uint32_t *length, const char *text)
{
    while (*text && *length + 1 < 128)
        line[(*length)++] = *text++;
    line[*length] = '\0';
}

static int set_static(unsigned count, char **words)
{
    if (count < 2 || count > 3 || !net_valid_address_bits(words[0]) || !net_valid_gateway(words[1]) ||
        (count == 3 && !net_valid_dns(words[2])))
    {
        print("Usage: net static ADDRESS/BITS GATEWAY [DNS[,DNS]], such as net static 10.0.2.15/24 10.0.2.2\n");
        return 1;
    }
    /* Without DNS servers the old DNS line stays. */
    static const char *const keys[] = {"MODE", "ADDRESS", "GATEWAY", "DNS", 0};
    static const char *const keep_dns[] = {"MODE", "ADDRESS", "GATEWAY", 0};
    char lines[128];
    uint32_t length = 0;
    append(lines, &length, "MODE=STATIC\nADDRESS=");
    append(lines, &length, words[0]);
    append(lines, &length, "\nGATEWAY=");
    append(lines, &length, words[1]);
    append(lines, &length, "\n");
    if (count == 3)
    {
        append(lines, &length, "DNS=");
        append(lines, &length, words[2]);
        append(lines, &length, "\n");
    }
    return rewrite(count == 3 ? keys : keep_dns, lines) ? reload() : 1;
}

static int set_dns(const char *servers)
{
    static const char *const keys[] = {"DNS", 0};
    if (same(servers, "auto"))
        return rewrite(keys, "") ? reload() : 1;
    if (!net_valid_dns(servers))
    {
        print("Usage: net dns ADDRESS[:PORT][,ADDRESS[:PORT]] or net dns auto; IPv6 with a port as [ADDRESS]:PORT\n");
        return 1;
    }
    char line[128];
    uint32_t length = 0;
    append(line, &length, "DNS=");
    append(line, &length, servers);
    append(line, &length, "\n");
    return rewrite(keys, line) ? reload() : 1;
}

static void usage(void)
{
    print("Usage: net                    show the network\n"
          "       net arp                list the neighbours on the local network\n"
          "       net dhcp               take the address from a DHCP server\n"
          "       net static ADDRESS/BITS GATEWAY [DNS]   use a fixed address\n"
          "       net dns SERVERS|auto   name servers, ADDRESS[:PORT] or [IPv6]:PORT, up to two\n"
          "       net ipv6 on|off        IPv6 addresses from the router (on by default)\n"
          "       net renew              ask the DHCP server again\n");
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 10)
        return -1;
    app_bind(api);
    static char line[256];
    char *words[WORD_LIMIT];
    unsigned count = 0;
    const char *source = api->command_line ? api->command_line : "";
    unsigned length = 0;
    while (source[length] && length + 1 < sizeof(line))
    {
        line[length] = source[length];
        ++length;
    }
    line[length] = '\0';
    /* The first word is the program's name. */
    for (char *c = line; *c && count <= WORD_LIMIT;)
    {
        while (*c == ' ' || *c == '\t')
            *c++ = '\0';
        if (!*c)
            break;
        if (count < WORD_LIMIT)
            words[count] = c;
        ++count;
        while (*c && *c != ' ' && *c != '\t')
            ++c;
    }
    if (count > WORD_LIMIT)
    {
        usage();
        return 1;
    }
    char **args = words + 1;
    unsigned argc = count ? count - 1 : 0;
    if (!argc)
    {
        static net_status_t now;
        int32_t got = status(&now, NET_STATUS);
        if (got < 0)
            return failed(got);
        print_status(&now);
        print_status6();
        return 0;
    }
    if (same(args[0], "ipv6") && argc == 2 && (same(args[1], "on") || same(args[1], "off")))
    {
        static const char *const keys[] = {"IPV6", 0};
        return rewrite(keys, same(args[1], "on") ? "IPV6=ON\n" : "IPV6=OFF\n") ? reload() : 1;
    }
    if (same(args[0], "arp") && argc == 1)
        return show_neighbours();
    if (same(args[0], "dhcp") && argc == 1)
    {
        static const char *const keys[] = {"MODE", "ADDRESS", "GATEWAY", 0};
        return rewrite(keys, "MODE=DHCP\n") ? reload() : 1;
    }
    if (same(args[0], "static") && argc >= 2)
        return set_static(argc - 1, args + 1);
    if (same(args[0], "dns") && argc == 2)
        return set_dns(args[1]);
    if (same(args[0], "renew") && argc == 1)
    {
        static net_status_t before;
        int32_t got = status(&before, NET_STATUS);
        if (got < 0)
            return failed(got);
        net_header_t request = {.type = NET_RENEW};
        got = net_call(&request, sizeof(request), &request, sizeof(request), 3000);
        if (got == NET_INVALID)
        {
            print("net renew works only with MODE=DHCP; type net dhcp first.\n");
            return 1;
        }
        if (got < 0)
            return failed(got);
        return wait_for_renewal(before.state == NET_STATE_READY ? before.lease_seconds : 0);
    }
    usage();
    return 1;
}
