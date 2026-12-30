/* SYStore's repositories without the network (apps/gui/apps/store_repo.c, docs/STORE.TXT) */
#include <stdio.h>
#include <string.h>
#include "store_repo.h"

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

/* A repository key and its signatures, made once by tools/store_sign.py (RFC 6979: the same
   signature again) from the private keys SHA-256("SYStore test repository key") and
   SHA-256("another key") */
static const char test_public[] = "043a4fe395c5e9a1eaad5f5044a10ffd11c42c58f76ceeff3c531d707126e5f4e60cc707e1b54ec5abbba5f4f722d393c8ecbda8e44e32313e31c17593dc472797";
static const char test_index[] =
    "# test\r\n"
    "@format 2\r\n"
    "@serial 1000\r\n"
    "@expires 2030-06-30\r\n"
    "PAIRS PAIRS.BIN 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8 APP.CFG:b79606fb3afea5bd1609ed40b622142f1c98125abcfe89a76a661b0e8e343910 LOGO.BMP:3598ce6f965b2481fe26316c06b30950c46ac7f8e7229f104aa78f579997668d SHOT1.BMP\r\n";
static const uint8_t test_signature[] = {0x30, 0x44, 0x02, 0x20, 0x1A, 0xE0, 0x07, 0x6F, 0x5B, 0x8F, 0x60, 0x65, 0xAE, 0x87, 0x4A, 0xFA, 0xE7, 0x68, 0x1A, 0xAE, 0xDA, 0x4F, 0x11, 0x85, 0x6D, 0x25, 0xDE, 0x1A, 0x99, 0x0A, 0x94, 0xB4, 0xE0, 0x51, 0x18, 0x3A, 0x02, 0x20, 0x71, 0x67, 0x9F, 0x35, 0xB9, 0xA1, 0x77, 0x85, 0xC1, 0x75, 0x8F, 0x08, 0x5B, 0x01, 0x26, 0x51, 0xB7, 0x08, 0x51, 0x61, 0x62, 0xF8, 0x89, 0x1C, 0xB3, 0xD1, 0x00, 0x23, 0x09, 0xB3, 0x78, 0xE3};
static const uint8_t other_signature[] = {0x30, 0x45, 0x02, 0x21, 0x00, 0xA3, 0xFA, 0x20, 0x50, 0x33, 0x9A, 0xC2, 0x2E, 0xC5, 0xEE, 0x57, 0xBB, 0xA3, 0x23, 0xD8, 0xC6, 0x70, 0x3D, 0xDF, 0x1B, 0x9B, 0x56, 0x5B, 0x83, 0xD0, 0x0D, 0x29, 0x5D, 0xB4, 0xE3, 0x49, 0x42, 0x02, 0x20, 0x52, 0x0F, 0x83, 0x99, 0x0E, 0x19, 0x17, 0x5E, 0xCD, 0xF0, 0xD5, 0x4E, 0xB2, 0x1D, 0x14, 0x08, 0xA6, 0x02, 0x0D, 0x7B, 0xC9, 0x47, 0xD5, 0xC2, 0x90, 0xF7, 0x12, 0x57, 0x17, 0x57, 0xAA, 0x97};

static store_repo_t signed_repo(void)
{
    char line[300];
    snprintf(line, sizeof(line), "Main=https://store.example/sytem key=%s\r\n", test_public);
    store_repo_t repo;
    check(store_repo_parse(line, &repo), "repos: a line with a key");
    return repo;
}

static void test_repos(void)
{
    store_repo_t repo = signed_repo();
    check(!strcmp(repo.name, "Main") && !strcmp(repo.url, "https://store.example/sytem/") && repo.has_key &&
              repo.key[0] == 0x04 && repo.key[1] == 0x3A && repo.key[64] == 0x97,
          "repos: the name, the address ending with / and the key's 65 bytes");
    check(store_repo_parse("Plain=HTTPS://store.example/", &repo) && !repo.has_key, "repos: no key, HTTPS in capitals");
    check(!store_repo_parse("Plain=http://store.example/", &repo), "repos: no plain http");
    check(!store_repo_parse("# Main=https://store.example/", &repo), "repos: comments");
    check(!store_repo_parse("Main=https://store.example/ key=04abcd", &repo), "repos: a short key");
    char line[300];
    snprintf(line, sizeof(line), "Main=https://a/ key=05%s", test_public + 2);
    check(!store_repo_parse(line, &repo), "repos: a key that is not an uncompressed point");
    snprintf(line, sizeof(line), "Main=https://a/ key=%s extra", test_public);
    check(!store_repo_parse(line, &repo), "repos: nothing after the key");
    check(!store_repo_parse("=https://a/", &repo) && !store_repo_parse("Main=https://", &repo),
          "repos: a name and a server are needed");
}

static void test_indexes(void)
{
    store_repo_t repo = signed_repo();
    store_index_info_t info;
    const uint8_t *index = (const uint8_t *)test_index;
    uint32_t size = (uint32_t)strlen(test_index);
    const char *problem = store_index_check(&repo, index, size, test_signature, sizeof(test_signature), 0, 20261128, &info);
    check(!problem && info.format == 2 && info.serial == 1000 && info.has_serial && info.expires == 20300630,
          "index: signed by the repository's key, with its format, serial and expiry");
    check(store_index_check(&repo, index, size, other_signature, sizeof(other_signature), 0, 0, &info) != 0,
          "index: another key's signature is refused");
    check(store_index_check(&repo, index, size, 0, 0, 0, 0, &info) != 0, "index: no signature is refused");
    static uint8_t changed[1024];
    memcpy(changed, test_index, size);
    changed[size - 5] ^= 1;
    check(store_index_check(&repo, changed, size, test_signature, sizeof(test_signature), 0, 0, &info) != 0,
          "index: one changed bit is refused");
    check(store_index_check(&repo, index, size, test_signature, sizeof(test_signature), 1001, 0, &info) != 0 &&
              !store_index_check(&repo, index, size, test_signature, sizeof(test_signature), 1000, 0, &info),
          "index: an older serial than one seen is refused, the same is taken");
    check(store_index_check(&repo, index, size, test_signature, sizeof(test_signature), 0, 20300701, &info) != 0 &&
              !store_index_check(&repo, index, size, test_signature, sizeof(test_signature), 0, 20300630, &info),
          "index: refused the day after @expires");
    store_repo_t plain;
    store_repo_parse("Plain=https://a/", &plain);
    const char *old = "# format 1\r\nPAIRS PAIRS.BIN 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8 LOGO.BMP\r\n";
    check(!store_index_check(&plain, (const uint8_t *)old, (uint32_t)strlen(old), 0, 0, 5, 0, &info) && info.format == 1,
          "index: format 1 without a key, as before");
    check(store_index_check(&repo, (const uint8_t *)old, (uint32_t)strlen(old), test_signature,
                            sizeof(test_signature), 0, 0, &info) != 0,
          "index: format 1 is not enough with a key");
    const char *future = "@format 3\r\n";
    check(store_index_check(&plain, (const uint8_t *)future, (uint32_t)strlen(future), 0, 0, 0, 0, &info) != 0,
          "index: an unknown format is refused");
    const char *wrong = "@expires 2030-13-01\r\n";
    check(store_index_check(&plain, (const uint8_t *)wrong, (uint32_t)strlen(wrong), 0, 0, 0, 0, &info) != 0,
          "index: a wrong date is refused");
}

static void test_entries(void)
{
    store_entry_t e;
    const char *line = strstr(test_index, "PAIRS ");
    char copy[400];
    snprintf(copy, sizeof(copy), "%.*s", (int)(strchr(line, '\r') - line), line);
    uint8_t sha[SHA256_SIZE];
    check(store_entry_parse(copy, &e) && !strcmp(e.id, "PAIRS") && !strcmp(e.program, "PAIRS.BIN") && e.files == 3 &&
              e.file_has_sha[0] && e.file_has_sha[1] && !e.file_has_sha[2] && !strcmp(e.file[2], "SHOT1.BMP"),
          "entry: the ID, the program and the files with and without checksums");
    check(store_entry_sha(&e, "pairs.bin", sha) && store_sha_same((const uint8_t *)"program", 7, sha),
          "entry: the program's checksum, the name in any case");
    check(store_entry_sha(&e, "APP.CFG", sha) && store_sha_same((const uint8_t *)"config", 6, sha) &&
              !store_sha_same((const uint8_t *)"configs", 7, sha),
          "entry: a file's checksum, and other bytes do not match it");
    check(!store_entry_sha(&e, "SHOT1.BMP", sha) && !store_entry_sha(&e, "SHOT2.BMP", sha),
          "entry: no checksum for a file without one or not named");
    check(!store_entry_parse("@serial 5", &e) && !store_entry_parse("# PAIRS PAIRS.BIN 00", &e),
          "entry: @ lines and comments are no apps");
    check(!store_entry_parse("PAIRS PAIRS.EXE 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8", &e) &&
              !store_entry_parse("PAIRS PAIRS.BIN 1310ca2c", &e) &&
              !store_entry_parse("../X PAIRS.BIN 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8", &e) &&
              !store_entry_parse("TOOLONGID9 PAIRS.BIN 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8", &e),
          "entry: only .BIN programs, whole checksums and plain names");
    check(store_entry_parse("PAIRS PAIRS.BIN 1310ca2c8932dbd118668bd97442558a3e1f546b5e15c69699dfbd6024f548d8 "
                            "../X.BMP A.BMP:12 B.BMP", &e) && e.files == 1 && !strcmp(e.file[0], "B.BMP"),
          "entry: files with wrong names or checksums are left out");
}

int main(void)
{
    test_repos();
    test_indexes();
    test_entries();
    printf("test_store_repo: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
