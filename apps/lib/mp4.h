#ifndef SYTEM_LIB_MP4_H
#define SYTEM_LIB_MP4_H
#include <stdbool.h>
#include <stdint.h>

/* The MP4 file format (ISO/IEC 14496-12 and -14) for ELF programs, with memory from
   lib/heap.h: the tracks of a movie box (moov) with their H.264 or AAC configuration, the
   samples of a whole file from its sample tables, and the samples of movie fragments
   (moof), which Media Source Extensions append. Times are in the track's timescale. */

#define MP4_TRACK_LIMIT 8

enum
{
    MP4_OTHER,
    MP4_VIDEO,
    MP4_AUDIO
};

enum
{
    MP4_OK = 0,
    MP4_DAMAGED = -1,
    MP4_UNSUPPORTED = -2,
    MP4_NO_MEMORY = -3
};

typedef struct
{
    uint32_t offset; /* in the file, or in the fragment from the start of its moof */
    uint32_t size;
    int64_t dts, pts;
    uint32_t duration;
    bool sync;
} mp4_sample_t;

typedef struct
{
    uint32_t id;
    uint8_t kind;
    char codec[24]; /* as in a MIME type: avc1.4d401e, mp4a.40.2; empty when unknown */
    uint32_t timescale;
    uint64_t duration;
    uint16_t width, height;
    uint16_t channels;
    uint32_t sample_rate;
    uint8_t *config; /* the avcC record, or the AudioSpecificConfig of AAC */
    uint32_t config_size;
    /* The samples of a file that is not fragmented */
    mp4_sample_t *samples;
    uint32_t sample_count;
    /* The media time where the presentation starts (the first edit of elst), in the track's
       timescale; already taken from the times of samples of a whole file */
    int64_t edit_start;
    /* Defaults of fragments (trex) */
    uint32_t default_duration, default_size, default_flags;
} mp4_track_t;

typedef struct
{
    uint32_t timescale;
    uint64_t duration;
    bool fragmented;
    unsigned track_count;
    mp4_track_t tracks[MP4_TRACK_LIMIT];
} mp4_movie_t;

/* A box at the start of data: its type (four letters as a big endian number), the size of
   its header and its whole size (0 when it lasts to the end of the file). False when there
   is no room for a header. */
bool mp4_box(const uint8_t *data, uint32_t size, uint32_t *type, uint32_t *header, uint64_t *box_size);
#define MP4_TYPE(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

/* Reads a whole moov box; mp4_free gives the memory back. */
int32_t mp4_read_movie(mp4_movie_t *movie, const uint8_t *moov, uint32_t size);
void mp4_free(mp4_movie_t *movie);
mp4_track_t *mp4_track(mp4_movie_t *movie, uint32_t id);
/* A time of a track in milliseconds (0 for negative times), without 64-bit division. */
uint32_t mp4_milliseconds(int64_t time, uint32_t timescale);

/* The samples of a moof box, with the mdat after it in the same data: found is called for
   each, with offsets from the start of the moof. */
int32_t mp4_read_fragment(mp4_movie_t *movie, const uint8_t *moof, uint32_t size,
                          void (*found)(void *user, const mp4_track_t *track, const mp4_sample_t *sample),
                          void *user);

#endif
