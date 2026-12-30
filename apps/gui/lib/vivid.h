#ifndef SYTEM_VIVID_H
#define SYTEM_VIVID_H
/* The accent color of a picture (ACCENT=WALLPAPER, README: Kolor akcentu z tapety): the hue
   that most of its colorful pixels share, made bright and strong enough for buttons with white
   text on them. Pictures with no such color (gray, black and white, or nearly) give false. */
#include <stdbool.h>
#include <stdint.h>

/* pixels: 0xRRGGBB (the top byte is ignored), w x h with stride pixels a row. At most about
   4096 pixels are looked at, spread over the whole picture. */
bool vivid_color(const uint32_t *pixels, int w, int h, int stride, uint32_t *color);

/* The hue (0-359), saturation and value (0-255) of a color */
void vivid_hsv(uint32_t color, int *hue, int *saturation, int *value);
uint32_t vivid_rgb(int hue, int saturation, int value);

#endif
