#include "runtime.h"
#include "net/client.h"

/* host NAME: the addresses of a name (AAAA and A records), and the real name behind an
   alias. */

static void print(const char *text)
{
    app_api->print(text);
}

static int usage(void)
{
    print("Usage: host NAME, such as host example.com\n");
    return 1;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 10)
        return -1;
    app_bind(api);
    static char name[NET_NAME_CAPACITY + 1];
    const char *source = api->command_line ? api->command_line : "";
    while (*source == ' ' || *source == '\t')
        ++source;
    while (*source && *source != ' ' && *source != '\t')
        ++source; /* the command's own name */
    while (*source == ' ' || *source == '\t')
        ++source;
    unsigned length = 0;
    for (; *source && *source != ' ' && *source != '\t'; ++source)
        if (length < NET_NAME_CAPACITY)
            name[length++] = *source;
    name[length] = '\0';
    while (*source == ' ' || *source == '\t')
        ++source;
    if (!length || *source)
        return usage();

    static net_resolve6_t answer;
    int32_t got = length < NET_NAME_CAPACITY ? net_resolve6(name, &answer) : NET_NOT_FOUND;
    if (got < 0)
    {
        print("host: ");
        print(name);
        print(": ");
        print(net_error(got));
        print(".\n");
        return 1;
    }
    const char *owner = name;
    if (answer.canonical[0])
    {
        print(name);
        print(" is an alias for ");
        print(answer.canonical);
        print(".\n");
        owner = answer.canonical;
    }
    /* IPv4 first, as other systems list them */
    for (unsigned pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < answer.count && i < NET_RESOLVE6_LIMIT; ++i)
        {
            bool four = pass == 0;
            if (net_ip_v4(&answer.addresses[i], 0) != four)
                continue;
            char text[NET_IP_TEXT];
            net_format_ip(&answer.addresses[i], text);
            print(owner);
            print(four ? " has address " : " has IPv6 address ");
            print(text);
            print("\n");
        }
    return 0;
}
