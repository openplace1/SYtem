/* test_webp FILE.webp REFERENCE.rgba [TOLERANCE]: decodes a WebP picture with the decoder of
   apps/lib and compares its pixels with REFERENCE (width * height RGBA bytes from another decoder).
   Lossless pictures must match exactly; lossy ones may differ by the rounding of the color
   conversion: the peak signal-to-noise ratio must reach TOLERANCE decibels (default 40). */
#include "lib/picture.h"
#include "lib/heap.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

void *heap_alloc(uint32_t size)
{
    return malloc(size ? size : 1);
}

void *heap_resize(void *block, uint32_t size)
{
    return realloc(block, size ? size : 1);
}

void heap_free(void *block)
{
    free(block);
}

static unsigned char *read_file(const char *path, long *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    fseek(f, 0, SEEK_END);
    *size = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *data = malloc((size_t)*size + 1);
    if (data && fread(data, 1, (size_t)*size, f) != (size_t)*size)
    {
        free(data);
        data = 0;
    }
    fclose(f);
    return data;
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: test_webp FILE.webp REFERENCE.rgba [TOLERANCE]\n");
        return 2;
    }
    double wanted = argc > 3 ? atof(argv[3]) : 40.0;
    long size = 0, reference_size = 0;
    unsigned char *data = read_file(argv[1], &size), *reference = read_file(argv[2], &reference_size);
    if (!data || !reference)
    {
        fprintf(stderr, "cannot read the files\n");
        return 2;
    }
    uint32_t w = 0, h = 0;
    if (!picture_size(data, (uint32_t)size, &w, &h))
    {
        printf("not a picture\n");
        return 1;
    }
    picture_t picture;
    int32_t result = picture_decode(data, (uint32_t)size, 1u << 26, &picture);
    if (result)
    {
        printf("decoding failed: %d\n", (int)result);
        return 1;
    }
    if (picture.width != w || picture.height != h || (long)w * h * 4 != reference_size)
    {
        printf("size %ux%u (header %ux%u), reference %ld bytes\n", picture.width, picture.height, w, h,
               reference_size);
        return 1;
    }
    double error = 0;
    long differ = 0, worst = 0;
    for (uint32_t i = 0; i < w * h; ++i)
    {
        uint32_t p = picture.pixels[i];
        int mine[4] = {(int)(p >> 16 & 255), (int)(p >> 8 & 255), (int)(p & 255), (int)(p >> 24)};
        for (int c = 0; c < 4; ++c)
        {
            long d = labs((long)mine[c] - reference[i * 4 + (uint32_t)c]);
            error += (double)(d * d);
            differ += d != 0;
            worst = d > worst ? d : worst;
        }
    }
    double mse = error / ((double)w * h * 4);
    double psnr = mse > 0 ? 10 * log10(255.0 * 255.0 / mse) : 99;
    printf("%ux%u: %ld values differ, at most by %ld, PSNR %.1f dB\n", w, h, differ, worst, psnr);
    picture_free(&picture);
    return psnr >= wanted ? 0 : 1;
}
