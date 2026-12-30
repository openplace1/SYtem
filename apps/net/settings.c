#include "net/settings.h"
#include "net/client.h"

#define SETTINGS_LIMIT 2048u

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* The value after "KEY=" at the start of a line, in any case; 0 for other lines. */
static const char *value_of(const char *line, const char *key)
{
    while (*key && upper(*line) == *key)
    {
        ++line;
        ++key;
    }
    return !*key && *line == '=' ? line + 1 : 0;
}

/* Copies a value without the blanks after it. */
static void copy_value(char *target, const char *value)
{
    unsigned length = 0;
    while (value[length] && length + 1 < NET_SETTING_CAPACITY)
    {
        target[length] = value[length];
        ++length;
    }
    while (length && (target[length - 1] == ' ' || target[length - 1] == '\t'))
        --length;
    target[length] = '\0';
}

void net_settings_read(net_settings_text_t *settings)
{
    static char text[SETTINGS_LIMIT];
    uint32_t size = 0;
    if (app_api->read_file(NET_SETTINGS_PATH, (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
        size = 0;
    text[size] = '\0';
    settings->dhcp = true;
    settings->address[0] = settings->gateway[0] = settings->dns[0] = '\0';
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        while (*line == ' ' || *line == '\t')
            ++line;
        const char *value;
        char mode[NET_SETTING_CAPACITY];
        if ((value = value_of(line, "MODE")))
        {
            copy_value(mode, value);
            const char *word = "STATIC";
            unsigned i = 0;
            while (word[i] && upper(mode[i]) == word[i])
                ++i;
            settings->dhcp = word[i] || mode[i];
        }
        else if ((value = value_of(line, "ADDRESS")))
            copy_value(settings->address, value);
        else if ((value = value_of(line, "GATEWAY")))
            copy_value(settings->gateway, value);
        else if ((value = value_of(line, "DNS")))
            copy_value(settings->dns, value);
        line = next;
    }
}

bool net_valid_address_bits(const char *text)
{
    uint32_t address, bits = 0;
    unsigned digits = 0;
    if (!net_parse_address(&text, &address) || !address || *text++ != '/')
        return false;
    for (; *text >= '0' && *text <= '9' && digits < 3; ++text, ++digits)
        bits = bits * 10u + (uint32_t)(*text - '0');
    return digits && !*text && bits >= 1 && bits <= 30;
}

bool net_valid_gateway(const char *text)
{
    uint32_t address;
    return net_parse_address(&text, &address) && !*text;
}

bool net_valid_dns(const char *text)
{
    for (unsigned i = 0; i < NET_DNS_SERVERS; ++i)
    {
        net_ip_t address;
        uint32_t v4 = 0;
        bool bracket = *text == '[';
        if (!net_parse_ip(&text, &address) || net_ip_empty(&address) ||
            (net_ip_v4(&address, &v4) && !v4))
            return false;
        /* IPv6 with a port goes in brackets: [fec0::3]:53 */
        if (*text == ':' && !bracket && !net_ip_v4(&address, 0))
            return false;
        if (*text == ':')
        {
            uint32_t port = 0;
            unsigned digits = 0;
            for (++text; *text >= '0' && *text <= '9' && digits < 6; ++text, ++digits)
                port = port * 10u + (uint32_t)(*text - '0');
            if (!digits || !port || port > 65535)
                return false;
        }
        if (*text != ',')
            return !*text;
        ++text;
    }
    return false;
}

fat32_result_t net_settings_rewrite(const char *const *keys, const char *added)
{
    static char old[SETTINGS_LIMIT];
    static char text[SETTINGS_LIMIT];
    uint32_t size = 0;
    if (app_api->read_file(NET_SETTINGS_PATH, (uint8_t *)old, sizeof(old) - 1, &size) != FAT32_OK)
        size = 0;
    old[size] = '\0';
    uint32_t length = 0;
    for (const char *line = old; *line;)
    {
        const char *end = line;
        while (*end && *end != '\n')
            ++end;
        bool dropped = false;
        for (unsigned k = 0; keys[k] && !dropped; ++k)
            dropped = value_of(line, keys[k]) != 0;
        if (!dropped)
            for (const char *c = line; c < end + (*end == '\n') && length + 1 < sizeof(text); ++c)
                text[length++] = *c;
        line = *end ? end + 1 : end;
    }
    if (length && text[length - 1] != '\n' && length + 1 < sizeof(text))
        text[length++] = '\n';
    for (const char *c = added; *c && length + 1 < sizeof(text); ++c)
        text[length++] = *c;
    fat32_result_t result = app_api->write_file(NET_SETTINGS_PATH, (const uint8_t *)text, length);
    if (result == FAT32_NOT_FOUND && app_api->create_file(NET_SETTINGS_PATH) == FAT32_OK)
        result = app_api->write_file(NET_SETTINGS_PATH, (const uint8_t *)text, length);
    return result;
}
