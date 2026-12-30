#ifndef SYTEM_LIB_INFLATE_H
#define SYTEM_LIB_INFLATE_H
#include <stdbool.h>
#include <stdint.h>

/* DEFLATE (RFC 1951) and the gzip (RFC 1952) and zlib (RFC 1950) wrappers around it. */

enum
{
    INFLATE_BAD_DATA = -1, /* not valid compressed data, or a checksum differs */
    INFLATE_TOO_BIG = -2,  /* the result does not fit into the output */
    INFLATE_SHORT = -3     /* the data ends too early */
};

/* Unpacks raw DEFLATE data; returns the bytes written or an INFLATE_* error. *used tells how
   many input bytes the data took. */
int32_t inflate_raw(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity,
                    uint32_t *used);
/* The size gzip data says it unpacks to, or 0 when input is not gzip data. */
uint32_t gzip_size(const uint8_t *input, uint32_t size);
int32_t gzip_unpack(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity);
int32_t zlib_unpack(const uint8_t *input, uint32_t size, uint8_t *output, uint32_t capacity);

uint32_t crc32_update(uint32_t crc, const uint8_t *bytes, uint32_t size);
uint32_t adler32_update(uint32_t adler, const uint8_t *bytes, uint32_t size);

#endif
