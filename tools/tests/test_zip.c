/* ZIP archives (apps/lib/zip.c) on the build computer: test_zip ARCHIVE.ZIP, the archive of
   tools/make_test_zip.py */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zip.h"

static int checks, failures;

static void check(int ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

typedef struct
{
    const uint8_t *bytes;
    uint32_t size;
} memory_t;

static uint32_t memory_read(void *context, uint32_t offset, uint8_t *buffer, uint32_t size)
{
    const memory_t *m = context;
    if (offset > m->size)
        return 0;
    uint32_t n = m->size - offset < size ? m->size - offset : size;
    memcpy(buffer, m->bytes + offset, n);
    return n;
}

static uint8_t out[1 << 16], scratch[1 << 16];

static int find(const zip_t *zip, const char *name, zip_entry_t *found)
{
    uint32_t cursor = 0;
    while (zip_next(zip, &cursor, found))
        if (!strcmp(found->name, name))
            return 1;
    return 0;
}

static void test_archive(uint8_t *bytes, uint32_t size)
{
    memory_t m = {bytes, size};
    zip_t zip;
    check(zip_open(&zip, memory_read, &m, size) == ZIP_OK && zip.entries == 6, "open: six entries behind a comment");
    zip_entry_t e;
    uint32_t cursor = 0, count = 0;
    while (zip_next(&zip, &cursor, &e))
        ++count;
    check(count == 6 && cursor == zip.directory_size, "next: every entry of the central directory");
    check(find(&zip, "docs/", &e) && e.directory && zip_safe_name(e.name), "a folder entry");
    check(find(&zip, "docs/readme.txt", &e) && e.method == 0 &&
              zip_extract(&zip, &e, 0, 0, out, sizeof(out)) == 26 && !memcmp(out, "Hello from a stored file.\n", 26),
          "extract a stored file");
    check(find(&zip, "docs/long.txt", &e) && e.method == 8 && e.compressed < 1000 &&
              zip_extract(&zip, &e, scratch, sizeof(scratch), out, sizeof(out)) == 30000 && !memcmp(out + 29994, "SYtem ", 6),
          "extract a deflated file of 30000 bytes");
    check(zip_extract(&zip, &e, scratch, sizeof(scratch), out, 29999) == ZIP_TOO_BIG &&
              zip_extract(&zip, &e, scratch, 10, out, sizeof(out)) == ZIP_TOO_BIG,
          "too small buffers are refused");
    check(find(&zip, "empty.txt", &e) && zip_extract(&zip, &e, scratch, sizeof(scratch), out, sizeof(out)) == 0,
          "an empty file");
    check(find(&zip, "../evil.txt", &e) && !zip_safe_name(e.name), "a name going up is not safe");
    check(find(&zip, "za\xC5\xBC\xC3\xB3\xC5\x82\xC4\x87.txt", &e) &&
              zip_extract(&zip, &e, scratch, sizeof(scratch), out, sizeof(out)) == 15 && !memcmp(out, "g\xC4\x99\xC5\x9Bl\xC4\x85 ja\xC5\xBA\xC5\x84", 15),
          "a UTF-8 name and its text");
    /* one changed byte of the deflated data: the CRC or the stream notices */
    check(find(&zip, "docs/readme.txt", &e), "find again");
    uint32_t data = e.local + 30 + (uint32_t)(bytes[e.local + 26] | bytes[e.local + 27] << 8) +
                    (uint32_t)(bytes[e.local + 28] | bytes[e.local + 29] << 8);
    bytes[data + 3] ^= 0x20;
    check(zip_extract(&zip, &e, 0, 0, out, sizeof(out)) == ZIP_CRC, "a changed byte fails the CRC-32");
    bytes[data + 3] ^= 0x20;
    /* every shorter archive and every byte of the end changed: no read outside, no crash */
    for (uint32_t cut = 0; cut < size; ++cut)
    {
        memory_t part = {bytes, cut};
        zip_t z;
        if (zip_open(&z, memory_read, &part, cut) == ZIP_OK)
        {
            uint32_t c = 0;
            while (zip_next(&z, &c, &e))
                (void)zip_extract(&z, &e, scratch, sizeof(scratch), out, sizeof(out));
        }
    }
    uint8_t *copy = malloc(size);
    for (uint32_t at = zip.directory; at < size; ++at)
        for (int bit = 0; bit < 8; ++bit)
        {
            memcpy(copy, bytes, size);
            copy[at] ^= (uint8_t)(1u << bit);
            memory_t changed = {copy, size};
            zip_t z;
            if (zip_open(&z, memory_read, &changed, size) == ZIP_OK)
            {
                uint32_t c = 0;
                while (zip_next(&z, &c, &e))
                    (void)zip_extract(&z, &e, scratch, sizeof(scratch), out, sizeof(out));
            }
        }
    free(copy);
    check(1, "cut and changed archives are read without a fault");
}

static void test_names(void)
{
    check(zip_safe_name("a/b/c.txt") && zip_safe_name("folder/") && zip_safe_name("..a") && zip_safe_name("a..b/c"),
          "safe names");
    check(!zip_safe_name("") && !zip_safe_name("/etc") && !zip_safe_name("a/../b") && !zip_safe_name("..") &&
              !zip_safe_name("./a") && !zip_safe_name("a//b") && !zip_safe_name("a\\b") && !zip_safe_name("C:x") &&
              !zip_safe_name("a\x01") && !zip_safe_name("/") && !zip_safe_name("a/./") && !zip_safe_name("a/.."),
          "unsafe names");
    memory_t m = {(const uint8_t *)"not a zip at all, just text....", 31};
    zip_t zip;
    check(zip_open(&zip, memory_read, &m, 31) == ZIP_NOT_ZIP && zip_open(&zip, memory_read, &m, 3) == ZIP_NOT_ZIP,
          "text is no archive");
    /* an empty archive: only the end record */
    static const uint8_t empty[22] = {0x50, 0x4B, 0x05, 0x06};
    memory_t e = {empty, 22};
    check(zip_open(&zip, memory_read, &e, 22) == ZIP_OK && zip.entries == 0, "an empty archive");
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return 2;
    static uint8_t bytes[1 << 16];
    uint32_t size = (uint32_t)fread(bytes, 1, sizeof(bytes), f);
    fclose(f);
    test_archive(bytes, size);
    test_names();
    printf("test_zip: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
