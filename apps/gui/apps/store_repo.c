#include "store_repo.h"

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool starts_nocase(const char *text, const char *prefix)
{
    for (; *prefix; ++text, ++prefix)
        if (lower(*text) != lower(*prefix))
            return false;
    return true;
}

static bool same_nocase(const char *a, const char *b)
{
    for (; *a && *b; ++a, ++b)
        if (lower(*a) != lower(*b))
            return false;
    return *a == *b;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* count bytes from 2 * count hexadecimal digits ending at a blank or the end */
static bool parse_hex(const char *hex, uint8_t *out, unsigned count, const char **end)
{
    for (unsigned k = 0; k < count; ++k)
    {
        int high = hex_digit(hex[2 * k]), low = high < 0 ? -1 : hex_digit(hex[2 * k + 1]);
        if (low < 0)
            return false;
        out[k] = (uint8_t)(high << 4 | low);
    }
    char after = hex[2 * count];
    if (after && after != ' ' && after != '\t' && after != '\r' && after != '\n')
        return false;
    if (end)
        *end = hex + 2 * count;
    return true;
}

bool store_plain_name(const char *name, bool extension)
{
    unsigned i = 0;
    while (name[i] && name[i] != '.')
    {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') || ++i > 8)
            return false;
    }
    if (!i || !extension)
        return i && !name[i];
    if (name[i] != '.')
        return false;
    unsigned dot = ++i;
    while (name[i])
    {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) || i - dot >= 3)
            return false;
        ++i;
    }
    return i > dot;
}

static const char *skip_blanks(const char *at)
{
    while (*at == ' ' || *at == '\t')
        ++at;
    return at;
}

/* the next word into out (capacity bytes); false when it does not fit */
static bool word(const char **at, char *out, unsigned capacity)
{
    const char *from = skip_blanks(*at);
    unsigned n = 0;
    for (; from[n] && from[n] != ' ' && from[n] != '\t' && from[n] != '\r' && from[n] != '\n'; ++n)
        if (n + 1 >= capacity)
            return false;
        else
            out[n] = from[n];
    out[n] = '\0';
    *at = from + n;
    return true;
}

bool store_repo_parse(const char *line, store_repo_t *repo)
{
    *repo = (store_repo_t){0};
    const char *at = line;
    unsigned n = 0;
    while (at[n] && at[n] != '=')
        ++n;
    if (line[0] == '#' || !at[n] || !n || n >= sizeof(repo->name))
        return false;
    for (unsigned i = 0; i < n; ++i)
        repo->name[i] = line[i];
    at = skip_blanks(line + n + 1);
    if (!word(&at, repo->url, sizeof(repo->url) - 1) || !starts_nocase(repo->url, "https://") || !repo->url[8])
        return false;
    unsigned length = 0;
    while (repo->url[length])
        ++length;
    if (repo->url[length - 1] != '/')
        repo->url[length] = '/', repo->url[length + 1] = '\0';
    at = skip_blanks(at);
    if (starts_nocase(at, "key="))
    {
        at += 4;
        if (!parse_hex(at, repo->key, STORE_KEY_SIZE, &at) || repo->key[0] != 0x04)
            return false;
        repo->has_key = true;
        at = skip_blanks(at);
    }
    while (*at == '\r' || *at == '\n')
        ++at;
    return !*at;
}

static bool parse_number(const char *at, uint64_t *value)
{
    uint64_t v = 0;
    unsigned digits = 0;
    for (; *at >= '0' && *at <= '9'; ++at, ++digits)
    {
        if (v > (UINT64_MAX - 9u) / 10u)
            return false;
        v = v * 10u + (uint64_t)(*at - '0');
    }
    *value = v;
    return digits && (!*at || *at == ' ' || *at == '\r');
}

/* YYYY-MM-DD as YYYYMMDD */
static bool parse_date(const char *at, uint32_t *value)
{
    uint32_t v = 0;
    for (int i = 0; i < 10; ++i)
    {
        bool dash = i == 4 || i == 7;
        if (dash ? at[i] != '-' : (at[i] < '0' || at[i] > '9'))
            return false;
        if (!dash)
            v = v * 10u + (uint32_t)(at[i] - '0');
    }
    uint32_t month = v / 100u % 100u, day = v % 100u;
    *value = v;
    return month >= 1 && month <= 12 && day >= 1 && day <= 31 && (!at[10] || at[10] == ' ' || at[10] == '\r');
}

const char *store_index_check(const store_repo_t *repo, const uint8_t *index, uint32_t size, const uint8_t *signature,
                              uint32_t signature_size, uint64_t last_serial, uint32_t today, store_index_info_t *info)
{
    *info = (store_index_info_t){.format = 1};
    if (repo->has_key)
    {
        uint8_t digest[SHA256_SIZE];
        sha256(index, size, digest);
        if (!signature || !signature_size ||
            !ecdsa_verify(CURVE_P256, repo->key, STORE_KEY_SIZE, digest, SHA256_SIZE, signature, signature_size))
            return "the signature of its index is not its key's";
    }
    for (uint32_t at = 0; at < size;)
    {
        uint32_t end = at;
        while (end < size && index[end] != '\n')
            ++end;
        if (index[at] == '@')
        {
            char line[64];
            uint32_t n = end - at < sizeof(line) - 1 ? end - at : sizeof(line) - 1;
            for (uint32_t k = 0; k < n; ++k)
                line[k] = (char)index[at + k];
            line[n] = '\0';
            uint64_t value;
            if (starts_nocase(line, "@format "))
            {
                if (!parse_number(line + 8, &value) || value < 1 || value > 2)
                    return "its index has a format this SYStore does not know";
                info->format = (uint32_t)value;
            }
            else if (starts_nocase(line, "@serial "))
            {
                if (!parse_number(line + 8, &info->serial))
                    return "its index has a wrong @serial";
                info->has_serial = true;
            }
            else if (starts_nocase(line, "@expires "))
            {
                if (!parse_date(line + 9, &info->expires))
                    return "its index has a wrong @expires";
            }
            /* other @ lines are for later versions (docs/STORE.TXT) */
        }
        at = end + 1;
    }
    if (repo->has_key && (info->format < 2 || !info->has_serial))
        return "its index has no @format 2 and @serial";
    if (info->has_serial && info->serial < last_serial)
        return "its index is older than one this computer had (@serial)";
    if (info->expires && today && today > info->expires)
        return "its index has expired (@expires)";
    return 0;
}

bool store_entry_parse(const char *line, store_entry_t *entry)
{
    *entry = (store_entry_t){0};
    const char *at = skip_blanks(line);
    if (*at == '#' || *at == '@')
        return false;
    char sha[80];
    if (!word(&at, entry->id, sizeof(entry->id)) || !word(&at, entry->program, sizeof(entry->program)) ||
        !word(&at, sha, sizeof(sha)) || !store_plain_name(entry->id, false) || !store_plain_name(entry->program, true))
        return false;
    unsigned length = 0;
    while (entry->program[length])
        ++length;
    if (length < 5 || !same_nocase(entry->program + length - 4, ".BIN") || !parse_hex(sha, entry->program_sha, SHA256_SIZE, 0))
        return false;
    for (;;)
    {
        char item[100];
        at = skip_blanks(at);
        if (!*at || *at == '\r' || *at == '\n')
            break;
        if (!word(&at, item, sizeof(item)))
        {
            while (*at && *at != ' ' && *at != '\t' && *at != '\r' && *at != '\n')
                ++at; /* too long: left out */
            continue;
        }
        if (entry->files == STORE_FILES)
            continue;
        unsigned colon = 0;
        while (item[colon] && item[colon] != ':')
            ++colon;
        bool has_sha = item[colon] == ':';
        item[colon] = '\0';
        unsigned k = entry->files;
        if (colon >= sizeof(entry->file[0]) || !store_plain_name(item, true) ||
            (has_sha && !parse_hex(item + colon + 1, entry->file_sha[k], SHA256_SIZE, 0)))
            continue;
        for (unsigned i = 0; i <= colon; ++i)
            entry->file[k][i] = item[i];
        entry->file_has_sha[k] = has_sha;
        ++entry->files;
    }
    return true;
}

bool store_entry_sha(const store_entry_t *entry, const char *file, uint8_t sha[SHA256_SIZE])
{
    if (same_nocase(file, entry->program))
    {
        for (unsigned k = 0; k < SHA256_SIZE; ++k)
            sha[k] = entry->program_sha[k];
        return true;
    }
    for (unsigned i = 0; i < entry->files; ++i)
        if (entry->file_has_sha[i] && same_nocase(file, entry->file[i]))
        {
            for (unsigned k = 0; k < SHA256_SIZE; ++k)
                sha[k] = entry->file_sha[i][k];
            return true;
        }
    return false;
}

bool store_sha_same(const uint8_t *data, uint32_t size, const uint8_t sha[SHA256_SIZE])
{
    uint8_t digest[SHA256_SIZE];
    sha256(data, size, digest);
    uint8_t differ = 0;
    for (unsigned k = 0; k < SHA256_SIZE; ++k)
        differ |= (uint8_t)(digest[k] ^ sha[k]);
    return !differ;
}
