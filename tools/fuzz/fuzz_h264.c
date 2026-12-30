/* H.264 and its MP4 boxes (apps/lib/h264*.c, mp4.c). The input is walked as MP4 boxes: a
   moov gives the tracks and the avcC record of the video, its samples and the samples of
   every moof go to the decoder. Data that is no MP4 file is an Annex B stream: NAL units
   after 00 00 01 start codes. Pictures are limited to 256x256 so that one input stays fast. */
#include "lib/h264.h"
#include "lib/mp4.h"
#include <stddef.h>

typedef struct
{
    h264_t *decoder;
    const uint8_t *base;
    uint32_t size;
    uint32_t length_size;
} fragment_t;

static void drain(h264_t *decoder)
{
    h264_frame_t frame;
    for (int i = 0; i < 64 && h264_next(decoder, &frame); ++i)
        ;
}

static void found(void *user, const mp4_track_t *track, const mp4_sample_t *sample)
{
    fragment_t *fragment = user;
    if (track->kind != MP4_VIDEO || sample->offset > fragment->size ||
        sample->size > fragment->size - sample->offset)
        return;
    (void)h264_sample(fragment->decoder, fragment->base + sample->offset, sample->size,
                      fragment->length_size, (uint32_t)sample->pts);
    drain(fragment->decoder);
}

static void annex_b(h264_t *decoder, const uint8_t *data, uint32_t size)
{
    uint32_t start = 0;
    for (uint32_t at = 0; at + 3 <= size; ++at)
        if (data[at] == 0 && data[at + 1] == 0 && data[at + 2] == 1)
        {
            if (at > start)
                (void)h264_nal(decoder, data + start, at - start, at);
            start = at + 3;
            at += 2;
            drain(decoder);
        }
    if (size > start)
        (void)h264_nal(decoder, data + start, size - start, size);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 0xFFFFFFFFu)
        return 0;
    h264_t *decoder = h264_open(256 * 256);
    if (!decoder)
        return 0;
    mp4_movie_t movie = {0};
    bool have_movie = false, boxes = false;
    fragment_t fragment = {decoder, 0, 0, 4};
    uint32_t at = 0;
    for (int count = 0; count < 64 && at < size; ++count)
    {
        uint32_t type, header;
        uint64_t box_size;
        if (!mp4_box(data + at, (uint32_t)size - at, &type, &header, &box_size))
            break;
        if (box_size == 0 || box_size > size - at)
            box_size = size - at;
        if (box_size < header)
            break;
        if (type == MP4_TYPE('f', 't', 'y', 'p'))
            boxes = true;
        else if (type == MP4_TYPE('m', 'o', 'o', 'v') && !have_movie)
        {
            boxes = true;
            have_movie = mp4_read_movie(&movie, data + at, (uint32_t)box_size) == 0;
            for (unsigned t = 0; have_movie && t < movie.track_count; ++t)
            {
                mp4_track_t *track = &movie.tracks[t];
                if (track->kind != MP4_VIDEO ||
                    h264_avcc(decoder, track->config, track->config_size, &fragment.length_size) != 0)
                    continue;
                for (uint32_t s = 0; s < track->sample_count && s < 32; ++s)
                {
                    const mp4_sample_t *sample = &track->samples[s];
                    if (sample->offset <= size && sample->size <= size - sample->offset)
                        (void)h264_sample(decoder, data + sample->offset, sample->size, fragment.length_size,
                                          (uint32_t)sample->pts);
                    drain(decoder);
                }
            }
        }
        else if (type == MP4_TYPE('m', 'o', 'o', 'f') && have_movie)
        {
            fragment.base = data + at;
            fragment.size = (uint32_t)(size - at);
            (void)mp4_read_fragment(&movie, data + at, fragment.size, found, &fragment);
        }
        at += (uint32_t)box_size;
    }
    if (!boxes)
        annex_b(decoder, data, (uint32_t)size);
    h264_flush(decoder);
    drain(decoder);
    if (have_movie)
        mp4_free(&movie);
    h264_close(decoder);
    return 0;
}
