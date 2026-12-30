/* The MP3 decoder (apps/lib/mp3.c) on the build machine: the melody of /Music/Demo.mp3 comes
   out with its notes at their frequencies, the length agrees, and damaged or cut data neither
   crashes it nor loops. */
#include "lib/mp3.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

/* Goertzel: the power of one frequency */
static double power(const int16_t *pcm, unsigned count, unsigned stride, double rate, double frequency)
{
    double c = 2 * cos(2 * M_PI * frequency / rate), s1 = 0, s2 = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        double s0 = pcm[i * stride] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

static unsigned decode(const uint8_t *data, uint32_t size, int16_t *out, unsigned capacity, unsigned *rate,
                       unsigned *channels)
{
    static mp3_t decoder;
    static int16_t pcm[MP3_FRAME_SAMPLES * 2];
    mp3_init(&decoder);
    uint32_t at = mp3_id3_size(data, size), frames = 0;
    unsigned guard = 0;
    while (at < size && guard++ < 100000)
    {
        mp3_frame_t frame = mp3_decode(&decoder, data + at, size - at, pcm);
        if (!frame.used)
            break;
        at += frame.used;
        if (frame.samples && frames + frame.samples <= capacity)
        {
            memcpy(out + frames * frame.channels, pcm, frame.samples * frame.channels * sizeof(int16_t));
            frames += frame.samples;
            *rate = frame.rate;
            *channels = frame.channels;
        }
    }
    return frames;
}

int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "apps/gui/media/DEMO.MP3";
    FILE *file = fopen(name, "rb");
    if (!file)
    {
        perror(name);
        return 1;
    }
    static uint8_t data[1 << 22];
    uint32_t size = (uint32_t)fread(data, 1, sizeof(data), file);
    fclose(file);
    static int16_t out[44100 * 12 * 2];
    unsigned rate = 0, channels = 0;
    unsigned frames = decode(data, size, out, 44100 * 12, &rate, &channels);
    check(rate == 32000 && channels == 2, "Demo.mp3 is 32 kHz stereo (96 kbit/s)");
    check(frames >= rate * 99 / 10 && frames <= rate * 103 / 10, "10 s of sound come out");
    uint32_t first = mp3_find(data, size, mp3_id3_size(data, size));
    uint32_t length = mp3_length_ms(data + first, size - first);
    check(length >= 9900 && length <= 10300, "the Info header gives the length");
    /* The notes: A 440 Hz from 0 s, D 587 Hz from 1.5 s, E 659 Hz from 2 s, C 523 Hz from 5.5 s */
    static const struct
    {
        double start, frequency;
    } notes[] = {{0.05, 440}, {1.55, 587}, {2.1, 659}, {5.6, 523}};
    for (unsigned i = 0; i < sizeof(notes) / sizeof(notes[0]); ++i)
    {
        const int16_t *at = out + (unsigned)(notes[i].start * rate) * 2;
        unsigned count = rate / 5;
        double wanted = power(at, count, 2, rate, notes[i].frequency), other = 0;
        static const double others[] = {392, 440, 494, 523, 587, 659, 784};
        for (unsigned k = 0; k < sizeof(others) / sizeof(others[0]); ++k)
            if (fabs(others[k] - notes[i].frequency) > 10)
            {
                double p = power(at, count, 2, rate, others[k]);
                other = p > other ? p : other;
            }
        char what[64];
        snprintf(what, sizeof(what), "note %u is %.0f Hz", i + 1, notes[i].frequency);
        check(wanted > 10 * other, what);
    }
    /* Damaged data: random bytes flipped, and cut frames */
    static uint8_t broken[1 << 22];
    unsigned seed = 12345;
    for (int round = 0; round < 20; ++round)
    {
        memcpy(broken, data, size);
        for (int k = 0; k < 400; ++k)
        {
            seed = seed * 1103515245u + 12345u;
            broken[(seed >> 8) % size] ^= (uint8_t)(seed >> 3);
        }
        uint32_t cut = round ? size - (seed % (size / 2)) : size;
        (void)decode(broken, cut, out, 44100 * 12, &rate, &channels);
    }
    check(1, "damaged and cut data decode without a crash");
    return failures ? 1 : 0;
}
