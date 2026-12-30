#ifndef SYTEM_LIB_MP3_H
#define SYTEM_LIB_MP3_H
#include <stdbool.h>
#include <stdint.h>

/* An MP3 decoder for ELF programs: MPEG-1, MPEG-2 and MPEG-2.5 Layer III in mono, stereo,
   M/S and intensity stereo, with the bit reservoir and every block type. Each frame gives
   1152 (MPEG-1) or 576 samples of each channel as 16-bit PCM, interleaved when stereo. */

#define MP3_FRAME_SAMPLES 1152u

typedef struct
{
    uint8_t reservoir[2048];
    uint32_t reserved;            /* bytes of main data kept from the frames before */
    float overlap[2][32][18];     /* the second halves of the last IMDCTs */
    float synth[2][1024];         /* the V vectors of the synthesis filter bank */
    uint32_t synth_at;
    bool started;
} mp3_t;

typedef struct
{
    uint32_t used;     /* bytes the call went through: skipped ones and the frame */
    uint32_t samples;  /* of each channel; 0 when no frame could be decoded */
    uint32_t rate;     /* samples per second */
    uint32_t channels; /* 1 or 2 */
    uint32_t kbps;
} mp3_frame_t;

void mp3_init(mp3_t *decoder);
/* Decodes the next frame of data into pcm (room for MP3_FRAME_SAMPLES * 2 samples). used is 0
   only when data holds no whole frame. A frame that needs bytes of the reservoir which never
   came (after a seek) gives silence. */
mp3_frame_t mp3_decode(mp3_t *decoder, const uint8_t *data, uint32_t size, int16_t *pcm);
/* The bytes of an ID3v2 tag at the start of data, 0 when there is none */
uint32_t mp3_id3_size(const uint8_t *data, uint32_t size);
/* Where the first frame starts in data (from), size when there is none */
uint32_t mp3_find(const uint8_t *data, uint32_t size, uint32_t from);
/* The length in milliseconds of a stream of size bytes whose first frame is at data: exact
   with a Xing or Info header, else from the bit rate; 0 when unknown */
uint32_t mp3_length_ms(const uint8_t *data, uint32_t size);

#endif
