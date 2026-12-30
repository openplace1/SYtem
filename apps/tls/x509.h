#ifndef SYTEM_TLS_X509_H
#define SYTEM_TLS_X509_H
#include <stdbool.h>
#include <stdint.h>

/* X.509 certificates (RFC 5280) as TLS needs them: the parts of one certificate, and the check
   of a server's chain against the roots in /Drivers/ROOTS.PEM. Fields point into the DER data,
   which must stay in place. */

#define X509_ROOTS_PATH "/Drivers/ROOTS.PEM"
#define X509_CHAIN_LIMIT 10u

enum
{
    X509_KEY_RSA = 1,
    X509_KEY_P256,
    X509_KEY_P384
};

enum
{
    X509_SIGN_RSA_PKCS1 = 1,
    X509_SIGN_RSA_PSS,
    X509_SIGN_ECDSA
};

typedef struct
{
    const uint8_t *data;
    uint32_t size;
} x509_bytes_t;

typedef struct
{
    x509_bytes_t signed_part; /* tbsCertificate with its tag and length */
    x509_bytes_t issuer;      /* Names with tag and length; compared byte by byte */
    x509_bytes_t subject;
    int64_t not_before; /* seconds since 1970 */
    int64_t not_after;
    uint32_t key_kind; /* X509_KEY_*, 0 for keys SYtem cannot use */
    x509_bytes_t key;  /* RSA: the modulus; EC: the point 04 || X || Y */
    x509_bytes_t exponent;
    uint32_t sign_kind; /* X509_SIGN_*, 0 for other algorithms */
    uint32_t sign_hash; /* HASH_* */
    x509_bytes_t signature;
    bool ca;
    int32_t path_limit; /* CA certificates allowed below this one; -1: any number */
    bool has_key_usage;
    uint8_t key_usage; /* first byte of the bits: 0x80 digitalSignature, 0x04 keyCertSign */
    bool server_auth;  /* no extKeyUsage, or one that allows TLS servers */
    bool unknown_critical;
    x509_bytes_t names;     /* contents of subjectAltName */
    x509_bytes_t permitted; /* contents of the nameConstraints subtrees */
    x509_bytes_t excluded;
} x509_t;

bool x509_parse(const uint8_t *der, uint32_t size, x509_t *certificate);
/* Reads the roots once for the program; TLS_NO_ROOTS or TLS_NO_MEMORY on failure. */
int32_t x509_load_roots(void);
/* Checks the server's chain, its certificate first, for host at now (seconds since 1970, in
   local time: a day of slack covers the time zone). Returns 0 or a TLS_* error. */
int32_t x509_check_chain(const x509_t *chain, uint32_t count, const char *host, int64_t now);
/* Checks a signature over data made with the key of signer. */
bool x509_verify(const x509_t *signer, uint32_t sign_kind, uint32_t hash_kind, const uint8_t *data,
                 uint32_t size, const uint8_t *signature, uint32_t signature_size);
/* Seconds since 1970 of a date and time. */
int64_t x509_seconds(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute,
                     uint32_t second);

#endif
