#include "vivid.h"

/* vivid.h: the accent color of a picture. Hues fall into 24 buckets of 15 degrees; each pixel
   weighs by how colorful it is (saturation times value) and pale or dark ones not at all. The
   heaviest bucket with its two neighbors wins if colorful pixels cover enough of the picture,
   and their average color, brought into a range that reads well under white text, is the
   accent. */

#define BUCKETS 24
#define SAMPLES 64           /* a grid of up to 64 x 64 */
#define LEAST_SATURATION 40  /* of 255: paler pixels do not count */
#define LEAST_VALUE 56       /* darker ones neither */
#define LEAST_SHARE 3        /* percent of the looked-at pixels' weight a hue needs */

void vivid_hsv(uint32_t color, int *hue, int *saturation, int *value)
{
    int r = (int)(color >> 16 & 0xFFu), g = (int)(color >> 8 & 0xFFu), b = (int)(color & 0xFFu);
    int high = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int low = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int range = high - low;
    *value = high;
    *saturation = high ? range * 255 / high : 0;
    if (!range)
    {
        *hue = 0;
        return;
    }
    int h;
    if (high == r)
        h = 60 * (g - b) / range;
    else if (high == g)
        h = 120 + 60 * (b - r) / range;
    else
        h = 240 + 60 * (r - g) / range;
    *hue = (h % 360 + 360) % 360;
}

uint32_t vivid_rgb(int hue, int saturation, int value)
{
    hue = (hue % 360 + 360) % 360;
    int region = hue / 60, rest = (hue % 60) * 255 / 60;
    int p = value * (255 - saturation) / 255;
    int q = value * (255 - saturation * rest / 255) / 255;
    int t = value * (255 - saturation * (255 - rest) / 255) / 255;
    int r, g, b;
    switch (region)
    {
    case 0: r = value, g = t, b = p; break;
    case 1: r = q, g = value, b = p; break;
    case 2: r = p, g = value, b = t; break;
    case 3: r = p, g = q, b = value; break;
    case 4: r = t, g = p, b = value; break;
    default: r = value, g = p, b = q; break;
    }
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* Relative luminance in 1/1000 with gamma 2 */
static uint32_t luminance(uint32_t color)
{
    uint32_t r = color >> 16 & 0xFFu, g = color >> 8 & 0xFFu, b = color & 0xFFu;
    return (2126u * r * r + 7152u * g * g + 722u * b * b) / 650250u;
}

bool vivid_color(const uint32_t *pixels, int w, int h, int stride, uint32_t *color)
{
    if (!pixels || w <= 0 || h <= 0 || stride < w || !color)
        return false;
    uint64_t weight[BUCKETS] = {0}, red[BUCKETS] = {0}, green[BUCKETS] = {0}, blue[BUCKETS] = {0};
    uint64_t total = 0;
    int columns = w < SAMPLES ? w : SAMPLES, rows = h < SAMPLES ? h : SAMPLES;
    for (int j = 0; j < rows; ++j)
        for (int i = 0; i < columns; ++i)
        {
            /* the middle of each cell of the grid */
            int x = (int)(((int64_t)i * 2 + 1) * w / (columns * 2)), y = (int)(((int64_t)j * 2 + 1) * h / (rows * 2));
            uint32_t pixel = pixels[(int64_t)y * stride + x] & 0xFFFFFFu;
            int hue, saturation, value;
            vivid_hsv(pixel, &hue, &saturation, &value);
            total += 255u * 255u;
            if (saturation < LEAST_SATURATION || value < LEAST_VALUE)
                continue;
            uint64_t part = (uint64_t)saturation * (uint64_t)value;
            int bucket = hue * BUCKETS / 360;
            weight[bucket] += part;
            red[bucket] += part * (pixel >> 16 & 0xFFu);
            green[bucket] += part * (pixel >> 8 & 0xFFu);
            blue[bucket] += part * (pixel & 0xFFu);
        }
    int best = -1;
    uint64_t best_weight = 0;
    for (int k = 0; k < BUCKETS; ++k)
    {
        uint64_t around = weight[k] + weight[(k + 1) % BUCKETS] + weight[(k + BUCKETS - 1) % BUCKETS];
        if (around > best_weight)
            best = k, best_weight = around;
    }
    if (best < 0 || best_weight * 100u < total * LEAST_SHARE)
        return false;
    uint64_t r = 0, g = 0, b = 0;
    for (int d = -1; d <= 1; ++d)
    {
        int k = (best + d + BUCKETS) % BUCKETS;
        r += red[k], g += green[k], b += blue[k];
    }
    uint32_t average = (uint32_t)(r / best_weight) << 16 | (uint32_t)(g / best_weight) << 8 | (uint32_t)(b / best_weight);
    int hue, saturation, value;
    vivid_hsv(average, &hue, &saturation, &value);
    /* strong enough to be a color, dark enough for white text, bright enough to be seen */
    if (saturation < 140)
        saturation = 140;
    if (value < 150)
        value = 150;
    if (value > 225)
        value = 225;
    /* yellow and green look lighter at the same value: darker until white text reads on it
       (luminance with gamma 2 at most 0.27 of white, a contrast of about 3) */
    uint32_t result = vivid_rgb(hue, saturation, value);
    while (value > 90 && luminance(result) > 270u)
        result = vivid_rgb(hue, saturation, value -= 5);
    *color = result;
    return true;
}
