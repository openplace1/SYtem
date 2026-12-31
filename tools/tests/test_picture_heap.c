/* Host test of apps/gui/lib/picture_heap.c, the heap the picture decoders use in desktop
   programs: the decoders are built with their heap_* calls going to gui_heap_* (as the
   Makefile's objcopy does), shared memory comes from calloc, and every file given (or every file
   of a folder given) is decoded with a limit of 4 million pixels, JPEG ones also at 1/8 of their
   sides (picture_decode_small). After each picture is freed,
   no shared memory may be left: a block kept would stay mapped in the program for good.
   Usage: test_picture_heap file|folder ... */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "lib/picture.h"
#include "runtime.h"

#define SHM_LIMIT 256u

static app_api_t fake_api;
const app_api_t *app_api = &fake_api;

static void *blocks[SHM_LIMIT];
static unsigned live, most;

static int32_t shm_create(uint32_t size, uint32_t peer, uintptr_t *address)
{
    (void)peer;
    if (size > 16u * 1024u * 1024u)
        return -1;
    for (unsigned i = 0; i < SHM_LIMIT; ++i)
        if (!blocks[i])
        {
            blocks[i] = calloc(1, size);
            if (!blocks[i])
                return -1;
            *address = (uintptr_t)blocks[i];
            if (++live > most)
                most = live;
            return (int32_t)i + 1;
        }
    return -1;
}

static int32_t shm_unmap(uint32_t id)
{
    if (!id || id > SHM_LIMIT || !blocks[id - 1])
    {
        fprintf(stderr, "test_picture_heap: shm_unmap of %u, which is not mapped\n", id);
        exit(1);
    }
    free(blocks[id - 1]);
    blocks[id - 1] = 0;
    --live;
    return 0;
}

static unsigned files, decoded, failed, small;

static unsigned luma(uint32_t c)
{
    return ((c >> 16 & 255u) * 77u + (c >> 8 & 255u) * 150u + (c & 255u) * 29u) >> 8;
}

/* A JPEG decoded at 1/8 of its sides: each pixel is near the mean of its 8 x 8 pixels whole */
static void check_small(const char *path, const uint8_t *data, uint32_t size, const picture_t *whole)
{
    if (data[0] != 0xFF || data[1] != 0xD8 || whole->width < 8 || whole->height < 8)
        return;
    picture_t part = {0};
    if (picture_decode_small(data, size, 4u * 1024u * 1024u, whole->width / 8u, whole->height / 8u, &part) != 0)
    {
        printf("FAIL %s: not decoded at 1/8\n", path);
        ++failed;
        return;
    }
    ++small;
    if (part.width != (whole->width + 7u) / 8u || part.height != (whole->height + 7u) / 8u)
    {
        printf("FAIL %s: 1/8 of %ux%u is %ux%u\n", path, whole->width, whole->height, part.width, part.height);
        ++failed;
    }
    else
    {
        /* Brightness is exact; color of subsampled pictures is a mean of 16 x 16 pixels there */
        unsigned worst = 0;
        for (uint32_t y = 0; y + 1u < part.height; ++y)
            for (uint32_t x = 0; x + 1u < part.width; ++x)
            {
                unsigned sum = 0;
                for (uint32_t dy = 0; dy < 8u; ++dy)
                    for (uint32_t dx = 0; dx < 8u; ++dx)
                        sum += luma(whole->pixels[(y * 8u + dy) * whole->width + x * 8u + dx]);
                int mean = (int)(sum / 64u), got = (int)luma(part.pixels[y * part.width + x]);
                unsigned off = (unsigned)(mean > got ? mean - got : got - mean);
                worst = off > worst ? off : worst;
            }
        if (worst > 16u)
        {
            printf("FAIL %s: a pixel at 1/8 is %u away from the brightness of its block\n", path, worst);
            ++failed;
        }
    }
    picture_free(&part);
}

static void decode(const char *path)
{
    FILE *input = fopen(path, "rb");
    if (!input)
        return;
    static uint8_t data[8u * 1024u * 1024u];
    size_t size = fread(data, 1, sizeof(data), input);
    fclose(input);
    ++files;
    picture_t picture = {0};
    if (picture_decode(data, (uint32_t)size, 4u * 1024u * 1024u, &picture) == 0)
    {
        ++decoded;
        if (!picture.pixels || !picture.width || !picture.height)
        {
            printf("FAIL %s: decoded without pixels\n", path);
            ++failed;
        }
        /* every pixel is read, so a short block shows under the address sanitizer */
        uint32_t sum = 0;
        for (uint32_t i = 0; i < picture.width * picture.height; ++i)
            sum += picture.pixels[i];
        (void)sum;
        check_small(path, data, (uint32_t)size, &picture);
        picture_free(&picture);
    }
    if (live)
    {
        printf("FAIL %s: %u blocks of shared memory stay after the picture\n", path, live);
        ++failed;
        for (unsigned i = 0; i < SHM_LIMIT; ++i)
            if (blocks[i])
                shm_unmap(i + 1);
    }
}

static void visit(const char *path)
{
    struct stat info;
    if (stat(path, &info) != 0)
        return;
    if (!S_ISDIR(info.st_mode))
    {
        decode(path);
        return;
    }
    DIR *folder = opendir(path);
    if (!folder)
        return;
    struct dirent *entry;
    while ((entry = readdir(folder)) != 0)
        if (entry->d_name[0] != '.')
        {
            char child[4096];
            snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
            visit(child);
        }
    closedir(folder);
}

int main(int argc, char **argv)
{
    fake_api.shm_create = shm_create;
    fake_api.shm_unmap = shm_unmap;
    for (int i = 1; i < argc; ++i)
        visit(argv[i]);
    printf("test_picture_heap: %u files, %u decoded (%u JPEG also at 1/8), at most %u blocks at once, %u failed\n",
           files, decoded, small, most, failed);
    return failed || !decoded || !small ? 1 : 0;
}
