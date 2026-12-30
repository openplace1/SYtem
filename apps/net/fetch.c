#include "runtime.h"
#include "lib/heap.h"
#include "net/http.h"
#include "shell/shell_internal.h"

/* fetch [-h] ADDRESS [FILE]: gets an address over HTTP. A text answer is printed, with UTF-8
   shown in the characters the console has; FILE keeps the answer as it came. -h shows the
   status line, the headers and the redirects too. An ELF program, so answers up to 8 MiB fit
   into its heap. */

#define BODY_LIMIT (8u * 1024u * 1024u)
#define CHUNK 200u

static bool show_headers;

static void print(const char *text)
{
    app_api->print(text);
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

static uint32_t length_of(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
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

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool contains(const char *text, const char *word)
{
    for (; *text; ++text)
    {
        unsigned i = 0;
        while (word[i] && lower(text[i]) == word[i])
            ++i;
        if (!word[i])
            return true;
    }
    return false;
}

/* Characters of code page 437 above 127, by their Unicode numbers; box drawing is left out. */
static const uint16_t cp437_high[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA,          0x00EB,
    0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6,          0x00F4,
    0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3,          0x00A5,
    0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA,          0x00BA,
    0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB, [0x60] = 0x03B1, 0x00DF,
    0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9,          0x03B4,
    0x221E, 0x03C6, 0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320,          0x2321,
    0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0};

/* Letters with marks the console lacks become their plain letters. */
static const char *plain_letter(uint32_t code)
{
    static const struct
    {
        uint16_t code;
        char text[4];
    } table[] = {{0x0104, "A"},   {0x0105, "a"}, {0x0106, "C"},   {0x0107, "c"},  {0x0118, "E"},
                 {0x0119, "e"},   {0x0141, "L"}, {0x0142, "l"},   {0x0143, "N"},  {0x0144, "n"},
                 {0x00D3, "O"},   {0x015A, "S"}, {0x015B, "s"},   {0x0179, "Z"},  {0x017A, "z"},
                 {0x017B, "Z"},   {0x017C, "z"}, {0x00A0, " "},   {0x2013, "-"},  {0x2014, "-"},
                 {0x2018, "'"},   {0x2019, "'"}, {0x201C, "\""},  {0x201D, "\""}, {0x201E, "\""},
                 {0x2026, "..."}, {0x2022, "*"}, {0x00A9, "(c)"}, {0x2212, "-"},  {0x00D7, "x"}};
    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); ++i)
        if (table[i].code == code)
            return table[i].text;
    return 0;
}

/* Prints text in pieces the print call takes, turning UTF-8 into what the console shows. */
static void print_text(const uint8_t *text, uint32_t size)
{
    char chunk[CHUNK + 8];
    uint32_t used = 0;
    for (uint32_t i = 0; i < size;)
    {
        uint32_t code = text[i];
        uint32_t length = 1;
        if (code >= 0xC0u && code < 0xF8u)
        {
            uint32_t extra = code >= 0xF0u ? 3u : code >= 0xE0u ? 2u : 1u;
            uint32_t value = code & (0x3Fu >> extra);
            bool valid = i + extra < size;
            for (uint32_t k = 1; valid && k <= extra; ++k)
            {
                valid = (text[i + k] & 0xC0u) == 0x80u;
                value = value << 6 | (text[i + k] & 0x3Fu);
            }
            if (valid)
            {
                code = value;
                length = 1 + extra;
            }
        }
        i += length;
        if (code == '\r')
            continue;
        if (code == '\t')
            code = ' ';
        if (code == '\n' || (code >= ' ' && code < 0x7F))
            chunk[used++] = (char)code;
        else
        {
            const char *plain = plain_letter(code);
            char byte = '?';
            for (unsigned k = 0; k < 128 && !plain; ++k)
                if (cp437_high[k] == code && code >= 0xA0u)
                    byte = (char)(0x80u + k);
            if (plain)
                while (*plain)
                    chunk[used++] = *plain++;
            else
                chunk[used++] = byte;
        }
        if (used >= CHUNK)
        {
            chunk[used] = '\0';
            print(chunk);
            used = 0;
        }
    }
    chunk[used] = '\0';
    print(chunk);
}

static void print_url(const http_url_t *url)
{
    static char text[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
    http_format_url(url, text, sizeof(text));
    print_text((const uint8_t *)text, length_of(text));
}

static void redirected(const http_url_t *url)
{
    print("Redirected to ");
    print_url(url);
    print("\n");
}

static bool is_text(const http_response_t *response)
{
    char type[96];
    if (http_header(response, "Content-Type", type, sizeof(type)))
        return contains(type, "text/") || contains(type, "json") || contains(type, "xml") ||
               contains(type, "javascript");
    for (uint32_t i = 0; i < response->body_size && i < 1024u; ++i)
        if (!response->body[i])
            return false;
    return true;
}

static const char *file_error(fat32_result_t result)
{
    switch (result)
    {
    case FAT32_NOT_FOUND:
        return "the folder does not exist";
    case FAT32_NO_SPACE:
        return "the disk is full";
    case FAT32_INVALID_NAME:
        return "invalid file name";
    case FAT32_IS_DIRECTORY:
        return "it is a folder";
    case FAT32_PERMISSION:
        return "permission denied: protected system file";
    case FAT32_READ_ONLY:
        return "the disk is read-only";
    default:
        return "the file cannot be written";
    }
}

static int usage(void)
{
    print("Usage: fetch [-h] ADDRESS [FILE], such as fetch https://example.com or fetch "
          "http://10.0.2.2/a.txt A.TXT\n");
    return 1;
}

int main(int argc, char **argv)
{
    int first = 1;
    if (argc > 1 && same(argv[1], "-h"))
    {
        show_headers = true;
        first = 2;
    }
    int count = argc - first;
    if (count < 1 || count > 2)
        return usage();
    const char *address = argv[first];
    static char path[SHELL_PATH_MAX];
    if (count == 2 && !path_resolve(argv[first + 1], path))
    {
        print("fetch: the file name is too long.\n");
        return 1;
    }
    static http_url_t url;
    if (!http_parse_url(address, &url))
    {
        print("fetch: ");
        print_text((const uint8_t *)address, length_of(address));
        print(": ");
        print(http_error(HTTP_BAD_URL));
        print(".\n");
        return 1;
    }
    http_user_agent = "SYtem-fetch/1.0";
    static http_response_t response;
    int32_t result = http_fetch(&url, BODY_LIMIT, &response, show_headers ? redirected : 0);
    if (result < 0)
    {
        print("fetch: ");
        print_url(&url);
        print(": ");
        print(http_error(result));
        print(".\n");
        return 1;
    }
    if (show_headers)
        print_text((const uint8_t *)response.headers, response.headers_size);
    if (response.status < 200 || response.status > 299)
    {
        /* The reason follows the version and the code in the status line. */
        const char *reason = response.headers;
        while (*reason && *reason != ' ')
            ++reason;
        uint32_t length = 0;
        while (reason[length] && reason[length] != '\r' && reason[length] != '\n')
            ++length;
        print("fetch: ");
        print_url(&url);
        print(": the server answered");
        print_text((const uint8_t *)reason, length);
        print(".\n");
        return 1;
    }
    if (count == 2)
    {
        fat32_result_t written = app_api->write_file(
            path, response.body ? response.body : (const uint8_t *)"", response.body_size);
        if (written != FAT32_OK)
        {
            print("fetch: ");
            print(path);
            print(": ");
            print(file_error(written));
            print(".\n");
            return 1;
        }
        print("Saved ");
        print_number(response.body_size);
        print(" bytes to ");
        print(path);
        print(".\n");
        return 0;
    }
    if (!is_text(&response))
    {
        char type[64] = "no type";
        (void)http_header(&response, "Content-Type", type, sizeof(type));
        print("fetch: the answer is not text (");
        print(type);
        print(", ");
        print_number(response.body_size);
        print(" bytes); give a file name to save it.\n");
        return 1;
    }
    print_text(response.body, response.body_size);
    if (response.body_size && response.body[response.body_size - 1] != '\n')
        print("\n");
    return 0;
}
