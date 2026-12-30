#ifndef SYTEM_LIB_AAC_H
#define SYTEM_LIB_AAC_H
#include <stdbool.h>
#include <stdint.h>

/* An AAC decoder (ISO/IEC 14496-3) for ELF programs, in fixed point: the Low Complexity
   profile (mp4a.40.2) in mono or stereo, with M/S and intensity stereo, perceptual noise
   substitution, temporal noise shaping, pulses and both window shapes. An HE-AAC stream gives
   its AAC-LC core at half the sample rate. Each raw_data_block of MP4 gives 1024 samples of
   each channel as 16-bit PCM. */

typedef struct aac aac_t;

#define AAC_FRAME 1024u

enum
{
    AAC_OK = 0,
    AAC_DAMAGED = -1,
    AAC_UNSUPPORTED = -2,
    AAC_NO_MEMORY = -3
};

aac_t *aac_open(void);
void aac_close(aac_t *decoder);
/* The AudioSpecificConfig of MP4 (esds); after it the rate and the channels are known. */
int32_t aac_config(aac_t *decoder, const uint8_t *config, uint32_t size);
uint32_t aac_rate(const aac_t *decoder);
uint32_t aac_channels(const aac_t *decoder);
/* One raw_data_block: AAC_FRAME samples per channel, interleaved, into pcm. */
int32_t aac_decode(aac_t *decoder, const uint8_t *data, uint32_t size, int16_t *pcm);
/* Forgets the sound before, as after a seek. */
void aac_reset(aac_t *decoder);

#endif
