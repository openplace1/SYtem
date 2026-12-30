#include "gui.h"
#include "sound/client.h"

/* Chime: plays the WAV file of a system sound (sounds.c) and ends. The compositor starts it
   with the event's name when the sounds are on; "EVENT test" plays it also when they are off
   (Setup's Play). It needs no window. A missing file, a file that is not 8- or 16-bit PCM of
   one or two channels at 8 to 48 kHz, or no sound driver: silence and a line in the system log. */

#define WAV_CAPACITY (1024u * 1024u)

static uint8_t wav[WAV_CAPACITY];

static uint32_t read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t read16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static bool tag(const uint8_t *p, const char *name)
{
    return p[0] == name[0] && p[1] == name[1] && p[2] == name[2] && p[3] == name[3];
}

typedef struct
{
    uint32_t rate;
    uint16_t channels;
    uint16_t bits;
    const uint8_t *data;
    uint32_t frames;
} wave_t;

/* RIFF WAVE with a fmt chunk of PCM (or WAVE_FORMAT_EXTENSIBLE holding PCM) and a data chunk */
static bool parse(uint32_t size, wave_t *wave)
{
    if (size < 12 || !tag(wav, "RIFF") || !tag(wav + 8, "WAVE"))
        return false;
    bool format = false;
    for (uint32_t at = 12; at + 8 <= size;)
    {
        uint32_t length = read32(wav + at + 4);
        const uint8_t *body = wav + at + 8;
        uint32_t room = size - at - 8;
        if (tag(wav + at, "fmt ") && length >= 16 && length <= room)
        {
            uint16_t kind = read16(body);
            if (kind == 0xFFFE && length >= 40)
                kind = read16(body + 24); /* the sub-format's first two bytes */
            wave->channels = read16(body + 2);
            wave->rate = read32(body + 4);
            wave->bits = read16(body + 14);
            format = kind == 1 && (wave->channels == 1 || wave->channels == 2) &&
                     (wave->bits == 8 || wave->bits == 16) && wave->rate >= SOUND_RATE_MINIMUM &&
                     wave->rate <= SOUND_RATE;
            if (!format)
                return false;
        }
        else if (tag(wav + at, "data") && format)
        {
            if (length > room)
                length = room; /* a file cut short plays what it has */
            wave->data = body;
            wave->frames = length / (wave->channels * (wave->bits / 8u));
            return wave->frames != 0;
        }
        if (length > room)
            break;
        at += 8 + length + (length & 1u);
    }
    return false;
}

static void play(const wave_t *wave, uint32_t volume)
{
    static sound_t sound;
    static int16_t block[2u * 512u];
    int32_t opened = sound_open(&sound, wave->rate, wave->channels, wave->rate / 4u, "System sounds", 0);
    if (opened < 0)
    {
        gui_log("System sounds: ", sound_error(opened), "; silence");
        return;
    }
    sound_volume(&sound, volume);
    uint32_t written = 0;
    uint32_t started = app_api->milliseconds();
    while (written < wave->frames && app_api->milliseconds() - started < 15000u)
    {
        uint32_t frames = wave->frames - written < 512u ? wave->frames - written : 512u;
        uint32_t space = sound_space(&sound);
        if (space < frames)
        {
            app_api->sleep(10);
            continue;
        }
        uint32_t samples = frames * wave->channels;
        uint32_t first = written * wave->channels;
        for (uint32_t i = 0; i < samples; ++i)
            block[i] = wave->bits == 16 ? (int16_t)read16(wave->data + 2u * (first + i))
                                        : (int16_t)((wave->data[first + i] - 128) * 256);
        written += sound_write(&sound, block, frames);
    }
    uint32_t start = app_api->milliseconds();
    while (sound_queued(&sound) && app_api->milliseconds() - start < 3000u)
        app_api->sleep(10);
    sound_close(&sound, 0);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 18)
        return -1;
    app_bind(api);
    char argument[64];
    text_copy(argument, text_arguments() ? text_arguments() : "", sizeof(argument));
    char *cursor = argument;
    char *name = text_word(&cursor);
    bool test = text_same_nocase(text_word(&cursor), "test");
    sounds_load();
    int event = sound_event_index(name);
    if (event < 0)
    {
        gui_log("System sounds: no event ", name, "");
        return 1;
    }
    char path[PATH_CAPACITY];
    if ((!gui_sounds.on && !test) || !sound_event_path((unsigned)event, path))
        return 0;
    /* read_file takes 128 KiB at a time, so the file comes in pieces */
    uint32_t size = 0, count = 0;
    fat32_result_t result = FAT32_OK;
    do
    {
        uint32_t piece = WAV_CAPACITY - size < 65536u ? WAV_CAPACITY - size : 65536u;
        result = app_api->read_at(path, size, wav + size, piece, &count);
        size += result == FAT32_OK ? count : 0;
    } while (result == FAT32_OK && count && size < WAV_CAPACITY);
    if (result != FAT32_OK || !size)
    {
        gui_log(path, " is missing or cannot be read; ", "the system sound is silent");
        return 1;
    }
    wave_t wave = {0};
    if (!parse(size, &wave))
    {
        gui_log(path, " is not a WAV file of 8- or 16-bit PCM at 8 to 48 kHz; ", "the system sound is silent");
        return 1;
    }
    play(&wave, gui_sounds.volume);
    return 0;
}
