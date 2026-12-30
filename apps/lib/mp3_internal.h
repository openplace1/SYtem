#ifndef SYTEM_LIB_MP3_INTERNAL_H
#define SYTEM_LIB_MP3_INTERNAL_H
#include <stdint.h>

/* The standard's tables (mp3_tables.c) */
extern const uint32_t mp3_codes[];
extern const uint16_t mp3_table_codes[32][2];
extern const uint8_t mp3_linbits[32];
extern const uint8_t mp3_count1[16][3];
extern const uint8_t mp3_bands_long[8][23];
extern const uint8_t mp3_bands_short[8][40];
extern const uint8_t mp3_bands_mixed[8][40];
extern const int32_t mp3_window[512];

#endif
