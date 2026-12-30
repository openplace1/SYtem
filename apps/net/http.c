#include "http.h"
#include "lib/heap.h"
#include "lib/inflate.h"
#include "runtime.h"

#define CONNECT_MS 15000u
#define IDLE_MS 30000u
#define HEADERS_LIMIT 32768u
#define READ_SIZE 4096u
#define LINE_CAPACITY 256u

const char *http_user_agent = "SYtem/1.0";
const char *(*http_agent_of)(const http_url_t *url);

typedef struct
{
    http_connection_t *connection;
    uint8_t buffer[READ_SIZE];
    uint32_t start;
    uint32_t end;
    bool finished;
} reader_t;

typedef struct
{
    uint8_t *data;
    uint32_t size;
    uint32_t capacity;
} bytes_t;

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static uint32_t length_of(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

static bool starts_with(const char *text, const char *prefix)
{
    while (*prefix && lower(*text) == lower(*prefix))
    {
        ++text;
        ++prefix;
    }
    return !*prefix;
}

static bool append(bytes_t *bytes, const void *data, uint32_t size, uint32_t limit)
{
    if (size > limit - bytes->size)
        return false;
    if (bytes->size + size > bytes->capacity)
    {
        uint32_t capacity = bytes->capacity ? bytes->capacity : 4096u;
        while (capacity < bytes->size + size)
            capacity = capacity > 0x40000000u ? bytes->size + size : capacity * 2u;
        uint8_t *grown = heap_resize(bytes->data, capacity);
        if (!grown)
            return false;
        bytes->data = grown;
        bytes->capacity = capacity;
    }
    memcpy(bytes->data + bytes->size, data, size);
    bytes->size += size;
    return true;
}

/* Characters a request line may not carry are sent as %XX. */
static bool plain(uint8_t c)
{
    return c > ' ' && c < 0x7F && c != '"' && c != '<' && c != '>' && c != '\\' && c != '^' &&
           c != '`' && c != '{' && c != '|' && c != '}';
}

static bool put_path(http_url_t *url, uint32_t *length, char c)
{
    if (*length + 1 >= HTTP_PATH_CAPACITY)
        return false;
    url->path[(*length)++] = c;
    url->path[*length] = '\0';
    return true;
}

static bool copy_path(http_url_t *url, const char *text)
{
    uint32_t length = 0;
    url->path[0] = '\0';
    if (*text != '/' && !put_path(url, &length, '/'))
        return false;
    for (; *text && *text != '#'; ++text)
    {
        uint8_t c = (uint8_t)*text;
        if (plain(c))
        {
            if (!put_path(url, &length, (char)c))
                return false;
        }
        else if (!put_path(url, &length, '%') ||
                 !put_path(url, &length, "0123456789ABCDEF"[c >> 4]) ||
                 !put_path(url, &length, "0123456789ABCDEF"[c & 15u]))
            return false;
    }
    return true;
}

/* host[:port] up to the path; false for addresses with a user name. An IPv6 address stays
   in brackets in url->host, as Host: and origins want it, written the short way. */
static bool parse_authority(const char **text, http_url_t *url)
{
    const char *c = *text;
    uint32_t length = 0;
    if (*c == '[')
    {
        net_ip_t ip;
        uint32_t v4;
        if (!net_parse_ip(&c, &ip) || net_ip_v4(&ip, &v4))
            return false;
        char written[NET_IP_TEXT];
        net_format_ip(&ip, written);
        url->host[length++] = '[';
        for (const char *w = written; *w; ++w)
            url->host[length++] = *w;
        url->host[length++] = ']';
    }
    bool bracketed = length != 0;
    while (!bracketed && *c && *c != '/' && *c != '?' && *c != '#' && *c != ':')
    {
        char letter = lower(*c);
        if (!((letter >= 'a' && letter <= 'z') || (letter >= '0' && letter <= '9') ||
              letter == '-' || letter == '.' || letter == '_') ||
            length + 1 >= NET_NAME_CAPACITY)
            return false;
        url->host[length++] = letter;
        ++c;
    }
    url->host[length] = '\0';
    if (!length)
        return false;
    if (*c == ':')
    {
        uint32_t port = 0;
        unsigned digits = 0;
        for (++c; *c >= '0' && *c <= '9' && digits < 6; ++c, ++digits)
            port = port * 10u + (uint32_t)(*c - '0');
        if (!digits || !port || port > 65535u)
            return false;
        url->port = (uint16_t)port;
    }
    if (*c && *c != '/' && *c != '?' && *c != '#')
        return false;
    *text = c;
    return true;
}

bool http_parse_url(const char *text, http_url_t *url)
{
    while (*text == ' ')
        ++text;
    http_url_t parsed = {.port = 80};
    if (starts_with(text, "https://"))
    {
        parsed.secure = true;
        parsed.port = 443;
        text += 8;
    }
    else if (starts_with(text, "http://"))
        text += 7;
    else if (text[0] == '/' && text[1] == '/')
        text += 2;
    else
    {
        /* Another scheme, such as mailto: or ftp://, is not for HTTP. */
        for (const char *c = text; *c && *c != '/' && *c != '?' && *c != '#'; ++c)
            if (*c == ':' && (c[1] == '/' || !(c[1] >= '0' && c[1] <= '9')))
                return false;
    }
    if (!parse_authority(&text, &parsed) || !copy_path(&parsed, text))
        return false;
    *url = parsed;
    return true;
}

/* Removes . and .. segments from the path before its query (RFC 3986, 5.2.4). */
static void remove_dots(char *path)
{
    const char *query = path;
    while (*query && *query != '?')
        ++query;
    static char result[HTTP_PATH_CAPACITY];
    uint32_t out = 0;
    bool trailing = false;
    for (const char *in = path; in < query;)
    {
        /* in points at a slash; the segment runs to the next one. */
        const char *segment = in + 1;
        const char *next = segment;
        while (next < query && *next != '/')
            ++next;
        uint32_t length = (uint32_t)(next - segment);
        bool last = next == query;
        if (length == 1 && segment[0] == '.')
            trailing = last;
        else if (length == 2 && segment[0] == '.' && segment[1] == '.')
        {
            while (out > 0 && result[--out] != '/')
                ;
            trailing = last;
        }
        else
        {
            result[out++] = '/';
            for (uint32_t i = 0; i < length; ++i)
                result[out++] = segment[i];
            trailing = false;
        }
        in = next;
    }
    if (trailing || !out)
        result[out++] = '/';
    for (const char *c = query; *c; ++c)
        result[out++] = *c;
    result[out] = '\0';
    for (uint32_t i = 0; i <= out; ++i)
        path[i] = result[i];
}

bool http_join_url(const http_url_t *base, const char *reference, http_url_t *url)
{
    while (*reference == ' ')
        ++reference;
    if (starts_with(reference, "http://") || starts_with(reference, "https://"))
        return http_parse_url(reference, url);
    for (const char *c = reference; *c && *c != '/' && *c != '?' && *c != '#'; ++c)
        if (*c == ':')
            return false; /* another scheme */
    http_url_t joined = *base;
    if (reference[0] == '/' && reference[1] == '/')
    {
        const char *text = reference + 2;
        joined.port = base->secure ? 443 : 80;
        if (!parse_authority(&text, &joined) || !copy_path(&joined, text))
            return false;
        *url = joined;
        return true;
    }
    static char combined[HTTP_PATH_CAPACITY];
    uint32_t length = 0;
    if (!*reference || *reference == '#')
    {
        *url = joined;
        return true;
    }
    if (*reference == '?')
    {
        while (base->path[length] && base->path[length] != '?')
        {
            combined[length] = base->path[length];
            ++length;
        }
    }
    else if (*reference != '/')
    {
        uint32_t directory = 0;
        for (uint32_t i = 0; base->path[i] && base->path[i] != '?'; ++i)
            if (base->path[i] == '/')
                directory = i + 1;
        for (; length < directory; ++length)
            combined[length] = base->path[length];
    }
    for (const char *c = reference; *c && *c != '#'; ++c)
    {
        if (length + 1 >= HTTP_PATH_CAPACITY)
            return false;
        combined[length++] = *c;
    }
    combined[length] = '\0';
    if (!copy_path(&joined, combined))
        return false;
    remove_dots(joined.path);
    *url = joined;
    return true;
}

static void put_text(char *text, uint32_t capacity, uint32_t *length, const char *part)
{
    while (*part && *length + 1 < capacity)
        text[(*length)++] = *part++;
    text[*length] = '\0';
}

/* host or host:port when the port is not the scheme's own. */
static void put_host(char *text, uint32_t capacity, uint32_t *length, const http_url_t *url)
{
    put_text(text, capacity, length, url->host);
    if (url->port == (url->secure ? 443 : 80))
        return;
    char port[8] = ":";
    char digits[6];
    unsigned count = 0;
    for (uint32_t value = url->port; value; value /= 10u)
        digits[count++] = (char)('0' + value % 10u);
    for (unsigned i = 0; i < count; ++i)
        port[1 + i] = digits[count - 1 - i];
    port[1 + count] = '\0';
    put_text(text, capacity, length, port);
}

void http_format_url(const http_url_t *url, char *text, uint32_t capacity)
{
    uint32_t length = 0;
    text[0] = '\0';
    put_text(text, capacity, &length, url->secure ? "https://" : "http://");
    put_host(text, capacity, &length, url);
    put_text(text, capacity, &length, url->path);
}

int32_t http_open(const http_url_t *url, http_connection_t *connection)
{
    *connection = (http_connection_t){0};
    /* IPv6 and IPv4 addresses of the name, tried in turn (net_tcp_connect) */
    int32_t result = net_tcp_connect(url->host, url->port, CONNECT_MS, &connection->socket, 0);
    if (result >= 0 && url->secure)
        result = tls_start(connection->socket, url->host, IDLE_MS, &connection->tls);
    if (result < 0)
        http_close(connection);
    return result;
}

void http_close(http_connection_t *connection)
{
    tls_close(connection->tls);
    if (connection->socket)
        net_tcp_close(connection->socket);
    *connection = (http_connection_t){0};
}

/* Reading the answer */

static int32_t fill(reader_t *reader)
{
    if (reader->finished)
        return 0;
    if (reader->start == reader->end)
        reader->start = reader->end = 0;
    if (reader->end == READ_SIZE)
        return HTTP_BAD_ANSWER;
    http_connection_t *connection = reader->connection;
    int32_t got = connection->tls
                      ? tls_receive(connection->tls, reader->buffer + reader->end,
                                    READ_SIZE - reader->end, IDLE_MS)
                      : net_tcp_receive(connection->socket, reader->buffer + reader->end,
                                        READ_SIZE - reader->end, IDLE_MS);
    if (got < 0)
        return got;
    if (!got)
        reader->finished = true;
    reader->end += (uint32_t)got;
    return got;
}

/* Copies one line without its line end; lines that are too long are cut. Returns its length,
   or an error; at the end of the data without a line, HTTP_BAD_ANSWER. */
static int32_t read_line(reader_t *reader, char *line, uint32_t capacity, bytes_t *raw)
{
    uint32_t length = 0;
    for (;;)
    {
        while (reader->start < reader->end)
        {
            char c = (char)reader->buffer[reader->start++];
            if (raw && !append(raw, &c, 1, HEADERS_LIMIT))
                return HTTP_TOO_BIG;
            if (c == '\n')
            {
                if (length && line[length - 1] == '\r')
                    --length;
                line[length] = '\0';
                return (int32_t)length;
            }
            if (length + 1 < capacity)
                line[length++] = c;
        }
        int32_t got = fill(reader);
        if (got < 0)
            return got;
        if (!got)
            return HTTP_BAD_ANSWER;
    }
}

/* Takes count bytes, or everything until the end when count is ~0u. */
static int32_t read_bytes(reader_t *reader, uint32_t count, bytes_t *body, uint32_t limit)
{
    bool until_end = count == ~0u;
    while (count)
    {
        if (reader->start == reader->end)
        {
            int32_t got = fill(reader);
            if (got < 0)
                return got;
            if (!got)
                return until_end ? 0 : HTTP_BAD_ANSWER;
        }
        uint32_t part = reader->end - reader->start;
        if (!until_end && part > count)
            part = count;
        if (part > limit - body->size)
            return HTTP_TOO_BIG;
        if (!append(body, reader->buffer + reader->start, part, limit))
            return HTTP_NO_MEMORY;
        reader->start += part;
        if (!until_end)
            count -= part;
    }
    return 0;
}

static bool parse_number(const char *text, uint32_t base, uint32_t *value)
{
    uint32_t result = 0;
    unsigned digits = 0;
    for (;; ++text, ++digits)
    {
        char c = lower(*text);
        uint32_t digit;
        if (c >= '0' && c <= '9')
            digit = (uint32_t)(c - '0');
        else if (base == 16 && c >= 'a' && c <= 'f')
            digit = (uint32_t)(c - 'a' + 10);
        else
            break;
        if (result > (0xFFFFFFFFu - digit) / base)
            return false;
        result = result * base + digit;
    }
    *value = result;
    return digits > 0;
}

static int32_t read_chunks(reader_t *reader, bytes_t *body, uint32_t limit)
{
    char line[LINE_CAPACITY];
    for (;;)
    {
        int32_t got = read_line(reader, line, sizeof(line), 0);
        if (got < 0)
            return got;
        uint32_t size;
        if (!parse_number(line, 16, &size))
            return HTTP_BAD_ANSWER;
        if (!size)
            break;
        got = read_bytes(reader, size, body, limit);
        if (got < 0)
            return got;
        got = read_line(reader, line, sizeof(line), 0);
        if (got != 0)
            return got < 0 ? got : HTTP_BAD_ANSWER;
    }
    /* Trailer lines end with an empty one. */
    for (unsigned lines = 0; lines < 64; ++lines)
    {
        int32_t got = read_line(reader, line, sizeof(line), 0);
        if (got <= 0)
            return got == HTTP_BAD_ANSWER ? 0 : got;
    }
    return HTTP_BAD_ANSWER;
}

bool http_header(const http_response_t *response, const char *name, char *value, uint32_t capacity)
{
    uint32_t name_length = length_of(name);
    const char *text = response->headers;
    const char *end = text + response->headers_size;
    /* The first line is the status line. */
    while (text < end && *text != '\n')
        ++text;
    while (text < end)
    {
        ++text;
        const char *line_end = text;
        while (line_end < end && *line_end != '\n')
            ++line_end;
        if ((uint32_t)(line_end - text) > name_length && text[name_length] == ':')
        {
            bool same = true;
            for (uint32_t i = 0; i < name_length && same; ++i)
                same = lower(text[i]) == lower(name[i]);
            if (same)
            {
                const char *c = text + name_length + 1;
                while (c < line_end && (*c == ' ' || *c == '\t'))
                    ++c;
                uint32_t length = 0;
                while (c < line_end && *c != '\r' && length + 1 < capacity)
                    value[length++] = *c++;
                while (length && (value[length - 1] == ' ' || value[length - 1] == '\t'))
                    --length;
                value[length] = '\0';
                return true;
            }
        }
        text = line_end;
    }
    return false;
}

static bool contains_word(const char *text, const char *word)
{
    uint32_t length = length_of(word);
    for (; *text; ++text)
    {
        bool same = true;
        for (uint32_t i = 0; i < length && same; ++i)
            same = lower(text[i]) == lower(word[i]);
        if (same)
            return true;
    }
    return false;
}

static int32_t unpack(http_response_t *response, uint32_t limit)
{
    char encoding[64];
    if (!http_header(response, "Content-Encoding", encoding, sizeof(encoding)) ||
        starts_with(encoding, "identity") || !encoding[0])
        return 0;
    bool gzip = starts_with(encoding, "gzip") || starts_with(encoding, "x-gzip");
    if (!gzip && !starts_with(encoding, "deflate"))
        return HTTP_BAD_ENCODING;
    /* gzip tells the size; for the rest, a guess that covers what HTML and text pack to. */
    uint32_t size =
        gzip ? gzip_size(response->body, response->body_size) : response->body_size * 20u + 65536u;
    if (!gzip && (size > limit || response->body_size > limit / 20u))
        size = limit;
    if (gzip && !size && response->body_size)
        return HTTP_BAD_ENCODING;
    if (size > limit)
        return HTTP_TOO_BIG;
    uint8_t *output = heap_alloc(size ? size : 1);
    if (!output)
        return HTTP_NO_MEMORY;
    int32_t written = gzip ? gzip_unpack(response->body, response->body_size, output, size)
                           : zlib_unpack(response->body, response->body_size, output, size);
    if (written == INFLATE_BAD_DATA && !gzip)
    {
        /* Some servers send raw DEFLATE data without the zlib wrapper. */
        uint32_t used;
        written = inflate_raw(response->body, response->body_size, output, size, &used);
    }
    if (written < 0)
    {
        heap_free(output);
        return written == INFLATE_TOO_BIG ? HTTP_TOO_BIG : HTTP_BAD_ENCODING;
    }
    heap_free(response->body);
    response->body = output;
    response->body_size = (uint32_t)written;
    return 0;
}

static int32_t send_data(http_connection_t *connection, const void *data, uint32_t length)
{
    return connection->tls ? tls_send(connection->tls, data, length)
                           : net_tcp_send(connection->socket, data, length);
}

static bool has_header(const char *headers, const char *name)
{
    uint32_t length = length_of(name);
    for (const char *line = headers; line && *line;)
    {
        bool same = true;
        for (uint32_t i = 0; i < length && same; ++i)
            same = lower(line[i]) == lower(name[i]);
        if (same && line[length] == ':')
            return true;
        while (*line && *line != '\n')
            ++line;
        if (*line)
            ++line;
    }
    return false;
}

static int32_t send_request(http_connection_t *connection, const http_url_t *url,
                            const http_request_t *options, bool keep)
{
    const char *method = options && options->method ? options->method : "GET";
    const char *extra = options && options->headers ? options->headers : "";
    uint32_t body_size = options ? options->body_size : 0;
    uint32_t capacity = HTTP_PATH_CAPACITY + 600u + length_of(extra);
    char *request = heap_alloc(capacity);
    if (!request)
        return HTTP_NO_MEMORY;
    uint32_t length = 0;
    put_text(request, capacity, &length, method);
    put_text(request, capacity, &length, " ");
    put_text(request, capacity, &length, url->path);
    put_text(request, capacity, &length, " HTTP/1.1\r\nHost: ");
    put_host(request, capacity, &length, url);
    put_text(request, capacity, &length, "\r\nUser-Agent: ");
    const char *agent = http_agent_of ? http_agent_of(url) : 0;
    put_text(request, capacity, &length, agent ? agent : http_user_agent);
    put_text(request, capacity, &length, "\r\n");
    if (!has_header(extra, "Accept"))
        put_text(request, capacity, &length, "Accept: */*\r\n");
    put_text(request, capacity, &length, extra);
    if (body_size || (options && options->body))
    {
        char digits[12];
        unsigned count = 0;
        uint32_t value = body_size;
        do
            digits[count++] = (char)('0' + value % 10u);
        while (value /= 10u);
        char number[12];
        for (unsigned i = 0; i < count; ++i)
            number[i] = digits[count - 1 - i];
        number[count] = '\0';
        put_text(request, capacity, &length, "Content-Length: ");
        put_text(request, capacity, &length, number);
        put_text(request, capacity, &length, "\r\n");
    }
    put_text(request, capacity, &length, "Accept-Encoding: gzip\r\nConnection: ");
    put_text(request, capacity, &length, keep ? "keep-alive\r\n\r\n" : "close\r\n\r\n");
    int32_t result = send_data(connection, request, length);
    heap_free(request);
    if (result >= 0 && body_size)
        result = send_data(connection, options->body, body_size);
    return result;
}

/* keep asks the server to leave the connection open; reusable tells whether it did, and
   whether the answer ended where its length said, so that the next one starts clean. */
static int32_t get(http_connection_t *connection, const http_url_t *url,
                   const http_request_t *options, uint32_t limit, http_response_t *response,
                   bool keep, bool *reusable)
{
    *response = (http_response_t){0};
    *reusable = false;
    int32_t result = send_request(connection, url, options, keep);
    if (result < 0)
        return result;
    static reader_t reader;
    reader = (reader_t){.connection = connection};
    bytes_t headers = {0};
    char line[LINE_CAPACITY];
    /* Answers 100 to 199 only say more is coming. */
    do
    {
        headers.size = 0;
        result = read_line(&reader, line, sizeof(line), &headers);
        if (result < 0)
            break;
        uint32_t status;
        if (!starts_with(line, "HTTP/1.") || line[8] != ' ' ||
            !parse_number(line + 9, 10, &status) || status < 100 || status > 999)
        {
            result = HTTP_BAD_ANSWER;
            break;
        }
        response->status = status;
        while ((result = read_line(&reader, line, sizeof(line), &headers)) > 0)
            ;
    } while (result == 0 && response->status < 200);
    if (result < 0 || !append(&headers, "", 1, HEADERS_LIMIT + 1))
    {
        heap_free(headers.data);
        return result < 0 ? result : HTTP_NO_MEMORY;
    }
    response->headers = (char *)headers.data;
    response->headers_size = headers.size - 1;
    bytes_t body = {0};
    char value[64];
    uint32_t length;
    bool delimited = true;
    bool head = options && options->method && starts_with(options->method, "HEAD");
    if (response->status == 204 || response->status == 304 || head)
        result = 0;
    else if (http_header(response, "Transfer-Encoding", value, sizeof(value)) &&
             contains_word(value, "chunked"))
        result = read_chunks(&reader, &body, limit);
    else if (http_header(response, "Content-Length", value, sizeof(value)))
        result = parse_number(value, 10, &length) ? read_bytes(&reader, length, &body, limit)
                                                  : HTTP_BAD_ANSWER;
    else
    {
        delimited = false;
        result = read_bytes(&reader, ~0u, &body, limit);
    }
    response->body = body.data;
    response->body_size = body.size;
    *reusable = keep && result == 0 && delimited && reader.start == reader.end &&
                !reader.finished && starts_with(response->headers, "HTTP/1.1") &&
                !(http_header(response, "Connection", value, sizeof(value)) &&
                  contains_word(value, "close"));
    if (result == 0)
        result = unpack(response, limit);
    if (result < 0)
        http_free(response);
    return result;
}

int32_t http_get(http_connection_t *connection, const http_url_t *url, uint32_t limit,
                 http_response_t *response)
{
    bool reusable;
    return get(connection, url, 0, limit, response, false, &reusable);
}

void http_free(http_response_t *response)
{
    heap_free(response->headers);
    heap_free(response->body);
    *response = (http_response_t){0};
}

bool http_header_next(const http_response_t *response, const char *name, uint32_t *at, char *value,
                      uint32_t capacity)
{
    uint32_t name_length = length_of(name);
    const char *text = response->headers;
    const char *end = text + response->headers_size;
    const char *line = text + *at;
    if (!*at)
    {
        while (line < end && *line != '\n')
            ++line;
    }
    while (line < end)
    {
        if (*line == '\n')
            ++line;
        const char *line_end = line;
        while (line_end < end && *line_end != '\n')
            ++line_end;
        bool same = (uint32_t)(line_end - line) > name_length && line[name_length] == ':';
        for (uint32_t i = 0; i < name_length && same; ++i)
            same = lower(line[i]) == lower(name[i]);
        if (same)
        {
            const char *c = line + name_length + 1;
            while (c < line_end && (*c == ' ' || *c == '\t'))
                ++c;
            uint32_t length = 0;
            while (c < line_end && *c != '\r' && length + 1 < capacity)
                value[length++] = *c++;
            value[length] = '\0';
            *at = (uint32_t)(line_end - text);
            return true;
        }
        line = line_end;
    }
    *at = response->headers_size;
    return false;
}

void http_session_close(http_session_t *session)
{
    if (session->open)
        http_close(&session->connection);
    session->open = false;
}

bool http_session_serves(const http_session_t *session, const http_url_t *url)
{
    if (!session->open || session->secure != url->secure || session->port != url->port)
        return false;
    const char *a = session->host, *b = url->host;
    while (*a && lower(*a) == lower(*b))
        ++a, ++b;
    return !*a && !*b;
}

/* One request over the session's connection, or a new one to the server of url. */
static int32_t session_get(http_session_t *session, const http_url_t *url,
                           const http_request_t *options, uint32_t limit, http_response_t *response,
                           bool keep)
{
    if (session->open && !http_session_serves(session, url))
        http_session_close(session);
    for (;;)
    {
        bool reused = session->open, reusable = false;
        if (!session->open)
        {
            int32_t result = http_open(url, &session->connection);
            if (result < 0)
                return result;
            session->open = true;
            session->secure = url->secure;
            session->port = url->port;
            memcpy(session->host, url->host, sizeof(session->host));
        }
        int32_t result = get(&session->connection, url, options, limit, response, keep, &reusable);
        if (result < 0 || !reusable)
            http_session_close(session);
        /* A server may close a connection that waited; then the request goes again on a new
           one. Errors about the answer itself would only repeat. */
        if (result < 0 && reused && result != HTTP_TOO_BIG && result != HTTP_NO_MEMORY &&
            result != HTTP_BAD_ENCODING)
            continue;
        return result;
    }
}

static int32_t fetch(http_session_t *session, http_url_t *url, uint32_t limit,
                     http_response_t *response, void (*redirected)(const http_url_t *url),
                     bool keep)
{
    for (unsigned redirects = 0;; ++redirects)
    {
        int32_t result = session_get(session, url, 0, limit, response, keep);
        if (result < 0)
            return result;
        uint32_t status = response->status;
        static char location[HTTP_PATH_CAPACITY + NET_NAME_CAPACITY + 16u];
        if ((status != 301 && status != 302 && status != 303 && status != 307 && status != 308) ||
            !http_header(response, "Location", location, sizeof(location)))
            return 0;
        http_url_t next;
        if (!http_join_url(url, location, &next))
            return 0; /* the program sees the redirect it cannot follow */
        if (redirects == HTTP_REDIRECT_LIMIT)
        {
            http_free(response);
            return HTTP_REDIRECTS;
        }
        http_free(response);
        *url = next;
        if (redirected)
            redirected(url);
    }
}

int32_t http_fetch(http_url_t *url, uint32_t limit, http_response_t *response,
                   void (*redirected)(const http_url_t *url))
{
    http_session_t session = {0};
    int32_t result = fetch(&session, url, limit, response, redirected, false);
    http_session_close(&session);
    return result;
}

int32_t http_session_fetch(http_session_t *session, http_url_t *url, uint32_t limit,
                           http_response_t *response, void (*redirected)(const http_url_t *url))
{
    return fetch(session, url, limit, response, redirected, true);
}

int32_t http_session_send(http_session_t *session, const http_url_t *url,
                          const http_request_t *request, uint32_t limit, http_response_t *response)
{
    return session_get(session, url, request, limit, response, true);
}

const char *http_error(int32_t code)
{
    switch (code)
    {
    case HTTP_BAD_URL:
        return "not an http:// or https:// address";
    case HTTP_BAD_ANSWER:
        return "the server's answer is not HTTP";
    case HTTP_TOO_BIG:
        return "the answer is too big";
    case HTTP_NO_MEMORY:
        return "out of memory";
    case HTTP_BAD_ENCODING:
        return "the answer is packed in an unknown way, or damaged";
    case HTTP_REDIRECTS:
        return "too many redirects";
    default:
        return tls_error(code);
    }
}
