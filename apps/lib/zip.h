#ifndef SYTEM_LIB_ZIP_H
#define SYTEM_LIB_ZIP_H
#include <stdbool.h>
#include <stdint.h>

/* ZIP archives (PKWARE APPNOTE 6.3): the central directory, entries stored or DEFLATEd (and
   their CRC-32), read through a callback so the archive never has to be in memory. Not ZIP64,
   not encrypted entries: they are listed and refused. Pure logic, tools/tests/test_zip.c tests it on
   the build computer. */

/* Reads size bytes at offset; returns how many it read */
typedef uint32_t (*zip_read_t)(void *context, uint32_t offset, uint8_t *buffer, uint32_t size);

typedef struct
{
    zip_read_t read;
    void *context;
    uint32_t size;      /* of the archive */
    uint32_t entries;   /* in the central directory */
    uint32_t directory; /* its offset */
    uint32_t directory_size;
} zip_t;

#define ZIP_NAME 256

typedef struct
{
    char name[ZIP_NAME]; /* as in the archive, '/' between folders; UTF-8 or CP437 as it came */
    uint32_t compressed;
    uint32_t size;
    uint32_t crc;
    uint32_t local; /* offset of its local header */
    uint16_t method; /* 0 stored, 8 deflate */
    uint16_t dos_time, dos_date;
    bool directory;  /* the name ends with / */
    bool encrypted;
    bool too_long;   /* its name did not fit into name */
} zip_entry_t;

enum
{
    ZIP_OK = 0,
    ZIP_NOT_ZIP = -1,     /* no end of central directory */
    ZIP_ZIP64 = -2,       /* sizes or counts that need ZIP64 */
    ZIP_BROKEN = -3,      /* headers that do not fit or do not agree */
    ZIP_METHOD = -4,      /* another method than stored or deflate */
    ZIP_ENCRYPTED = -5,
    ZIP_CRC = -6,         /* the data is not what its CRC-32 says */
    ZIP_TOO_BIG = -7,     /* the output buffer is too small */
    ZIP_READ = -8         /* the callback read less than asked */
};

/* Finds the central directory of an archive of size bytes */
int zip_open(zip_t *zip, zip_read_t read, void *context, uint32_t size);
/* The entry at *cursor (start with 0) of the central directory, and the cursor moves to the
   next; false at the end or when the directory is broken */
bool zip_next(const zip_t *zip, uint32_t *cursor, zip_entry_t *entry);
/* The data of an entry into out (capacity >= entry->size); scratch holds its compressed bytes
   (scratch_size >= entry->compressed, 0 for stored entries, which are read straight into out).
   The number of bytes or a ZIP_ error. */
int32_t zip_extract(const zip_t *zip, const zip_entry_t *entry, uint8_t *scratch, uint32_t scratch_size,
                    uint8_t *out, uint32_t capacity);
/* A name that may become a path below a folder: not empty, relative, no . or .. parts, no \,
   :, control characters or empty parts (except the / that ends a folder) */
bool zip_safe_name(const char *name);
const char *zip_error_text(int error);

#endif
