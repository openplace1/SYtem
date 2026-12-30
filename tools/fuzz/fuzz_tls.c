/* TLS 1.3 and X.509 (apps/tls). An input that starts as DER (0x30) is a chain of certificates:
   each is parsed, checked as a chain for test.sytem against the roots of
   apps/drivers/ROOTS.PEM, and its signature checked with the next one's key. Any other input
   is what a server sends: tls_start reads its records (ServerHello, HelloRetryRequest, alerts,
   encrypted records) in parts of up to 1500 bytes. Certificates of TLS 1.3 come encrypted
   with keys the input cannot know, so the first form reaches them. */
#include "tls/tls.h"
#include "tls/x509.h"
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *roots;
static uint32_t roots_size;
static const uint8_t *stream;
static size_t stream_size, stream_at;
static uint8_t random_byte;

static fat32_result_t fake_stat(const char *path, fat32_entry_t *entry)
{
    memset(entry, 0, sizeof(*entry));
    if (strcmp(path, X509_ROOTS_PATH) != 0 || !roots)
        return FAT32_NOT_FOUND;
    entry->size = roots_size;
    return FAT32_OK;
}

static fat32_result_t fake_read_at(const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                                   uint32_t *count)
{
    *count = 0;
    if (strcmp(path, X509_ROOTS_PATH) != 0 || !roots || offset > roots_size)
        return FAT32_NOT_FOUND;
    *count = roots_size - offset < capacity ? roots_size - offset : capacity;
    memcpy(buffer, roots + offset, *count);
    return FAT32_OK;
}

static bool fake_rtc(rtc_time_t *time)
{
    *time = (rtc_time_t){.year = 2026, .month = 11, .day = 25, .hour = 12};
    return true;
}

/* The same bytes every run, so that a fault repeats */
static bool fake_random(void *buffer, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        ((uint8_t *)buffer)[i] = (uint8_t)(random_byte++ * 151u + 7u);
    return true;
}

static const app_api_t fake_api = {
    .stat = fake_stat, .read_at = fake_read_at, .rtc_read = fake_rtc, .random = fake_random};
const app_api_t *app_api = &fake_api;

/* The socket (apps/net/client.c is built with its own net_tcp_send and net_tcp_receive renamed) */
int32_t net_tcp_send(uint32_t socket, const void *data, uint32_t size)
{
    (void)socket;
    (void)data;
    return (int32_t)size;
}

int32_t net_tcp_receive(uint32_t socket, void *buffer, uint32_t capacity, uint32_t timeout_ms)
{
    (void)socket;
    (void)timeout_ms;
    size_t part = stream_size - stream_at;
    if (part > capacity)
        part = capacity;
    if (part > 1500)
        part = 1500;
    memcpy(buffer, stream + stream_at, part);
    stream_at += part;
    return (int32_t)part;
}

int LLVMFuzzerInitialize(int *argc, char ***argv)
{
    (void)argc;
    (void)argv;
    const char *path = getenv("FUZZ_ROOTS") ? getenv("FUZZ_ROOTS") : "apps/drivers/ROOTS.PEM";
    FILE *file = fopen(path, "rb");
    if (file)
    {
        roots = malloc(1u << 20);
        roots_size = roots ? (uint32_t)fread(roots, 1, 1u << 20, file) : 0;
        fclose(file);
    }
    if (!roots_size)
        fprintf(stderr, "fuzz_tls: no roots in %s; chains are checked without them\n", path);
    return 0;
}

static uint32_t der_length(const uint8_t *data, size_t size)
{
    if (size < 2 || data[0] != 0x30)
        return 0;
    if (data[1] < 0x80)
        return 2u + data[1];
    unsigned bytes = data[1] & 0x7Fu;
    if (bytes == 0 || bytes > 3 || size < 2u + bytes)
        return 0;
    uint32_t length = 0;
    for (unsigned i = 0; i < bytes; ++i)
        length = length << 8 | data[2 + i];
    return 2u + bytes + length;
}

static void chain(const uint8_t *data, size_t size)
{
    x509_t certificates[X509_CHAIN_LIMIT];
    uint32_t count = 0;
    size_t at = 0;
    while (count < X509_CHAIN_LIMIT && at < size)
    {
        uint32_t length = der_length(data + at, size - at);
        if (!length || length > size - at)
            length = (uint32_t)(size - at);
        if (x509_parse(data + at, length, &certificates[count]))
            ++count;
        at += length;
    }
    if (!count)
        return;
    for (uint32_t i = 0; i + 1 < count; ++i)
        (void)x509_verify(&certificates[i + 1], certificates[i].sign_kind, certificates[i].sign_hash,
                          certificates[i].signed_part.data, certificates[i].signed_part.size,
                          certificates[i].signature.data, certificates[i].signature.size);
    int64_t now = x509_seconds(2026, 11, 25, 12, 0, 0);
    (void)x509_check_chain(certificates, count, "test.sytem", now);
    (void)x509_check_chain(certificates, count, "192.168.1.1", now);
    (void)x509_check_chain(certificates, count, "[fe80::1]", now);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    random_byte = 0;
    if (size && data[0] == 0x30)
    {
        chain(data, size);
        return 0;
    }
    stream = data;
    stream_size = size;
    stream_at = 0;
    tls_t *tls = 0;
    if (tls_start(1, "test.sytem", 1000, &tls) == 0 && tls)
    {
        uint8_t buffer[512];
        (void)tls_send(tls, "GET / HTTP/1.1\r\n\r\n", 18);
        for (int i = 0; i < 8 && tls_receive(tls, buffer, sizeof(buffer), 1000) > 0; ++i)
            ;
    }
    if (tls)
        tls_close(tls);
    return 0;
}
