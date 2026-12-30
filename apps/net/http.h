#ifndef SYTEM_NET_HTTP_H
#define SYTEM_NET_HTTP_H
#include "client.h"
#include "tls/tls.h"

/* HTTP/1.1 GET requests for ELF programs: the answer is read whole into heap memory
   (lib/heap.h), with chunked transfers joined and gzip unpacked. https:// goes over TLS 1.3
   (tls/tls.h), whose errors http_error also explains. */

#define HTTP_PATH_CAPACITY 2048u
#define HTTP_REDIRECT_LIMIT 5u

enum
{
    HTTP_BAD_URL = -60,    /* not an http:// or https:// address SYtem can use */
    HTTP_BAD_ANSWER = -61, /* the server's answer is not HTTP */
    HTTP_TOO_BIG = -62,    /* more than the program allows */
    HTTP_NO_MEMORY = -63,
    HTTP_BAD_ENCODING = -64, /* packed in an unknown way, or damaged */
    HTTP_REDIRECTS = -65     /* too many redirects */
};

typedef struct
{
    bool secure; /* https */
    uint16_t port;
    char host[NET_NAME_CAPACITY];
    char path[HTTP_PATH_CAPACITY]; /* from the first slash, with the query, without the fragment */
} http_url_t;

typedef struct
{
    uint32_t socket;
    tls_t *tls; /* https */
} http_connection_t;

typedef struct
{
    uint32_t status;
    char *headers; /* the status line and the header lines as they came */
    uint32_t headers_size;
    uint8_t *body; /* unpacked */
    uint32_t body_size;
} http_response_t;

/* Reads an absolute address; one without a scheme, such as example.com/a, counts as http. */
bool http_parse_url(const char *text, http_url_t *url);
/* Resolves a reference found at base: a whole address, //host/path, /path, ?query or a
   relative path. */
bool http_join_url(const http_url_t *base, const char *reference, http_url_t *url);
void http_format_url(const http_url_t *url, char *text, uint32_t capacity);

/* Connects, for https:// with a checked certificate; on failure nothing stays open. */
int32_t http_open(const http_url_t *url, http_connection_t *connection);
/* Sends the request and reads the whole answer; the body may hold up to limit bytes. */
int32_t http_get(http_connection_t *connection, const http_url_t *url, uint32_t limit,
                 http_response_t *response);
void http_close(http_connection_t *connection);

/* Gets url and follows up to HTTP_REDIRECT_LIMIT redirects; url becomes the address that
   answered. redirected, when given, hears of each new address. */
int32_t http_fetch(http_url_t *url, uint32_t limit, http_response_t *response,
                   void (*redirected)(const http_url_t *url));

/* A connection kept open between requests, for a program that gets many files from one server:
   start it zeroed. http_session_fetch works as http_fetch, but leaves the connection open when
   the server allows it and takes it for the next request to the same server; when the server
   has closed it meanwhile, the request goes again on a new connection. */
typedef struct
{
    http_connection_t connection;
    bool open;
    bool secure;
    uint16_t port;
    char host[NET_NAME_CAPACITY];
} http_session_t;

int32_t http_session_fetch(http_session_t *session, http_url_t *url, uint32_t limit,
                           http_response_t *response, void (*redirected)(const http_url_t *url));

/* Any method, with header lines of the caller ("Name: value\r\n" each) and a body, which gets
   its Content-Length. One exchange: redirects come back as they are. */
typedef struct
{
    const char *method; /* 0 for GET */
    const char *headers;
    const uint8_t *body;
    uint32_t body_size;
} http_request_t;

int32_t http_session_send(http_session_t *session, const http_url_t *url,
                          const http_request_t *request, uint32_t limit, http_response_t *response);
void http_session_close(http_session_t *session);
/* True when the session has a connection open to the server of url. */
bool http_session_serves(const http_session_t *session, const http_url_t *url);

/* Copies the value of a header into value; false when the answer has none. */
bool http_header(const http_response_t *response, const char *name, char *value, uint32_t capacity);
/* Each header of the name in turn, such as Set-Cookie: start with *at 0 */
bool http_header_next(const http_response_t *response, const char *name, uint32_t *at, char *value,
                      uint32_t capacity);
void http_free(http_response_t *response);
const char *http_error(int32_t code);

/* Sent as User-Agent; programs may change it, or set http_agent_of to choose one for each
   address (it returns 0 for http_user_agent). */
extern const char *http_user_agent;
extern const char *(*http_agent_of)(const http_url_t *url);

#endif
