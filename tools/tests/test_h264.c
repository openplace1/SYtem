/* Decodes an Annex B H.264 stream, or the video of an MP4 file (whole or fragmented), with
   apps/lib/h264.c and apps/lib/mp4.c on the build machine and compares the pictures with raw
   4:2:0 ones of a reference decoder (ffmpeg -f rawvideo -pix_fmt yuv420p).

   test_h264 STREAM.264|FILE.MP4 REFERENCE.YUV [OUT.YUV] */

#include "lib/h264.h"
#include "lib/mp4.h"
#include "lib/heap.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static uint8_t *read_file(const char *path, long *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    fseek(file, 0, SEEK_END);
    *size = ftell(file);
    fseek(file, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)*size + 1);
    if (fread(data, 1, (size_t)*size, file) != (size_t)*size)
        *size = 0;
    fclose(file);
    return data;
}

static long frames, bad_frames;
static const uint8_t *reference;
static long reference_size, reference_at;
static FILE *out;

static void compare(h264_t *h)
{
    h264_frame_t f;
    while (h264_next(h, &f))
    {
        long size = (long)(f.width * f.height * 3 / 2);
        const uint8_t *r = reference_at + size <= reference_size ? reference + reference_at : 0;
        reference_at += size;
        long wrong = 0, first = -1;
        for (int plane = 0; plane < 3; ++plane)
        {
            uint32_t w = plane ? f.width / 2 : f.width, hh = plane ? f.height / 2 : f.height;
            const uint8_t *p = plane == 0 ? f.y : plane == 1 ? f.u : f.v;
            uint32_t stride = plane ? f.stride_c : f.stride_y;
            const uint8_t *rp = r ? r + (plane == 0 ? 0 : plane == 1 ? f.width * f.height
                                                                      : f.width * f.height * 5 / 4)
                                  : 0;
            for (uint32_t y = 0; y < hh; ++y)
            {
                if (out)
                    fwrite(p + y * stride, 1, w, out);
                for (uint32_t x = 0; x < w; ++x)
                    if (!rp || p[y * stride + x] != rp[y * w + x])
                    {
                        if (first < 0)
                            first = (long)(plane * 100000000 + (y * 10000) + x);
                        ++wrong;
                    }
            }
        }
        if (wrong)
        {
            if (bad_frames < 5)
                printf("frame %ld (tag %u): %ld samples differ, first plane %ld y %ld x %ld\n", frames,
                       f.tag, wrong, first / 100000000, first % 100000000 / 10000, first % 10000);
            ++bad_frames;
        }
        ++frames;
    }
}

static h264_t *decoder;
static uint32_t length_size;
static const uint8_t *fragment;
static long mp4_errors;

static void fragment_sample(void *user, const mp4_track_t *track, const mp4_sample_t *sample)
{
    (void)user;
    if (track->kind != MP4_VIDEO)
        return;
    if (h264_sample(decoder, fragment + sample->offset, sample->size, length_size, (uint32_t)sample->pts))
        ++mp4_errors;
    compare(decoder);
}

static int mp4_main(const uint8_t *data, long size)
{
    mp4_movie_t movie;
    bool have_movie = false;
    decoder = h264_open(4096u * 2304u);
    long at = 0;
    while (at < size)
    {
        uint32_t type, header;
        uint64_t length;
        if (!mp4_box(data + at, (uint32_t)(size - at), &type, &header, &length))
            break;
        if (!length || (long)length > size - at)
            length = (uint64_t)(size - at);
        if (type == MP4_TYPE('m', 'o', 'o', 'v'))
        {
            int32_t error = mp4_read_movie(&movie, data + at, (uint32_t)length);
            if (error)
            {
                printf("moov: error %d\n", error);
                return 1;
            }
            have_movie = true;
            for (unsigned i = 0; i < movie.track_count; ++i)
            {
                mp4_track_t *t = &movie.tracks[i];
                printf("track %u: kind %u codec %s timescale %u %ux%u %u Hz %u channels, %u samples\n",
                       t->id, t->kind, t->codec, t->timescale, t->width, t->height, t->sample_rate,
                       t->channels, t->sample_count);
                if (t->kind == MP4_VIDEO && h264_avcc(decoder, t->config, t->config_size, &length_size))
                    printf("avcC: error\n");
            }
            for (unsigned i = 0; i < movie.track_count; ++i)
            {
                mp4_track_t *t = &movie.tracks[i];
                if (t->kind != MP4_VIDEO)
                    continue;
                for (uint32_t k = 0; k < t->sample_count; ++k)
                {
                    const mp4_sample_t *s = &t->samples[k];
                    if ((long)s->offset + (long)s->size > size)
                    {
                        printf("sample %u out of the file\n", k);
                        return 1;
                    }
                    if (h264_sample(decoder, data + s->offset, s->size, length_size, (uint32_t)s->pts))
                        ++mp4_errors;
                    compare(decoder);
                }
            }
        }
        else if (type == MP4_TYPE('m', 'o', 'o', 'f') && have_movie)
        {
            fragment = data + at;
            /* The fragment's data is the moof and the mdat after it */
            if (mp4_read_fragment(&movie, data + at, (uint32_t)(size - at), fragment_sample, 0))
                ++mp4_errors;
        }
        at += (long)length;
    }
    h264_flush(decoder);
    compare(decoder);
    h264_close(decoder);
    if (have_movie)
        mp4_free(&movie);
    printf("%ld pictures, %ld differ, %ld errors, reference has %ld bytes left\n", frames, bad_frames,
           mp4_errors, reference_size - reference_at);
    return bad_frames || mp4_errors || reference_at != reference_size;
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: test_h264 STREAM.264 REFERENCE.YUV [OUT.YUV]\n");
        return 2;
    }
    long size;
    uint8_t *data = read_file(argv[1], &size);
    reference = read_file(argv[2], &reference_size);
    if (!data || !reference)
        return 2;
    out = argc > 3 ? fopen(argv[3], "wb") : 0;
    size_t name_length = strlen(argv[1]);
    if (name_length > 4 && !strcmp(argv[1] + name_length - 4, ".mp4"))
        return mp4_main(data, size);
    h264_t *h = h264_open(4096u * 2304u);
    long at = 0, errors = 0;
    uint32_t tag = 0;
    while (at < size)
    {
        /* Start codes */
        long start = at;
        while (start + 3 <= size && !(data[start] == 0 && data[start + 1] == 0 && data[start + 2] == 1))
            ++start;
        if (start + 3 > size)
            break;
        start += 3;
        long end = start;
        while (end + 3 <= size && !(data[end] == 0 && data[end + 1] == 0 && (data[end + 2] == 1 || data[end + 2] == 0)))
            ++end;
        if (end + 3 > size)
            end = size;
        int32_t result = h264_nal(h, data + start, (uint32_t)(end - start), tag);
        if ((data[start] & 31) == 1 || (data[start] & 31) == 5)
            ++tag;
        if (result)
        {
            if (errors < 5)
                printf("NAL at %ld (type %d): error %d\n", start, data[start] & 31, result);
            ++errors;
        }
        compare(h);
        at = end;
    }
    h264_flush(h);
    compare(h);
    h264_close(h);
    long expected = reference_size / 1;
    (void)expected;
    printf("%ld pictures, %ld differ, %ld errors, reference has %ld bytes left\n", frames, bad_frames,
           errors, reference_size - reference_at);
    return bad_frames || errors || reference_at != reference_size;
}
