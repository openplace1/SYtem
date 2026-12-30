/* Host test of apps/gui/lib/vivid.c: the accent color of pictures (ACCENT=WALLPAPER). */
#include "vivid.h"
#include <stdio.h>
#include <stdlib.h>

static int checks, failures;

static void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static int hue_of(uint32_t color)
{
    int h, s, v;
    vivid_hsv(color, &h, &s, &v);
    return h;
}

static int hue_distance(int a, int b)
{
    int d = abs(a - b) % 360;
    return d > 180 ? 360 - d : d;
}

/* White text on the color: the contrast of WCAG, times 10 */
static double channel(int c)
{
    double v = c / 255.0;
    return v <= 0.03928 ? v / 12.92 : __builtin_pow((v + 0.055) / 1.055, 2.4);
}

static double contrast_with_white(uint32_t color)
{
    double l = 0.2126 * channel((int)(color >> 16 & 255)) + 0.7152 * channel((int)(color >> 8 & 255)) +
               0.0722 * channel((int)(color & 255));
    return 1.05 / (l + 0.05);
}

int main(void)
{
    /* hsv there and back */
    static const uint32_t colors[] = {0xFF0000u, 0x00FF00u, 0x0000FFu, 0x2F81F7u, 0xD1242Fu, 0x808080u, 0xFFFF00u};
    bool round = true;
    for (unsigned i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i)
    {
        int h, s, v;
        vivid_hsv(colors[i], &h, &s, &v);
        uint32_t back = vivid_rgb(h, s, v);
        for (int shift = 0; shift < 24; shift += 8)
            round &= abs((int)(back >> shift & 255) - (int)(colors[i] >> shift & 255)) <= 4;
    }
    check(round, "colors go to hue, saturation and value and back");
    check(hue_of(0xFF0000u) == 0 && hue_of(0x00FF00u) == 120 && hue_of(0x0000FFu) == 240, "the hues of red, green, blue");

    enum { W = 320, H = 200 };
    static uint32_t picture[W * H];
    uint32_t accent = 0;
    /* gray, black and white: no color */
    for (int i = 0; i < W * H; ++i)
        picture[i] = (i % 7) * 0x202020u;
    check(!vivid_color(picture, W, H, W, &accent), "a gray picture has no accent");
    /* a few colored pixels are not enough */
    for (int i = 0; i < 40; ++i)
        picture[i * 997 % (W * H)] = 0xFF0000u;
    check(!vivid_color(picture, W, H, W, &accent), "a few red pixels make no accent");

    /* a dusk: a dark blue sky (most of it) and an orange sun: blue wins, orange when larger */
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            picture[y * W + x] = y < H * 3 / 4 ? 0x1D3E8Au : 0x30302Cu;
    for (int y = 120; y < 150; ++y)
        for (int x = 140; x < 180; ++x)
            picture[y * W + x] = 0xF08A24u;
    check(vivid_color(picture, W, H, W, &accent) && hue_distance(hue_of(accent), hue_of(0x1D3E8Au)) <= 15,
          "a mostly blue sky gives a blue accent");
    for (int y = 0; y < H / 2; ++y)
        for (int x = 0; x < W; ++x)
            picture[y * W + x] = 0xF08A24u;
    check(vivid_color(picture, W, H, W, &accent) && hue_distance(hue_of(accent), hue_of(0xF08A24u)) <= 15,
          "a larger orange part gives an orange accent");
    /* a pale green: brought up to a strong color */
    for (int i = 0; i < W * H; ++i)
        picture[i] = 0xA8D8A8u;
    int h, s, v;
    check(vivid_color(picture, W, H, W, &accent), "a pale green picture has an accent");
    vivid_hsv(accent, &h, &s, &v);
    check(hue_distance(h, 120) <= 15 && s >= 140, "it is a strong green");

    /* every accent reads well under white text, whatever the picture's color */
    double worst = 99;
    bool all = true;
    for (int hue = 0; hue < 360; hue += 5)
        for (int value = 80; value <= 255; value += 35)
        {
            uint32_t c = vivid_rgb(hue, 200, value);
            for (int i = 0; i < W * H; ++i)
                picture[i] = c;
            if (!vivid_color(picture, W, H, W, &accent))
            {
                all = false;
                continue;
            }
            double contrast = contrast_with_white(accent);
            if (contrast < worst)
                worst = contrast;
            all &= hue_distance(hue_of(accent), hue) <= 15;
        }
    check(all, "every strong color gives an accent of its own hue");
    printf("vivid: the worst contrast of white text on an accent is %.2f\n", worst);
    check(worst >= 2.2, "white text stays readable on every accent");

    /* the stride is kept, and odd sizes work */
    static uint32_t wide[37 * 5];
    for (int y = 0; y < 5; ++y)
        for (int x = 0; x < 37; ++x)
            wide[y * 37 + x] = x < 30 ? 0x7A2FD0u : 0x00FF00u;
    check(vivid_color(wide, 30, 5, 37, &accent) && hue_distance(hue_of(accent), hue_of(0x7A2FD0u)) <= 15,
          "only the picture's width counts, not the rest of its rows");
    check(!vivid_color(wide, 0, 5, 37, &accent) && !vivid_color(wide, 30, 5, 20, &accent) && !vivid_color(0, 3, 3, 3, &accent),
          "no picture, no accent");

    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
