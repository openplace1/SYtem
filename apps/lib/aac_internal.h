#ifndef SYTEM_LIB_AAC_INTERNAL_H
#define SYTEM_LIB_AAC_INTERNAL_H
#include "lib/aac.h"

typedef struct
{
    uint16_t first, count; /* in aac_band_offsets: count bands, count + 1 offsets from 0 */
} aac_bands_t;

/* Book 0 is the scalefactor book, books 1-11 the spectral ones; symbols of book b are
   aac_huffman_start[b] .. aac_huffman_start[b + 1] - 1, each with its codeword and length. */
extern const uint32_t aac_huffman_codes[];
extern const uint8_t aac_huffman_lengths[];
extern const uint16_t aac_huffman_start[13];
extern const uint16_t aac_band_offsets[];
extern const aac_bands_t aac_bands[13][2]; /* per sampling frequency index: long, short */
/* Rising halves of the windows, Q31 */
extern const int32_t aac_sine_long[1024], aac_sine_short[128];
extern const int32_t aac_kbd_long[1024], aac_kbd_short[128];
/* cos and sin of 2 pi (i + 1/8) / N for the IMDCT, and of 2 pi k / 512 for its FFT, Q31 */
extern const int32_t aac_rotate_long[1024], aac_rotate_short[128], aac_turn[512];
/* TNS reflection coefficients: 3 bits at value + 4, 4 bits at 8 + value + 8, Q31 */
extern const int32_t aac_tns_sin[24];

#endif
