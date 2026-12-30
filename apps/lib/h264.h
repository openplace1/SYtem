#ifndef SYTEM_LIB_H264_H
#define SYTEM_LIB_H264_H
#include <stdbool.h>
#include <stdint.h>

/* An H.264 (MPEG-4 AVC) video decoder for ELF programs, with its memory from lib/heap.h. It
   takes progressive 8-bit 4:2:0 video of the Constrained Baseline, Main and High profiles
   without 8x8 transforms and scaling matrices, coded with CAVLC or CABAC, with I, P and B
   slices, several reference pictures, weighted prediction and both direct modes; this is
   what web video in MP4 uses. Interlaced pictures, slice groups and SP/SI slices are left out.
   Pictures come out in display order, each with the tag of the data it was decoded from. */

typedef struct h264 h264_t;

typedef struct
{
    uint32_t width, height; /* after cropping */
    const uint8_t *y, *u, *v; /* the top left of the cropped picture */
    uint32_t stride_y, stride_c;
    uint32_t tag;
} h264_frame_t;

enum
{
    H264_OK = 0,
    H264_DAMAGED = -1,     /* the data breaks the rules; the picture may show damage */
    H264_UNSUPPORTED = -2, /* a feature the decoder does not have */
    H264_NO_MEMORY = -3,
    H264_TOO_BIG = -4 /* more pixels than allowed */
};

/* A decoder for pictures of at most pixel_limit pixels; 0 without memory. */
h264_t *h264_open(uint32_t pixel_limit);
void h264_close(h264_t *decoder);
/* The decoder configuration of MP4 (the avcC box): its parameter sets, and the size of the
   NAL unit lengths in samples (1, 2 or 4). */
int32_t h264_avcc(h264_t *decoder, const uint8_t *record, uint32_t size, uint32_t *length_size);
/* One sample of MP4: one picture as NAL units, each after its length in length_size bytes. */
int32_t h264_sample(h264_t *decoder, const uint8_t *data, uint32_t size, uint32_t length_size,
                    uint32_t tag);
/* One NAL unit without its start code, as in an Annex B stream; a picture ends with the
   first slice of the next one or with h264_flush. */
int32_t h264_nal(h264_t *decoder, const uint8_t *nal, uint32_t size, uint32_t tag);
/* The next picture to show, if one is ready. It stays valid until the next call of another
   h264 function. */
bool h264_next(h264_t *decoder, h264_frame_t *frame);
/* The end of the stream: every picture still held becomes ready to show. */
void h264_flush(h264_t *decoder);
/* Forgets all pictures, as before a seek; decoding goes on from the next IDR picture. */
void h264_reset(h264_t *decoder);

#endif
