/* Decodes the AAC sound of an MP4 file (whole or fragmented) with apps/lib/aac.c and
   apps/lib/mp4.c on the build machine and compares it with 16-bit PCM of a reference decoder
   (ffmpeg -f s16le), which leaves out the samples the edit list skips. The signal-to-noise
   ratio must reach the limit given in dB.

   test_aac FILE.MP4 REFERENCE.PCM MIN_DB [OUT.PCM] */

#include "lib/aac.h"
#include "lib/mp4.h"
#include "lib/heap.h"
#include <math.h>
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

static int16_t *pcm;
static size_t pcm_count, pcm_capacity;
static aac_t *decoder;
static const uint8_t *file_data;
static int failures;

static void decode(const uint8_t *data, uint32_t size)
{
    int16_t frame[AAC_FRAME * 2];
    int32_t error = aac_decode(decoder, data, size, frame);
    if (error)
    {
        if (!failures++)
            fprintf(stderr, "a frame fails with %d\n", error);
        memset(frame, 0, sizeof(frame));
    }
    size_t n = AAC_FRAME * aac_channels(decoder);
    if (pcm_count + n > pcm_capacity)
    {
        pcm_capacity = (pcm_count + n) * 2;
        pcm = realloc(pcm, pcm_capacity * sizeof(int16_t));
    }
    memcpy(pcm + pcm_count, frame, n * sizeof(int16_t));
    pcm_count += n;
}

static uint32_t audio_id;
static void found(void *user, const mp4_track_t *track, const mp4_sample_t *sample)
{
    const uint8_t *moof = user;
    if (track->id == audio_id)
        decode(moof + sample->offset, sample->size);
}

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "test_aac FILE.MP4 REFERENCE.PCM MIN_DB [OUT.PCM]\n");
        return 2;
    }
    long size, ref_size;
    uint8_t *data = read_file(argv[1], &size);
    int16_t *ref = (int16_t *)read_file(argv[2], &ref_size);
    if (!data || !ref)
    {
        fprintf(stderr, "cannot read the files\n");
        return 2;
    }
    file_data = data;
    mp4_movie_t movie;
    memset(&movie, 0, sizeof(movie));
    mp4_track_t *audio = 0;
    long at = 0;
    while (at < size)
    {
        uint32_t type, header;
        uint64_t box;
        if (!mp4_box(data + at, (uint32_t)(size - at), &type, &header, &box))
            break;
        if (!box || box > (uint64_t)(size - at))
            box = (uint64_t)(size - at);
        if (type == MP4_TYPE('m', 'o', 'o', 'v'))
        {
            if (mp4_read_movie(&movie, data + at, (uint32_t)box) != MP4_OK)
            {
                fprintf(stderr, "the movie is damaged\n");
                return 1;
            }
            for (unsigned i = 0; i < movie.track_count; ++i)
                if (movie.tracks[i].kind == MP4_AUDIO && !audio)
                    audio = &movie.tracks[i];
            if (!audio || !(decoder = aac_open()) ||
                aac_config(decoder, audio->config, audio->config_size) != AAC_OK)
            {
                fprintf(stderr, "no AAC-LC track\n");
                return 1;
            }
            audio_id = audio->id;
            for (uint32_t i = 0; i < audio->sample_count; ++i)
                decode(data + audio->samples[i].offset, audio->samples[i].size);
        }
        else if (type == MP4_TYPE('m', 'o', 'o', 'f') && decoder)
            mp4_read_fragment(&movie, data + at, (uint32_t)(size - at), found, data + at);
        at += (long)box;
    }
    if (!decoder)
    {
        fprintf(stderr, "no movie\n");
        return 1;
    }
    if (argc > 4)
    {
        FILE *out = fopen(argv[4], "wb");
        fwrite(pcm, sizeof(int16_t), pcm_count, out);
        fclose(out);
    }
    /* The reference starts after the samples the edit list skips: try the usual delays */
    size_t ref_count = (size_t)ref_size / 2, channels = aac_channels(decoder);
    double best = -1000;
    size_t best_skip = 0;
    for (size_t skip = 0; skip <= 2112; ++skip)
    {
        size_t skip_values = skip * channels;
        if (skip_values >= pcm_count)
            break;
        size_t n = pcm_count - skip_values < ref_count ? pcm_count - skip_values : ref_count;
        if (skip % 64 && skip != 1024 + 0 && skip != 2048 && skip != 2112)
            continue;
        double signal = 0, noise = 0;
        for (size_t i = 0; i < n; ++i)
        {
            double r = ref[i], d = (double)pcm[skip_values + i] - r;
            signal += r * r;
            noise += d * d;
        }
        double snr = noise ? 10 * log10(signal / noise) : 200;
        if (snr > best)
            best = snr, best_skip = skip;
    }
    double limit = atof(argv[3]);
    printf("%s: %u Hz, %u channels, %zu samples, %d bad frames, skip %zu, SNR %.1f dB\n",
           argv[1], aac_rate(decoder), (unsigned)channels, pcm_count / channels, failures,
           best_skip, best);
    return best >= limit && !failures ? 0 : 1;
}
