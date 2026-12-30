/* MP3 and AAC (apps/lib/mp3.c, aac.c), which pages and the Player bring. Input that starts with
   an ADTS header is AAC: each frame's header gives the AudioSpecificConfig, its body is a
   raw_data_block. Other input is an MP3 stream, after an ID3 tag when there is one; its
   frames are decoded in turn. */
#include "lib/aac.h"
#include "lib/mp3.h"
#include <stddef.h>
#include <stdlib.h>

static int16_t pcm[MP3_FRAME_SAMPLES * 2 > AAC_FRAME * 8 ? MP3_FRAME_SAMPLES * 2 : AAC_FRAME * 8];

static void adts(const uint8_t *data, uint32_t size)
{
    aac_t *decoder = aac_open();
    if (!decoder)
        return;
    uint32_t at = 0;
    for (unsigned frames = 0; frames < 64 && at + 7 <= size; ++frames)
    {
        const uint8_t *h = data + at;
        if (h[0] != 0xFF || (h[1] & 0xF0) != 0xF0)
            break;
        uint32_t header = (h[1] & 1) ? 7 : 9; /* protection_absent, else a CRC follows */
        uint32_t length = (uint32_t)(h[3] & 3) << 11 | (uint32_t)h[4] << 3 | h[5] >> 5;
        if (length < header || length > size - at)
            break;
        uint8_t object = (uint8_t)((h[2] >> 6) + 1), rate = (uint8_t)(h[2] >> 2 & 15);
        uint8_t channels = (uint8_t)((h[2] & 1) << 2 | h[3] >> 6);
        uint8_t config[2] = {(uint8_t)(object << 3 | rate >> 1), (uint8_t)((rate & 1) << 7 | channels << 3)};
        if (aac_config(decoder, config, sizeof(config)) == AAC_OK)
            (void)aac_decode(decoder, h + header, length - header, pcm);
        at += length;
    }
    aac_close(decoder);
}

static void mp3(const uint8_t *data, uint32_t size)
{
    mp3_t *decoder = malloc(sizeof(mp3_t));
    if (!decoder)
        return;
    mp3_init(decoder);
    uint32_t at = mp3_find(data, size, mp3_id3_size(data, size));
    if (at < size)
        (void)mp3_length_ms(data + at, size - at);
    for (unsigned frames = 0; frames < 64 && at < size; ++frames)
    {
        mp3_frame_t frame = mp3_decode(decoder, data + at, size - at, pcm);
        if (!frame.used)
            break;
        at += frame.used;
    }
    free(decoder);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > (1u << 22))
        return 0;
    if (size >= 7 && data[0] == 0xFF && (data[1] & 0xF6) == 0xF0)
        adts(data, (uint32_t)size);
    else
        mp3(data, (uint32_t)size);
    return 0;
}
