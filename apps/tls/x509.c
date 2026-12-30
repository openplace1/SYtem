#include "x509.h"
#include "crypto.h"
#include "lib/heap.h"
#include "net/client.h"
#include "runtime.h"
#include "tls.h"

/* Clocks of SYtem keep local time, so a day of slack covers any time zone. */
#define SLACK_SECONDS 86400

typedef struct
{
    const uint8_t *at;
    const uint8_t *end;
} der_t;

static const uint8_t oid_rsa[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01};
static const uint8_t oid_rsa_pss[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0A};
static const uint8_t oid_rsa_sha256[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0B};
static const uint8_t oid_rsa_sha384[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0C};
static const uint8_t oid_rsa_sha512[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x0D};
static const uint8_t oid_mgf1[] = {0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x08};
static const uint8_t oid_ec[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};
static const uint8_t oid_p256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
static const uint8_t oid_p384[] = {0x2B, 0x81, 0x04, 0x00, 0x22};
static const uint8_t oid_ecdsa_sha256[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02};
static const uint8_t oid_ecdsa_sha384[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x03};
static const uint8_t oid_ecdsa_sha512[] = {0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x04};
static const uint8_t oid_sha256[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x01};
static const uint8_t oid_sha384[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x02};
static const uint8_t oid_sha512[] = {0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03};
static const uint8_t oid_server_auth[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03, 0x01};
static const uint8_t oid_any_purpose[] = {0x55, 0x1D, 0x25, 0x00};
/* Extensions that change nothing in the check, so they may be critical. */
static const uint8_t oid_info_access[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x01, 0x01};
static const uint8_t oid_subject_access[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x01, 0x0B};
static const uint8_t oid_tls_feature[] = {0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x01, 0x18};
static const uint8_t oid_timestamps[] = {0x2B, 0x06, 0x01, 0x04, 0x01,
                                         0xD6, 0x79, 0x02, 0x04, 0x02};

static x509_t *roots;
static uint32_t root_count;

static uint32_t left(const der_t *der)
{
    return (uint32_t)(der->end - der->at);
}

static bool same_bytes(const uint8_t *a, const uint8_t *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool is(const der_t *oid, const uint8_t *bytes, uint32_t size)
{
    return left(oid) == size && same_bytes(oid->at, bytes, size);
}

#define IS(oid, constant) is(oid, constant, sizeof(constant))

static x509_bytes_t span(const uint8_t *start, const uint8_t *end)
{
    return (x509_bytes_t){start, (uint32_t)(end - start)};
}

static der_t view(x509_bytes_t bytes)
{
    return (der_t){bytes.data, bytes.data + bytes.size};
}

/* Reads the next element: its tag, its contents, and where it starts. Tags above 30 and
   lengths of 16 MiB or more do not occur in certificates. */
static bool next(der_t *der, uint8_t *tag, der_t *inside, const uint8_t **start)
{
    const uint8_t *at = der->at;
    uint32_t rest = left(der);
    if (rest < 2 || (at[0] & 0x1F) == 0x1F)
        return false;
    uint32_t length = at[1];
    at += 2;
    rest -= 2;
    if (length & 0x80)
    {
        uint32_t count = length & 0x7F;
        if (count == 0 || count > 3 || rest < count)
            return false;
        length = 0;
        for (uint32_t i = 0; i < count; ++i)
            length = length << 8 | *at++;
        rest -= count;
    }
    if (length > rest)
        return false;
    *tag = der->at[0];
    if (start)
        *start = der->at;
    inside->at = at;
    inside->end = at + length;
    der->at = at + length;
    return true;
}

static bool expect(der_t *der, uint8_t tag, der_t *inside)
{
    der_t copy = *der;
    uint8_t found;
    if (!next(&copy, &found, inside, 0) || found != tag)
        return false;
    *der = copy;
    return true;
}

/* Reads an element with this tag when one comes next. */
static bool optional(der_t *der, uint8_t tag, der_t *inside)
{
    return der->at < der->end && der->at[0] == tag && expect(der, tag, inside);
}

/* AlgorithmIdentifier of a hash: SEQUENCE { OID, NULL OPTIONAL }. */
static uint32_t hash_algorithm(der_t *der)
{
    der_t algorithm, oid, empty;
    if (!expect(der, 0x30, &algorithm) || !expect(&algorithm, 0x06, &oid))
        return 0;
    (void)optional(&algorithm, 0x05, &empty);
    if (left(&algorithm))
        return 0;
    return IS(&oid, oid_sha256)   ? HASH_SHA256
           : IS(&oid, oid_sha384) ? HASH_SHA384
           : IS(&oid, oid_sha512) ? HASH_SHA512
                                  : 0;
}

/* RSASSA-PSS-params: only the same hash for the message and MGF1, and a salt as long as it. */
static uint32_t pss_hash(der_t parameters)
{
    der_t list, part, mgf, oid, salt;
    if (!expect(&parameters, 0x30, &list) || !expect(&list, 0xA0, &part))
        return 0;
    uint32_t hash = hash_algorithm(&part);
    if (!hash || !expect(&list, 0xA1, &part) || !expect(&part, 0x30, &mgf) ||
        !expect(&mgf, 0x06, &oid) || !IS(&oid, oid_mgf1) || hash_algorithm(&mgf) != hash ||
        !expect(&list, 0xA2, &part) || !expect(&part, 0x02, &salt) || left(&salt) != 1 ||
        salt.at[0] != hash_size(hash))
        return 0;
    if (optional(&list, 0xA3, &part) &&
        (!expect(&part, 0x02, &salt) || left(&salt) != 1 || salt.at[0] != 1))
        return 0;
    return left(&list) ? 0 : hash;
}

/* The contents of a signature's AlgorithmIdentifier; kind 0 for algorithms SYtem lacks. */
static void signature_algorithm(der_t algorithm, uint32_t *kind, uint32_t *hash)
{
    der_t oid;
    *kind = *hash = 0;
    if (!expect(&algorithm, 0x06, &oid))
        return;
    if (IS(&oid, oid_rsa_sha256) || IS(&oid, oid_rsa_sha384) || IS(&oid, oid_rsa_sha512))
    {
        *kind = X509_SIGN_RSA_PKCS1;
        *hash = oid.at[8] == 0x0B ? HASH_SHA256 : oid.at[8] == 0x0C ? HASH_SHA384 : HASH_SHA512;
    }
    else if (IS(&oid, oid_ecdsa_sha256) || IS(&oid, oid_ecdsa_sha384) || IS(&oid, oid_ecdsa_sha512))
    {
        *kind = X509_SIGN_ECDSA;
        *hash = oid.at[7] == 0x02 ? HASH_SHA256 : oid.at[7] == 0x03 ? HASH_SHA384 : HASH_SHA512;
    }
    else if (IS(&oid, oid_rsa_pss) && (*hash = pss_hash(algorithm)) != 0)
        *kind = X509_SIGN_RSA_PSS;
}

int64_t x509_seconds(uint32_t year, uint32_t month, uint32_t day, uint32_t hour, uint32_t minute,
                     uint32_t second)
{
    /* Days since 1970 counted in years that start in March, so leap days come last. */
    int32_t y = (int32_t)year - (month <= 2);
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    uint32_t year_of_era = (uint32_t)(y - era * 400);
    uint32_t day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    uint32_t day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    int32_t days = era * 146097 + (int32_t)day_of_era - 719468;
    return (int64_t)days * 86400 + hour * 3600 + minute * 60 + second;
}

static bool two_digits(const uint8_t *text, uint32_t *value)
{
    if (text[0] < '0' || text[0] > '9' || text[1] < '0' || text[1] > '9')
        return false;
    *value = (uint32_t)(text[0] - '0') * 10 + (uint32_t)(text[1] - '0');
    return true;
}

/* UTCTime YYMMDDHHMMSSZ or GeneralizedTime YYYYMMDDHHMMSSZ. */
static bool read_time(der_t *der, int64_t *seconds)
{
    der_t inside;
    uint8_t tag;
    if (!next(der, &tag, &inside, 0))
        return false;
    const uint8_t *t = inside.at;
    uint32_t century, year, month, day, hour, minute, second;
    if (tag == 0x17 && left(&inside) == 13 && two_digits(t, &year))
        year += year < 50 ? 2000 : 1900;
    else if (tag == 0x18 && left(&inside) == 15 && two_digits(t, &century) &&
             two_digits(t + 2, &year))
    {
        year += century * 100;
        t += 2;
    }
    else
        return false;
    if (!two_digits(t + 2, &month) || !two_digits(t + 4, &day) || !two_digits(t + 6, &hour) ||
        !two_digits(t + 8, &minute) || !two_digits(t + 10, &second) || t[12] != 'Z' || month < 1 ||
        month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
        return false;
    *seconds = x509_seconds(year, month, day, hour, minute, second);
    return true;
}

/* SubjectPublicKeyInfo; keys of other kinds leave key_kind 0. */
static bool read_key(der_t info, x509_t *c)
{
    der_t algorithm, oid, bits, curve, key, modulus, exponent;
    if (!expect(&info, 0x30, &algorithm) || !expect(&algorithm, 0x06, &oid) ||
        !expect(&info, 0x03, &bits) || !left(&bits) || bits.at[0] || left(&info))
        return false;
    ++bits.at;
    if (IS(&oid, oid_rsa))
    {
        if (expect(&bits, 0x30, &key) && expect(&key, 0x02, &modulus) &&
            expect(&key, 0x02, &exponent))
        {
            c->key = span(modulus.at, modulus.end);
            c->exponent = span(exponent.at, exponent.end);
            c->key_kind = X509_KEY_RSA;
        }
    }
    else if (IS(&oid, oid_ec) && expect(&algorithm, 0x06, &curve))
    {
        c->key = span(bits.at, bits.end);
        c->key_kind = IS(&curve, oid_p256)   ? X509_KEY_P256
                      : IS(&curve, oid_p384) ? X509_KEY_P384
                                             : 0;
    }
    return true;
}

static bool read_extension(const der_t *oid, der_t value, bool critical, x509_t *c)
{
    der_t inside, part;
    if (left(oid) == 3 && oid->at[0] == 0x55 && oid->at[1] == 0x1D)
        switch (oid->at[2])
        {
        case 0x11: /* subjectAltName */
            if (!expect(&value, 0x30, &inside))
                return false;
            c->names = span(inside.at, inside.end);
            return true;
        case 0x13: /* basicConstraints */
            if (!expect(&value, 0x30, &inside))
                return false;
            if (optional(&inside, 0x01, &part))
                c->ca = left(&part) == 1 && part.at[0];
            if (optional(&inside, 0x02, &part))
            {
                if (!left(&part) || left(&part) > 2 || part.at[0] & 0x80)
                    return false;
                c->path_limit = left(&part) == 1 ? part.at[0] : part.at[0] << 8 | part.at[1];
            }
            return true;
        case 0x0F: /* keyUsage */
            if (!expect(&value, 0x03, &inside) || !left(&inside))
                return false;
            c->has_key_usage = true;
            c->key_usage = left(&inside) > 1 ? inside.at[1] : 0;
            return true;
        case 0x25: /* extKeyUsage */
            if (!expect(&value, 0x30, &inside))
                return false;
            c->server_auth = false;
            while (expect(&inside, 0x06, &part))
                if (IS(&part, oid_server_auth) || IS(&part, oid_any_purpose))
                    c->server_auth = true;
            return true;
        case 0x1E: /* nameConstraints */
            if (!expect(&value, 0x30, &inside))
                return false;
            if (optional(&inside, 0xA0, &part))
                c->permitted = span(part.at, part.end);
            if (optional(&inside, 0xA1, &part))
                c->excluded = span(part.at, part.end);
            return true;
        case 0x09: /* subjectDirectoryAttributes */
        case 0x0E: /* subjectKeyIdentifier */
        case 0x12: /* issuerAltName */
        case 0x1F: /* cRLDistributionPoints */
        case 0x20: /* certificatePolicies */
        case 0x21: /* policyMappings */
        case 0x23: /* authorityKeyIdentifier */
        case 0x24: /* policyConstraints */
        case 0x2E: /* freshestCRL */
        case 0x36: /* inhibitAnyPolicy */
            return true;
        }
    if (!IS(oid, oid_info_access) && !IS(oid, oid_subject_access) && !IS(oid, oid_tls_feature) &&
        !IS(oid, oid_timestamps) && critical)
        c->unknown_critical = true;
    return true;
}

static bool read_extensions(der_t list, x509_t *c)
{
    der_t extension, oid, flag, value;
    while (left(&list))
    {
        bool critical = false;
        if (!expect(&list, 0x30, &extension) || !expect(&extension, 0x06, &oid))
            return false;
        if (optional(&extension, 0x01, &flag))
            critical = left(&flag) == 1 && flag.at[0];
        if (!expect(&extension, 0x04, &value) || left(&extension) ||
            !read_extension(&oid, value, critical, c))
            return false;
    }
    return true;
}

bool x509_parse(const uint8_t *der, uint32_t size, x509_t *c)
{
    *c = (x509_t){.path_limit = -1, .server_auth = true};
    der_t all = {der, der + size}, certificate, tbs, algorithm, inner, bits, part, validity, key;
    const uint8_t *start, *algorithm_start, *inner_start;
    uint8_t tag;
    if (!expect(&all, 0x30, &certificate) || left(&all) ||
        !next(&certificate, &tag, &tbs, &start) || tag != 0x30)
        return false;
    c->signed_part = span(start, tbs.end);
    if (!next(&certificate, &tag, &algorithm, &algorithm_start) || tag != 0x30 ||
        !expect(&certificate, 0x03, &bits) || !left(&bits) || bits.at[0] || left(&certificate))
        return false;
    c->signature = span(bits.at + 1, bits.end);
    signature_algorithm(algorithm, &c->sign_kind, &c->sign_hash);
    /* version (v3 has extensions), serialNumber, and the signature algorithm again */
    if (optional(&tbs, 0xA0, &part) &&
        (!expect(&part, 0x02, &inner) || left(&inner) != 1 || inner.at[0] > 2))
        return false;
    if (!expect(&tbs, 0x02, &part) || !next(&tbs, &tag, &inner, &inner_start) || tag != 0x30 ||
        inner.end - inner_start != algorithm.end - algorithm_start ||
        !same_bytes(inner_start, algorithm_start, (uint32_t)(algorithm.end - algorithm_start)))
        return false;
    if (!next(&tbs, &tag, &part, &start) || tag != 0x30)
        return false;
    c->issuer = span(start, part.end);
    if (!expect(&tbs, 0x30, &validity) || !read_time(&validity, &c->not_before) ||
        !read_time(&validity, &c->not_after) || left(&validity))
        return false;
    if (!next(&tbs, &tag, &part, &start) || tag != 0x30)
        return false;
    c->subject = span(start, part.end);
    if (!expect(&tbs, 0x30, &key) || !read_key(key, c))
        return false;
    (void)optional(&tbs, 0x81, &part);
    (void)optional(&tbs, 0x82, &part);
    if (optional(&tbs, 0xA3, &part) &&
        (!expect(&part, 0x30, &inner) || left(&part) || !read_extensions(inner, c)))
        return false;
    return !left(&tbs);
}

bool x509_verify(const x509_t *signer, uint32_t sign_kind, uint32_t hash_kind, const uint8_t *data,
                 uint32_t size, const uint8_t *signature, uint32_t signature_size)
{
    uint8_t digest[HASH_LIMIT];
    if (!hash_kind)
        return false;
    hash_data(hash_kind, data, size, digest);
    const x509_bytes_t *key = &signer->key, *exponent = &signer->exponent;
    switch (sign_kind)
    {
    case X509_SIGN_ECDSA:
        if (signer->key_kind != X509_KEY_P256 && signer->key_kind != X509_KEY_P384)
            return false;
        return ecdsa_verify(signer->key_kind == X509_KEY_P256 ? CURVE_P256 : CURVE_P384, key->data,
                            key->size, digest, hash_size(hash_kind), signature, signature_size);
    case X509_SIGN_RSA_PKCS1:
        return signer->key_kind == X509_KEY_RSA &&
               rsa_verify_pkcs1(key->data, key->size, exponent->data, exponent->size, hash_kind,
                                digest, signature, signature_size);
    case X509_SIGN_RSA_PSS:
        return signer->key_kind == X509_KEY_RSA &&
               rsa_verify_pss(key->data, key->size, exponent->data, exponent->size, hash_kind,
                              digest, signature, signature_size);
    }
    return false;
}

/* Roots */

static int base64_value(uint8_t c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

static bool text_at(const uint8_t *text, uint32_t size, uint32_t at, const char *word)
{
    for (uint32_t i = 0; word[i]; ++i)
        if (at + i >= size || text[at + i] != (uint8_t)word[i])
            return false;
    return true;
}

/* Each certificate is decoded over its own text, which is longer, so the DER of all of them
   stays in the buffer of the file for the life of the program. */
int32_t x509_load_roots(void)
{
    static const char begin[] = "-----BEGIN CERTIFICATE-----", end[] = "-----END CERTIFICATE-----";
    if (root_count)
        return 0;
    fat32_entry_t entry;
    if (app_api->stat(X509_ROOTS_PATH, &entry) != FAT32_OK || entry.directory || !entry.size)
        return TLS_NO_ROOTS;
    uint8_t *text = heap_alloc(entry.size);
    uint32_t size = 0, blocks = 0, count = 0;
    if (!text)
        return TLS_NO_MEMORY;
    /* read_at takes 64 KiB a call. */
    while (size < entry.size)
    {
        uint32_t part = entry.size - size < 65536u ? entry.size - size : 65536u;
        if (app_api->read_at(X509_ROOTS_PATH, size, text + size, part, &count) != FAT32_OK ||
            !count)
        {
            heap_free(text);
            return TLS_NO_ROOTS;
        }
        size += count;
    }
    for (uint32_t at = 0; at < size; ++at)
        blocks += text_at(text, size, at, begin);
    roots = blocks ? heap_alloc(blocks * sizeof(x509_t)) : 0;
    if (!roots)
    {
        heap_free(text);
        return blocks ? TLS_NO_MEMORY : TLS_NO_ROOTS;
    }
    uint32_t in = 0, out = 0;
    while (in < size && root_count < blocks)
    {
        if (!text_at(text, size, in, begin))
        {
            ++in;
            continue;
        }
        in += sizeof(begin) - 1;
        uint32_t start = out, bits = 0, value = 0;
        while (in < size && text[in] != '-')
        {
            int digit = base64_value(text[in++]);
            if (digit < 0)
                continue;
            value = value << 6 | (uint32_t)digit;
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                text[out++] = (uint8_t)(value >> bits);
            }
        }
        if (text_at(text, size, in, end) &&
            x509_parse(text + start, out - start, &roots[root_count]))
            ++root_count;
        else
            out = start;
    }
    return root_count ? 0 : TLS_NO_ROOTS;
}

/* The chain */

static char lower(uint8_t c)
{
    return (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
}

static bool same_text(const uint8_t *a, const uint8_t *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        if (lower(a[i]) != lower(b[i]))
            return false;
    return true;
}

/* A dNSName of the certificate against the host; *.example.com stands for one whole label in
   front of a name of two labels at least. */
static bool name_fits(const uint8_t *name, uint32_t size, const uint8_t *host, uint32_t host_size)
{
    if (size && name[size - 1] == '.')
        --size;
    if (size > 2 && name[0] == '*' && name[1] == '.')
    {
        uint32_t dot = 0;
        bool two_labels = false;
        while (dot < host_size && host[dot] != '.')
            ++dot;
        for (uint32_t i = 2; i < size; ++i)
            two_labels |= name[i] == '.';
        return dot > 0 && two_labels && host_size - dot == size - 1 &&
               same_text(name + 1, host + dot, size - 1);
    }
    return size == host_size && same_text(name, host, size);
}

static bool host_fits(const x509_t *leaf, const char *host)
{
    uint32_t host_size = 0, address = 0;
    while (host[host_size])
        ++host_size;
    if (host_size && host[host_size - 1] == '.')
        --host_size;
    const char *rest = host;
    bool numeric = net_parse_address(&rest, &address) && !*rest;
    net_ip_t six;
    rest = host;
    bool numeric6 = host[0] == '[' && net_parse_ip(&rest, &six) && !*rest;
    der_t names = view(leaf->names), name;
    uint8_t tag;
    while (next(&names, &tag, &name, 0))
    {
        if (numeric6)
        {
            if (tag == 0x87 && left(&name) == 16)
            {
                bool equal = true;
                for (unsigned i = 0; i < 16; ++i)
                    equal &= name.at[i] == six.bytes[i];
                if (equal)
                    return true;
            }
        }
        else if (numeric && tag == 0x87 && left(&name) == 4)
        {
            bool equal = true;
            for (unsigned i = 0; i < 4; ++i)
                equal &= name.at[i] == (uint8_t)(address >> (8 * i));
            if (equal)
                return true;
        }
        else if (!numeric && tag == 0x82 &&
                 name_fits(name.at, left(&name), (const uint8_t *)host, host_size))
            return true;
    }
    return false;
}

/* A dNSName constraint covers its name and the names below it; one that starts with a dot
   only the names below. An iPAddress constraint is an address and a mask. */
static bool covered(const der_t *base, uint8_t tag, const der_t *name)
{
    uint32_t size = left(name), base_size = left(base);
    if (tag == 0x87)
    {
        if (base_size != 8 || size != 4)
            return false;
        for (unsigned i = 0; i < 4; ++i)
            if ((name->at[i] & base->at[4 + i]) != (base->at[i] & base->at[4 + i]))
                return false;
        return true;
    }
    if (!base_size)
        return true;
    if (size < base_size || !same_text(base->at, name->at + size - base_size, base_size))
        return false;
    if (size == base_size)
        return base->at[0] != '.';
    return base->at[0] == '.' || name->at[size - base_size - 1] == '.';
}

/* Whether a subtree of the list covers the name; *seen tells if any has the name's type. */
static bool in_trees(x509_bytes_t trees, uint8_t tag, const der_t *name, bool *seen)
{
    der_t list = view(trees), subtree, base;
    uint8_t found;
    bool result = false;
    *seen = false;
    while (expect(&list, 0x30, &subtree))
        if (next(&subtree, &found, &base, 0) && found == tag)
        {
            *seen = true;
            result |= covered(&base, tag, name);
        }
    return result;
}

/* Name constraints of a CA, applied to the names of the server's certificate. */
static bool names_allowed(const x509_t *ca, const x509_t *leaf)
{
    der_t names = view(leaf->names), name;
    uint8_t tag;
    bool seen;
    if (!ca->permitted.size && !ca->excluded.size)
        return true;
    while (next(&names, &tag, &name, 0))
    {
        if (tag != 0x82 && tag != 0x87)
            continue;
        if (in_trees(ca->excluded, tag, &name, &seen))
            return false;
        if (!in_trees(ca->permitted, tag, &name, &seen) && seen)
            return false;
    }
    return true;
}

static bool signed_by(const x509_t *child, const x509_t *parent)
{
    return child->issuer.size == parent->subject.size &&
           same_bytes(child->issuer.data, parent->subject.data, child->issuer.size) &&
           x509_verify(parent, child->sign_kind, child->sign_hash, child->signed_part.data,
                       child->signed_part.size, child->signature.data, child->signature.size);
}

static bool valid_at(const x509_t *c, int64_t now)
{
    return now + SLACK_SECONDS >= c->not_before && now - SLACK_SECONDS <= c->not_after;
}

int32_t x509_check_chain(const x509_t *chain, uint32_t count, const char *host, int64_t now)
{
    if (!count || !root_count)
        return count ? TLS_NO_ROOTS : TLS_BAD_CERTIFICATE;
    const x509_t *leaf = &chain[0], *current = leaf;
    if (!host_fits(leaf, host))
        return TLS_WRONG_NAME;
    if (!valid_at(leaf, now))
        return TLS_EXPIRED;
    if (leaf->unknown_critical || !leaf->server_auth ||
        (leaf->has_key_usage && !(leaf->key_usage & 0x80)))
        return TLS_BAD_CERTIFICATE;
    bool used[X509_CHAIN_LIMIT] = {true};
    for (uint32_t below = 0; below < X509_CHAIN_LIMIT; ++below)
    {
        /* A root ends the chain; its dates are not checked, as browsers do not either. */
        for (uint32_t i = 0; i < root_count; ++i)
            if (signed_by(current, &roots[i]))
                return names_allowed(&roots[i], leaf) ? 0 : TLS_BAD_CERTIFICATE;
        const x509_t *issuer = 0;
        for (uint32_t i = 1; i < count && i < X509_CHAIN_LIMIT && !issuer; ++i)
            if (!used[i] && signed_by(current, &chain[i]))
            {
                used[i] = true;
                issuer = &chain[i];
            }
        if (!issuer)
            return TLS_UNKNOWN_ISSUER;
        if (!valid_at(issuer, now))
            return TLS_EXPIRED;
        if (!issuer->ca || issuer->unknown_critical || !issuer->server_auth ||
            (issuer->has_key_usage && !(issuer->key_usage & 0x04)) ||
            (issuer->path_limit >= 0 && below > (uint32_t)issuer->path_limit) ||
            !names_allowed(issuer, leaf))
            return TLS_BAD_CERTIFICATE;
        current = issuer;
    }
    return TLS_UNKNOWN_ISSUER;
}
