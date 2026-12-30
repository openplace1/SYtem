#ifndef SYTEM_STORE_REPO_H
#define SYTEM_STORE_REPO_H
#include <stdbool.h>
#include <stdint.h>
#include "crypto.h"

/* SYStore's repositories on the web (docs/STORE.TXT, README: SYStore): the lines of
   /Store/REPOS.CFG, the checks of INDEX.TXT (its signature, format, serial and expiry) and its
   app lines. Pure logic, so tools/tests/test_store_repo.c tests it on the build computer. */

#define STORE_KEY_SIZE 65 /* 04 || X || Y of P-256 */

typedef struct
{
    char name[32];
    char url[200]; /* https://..., ending with / */
    uint8_t key[STORE_KEY_SIZE];
    bool has_key;
} store_repo_t;

/* Name=https://server/path/ [key=04...]: false for comments, http://, a name or address that
   does not fit and a key that is not 130 hexadecimal digits starting with 04 */
bool store_repo_parse(const char *line, store_repo_t *repo);

typedef struct
{
    uint32_t format;  /* @format, 1 without it */
    uint64_t serial;  /* @serial */
    bool has_serial;
    uint32_t expires; /* @expires as YYYYMMDD, 0 without it */
} store_index_info_t;

/* The checks of INDEX.TXT (size bytes) from repo before any app of it is taken: with a key the
   signature (DER ECDSA P-256 SHA-256 of the bytes), @format 2, @serial not below last_serial
   (0: none seen yet); with or without, @expires not before today (YYYYMMDD, 0: the clock is
   unknown). 0 when it may be used, else why not, in English. */
const char *store_index_check(const store_repo_t *repo, const uint8_t *index, uint32_t size, const uint8_t *signature,
                              uint32_t signature_size, uint64_t last_serial, uint32_t today, store_index_info_t *info);

#define STORE_FILES 8

typedef struct
{
    char id[9];
    char program[13];
    uint8_t program_sha[SHA256_SIZE];
    unsigned files;
    char file[STORE_FILES][13];
    uint8_t file_sha[STORE_FILES][SHA256_SIZE];
    bool file_has_sha[STORE_FILES];
} store_entry_t;

/* One app line of INDEX.TXT: ID PROGRAM.BIN SHA256 FILE[:SHA256]...; false for comments, @
   lines and lines that are not right (names of 8.3 letters, digits and _, .BIN, checksums of
   64 hexadecimal digits); files that are not right are left out */
bool store_entry_parse(const char *line, store_entry_t *entry);
/* The checksum the entry gives for a file (the program too); false when it gives none */
bool store_entry_sha(const store_entry_t *entry, const char *file, uint8_t sha[SHA256_SIZE]);
/* data has that SHA-256 */
bool store_sha_same(const uint8_t *data, uint32_t size, const uint8_t sha[SHA256_SIZE]);
/* 1 to 8 letters, digits or _, and for files .EXT of 1 to 3 */
bool store_plain_name(const char *name, bool extension);

#endif
