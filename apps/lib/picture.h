#ifndef SYTEM_LIB_PICTURE_H
#define SYTEM_LIB_PICTURE_H
#include <stdbool.h>
#include <stdint.h>

/* PNG, JPEG, GIF and WebP pictures for ELF programs, decoded into heap memory (lib/heap.h). PNG
   takes every color type and depth, with interlacing and transparency; JPEG baseline and
   progressive pictures in gray or YCbCr; GIF its first frame; WebP lossy and lossless pictures
   with alpha, and the first frame of animated ones (lib/webp.c). */

typedef struct
{
    uint32_t width;
    uint32_t height;
    uint32_t *pixels; /* 0xAARRGGBB row by row; alpha 255 is opaque */
} picture_t;

enum
{
    PICTURE_UNKNOWN = -1, /* not a PNG, JPEG, GIF or WebP picture */
    PICTURE_DAMAGED = -2, /* the data is broken or ends too early */
    PICTURE_TOO_BIG = -3, /* more pixels than allowed */
    PICTURE_NO_MEMORY = -4,
    PICTURE_UNSUPPORTED = -5 /* a kind the decoders do not know, such as a CMYK JPEG */
};

/* The size a picture says it has, without decoding it; false when it is none of the four. */
bool picture_size(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height);
/* Decodes a picture of at most pixel_limit pixels; 0 or a PICTURE_* error. */
int32_t picture_decode(const uint8_t *data, uint32_t size, uint32_t pixel_limit,
                       picture_t *picture);
/* The same for a picture to be shown at width x height or smaller: a JPEG at least 8 times as
   large on each side comes at 1/8 of its sides, from the means of its blocks, with a fraction of
   the memory (thumbnails); other pictures come whole. */
int32_t picture_decode_small(const uint8_t *data, uint32_t size, uint32_t pixel_limit,
                             uint32_t width, uint32_t height, picture_t *picture);
void picture_free(picture_t *picture);
/* A copy of a picture at another size in new memory: smaller ones average the pixels they cover,
   larger ones mix the nearest two in each direction. 0 or a PICTURE_* error. */
int32_t picture_scale(const picture_t *source, uint32_t width, uint32_t height, picture_t *target);

#endif
