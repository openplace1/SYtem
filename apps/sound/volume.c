#include "runtime.h"
#include "sound/client.h"

/* volume: the master volume and the volume of each program, as the sound driver keeps them in
   /GUI/SOUND.CFG; volume test plays a tone. */

#define WORDS 6u
#define WORD_CAPACITY SOUND_NAME_CAPACITY
#define TONE_RATE 44100u
#define TONE_HZ 1000u
#define TONE_MS 1000u
#define TONE_LEVEL 16000

static char words[WORDS][WORD_CAPACITY];
static unsigned word_count;
static sound_status_t status;
static char name[SOUND_NAME_CAPACITY];

static void print(const char *text)
{
    app_api->print(text);
}

static void print_number(uint32_t value)
{
    char digits[11];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count)
        app_api->putc(digits[--count]);
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool is(const char *word, const char *text)
{
    while (*word && lower(*word) == *text)
    {
        ++word;
        ++text;
    }
    return !*word && !*text;
}

/* A volume from 0 to 100; false for anything else. */
static bool volume_word(const char *word, uint32_t *value)
{
    uint32_t result = 0;
    unsigned digits = 0;
    for (; *word >= '0' && *word <= '9'; ++word, ++digits)
        result = result * 10u + (uint32_t)(*word - '0');
    if (!digits || *word || digits > 3 || result > SOUND_VOLUME_FULL)
        return false;
    *value = result;
    return true;
}

/* The program's name from words first to last - 1; names may hold spaces. */
static void join_text(unsigned *length, const char *text)
{
    for (; *text && *length + 1 < SOUND_NAME_CAPACITY; ++text)
        name[(*length)++] = *text;
}

static const char *join(unsigned first, unsigned last)
{
    unsigned length = 0;
    for (unsigned i = first; i < last; ++i)
    {
        if (i > first)
            join_text(&length, " ");
        join_text(&length, words[i]);
    }
    name[length] = '\0';
    return name;
}

static int usage(void)
{
    /* One line a call: the kernel takes a limited text at once */
    static const char *const lines[] = {
        "Usage: volume                 the volumes\n",
        "       volume 0-100           the master volume\n",
        "       volume mute|unmute     all sound\n",
        "       volume NAME 0-100      a program's volume; NAME may hold spaces\n",
        "       volume NAME mute|unmute\n",
        "       volume forget NAME     a program leaves the list\n",
        "       volume test            plays a tone of 1 kHz for a second\n"};
    for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i)
        print(lines[i]);
    return 1;
}

static int failed(int32_t code)
{
    print("volume: ");
    print(sound_error(code));
    print(".\n");
    return 1;
}

static void show(void)
{
    print("Master: ");
    print_number(status.master);
    print(status.muted ? "% (muted)\n" : "%\n");
    for (uint32_t i = 0; i < status.count && i < SOUND_APP_LIMIT; ++i)
    {
        const sound_app_t *app = &status.apps[i];
        print("  ");
        print(app->name);
        print(": ");
        print_number(app->volume);
        print("%");
        if (app->muted)
            print(" (muted)");
        if (app->streams)
            print(" [playing]");
        print("\n");
    }
}

/* A sine from a parabola on each half turn: phase runs over 65536 for a whole turn. */
static int16_t tone_sample(uint32_t phase)
{
    uint32_t half = phase & 0x7FFFu;
    int32_t height = (int32_t)(half * (0x8000u - half) >> 14); /* 0..16384 */
    int32_t value = height * TONE_LEVEL / 16384;
    return (int16_t)(phase & 0x8000u ? -value : value);
}

static int test_tone(void)
{
    static sound_t sound;
    static int16_t block[2u * 512u];
    int32_t opened = sound_open(&sound, TONE_RATE, 2, TONE_RATE / 4u, "Test tone", 0);
    if (opened < 0)
        return failed(opened);
    print("Playing a tone of 1 kHz.\n");
    uint32_t total = TONE_RATE * TONE_MS / 1000u;
    uint32_t step = TONE_HZ * 65536u / TONE_RATE;
    uint32_t phase = 0;
    uint32_t written = 0;
    while (written < total)
    {
        uint32_t frames = total - written < 512u ? total - written : 512u;
        uint32_t space = sound_space(&sound);
        if (space < frames)
        {
            app_api->sleep(10);
            continue;
        }
        for (uint32_t i = 0; i < frames; ++i)
        {
            block[2u * i] = block[2u * i + 1u] = tone_sample(phase);
            phase += step;
        }
        written += sound_write(&sound, block, frames);
    }
    uint32_t start = app_api->milliseconds();
    while (sound_queued(&sound) && app_api->milliseconds() - start < 2000u)
        app_api->sleep(10);
    sound_close(&sound, 0);
    return 0;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 10)
        return -1;
    app_bind(api);
    const char *source = api->command_line ? api->command_line : "";
    while (*source == ' ' || *source == '\t')
        ++source;
    while (*source && *source != ' ' && *source != '\t')
        ++source; /* the command's own name */
    for (;;)
    {
        while (*source == ' ' || *source == '\t')
            ++source;
        if (!*source)
            break;
        if (word_count == WORDS)
            return usage();
        unsigned length = 0;
        for (; *source && *source != ' ' && *source != '\t'; ++source)
            if (length + 1 < WORD_CAPACITY)
                words[word_count][length++] = *source;
        words[word_count++][length] = '\0';
    }
    int32_t result;
    uint32_t value = 0;
    if (!word_count)
        result = sound_status(&status, 0);
    else if (word_count == 1 && is(words[0], "test"))
        return test_tone();
    else if (word_count == 1 && volume_word(words[0], &value))
        result = sound_set(SOUND_SET_MASTER, value, "", &status, 0);
    else if (word_count == 1 && (is(words[0], "mute") || is(words[0], "unmute")))
        result = sound_set(SOUND_SET_MUTE, is(words[0], "mute"), "", &status, 0);
    else if (word_count >= 2 && is(words[0], "forget"))
        result = sound_set(SOUND_SET_FORGET, 0, join(1, word_count), &status, 0);
    else if (word_count >= 2 && volume_word(words[word_count - 1], &value))
        result = sound_set(SOUND_SET_APP_VOLUME, value, join(0, word_count - 1), &status, 0);
    else if (word_count >= 2 && (is(words[word_count - 1], "mute") || is(words[word_count - 1], "unmute")))
        result = sound_set(SOUND_SET_APP_MUTE, is(words[word_count - 1], "mute"), join(0, word_count - 1), &status, 0);
    else
        return usage();
    if (result == SOUND_INVALID && word_count >= 2)
    {
        print("volume: no program ");
        print(name);
        print(" in the list.\n");
        return 1;
    }
    if (result < 0)
        return failed(result);
    show();
    return 0;
}
