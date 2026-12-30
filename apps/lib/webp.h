#ifndef SYTEM_LIB_WEBP_H
#define SYTEM_LIB_WEBP_H
#include <stdbool.h>
#include <stdint.h>
#include "lib/picture.h"

/* WebP pictures for lib/picture.c: lossy ones (VP8 key frames) and lossless ones (VP8L), with
   their alpha, and the first frame of animated ones. */

bool webp_header(const uint8_t *data, uint32_t size, uint32_t *width, uint32_t *height);
int32_t webp_decode(const uint8_t *data, uint32_t size, uint32_t limit, picture_t *picture);

/* The fixed tables of VP8 (webp_tables.c) */
extern const uint8_t vp8_bmode_probs[10 * 10 * 9];
extern const uint8_t vp8_coeff_update_probs[4 * 8 * 3 * 11];
extern const uint8_t vp8_default_coeff_probs[4 * 8 * 3 * 11];
extern const uint16_t vp8_dc_quant[128];
extern const uint16_t vp8_ac_quant[128];

#endif
