#ifndef SYTEM_TLS_H
#define SYTEM_TLS_H
#include "crypto.h"
#include <stdbool.h>
#include <stdint.h>

/* TLS 1.3 clients (RFC 8446) for ELF programs, over a TCP socket of the network driver. The
   server's certificate must lead to a root in /Drivers/ROOTS.PEM and name the host; anything
   else ends the connection. Key exchange: X25519; ciphers: AES-128-GCM, ChaCha20-Poly1305
   and AES-256-GCM; signatures: ECDSA on P-256 and P-384, and RSA. */

enum
{
    TLS_BAD_MESSAGE = -70,     /* the server broke the protocol */
    TLS_ALERT = -71,           /* the server ended the connection with an alert */
    TLS_NO_COMMON = -72,       /* the server wants a version, cipher or key exchange SYtem lacks */
    TLS_BAD_RECORD = -73,      /* a record was changed on the way */
    TLS_NO_ROOTS = -74,        /* /Drivers/ROOTS.PEM is missing or holds no certificates */
    TLS_UNKNOWN_ISSUER = -75,  /* no root in /Drivers/ROOTS.PEM vouches for the certificate */
    TLS_EXPIRED = -76,         /* a certificate expired or is not valid yet */
    TLS_WRONG_NAME = -77,      /* the certificate is for other names */
    TLS_BAD_CERTIFICATE = -78, /* damaged, not for servers, or with keys SYtem cannot check */
    TLS_BAD_SIGNATURE = -79,   /* the server's signature does not match its certificate */
    TLS_NO_MEMORY = -80,
    TLS_NO_CLOCK = -81 /* certificates need the date */
};

#define TLS_RECORD_LIMIT 16384u

typedef struct tls_connection tls_t;

/* Shakes hands on an open TCP socket; tls_close frees the connection, also after an error.
   Each wait for the server lasts up to timeout_ms. */
int32_t tls_start(uint32_t socket, const char *host, uint32_t timeout_ms, tls_t **tls);
int32_t tls_send(tls_t *tls, const void *data, uint32_t size);
/* Bytes stored, 0 when the server has finished, or an error. */
int32_t tls_receive(tls_t *tls, void *buffer, uint32_t capacity, uint32_t timeout_ms);
/* Tells the server the connection ends; the socket stays open for its owner to close. */
void tls_close(tls_t *tls);
const char *tls_error(int32_t code);

#endif
