#include "tls.h"
#include "lib/heap.h"
#include "net/client.h"
#include "runtime.h"
#include "x509.h"

#define HEADER 5u
#define CIPHERTEXT_LIMIT (TLS_RECORD_LIMIT + 256u)
/* The longest handshake message taken, such as a long chain of certificates. */
#define HANDSHAKE_LIMIT 65536u
#define INPUT_SIZE (HEADER + CIPHERTEXT_LIMIT + 16384u)

enum
{
    CHANGE_CIPHER_SPEC = 20,
    ALERT = 21,
    HANDSHAKE = 22,
    APPLICATION_DATA = 23
};

enum
{
    CLIENT_HELLO = 1,
    SERVER_HELLO = 2,
    NEW_SESSION_TICKET = 4,
    ENCRYPTED_EXTENSIONS = 8,
    CERTIFICATE = 11,
    CERTIFICATE_REQUEST = 13,
    CERTIFICATE_VERIFY = 15,
    FINISHED = 20,
    KEY_UPDATE = 24
};

enum
{
    CLOSE_NOTIFY = 0,
    UNEXPECTED_MESSAGE = 10,
    BAD_RECORD_MAC = 20,
    RECORD_OVERFLOW = 22,
    HANDSHAKE_FAILURE = 40,
    BAD_CERTIFICATE = 42,
    CERTIFICATE_EXPIRED = 45,
    ILLEGAL_PARAMETER = 47,
    UNKNOWN_CA = 48,
    DECODE_ERROR = 50,
    DECRYPT_ERROR = 51,
    PROTOCOL_VERSION = 70,
    INTERNAL_ERROR = 80,
    MISSING_EXTENSION = 109,
    UNSUPPORTED_EXTENSION = 110,
    UNRECOGNIZED_NAME = 112
};

enum
{
    AES_128_GCM = 0x1301,
    AES_256_GCM = 0x1302,
    CHACHA20_POLY1305 = 0x1303
};

typedef struct
{
    gcm_t gcm;
    uint8_t key[32]; /* ChaCha20-Poly1305 */
    uint8_t iv[12];
    uint64_t sequence;
    uint8_t secret[HASH_LIMIT];
    bool on; /* records are protected */
} direction_t;

struct tls_connection
{
    uint32_t socket;
    uint32_t timeout_ms;
    uint32_t suite;
    uint32_t hash_kind;
    uint32_t key_size;
    direction_t read;
    direction_t write;
    hash_t transcript;
    bool connected; /* the handshake is over */
    bool failed;
    bool finished; /* the server sent close_notify */
    x509_t leaf;   /* only the key; it signs CertificateVerify */
    uint8_t leaf_key[RSA_BYTES_LIMIT + 1];
    uint8_t leaf_exponent[RSA_BYTES_LIMIT];
    uint8_t *handshake; /* handshake messages not yet handled */
    uint32_t handshake_size;
    uint32_t handshake_capacity;
    uint8_t plain_type;
    uint32_t plain_start;
    uint32_t plain_end;
    uint32_t input_start;
    uint32_t input_end;
    uint8_t plain[CIPHERTEXT_LIMIT];
    uint8_t input[INPUT_SIZE];
    uint8_t output[HEADER + TLS_RECORD_LIMIT + 1 + 16];
};

typedef struct
{
    const uint8_t *at;
    const uint8_t *end;
    bool bad;
} reader_t;

static uint8_t last_alert;

/* Reading messages */

static uint32_t take(reader_t *r, uint32_t count)
{
    uint32_t value = 0;
    if (r->bad || (uint32_t)(r->end - r->at) < count)
    {
        r->bad = true;
        return 0;
    }
    for (uint32_t i = 0; i < count; ++i)
        value = value << 8 | *r->at++;
    return value;
}

static uint32_t size_of(const reader_t *r)
{
    return (uint32_t)(r->end - r->at);
}

static const uint8_t *take_bytes(reader_t *r, uint32_t count)
{
    const uint8_t *start = r->at;
    if (r->bad || size_of(r) < count)
        r->bad = true;
    else
        r->at += count;
    return start;
}

static bool differ(const uint8_t *a, const uint8_t *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return true;
    return false;
}

static reader_t take_vector(reader_t *r, uint32_t length_bytes)
{
    uint32_t size = take(r, length_bytes);
    reader_t inner = {r->at, r->at, true};
    if (r->bad || (uint32_t)(r->end - r->at) < size)
    {
        r->bad = true;
        return inner;
    }
    inner = (reader_t){r->at, r->at + size, false};
    r->at += size;
    return inner;
}

static bool done(const reader_t *r)
{
    return !r->bad && r->at == r->end;
}

static uint32_t length_of(const char *text)
{
    uint32_t length = 0;
    while (text[length])
        ++length;
    return length;
}

/* Writing messages */

static uint32_t put(uint8_t *out, uint32_t at, uint32_t value, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        out[at + i] = (uint8_t)(value >> (8 * (count - 1 - i)));
    return at + count;
}

static uint32_t put_bytes(uint8_t *out, uint32_t at, const void *data, uint32_t size)
{
    memcpy(out + at, data, size);
    return at + size;
}

/* Fills in the length of a vector that starts at start with count bytes of length. */
static void close_vector(uint8_t *out, uint32_t start, uint32_t count, uint32_t end)
{
    (void)put(out, start, end - start - count, count);
}

/* Keys (RFC 8446, 7.1) */

static void expand_label(const tls_t *tls, const uint8_t *secret, const char *label,
                         const uint8_t *context, uint32_t context_size, uint8_t *out, uint32_t size)
{
    uint8_t info[2 + 1 + 6 + 32 + 1 + HASH_LIMIT];
    uint32_t label_size = length_of(label);
    uint32_t at = put(info, 0, size, 2);
    at = put(info, at, 6 + label_size, 1);
    at = put_bytes(info, at, "tls13 ", 6);
    at = put_bytes(info, at, label, label_size);
    at = put(info, at, context_size, 1);
    at = put_bytes(info, at, context, context_size);
    hkdf_expand(tls->hash_kind, secret, info, at, out, size);
}

static void derive_secret(const tls_t *tls, const uint8_t *secret, const char *label,
                          const uint8_t *digest, uint8_t *out)
{
    uint32_t size = hash_size(tls->hash_kind);
    expand_label(tls, secret, label, digest, size, out, size);
}

static void set_keys(const tls_t *tls, direction_t *d, const uint8_t *secret)
{
    uint8_t key[32];
    memcpy(d->secret, secret, hash_size(tls->hash_kind));
    expand_label(tls, secret, "key", 0, 0, key, tls->key_size);
    expand_label(tls, secret, "iv", 0, 0, d->iv, 12);
    if (tls->suite == CHACHA20_POLY1305)
        memcpy(d->key, key, 32);
    else
        gcm_start(&d->gcm, key, tls->key_size);
    d->sequence = 0;
    d->on = true;
    crypto_wipe(key, sizeof(key));
}

static void update_keys(const tls_t *tls, direction_t *d)
{
    uint8_t secret[HASH_LIMIT];
    uint32_t size = hash_size(tls->hash_kind);
    expand_label(tls, d->secret, "traffic upd", 0, 0, secret, size);
    set_keys(tls, d, secret);
    crypto_wipe(secret, sizeof(secret));
}

static void nonce_of(const direction_t *d, uint8_t nonce[12])
{
    memcpy(nonce, d->iv, 12);
    for (unsigned i = 0; i < 8; ++i)
        nonce[4 + i] ^= (uint8_t)(d->sequence >> (56 - 8 * i));
}

/* Records */

static int32_t send_record(tls_t *tls, uint8_t type, const uint8_t *data, uint32_t size)
{
    uint8_t *out = tls->output;
    uint32_t length = size;
    out[0] = type;
    out[1] = 3;
    out[2] =
        !tls->write.on && type == HANDSHAKE && !tls->hash_kind ? 1 : 3; /* the first ClientHello */
    memmove(out + HEADER, data, size);
    if (tls->write.on)
    {
        uint8_t nonce[12];
        out[0] = APPLICATION_DATA;
        out[HEADER + size] = type;
        length = size + 1 + 16;
        (void)put(out, 3, length, 2);
        nonce_of(&tls->write, nonce);
        if (tls->suite == CHACHA20_POLY1305)
            chachapoly_seal(tls->write.key, nonce, out, HEADER, out + HEADER, size + 1,
                            out + HEADER, out + HEADER + size + 1);
        else
            gcm_seal(&tls->write.gcm, nonce, out, HEADER, out + HEADER, size + 1, out + HEADER,
                     out + HEADER + size + 1);
        ++tls->write.sequence;
    }
    (void)put(out, 3, length, 2);
    return net_tcp_send(tls->socket, out, HEADER + length);
}

/* Ends the connection with an alert; returns code. */
static int32_t fail(tls_t *tls, uint8_t alert, int32_t code)
{
    if (!tls->failed)
    {
        uint8_t message[2] = {2, alert};
        tls->failed = true;
        (void)send_record(tls, ALERT, message, 2);
    }
    return code;
}

/* Takes the next record off the input and opens it into plain. Returns 1, 0 when the
   connection ended between records, or an error. */
static int32_t next_record(tls_t *tls)
{
    uint32_t length = 0;
    for (;;)
    {
        uint32_t have = tls->input_end - tls->input_start;
        if (have >= HEADER)
        {
            length =
                (uint32_t)tls->input[tls->input_start + 3] << 8 | tls->input[tls->input_start + 4];
            if (length > CIPHERTEXT_LIMIT)
                return fail(tls, RECORD_OVERFLOW, TLS_BAD_MESSAGE);
            if (have >= HEADER + length)
                break;
        }
        if (tls->input_start)
        {
            memmove(tls->input, tls->input + tls->input_start, have);
            tls->input_start = 0;
            tls->input_end = have;
        }
        int32_t got = net_tcp_receive(tls->socket, tls->input + tls->input_end,
                                      INPUT_SIZE - tls->input_end, tls->timeout_ms);
        if (got < 0)
        {
            tls->failed = true;
            return got;
        }
        if (!got)
            return have ? fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE) : 0;
        tls->input_end += (uint32_t)got;
    }
    uint8_t *record = tls->input + tls->input_start;
    uint8_t type = record[0];
    tls->input_start += HEADER + length;
    tls->plain_start = 0;
    if (!tls->read.on || type == CHANGE_CIPHER_SPEC)
    {
        /* ServerHello and alerts before it come as they are; so does the ChangeCipherSpec
           servers send for middleboxes, which means nothing in TLS 1.3. */
        if (type == CHANGE_CIPHER_SPEC)
        {
            if (tls->connected || length != 1 || record[HEADER] != 1)
                return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
            tls->plain_type = CHANGE_CIPHER_SPEC;
            tls->plain_end = 0;
            return 1;
        }
        if ((type != HANDSHAKE && type != ALERT) || length > TLS_RECORD_LIMIT)
            return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
        memcpy(tls->plain, record + HEADER, length);
        tls->plain_type = type;
        tls->plain_end = length;
        return 1;
    }
    if (type != APPLICATION_DATA || length < 17)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    uint8_t nonce[12];
    uint32_t size = length - 16;
    bool opened;
    nonce_of(&tls->read, nonce);
    if (tls->suite == CHACHA20_POLY1305)
        opened = chachapoly_open(tls->read.key, nonce, record, HEADER, record + HEADER, size,
                                 record + HEADER + size, tls->plain);
    else
        opened = gcm_open(&tls->read.gcm, nonce, record, HEADER, record + HEADER, size,
                          record + HEADER + size, tls->plain);
    if (!opened)
        return fail(tls, BAD_RECORD_MAC, TLS_BAD_RECORD);
    ++tls->read.sequence;
    /* Zeros may pad the contents; the byte before them is the real type. */
    while (size && !tls->plain[size - 1])
        --size;
    if (!size)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if (size - 1 > TLS_RECORD_LIMIT)
        return fail(tls, RECORD_OVERFLOW, TLS_BAD_MESSAGE);
    tls->plain_type = tls->plain[size - 1];
    tls->plain_end = size - 1;
    return 1;
}

static int32_t alert_received(tls_t *tls)
{
    if (tls->plain_end != 2)
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    tls->plain_start = tls->plain_end;
    if (tls->plain[1] == CLOSE_NOTIFY)
    {
        tls->finished = true;
        return 0;
    }
    last_alert = tls->plain[1];
    tls->failed = true;
    return TLS_ALERT;
}

/* Moves the contents of a handshake record to the messages not yet handled. */
static int32_t gather_handshake(tls_t *tls)
{
    uint32_t size = tls->plain_end - tls->plain_start;
    if (!size)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if (tls->handshake_size + size > tls->handshake_capacity)
    {
        uint32_t capacity = tls->handshake_size + size + 4096;
        if (capacity > 4 + HANDSHAKE_LIMIT + CIPHERTEXT_LIMIT)
            return fail(tls, HANDSHAKE_FAILURE, TLS_BAD_MESSAGE);
        uint8_t *bigger = heap_resize(tls->handshake, capacity);
        if (!bigger)
            return fail(tls, INTERNAL_ERROR, TLS_NO_MEMORY);
        tls->handshake = bigger;
        tls->handshake_capacity = capacity;
    }
    memcpy(tls->handshake + tls->handshake_size, tls->plain + tls->plain_start, size);
    tls->handshake_size += size;
    tls->plain_start = tls->plain_end;
    return 0;
}

/* The next whole handshake message: returns its type, with its body in *body. */
static int32_t read_message(tls_t *tls, reader_t *body)
{
    for (;;)
    {
        if (tls->handshake_size >= 4)
        {
            uint32_t length = (uint32_t)tls->handshake[1] << 16 | (uint32_t)tls->handshake[2] << 8 |
                              tls->handshake[3];
            if (length > HANDSHAKE_LIMIT)
                return fail(tls, HANDSHAKE_FAILURE, TLS_BAD_MESSAGE);
            if (tls->handshake_size >= 4 + length)
            {
                *body = (reader_t){tls->handshake + 4, tls->handshake + 4 + length, false};
                return tls->handshake[0];
            }
        }
        int32_t result = next_record(tls);
        if (result < 0)
            return result;
        if (!result)
            return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
        if (tls->plain_type == ALERT)
        {
            result = alert_received(tls);
            return result ? result : TLS_BAD_MESSAGE;
        }
        if (tls->plain_type == CHANGE_CIPHER_SPEC)
            continue;
        if (tls->plain_type != HANDSHAKE)
            return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
        if ((result = gather_handshake(tls)) < 0)
            return result;
    }
}

/* Adds the message read last to the transcript and drops it. at_key_change: the keys change
   after it, so no other message may wait behind it. */
static int32_t finish_message(tls_t *tls, const reader_t *body, bool at_key_change)
{
    uint32_t size = (uint32_t)(body->end - tls->handshake);
    hash_add(&tls->transcript, tls->handshake, size);
    memmove(tls->handshake, tls->handshake + size, tls->handshake_size - size);
    tls->handshake_size -= size;
    if (at_key_change && (tls->handshake_size || tls->plain_start != tls->plain_end))
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    return 0;
}

static int32_t send_message(tls_t *tls, uint8_t type, const uint8_t *body, uint32_t size)
{
    static uint8_t message[4 + 512];
    uint32_t at = put(message, 0, type, 1);
    at = put(message, at, size, 3);
    at = put_bytes(message, at, body, size);
    if (tls->hash_kind)
        hash_add(&tls->transcript, message, at);
    return send_record(tls, HANDSHAKE, message, at);
}

/* The handshake */

/* An address is no server name: a.b.c.d, or IPv6 in brackets */
static bool numeric_host(const char *host)
{
    uint32_t address;
    return host[0] == '[' || (net_parse_address(&host, &address) && !*host);
}

static uint32_t client_hello(const char *host, const uint8_t session[32], const uint8_t random[32],
                             const uint8_t key[32], uint8_t *out)
{
    static const uint8_t suites[] = {0x13, 0x01, 0x13, 0x03, 0x13, 0x02};
    /* ECDSA P-256 and P-384, RSA-PSS, and RSA PKCS #1 for certificates */
    static const uint8_t schemes[] = {0x04, 0x03, 0x05, 0x03, 0x08, 0x04, 0x08, 0x05,
                                      0x08, 0x06, 0x04, 0x01, 0x05, 0x01, 0x06, 0x01};
    uint32_t at = put(out, 0, CLIENT_HELLO, 1) + 3;
    at = put(out, at, 0x0303, 2);
    at = put_bytes(out, at, random, 32);
    at = put(out, at, 32, 1);
    at = put_bytes(out, at, session, 32);
    at = put(out, at, sizeof(suites), 2);
    at = put_bytes(out, at, suites, sizeof(suites));
    at = put(out, at, 0x0100, 2); /* no compression */
    uint32_t extensions = at;
    at += 2;
    uint32_t host_size = length_of(host);
    if (host_size && host[host_size - 1] == '.')
        --host_size;
    if (!numeric_host(host) && host_size)
    {
        at = put(out, at, 0, 2); /* server_name */
        at = put(out, at, host_size + 5, 2);
        at = put(out, at, host_size + 3, 2);
        at = put(out, at, 0, 1);
        at = put(out, at, host_size, 2);
        at = put_bytes(out, at, host, host_size);
    }
    at = put(out, at, 10, 2); /* supported_groups: x25519 */
    at = put(out, at, 4, 2);
    at = put(out, at, 2, 2);
    at = put(out, at, 0x001D, 2);
    at = put(out, at, 13, 2); /* signature_algorithms */
    at = put(out, at, sizeof(schemes) + 2, 2);
    at = put(out, at, sizeof(schemes), 2);
    at = put_bytes(out, at, schemes, sizeof(schemes));
    at = put(out, at, 43, 2); /* supported_versions: 1.3 */
    at = put(out, at, 3, 2);
    at = put(out, at, 2, 1);
    at = put(out, at, 0x0304, 2);
    at = put(out, at, 51, 2); /* key_share */
    at = put(out, at, 38, 2);
    at = put(out, at, 36, 2);
    at = put(out, at, 0x001D, 2);
    at = put(out, at, 32, 2);
    at = put_bytes(out, at, key, 32);
    close_vector(out, extensions, 2, at);
    close_vector(out, 1, 3, at);
    return at;
}

static int32_t server_hello(tls_t *tls, reader_t body, const uint8_t session[32], uint8_t key[32])
{
    static const uint8_t retry[32] = {0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11,
                                      0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
                                      0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E,
                                      0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C};
    uint32_t version = take(&body, 2);
    const uint8_t *random = take_bytes(&body, 32);
    reader_t echo = take_vector(&body, 1);
    uint32_t suite = take(&body, 2), compression = take(&body, 1);
    reader_t extensions = take_vector(&body, 2), list = extensions;
    if (!done(&body))
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    /* A server of TLS 1.2 or older answers without supported_versions. */
    bool version_ok = false;
    while (size_of(&list) && !list.bad)
    {
        uint32_t type = take(&list, 2);
        reader_t data = take_vector(&list, 2);
        if (type == 43)
            version_ok = take(&data, 2) == 0x0304 && done(&data);
    }
    if (list.bad)
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    if (!version_ok)
        return fail(tls, PROTOCOL_VERSION, TLS_NO_COMMON);
    /* A HelloRetryRequest asks for a key exchange other than X25519. */
    if (!differ(random, retry, 32))
        return fail(tls, HANDSHAKE_FAILURE, TLS_NO_COMMON);
    if (version != 0x0303 || compression || size_of(&echo) != 32 || differ(echo.at, session, 32))
        return fail(tls, ILLEGAL_PARAMETER, TLS_BAD_MESSAGE);
    if (suite != AES_128_GCM && suite != AES_256_GCM && suite != CHACHA20_POLY1305)
        return fail(tls, ILLEGAL_PARAMETER, TLS_NO_COMMON);
    tls->suite = suite;
    tls->hash_kind = suite == AES_256_GCM ? HASH_SHA384 : HASH_SHA256;
    tls->key_size = suite == AES_128_GCM ? 16 : 32;
    bool key_ok = false;
    while (size_of(&extensions))
    {
        uint32_t type = take(&extensions, 2);
        reader_t data = take_vector(&extensions, 2);
        if (type == 51)
        {
            uint32_t group = take(&data, 2);
            reader_t share = take_vector(&data, 2);
            if (group != 0x001D || size_of(&share) != 32 || !done(&data))
                return fail(tls, ILLEGAL_PARAMETER, TLS_BAD_MESSAGE);
            memcpy(key, share.at, 32);
            key_ok = true;
        }
        else if (type != 43)
            return fail(tls, UNSUPPORTED_EXTENSION, TLS_BAD_MESSAGE);
    }
    return key_ok ? 0 : fail(tls, MISSING_EXTENSION, TLS_BAD_MESSAGE);
}

static int32_t certificate_alert(int32_t code)
{
    switch (code)
    {
    case TLS_UNKNOWN_ISSUER:
        return UNKNOWN_CA;
    case TLS_EXPIRED:
        return CERTIFICATE_EXPIRED;
    case TLS_NO_ROOTS:
    case TLS_NO_MEMORY:
        return INTERNAL_ERROR;
    default:
        return BAD_CERTIFICATE;
    }
}

static int32_t check_certificates(tls_t *tls, reader_t body, const char *host)
{
    static x509_t chain[X509_CHAIN_LIMIT];
    uint32_t count = 0;
    reader_t context = take_vector(&body, 1), list = take_vector(&body, 3);
    if (!done(&body) || size_of(&context))
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    /* Certificates SYtem cannot read are left out, but the server's own must be readable. */
    for (bool first = true; size_of(&list); first = false)
    {
        reader_t data = take_vector(&list, 3);
        (void)take_vector(&list, 2);
        if (list.bad || !size_of(&data))
            return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
        if (count < X509_CHAIN_LIMIT && x509_parse(data.at, size_of(&data), &chain[count]))
            ++count;
        else if (first)
            return fail(tls, BAD_CERTIFICATE, TLS_BAD_CERTIFICATE);
    }
    if (!count)
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    rtc_time_t time;
    if (!app_api->rtc_read(&time))
        return fail(tls, INTERNAL_ERROR, TLS_NO_CLOCK);
    int64_t now =
        x509_seconds(time.year, time.month, time.day, time.hour, time.minute, time.second);
    int32_t result = x509_check_chain(chain, count, host, now);
    if (result < 0)
        return fail(tls, (uint8_t)certificate_alert(result), result);
    const x509_t *leaf = &chain[0];
    if (leaf->key.size > sizeof(tls->leaf_key) || leaf->exponent.size > sizeof(tls->leaf_exponent))
        return fail(tls, BAD_CERTIFICATE, TLS_BAD_CERTIFICATE);
    memcpy(tls->leaf_key, leaf->key.data, leaf->key.size);
    memcpy(tls->leaf_exponent, leaf->exponent.data, leaf->exponent.size);
    tls->leaf = (x509_t){.key_kind = leaf->key_kind,
                         .key = {tls->leaf_key, leaf->key.size},
                         .exponent = {tls->leaf_exponent, leaf->exponent.size}};
    return 0;
}

static int32_t check_signature(tls_t *tls, reader_t body)
{
    static const char label[] = "TLS 1.3, server CertificateVerify";
    uint32_t scheme = take(&body, 2);
    reader_t signature = take_vector(&body, 2);
    if (!done(&body))
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    uint32_t kind, hash, key_kind = tls->leaf.key_kind;
    switch (scheme)
    {
    case 0x0403:
    case 0x0503:
        kind = X509_SIGN_ECDSA;
        hash = scheme == 0x0403 ? HASH_SHA256 : HASH_SHA384;
        if (key_kind != (scheme == 0x0403 ? X509_KEY_P256 : X509_KEY_P384))
            return fail(tls, ILLEGAL_PARAMETER, TLS_BAD_SIGNATURE);
        break;
    case 0x0804:
    case 0x0805:
    case 0x0806:
        kind = X509_SIGN_RSA_PSS;
        hash = scheme == 0x0804 ? HASH_SHA256 : scheme == 0x0805 ? HASH_SHA384 : HASH_SHA512;
        break;
    default:
        return fail(tls, ILLEGAL_PARAMETER, TLS_BAD_SIGNATURE);
    }
    /* 64 spaces, the label, a zero byte and the transcript so far */
    uint8_t content[64 + sizeof(label) + HASH_LIMIT];
    memset(content, ' ', 64);
    memcpy(content + 64, label, sizeof(label));
    hash_peek(&tls->transcript, content + 64 + sizeof(label));
    if (!x509_verify(&tls->leaf, kind, hash, content,
                     64 + sizeof(label) + hash_size(tls->hash_kind), signature.at,
                     size_of(&signature)))
        return fail(tls, DECRYPT_ERROR, TLS_BAD_SIGNATURE);
    return 0;
}

static void finished_mac(const tls_t *tls, const uint8_t *secret, uint8_t *mac)
{
    uint8_t key[HASH_LIMIT], digest[HASH_LIMIT];
    uint32_t size = hash_size(tls->hash_kind);
    expand_label(tls, secret, "finished", 0, 0, key, size);
    hash_peek(&tls->transcript, digest);
    hmac(tls->hash_kind, key, size, digest, size, mac);
    crypto_wipe(key, sizeof(key));
}

typedef struct
{
    uint8_t secret[32]; /* X25519 */
    uint8_t client_handshake[HASH_LIMIT];
    uint8_t server_handshake[HASH_LIMIT];
    uint8_t master[HASH_LIMIT];
    uint8_t shared[32];
} secrets_t;

static int32_t key_schedule(tls_t *tls, secrets_t *s, const uint8_t server_key[32])
{
    static const uint8_t zeros[HASH_LIMIT];
    uint8_t early[HASH_LIMIT], derived[HASH_LIMIT], handshake[HASH_LIMIT], empty[HASH_LIMIT],
        digest[HASH_LIMIT];
    uint32_t size = hash_size(tls->hash_kind);
    x25519(s->shared, s->secret, server_key);
    if (crypto_equal(s->shared, zeros, 32))
        return fail(tls, ILLEGAL_PARAMETER, TLS_BAD_MESSAGE);
    hash_data(tls->hash_kind, "", 0, empty);
    hkdf_extract(tls->hash_kind, 0, 0, zeros, size, early);
    derive_secret(tls, early, "derived", empty, derived);
    hkdf_extract(tls->hash_kind, derived, size, s->shared, 32, handshake);
    hash_peek(&tls->transcript, digest);
    derive_secret(tls, handshake, "c hs traffic", digest, s->client_handshake);
    derive_secret(tls, handshake, "s hs traffic", digest, s->server_handshake);
    derive_secret(tls, handshake, "derived", empty, derived);
    hkdf_extract(tls->hash_kind, derived, size, zeros, size, s->master);
    set_keys(tls, &tls->read, s->server_handshake);
    crypto_wipe(early, sizeof(early));
    crypto_wipe(handshake, sizeof(handshake));
    crypto_wipe(derived, sizeof(derived));
    return 0;
}

static int32_t handshake(tls_t *tls, const char *host, secrets_t *s)
{
    static uint8_t hello[512 + 256];
    uint8_t session[32], random[32], public_key[32], server_key[32];
    if (!app_api->random(s->secret, 32) || !app_api->random(session, 32) ||
        !app_api->random(random, 32))
        return TLS_NO_MEMORY;
    x25519_public(public_key, s->secret);
    uint32_t hello_size = client_hello(host, session, random, public_key, hello);
    int32_t result = send_record(tls, HANDSHAKE, hello, hello_size);
    reader_t body;
    if (result < 0 || (result = read_message(tls, &body)) < 0)
        return result;
    if (result != SERVER_HELLO)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if ((result = server_hello(tls, body, session, server_key)) < 0)
        return result;
    hash_start(&tls->transcript, tls->hash_kind);
    hash_add(&tls->transcript, hello, hello_size);
    if ((result = finish_message(tls, &body, true)) < 0 ||
        (result = key_schedule(tls, s, server_key)) < 0)
        return result;
    /* EncryptedExtensions; nothing in them matters to SYtem. */
    if ((result = read_message(tls, &body)) < 0)
        return result;
    reader_t extensions = take_vector(&body, 2);
    if (result != ENCRYPTED_EXTENSIONS || !done(&body))
        return fail(tls, result != ENCRYPTED_EXTENSIONS ? UNEXPECTED_MESSAGE : DECODE_ERROR,
                    TLS_BAD_MESSAGE);
    while (size_of(&extensions) && !extensions.bad)
    {
        (void)take(&extensions, 2);
        (void)take_vector(&extensions, 2);
    }
    if (extensions.bad)
        return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
    (void)finish_message(tls, &body, false);
    /* A server may ask for a certificate; SYtem sends none, which servers may accept. */
    static uint8_t request_context[256];
    uint32_t request_size = 0;
    bool requested = false;
    if ((result = read_message(tls, &body)) == CERTIFICATE_REQUEST)
    {
        reader_t context = take_vector(&body, 1);
        if (context.bad)
            return fail(tls, DECODE_ERROR, TLS_BAD_MESSAGE);
        request_size = size_of(&context);
        memcpy(request_context, context.at, request_size);
        requested = true;
        (void)finish_message(tls, &body, false);
        result = read_message(tls, &body);
    }
    if (result < 0)
        return result;
    if (result != CERTIFICATE)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if ((result = check_certificates(tls, body, host)) < 0)
        return result;
    (void)finish_message(tls, &body, false);
    if ((result = read_message(tls, &body)) < 0)
        return result;
    if (result != CERTIFICATE_VERIFY)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if ((result = check_signature(tls, body)) < 0)
        return result;
    (void)finish_message(tls, &body, false);
    if ((result = read_message(tls, &body)) < 0)
        return result;
    uint8_t mac[HASH_LIMIT], digest[HASH_LIMIT], client_traffic[HASH_LIMIT],
        server_traffic[HASH_LIMIT];
    uint32_t size = hash_size(tls->hash_kind);
    finished_mac(tls, s->server_handshake, mac);
    if (result != FINISHED)
        return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    if (size_of(&body) != size || !crypto_equal(mac, body.at, size))
        return fail(tls, DECRYPT_ERROR, TLS_BAD_MESSAGE);
    if ((result = finish_message(tls, &body, true)) < 0)
        return result;
    hash_peek(&tls->transcript, digest);
    derive_secret(tls, s->master, "c ap traffic", digest, client_traffic);
    derive_secret(tls, s->master, "s ap traffic", digest, server_traffic);
    /* The client's answer: ChangeCipherSpec for middleboxes, an empty Certificate when one
       was asked for, and Finished. */
    static const uint8_t change[1] = {1};
    if ((result = send_record(tls, CHANGE_CIPHER_SPEC, change, 1)) < 0)
        return result;
    set_keys(tls, &tls->write, s->client_handshake);
    if (requested)
    {
        uint8_t certificate[1 + 255 + 3];
        uint32_t at = put(certificate, 0, request_size, 1);
        at = put_bytes(certificate, at, request_context, request_size);
        at = put(certificate, at, 0, 3);
        if ((result = send_message(tls, CERTIFICATE, certificate, at)) < 0)
            return result;
    }
    finished_mac(tls, s->client_handshake, mac);
    if ((result = send_message(tls, FINISHED, mac, size)) < 0)
        return result;
    set_keys(tls, &tls->write, client_traffic);
    set_keys(tls, &tls->read, server_traffic);
    crypto_wipe(client_traffic, sizeof(client_traffic));
    crypto_wipe(server_traffic, sizeof(server_traffic));
    tls->connected = true;
    return 0;
}

int32_t tls_start(uint32_t socket, const char *host, uint32_t timeout_ms, tls_t **result)
{
    *result = 0;
    int32_t code = x509_load_roots();
    if (code < 0)
        return code;
    tls_t *tls = heap_alloc(sizeof(tls_t));
    if (!tls)
        return TLS_NO_MEMORY;
    memset(tls, 0, sizeof(*tls));
    tls->socket = socket;
    tls->timeout_ms = timeout_ms;
    *result = tls;
    static secrets_t secrets;
    code = handshake(tls, host, &secrets);
    crypto_wipe(&secrets, sizeof(secrets));
    if (code < 0)
        tls->failed = true;
    return code;
}

/* After the handshake: tickets for later connections, which SYtem does not keep, and new keys. */
static int32_t after_handshake(tls_t *tls)
{
    int32_t result = gather_handshake(tls);
    while (result >= 0 && tls->handshake_size >= 4)
    {
        uint32_t length = (uint32_t)tls->handshake[1] << 16 | (uint32_t)tls->handshake[2] << 8 |
                          tls->handshake[3];
        if (length > HANDSHAKE_LIMIT)
            return fail(tls, HANDSHAKE_FAILURE, TLS_BAD_MESSAGE);
        if (tls->handshake_size < 4 + length)
            break;
        uint8_t type = tls->handshake[0], request = tls->handshake[4];
        if (type == KEY_UPDATE)
        {
            if (length != 1 || request > 1 || tls->handshake_size != 5)
                return fail(tls, length != 1 ? DECODE_ERROR : UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
            update_keys(tls, &tls->read);
            if (request)
            {
                static const uint8_t not_requested[1] = {0};
                if ((result = send_message(tls, KEY_UPDATE, not_requested, 1)) < 0)
                    return result;
                update_keys(tls, &tls->write);
            }
        }
        else if (type != NEW_SESSION_TICKET)
            return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
        memmove(tls->handshake, tls->handshake + 4 + length, tls->handshake_size - 4 - length);
        tls->handshake_size -= 4 + length;
    }
    return result;
}

int32_t tls_send(tls_t *tls, const void *data, uint32_t size)
{
    const uint8_t *bytes = data;
    if (!tls->connected || tls->failed)
        return TLS_BAD_MESSAGE;
    while (size)
    {
        uint32_t part = size < TLS_RECORD_LIMIT ? size : TLS_RECORD_LIMIT;
        int32_t result = send_record(tls, APPLICATION_DATA, bytes, part);
        if (result < 0)
            return result;
        bytes += part;
        size -= part;
    }
    return 0;
}

int32_t tls_receive(tls_t *tls, void *buffer, uint32_t capacity, uint32_t timeout_ms)
{
    if (!tls->connected || tls->failed)
        return TLS_BAD_MESSAGE;
    tls->timeout_ms = timeout_ms;
    for (;;)
    {
        if (tls->plain_type == APPLICATION_DATA && tls->plain_start < tls->plain_end)
        {
            uint32_t size = tls->plain_end - tls->plain_start;
            if (size > capacity)
                size = capacity;
            memcpy(buffer, tls->plain + tls->plain_start, size);
            tls->plain_start += size;
            return (int32_t)size;
        }
        if (tls->finished)
            return 0;
        int32_t result = next_record(tls);
        if (result <= 0)
            return result;
        if (tls->plain_type == ALERT)
            return alert_received(tls);
        if (tls->plain_type == HANDSHAKE && (result = after_handshake(tls)) < 0)
            return result;
        if (tls->plain_type != APPLICATION_DATA && tls->plain_type != HANDSHAKE)
            return fail(tls, UNEXPECTED_MESSAGE, TLS_BAD_MESSAGE);
    }
}

void tls_close(tls_t *tls)
{
    if (!tls)
        return;
    if (tls->connected && !tls->failed)
    {
        static const uint8_t close_notify[2] = {1, CLOSE_NOTIFY};
        (void)send_record(tls, ALERT, close_notify, 2);
    }
    heap_free(tls->handshake);
    crypto_wipe(tls, sizeof(*tls));
    heap_free(tls);
}

const char *tls_error(int32_t code)
{
    static char text[64];
    switch (code)
    {
    case TLS_BAD_MESSAGE:
        return "the server broke the TLS protocol";
    case TLS_ALERT:
    {
        if (last_alert == HANDSHAKE_FAILURE || last_alert == PROTOCOL_VERSION)
            return "the server shares no TLS settings with SYtem; it may lack TLS 1.3";
        if (last_alert == UNRECOGNIZED_NAME)
            return "the server does not serve this name over TLS";
        const char *start = "the server ended the TLS connection (alert ";
        uint32_t at = 0;
        while (start[at])
        {
            text[at] = start[at];
            ++at;
        }
        if (last_alert >= 100)
            text[at++] = (char)('0' + last_alert / 100);
        if (last_alert >= 10)
            text[at++] = (char)('0' + last_alert / 10 % 10);
        text[at++] = (char)('0' + last_alert % 10);
        text[at++] = ')';
        text[at] = '\0';
        return text;
    }
    case TLS_NO_COMMON:
        return "the server wants a TLS version or cipher SYtem lacks";
    case TLS_BAD_RECORD:
        return "TLS data was changed on the way";
    case TLS_NO_ROOTS:
        return "/Drivers/ROOTS.PEM is missing or holds no certificates";
    case TLS_UNKNOWN_ISSUER:
        return "the certificate is not signed by an authority in /Drivers/ROOTS.PEM";
    case TLS_EXPIRED:
        return "the certificate has expired or is not valid yet; check the clock";
    case TLS_WRONG_NAME:
        return "the certificate is for another name";
    case TLS_BAD_CERTIFICATE:
        return "the certificate is damaged, not for servers, or uses keys SYtem cannot check";
    case TLS_BAD_SIGNATURE:
        return "the server's signature does not match its certificate";
    case TLS_NO_MEMORY:
        return "out of memory";
    case TLS_NO_CLOCK:
        return "the clock cannot be read, and certificates need the date";
    default:
        return net_error(code);
    }
}
