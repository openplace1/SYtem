#include "sounddrv.h"
#include "ac97.h"
#include "sound_api.h"

/* The mixer that programs play through (sound_api.h), for every sound card (sounddrv.h). The
   kernel owns the card's descriptors and PCM buffers: the driver mixes the streams of the
   programs into 20 ms periods of 48 kHz stereo and hands each to the kernel, which copies it
   into the buffer the card reads next. With the argument selftest it first checks that the
   kernel refuses what could point the card at memory that is not the driver's. */

#define AHEAD 4u           /* periods queued after the one playing: 80 ms */
#define STOP_PERIODS 25u   /* the output stops after this many silent periods */
#define IDLE_POLL_MS 20u   /* how often an open stream is looked at while the card is stopped */
#define CHECK_MS 1000u     /* how often the driver looks for programs that ended */
#define SAVE_DELAY_MS 1000u
#define STREAMS_PER_PROGRAM 4u
#define SETTINGS_CAPACITY 2048u

typedef struct
{
    bool open;
    uint32_t id;
    uint32_t pid;
    uint32_t shm;
    sound_ring_t *ring;
    const int16_t *samples;
    uint32_t rate;
    uint32_t channels;
    uint32_t capacity;
    uint32_t step;     /* source frames per output frame, 16.16 */
    uint32_t fraction; /* position between read and read + 1, 16.16 */
    uint32_t read;     /* the driver's own copy; the program cannot move it */
    uint32_t flushed;
    bool dry;
    uint32_t positions[AC97_DESCRIPTORS]; /* read after each queued period */
    char name[SOUND_NAME_CAPACITY];
} stream_t;

typedef struct
{
    char name[SOUND_NAME_CAPACITY];
    uint32_t volume;
    uint32_t muted;
} app_setting_t;

static const sounddrv_card_t *card;
static uint32_t result[4];
static uint32_t irq;
static stream_t streams[SOUND_STREAM_LIMIT];
static uint32_t last_stream_id;
static app_setting_t apps[SOUND_APP_LIMIT];
static uint32_t app_count;
static uint32_t master = 80;
static uint32_t master_muted;
static bool dirty;
static uint32_t dirty_at;
static uint32_t checked_at;

static bool running;
static uint32_t next_period; /* the first period not filled yet */
static uint32_t silent_periods;
static int32_t mix[AC97_PERIOD_FRAMES * 2u];
static int16_t period[AC97_PERIOD_FRAMES * 2u];

void sounddrv_print(const char *text)
{
    app_api->print(text);
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b))
    {
        ++a;
        ++b;
    }
    return lower(*a) == lower(*b);
}

static void copy_name(char *target, const char *source)
{
    unsigned i = 0;
    for (; source[i] && i + 1 < SOUND_NAME_CAPACITY; ++i)
        target[i] = source[i] == ',' || (uint8_t)source[i] < ' ' ? '_' : source[i];
    target[i] = '\0';
}

static void zero(void *target, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        ((uint8_t *)target)[i] = 0;
}

int32_t sounddrv_request(uint32_t type, uint32_t a, uint32_t b, uint32_t *answer)
{
    static uint32_t got[4];
    int32_t outcome = app_api->driver_device(type, a, b, got);
    if (answer)
        *answer = outcome == 0 ? got[0] : 0;
    return outcome;
}

uint32_t sounddrv_read(uint32_t reg)
{
    uint32_t value;
    (void)sounddrv_request(DRIVER_DEVICE_SOUND_READ, reg, 0, &value);
    return value;
}

void sounddrv_write(uint32_t reg, uint32_t value)
{
    (void)sounddrv_request(DRIVER_DEVICE_SOUND_WRITE, reg, value, 0);
}

uint32_t sounddrv_mixer_read(uint32_t reg)
{
    uint32_t value;
    (void)sounddrv_request(DRIVER_DEVICE_SOUND_MIXER_READ, reg, 0, &value);
    return value;
}

void sounddrv_mixer_write(uint32_t reg, uint32_t value)
{
    (void)sounddrv_request(DRIVER_DEVICE_SOUND_MIXER_WRITE, reg, value, 0);
}

/* Settings */

static app_setting_t *find_app(const char *name, bool add)
{
    for (uint32_t i = 0; i < app_count; ++i)
        if (same_name(apps[i].name, name))
            return &apps[i];
    if (!add || !name[0])
        return 0;
    if (app_count == SOUND_APP_LIMIT)
    {
        /* The oldest one without an open stream makes room. */
        uint32_t victim = SOUND_APP_LIMIT;
        for (uint32_t i = 0; i < app_count && victim == SOUND_APP_LIMIT; ++i)
        {
            bool used = false;
            for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
                used = used || (streams[s].open && same_name(streams[s].name, apps[i].name));
            if (!used)
                victim = i;
        }
        if (victim == SOUND_APP_LIMIT)
            return 0;
        for (uint32_t i = victim; i + 1 < app_count; ++i)
            apps[i] = apps[i + 1];
        --app_count;
    }
    app_setting_t *app = &apps[app_count++];
    copy_name(app->name, name);
    app->volume = SOUND_VOLUME_FULL;
    app->muted = 0;
    return app;
}

static uint32_t number(const char **text)
{
    uint32_t value = 0;
    while (**text >= '0' && **text <= '9')
        value = value * 10u + (uint32_t)(*(*text)++ - '0');
    return value;
}

static uint32_t clamp_volume(uint32_t value)
{
    return value > SOUND_VOLUME_FULL ? SOUND_VOLUME_FULL : value;
}

static bool starts(const char *text, const char *prefix)
{
    while (*prefix && *text == *prefix)
    {
        ++text;
        ++prefix;
    }
    return !*prefix;
}

/* MASTER=80, MUTE=0 and APP=name,volume,muted lines; # starts a comment. */
static void load_settings(void)
{
    static char text[SETTINGS_CAPACITY];
    uint32_t size = 0;
    if (app_api->read_file(SOUND_SETTINGS_PATH, (uint8_t *)text, sizeof(text) - 1, &size) != FAT32_OK)
        return;
    text[size] = '\0';
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        const char *p = line;
        if (starts(p, "MASTER="))
        {
            p += 7;
            master = clamp_volume(number(&p));
        }
        else if (starts(p, "MUTE="))
        {
            p += 5;
            master_muted = number(&p) ? 1u : 0u;
        }
        else if (starts(p, "APP="))
        {
            char *name = line + 4;
            char *comma = name;
            while (*comma && *comma != ',')
                ++comma;
            if (*comma)
            {
                *comma = '\0';
                p = comma + 1;
                uint32_t volume = clamp_volume(number(&p));
                uint32_t muted = *p == ',' ? (++p, number(&p) ? 1u : 0u) : 0u;
                app_setting_t *app = find_app(name, true);
                if (app)
                {
                    app->volume = volume;
                    app->muted = muted;
                }
            }
        }
        line = next;
    }
}

static char *append(char *out, const char *end, const char *text)
{
    while (*text && out < end)
        *out++ = *text++;
    return out;
}

static char *append_number(char *out, const char *end, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (count && out < end)
        *out++ = digits[--count];
    return out;
}

static void save_settings(void)
{
    static char text[SETTINGS_CAPACITY];
    const char *end = text + sizeof(text);
    char *out = append(text, end, "# Sound volumes from 0 to 100; the sound driver keeps this file.\nMASTER=");
    out = append_number(out, end, master);
    out = append(out, end, "\nMUTE=");
    out = append_number(out, end, master_muted);
    out = append(out, end, "\n");
    for (uint32_t i = 0; i < app_count; ++i)
    {
        out = append(out, end, "APP=");
        out = append(out, end, apps[i].name);
        out = append(out, end, ",");
        out = append_number(out, end, apps[i].volume);
        out = append(out, end, ",");
        out = append_number(out, end, apps[i].muted);
        out = append(out, end, "\n");
    }
    (void)app_api->write_file(SOUND_SETTINGS_PATH, (const uint8_t *)text, (uint32_t)(out - text));
    dirty = false;
}

static void changed(void)
{
    dirty = true;
    dirty_at = app_api->milliseconds();
}

/* Volume 0..100 to a factor of 0..65536 that sounds even: the square of the setting. */
static uint32_t curve(uint32_t volume)
{
    volume = clamp_volume(volume);
    return volume * volume * 65536u / (SOUND_VOLUME_FULL * SOUND_VOLUME_FULL);
}

/* Streams */

static uint32_t waiting(const stream_t *stream)
{
    uint32_t available = stream->ring->write - stream->read;
    return available > stream->capacity ? stream->capacity : available;
}

static void set_positions(stream_t *stream)
{
    for (uint32_t i = 0; i < AC97_DESCRIPTORS; ++i)
        stream->positions[i] = stream->read;
}

static void close_stream(stream_t *stream)
{
    (void)app_api->shm_unmap(stream->shm);
    stream->open = false;
    stream->ring = 0;
}

/* The program dropped what waits, e.g. to seek. */
static void follow_flush(stream_t *stream)
{
    sound_ring_t *ring = stream->ring;
    if (ring->flush == stream->flushed)
        return;
    stream->flushed = ring->flush;
    /* Up to where the program flushed; samples it wrote after that stay */
    uint32_t to = ring->flush_to;
    stream->read = to - stream->read <= ring->write - stream->read ? to : ring->write;
    stream->fraction = 0;
    stream->dry = false;
    ring->read = stream->read;
    ring->played = stream->read;
    ring->flushed = stream->flushed;
    set_positions(stream);
}

static int16_t sample_at(const stream_t *stream, uint32_t frame, uint32_t channel)
{
    return stream->samples[(frame % stream->capacity) * stream->channels + channel];
}

/* Adds one period of the stream to mix; true when it had samples. */
static bool mix_stream(stream_t *stream, uint32_t gain)
{
    sound_ring_t *ring = stream->ring;
    follow_flush(stream);
    if (ring->paused)
        return false;
    uint32_t available = waiting(stream);
    uint32_t position = stream->fraction;
    uint32_t done = 0;
    for (; done < AC97_PERIOD_FRAMES; ++done)
    {
        uint32_t index = position >> 16;
        if (index >= available)
            break;
        int32_t left = sample_at(stream, stream->read + index, 0);
        int32_t right = stream->channels == 2 ? sample_at(stream, stream->read + index, 1) : left;
        /* Between two samples the line between them; the last one waiting holds. */
        uint32_t part = position & 0xFFFFu;
        if (part && index + 1u < available)
        {
            int32_t next_left = sample_at(stream, stream->read + index + 1u, 0);
            int32_t next_right = stream->channels == 2 ? sample_at(stream, stream->read + index + 1u, 1) : next_left;
            left += ((next_left - left) * (int32_t)(part >> 1)) >> 15;
            right += ((next_right - right) * (int32_t)(part >> 1)) >> 15;
        }
        mix[done * 2u] += (left * (int32_t)gain) >> 16;
        mix[done * 2u + 1u] += (right * (int32_t)gain) >> 16;
        position += stream->step;
    }
    if (done < AC97_PERIOD_FRAMES && available)
    {
        if (!stream->dry)
            ++ring->underruns;
        stream->dry = true;
    }
    else if (done == AC97_PERIOD_FRAMES)
        stream->dry = false;
    uint32_t consumed = position >> 16;
    if (consumed >= available)
    {
        consumed = available;
        position = 0;
    }
    stream->read += consumed;
    stream->fraction = position & 0xFFFFu;
    ring->read = stream->read;
    return done > 0;
}

static uint32_t stream_gain(const stream_t *stream)
{
    if (master_muted)
        return 0;
    const app_setting_t *app = find_app(stream->name, false);
    if (app && app->muted)
        return 0;
    uint32_t gain = curve(master);
    if (app)
        gain = (gain * curve(app->volume)) >> 16;
    return (gain * curve(stream->ring->volume)) >> 16;
}

/* Mixes the next period and hands it to the kernel; true when any stream had samples. */
static bool fill_period(uint32_t index)
{
    for (uint32_t i = 0; i < AC97_PERIOD_FRAMES * 2u; ++i)
        mix[i] = 0;
    bool sounding = false;
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
    {
        stream_t *stream = &streams[s];
        if (!stream->open)
            continue;
        sounding = mix_stream(stream, stream_gain(stream)) || sounding;
        stream->positions[index] = stream->read;
    }
    for (uint32_t i = 0; i < AC97_PERIOD_FRAMES * 2u; ++i)
        period[i] = (int16_t)(mix[i] > 32767 ? 32767 : mix[i] < -32768 ? -32768 : mix[i]);
    (void)app_api->driver_device(DRIVER_DEVICE_SOUND_FILL, index, (uint32_t)(uintptr_t)period, result);
    return sounding;
}

static bool anything_waiting(void)
{
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
    {
        stream_t *stream = &streams[s];
        if (stream->open && stream->ring->flush == stream->flushed && !stream->ring->paused && waiting(stream))
            return true;
    }
    return false;
}

static uint32_t queued(void)
{
    uint32_t heard;
    return (next_period - card->position(&heard)) % AC97_DESCRIPTORS;
}

/* Keeps AHEAD periods queued after the one playing, while something sounds. */
static void top_up(void)
{
    bool filled = false;
    while (silent_periods < STOP_PERIODS && queued() <= AHEAD)
    {
        if (fill_period(next_period))
            silent_periods = 0;
        else
            ++silent_periods;
        next_period = (next_period + 1u) % AC97_DESCRIPTORS;
        filled = true;
    }
    if (filled && card->queued_to)
        card->queued_to((next_period + AC97_DESCRIPTORS - 1u) % AC97_DESCRIPTORS);
}

static void start_output(void)
{
    (void)app_api->driver_device(DRIVER_DEVICE_SOUND_RESET, 0, 0, result);
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
        if (streams[s].open)
            set_positions(&streams[s]);
    next_period = 0;
    silent_periods = 0;
    for (uint32_t i = 0; i <= AHEAD; ++i)
    {
        if (!fill_period(i))
            ++silent_periods;
        next_period = i + 1u;
    }
    if (card->queued_to)
        card->queued_to(AHEAD);
    card->run();
    running = true;
}

/* How far each listener has heard: the position after the periods played, and the part of
   the current one the card has read. */
static void update_played(void)
{
    uint32_t now = app_api->milliseconds();
    uint32_t heard = 0;
    uint32_t current = running ? card->position(&heard) % AC97_DESCRIPTORS : 0;
    if (heard > AC97_PERIOD_FRAMES)
        heard = AC97_PERIOD_FRAMES;
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
    {
        stream_t *stream = &streams[s];
        if (!stream->open)
            continue;
        uint32_t played = stream->read;
        if (running)
        {
            uint32_t start = stream->positions[(current + AC97_DESCRIPTORS - 1u) % AC97_DESCRIPTORS];
            uint32_t end = stream->positions[current];
            played = start + (end - start) * heard / AC97_PERIOD_FRAMES;
        }
        stream->ring->played = played;
        stream->ring->played_ms = now;
    }
}

static void pump(void)
{
    /* Played out: everything queued was heard. A card that plays its ring round stops once
       what it plays and what waits after it is the silence after the sound. */
    if (running && (card->played_out ? card->played_out()
                                     : silent_periods >= STOP_PERIODS && queued() <= silent_periods))
    {
        running = false;
        card->stop();
    }
    if (running)
    {
        if (anything_waiting())
            silent_periods = 0;
        top_up();
    }
    else
    {
        for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
            if (streams[s].open)
                follow_flush(&streams[s]);
        if (anything_waiting())
            start_output();
    }
    update_played();
}

/* Requests */

static void program_name(uint32_t pid, char name[SOUND_NAME_CAPACITY])
{
    static process_stats_t stats;
    name[0] = '\0';
    if (!app_api->process_stats(pid, &stats))
        return;
    const char *base = stats.path;
    for (const char *c = stats.path; *c; ++c)
        if (*c == '/')
            base = c + 1;
    unsigned i = 0;
    for (; base[i] && base[i] != '.' && i + 1 < SOUND_NAME_CAPACITY; ++i)
        name[i] = i ? lower(base[i]) : base[i];
    name[i] = '\0';
}

static int32_t open_stream(uint32_t sender, sound_open_t *request)
{
    stream_t *stream = 0;
    uint32_t owned = 0;
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
    {
        if (streams[s].open && streams[s].pid == sender)
            ++owned;
        else if (!streams[s].open && !stream)
            stream = &streams[s];
    }
    if (!stream || owned >= STREAMS_PER_PROGRAM)
        return SOUND_BUSY;
    uintptr_t address = 0;
    uint32_t size = 0;
    if (app_api->shm_map(request->shm, &address, &size) < 0)
        return SOUND_INVALID;
    sound_ring_t *ring = (sound_ring_t *)(uintptr_t)address;
    uint32_t rate = ring->rate, channels = ring->channels, capacity = ring->capacity;
    uint32_t room = size >= sizeof(sound_ring_t) ? (size - (uint32_t)sizeof(sound_ring_t)) / 4u : 0;
    if (size < sizeof(sound_ring_t) || ring->magic != SOUND_RING_MAGIC || rate < SOUND_RATE_MINIMUM ||
        rate > SOUND_RATE || (channels != 1 && channels != 2) || capacity < 2 ||
        capacity > room * (channels == 1 ? 2u : 1u))
    {
        (void)app_api->shm_unmap(request->shm);
        return SOUND_INVALID;
    }
    zero(stream, sizeof(*stream));
    stream->open = true;
    stream->id = ++last_stream_id;
    stream->pid = sender;
    stream->shm = request->shm;
    stream->ring = ring;
    stream->samples = (const int16_t *)(ring + 1);
    stream->rate = rate;
    stream->channels = channels;
    stream->capacity = capacity;
    stream->step = (rate << 16) / SOUND_RATE;
    stream->read = ring->write;
    stream->flushed = ring->flush;
    ring->read = stream->read;
    ring->played = stream->read;
    ring->played_ms = app_api->milliseconds();
    ring->flushed = stream->flushed;
    set_positions(stream);
    request->name[SOUND_NAME_CAPACITY - 1] = '\0';
    if (request->name[0])
        copy_name(stream->name, request->name);
    else
        program_name(sender, stream->name);
    if (!stream->name[0])
        copy_name(stream->name, "Program");
    if (!find_app(stream->name, false))
    {
        (void)find_app(stream->name, true);
        changed();
    }
    request->stream = stream->id;
    return 0;
}

static stream_t *own_stream(uint32_t sender, uint32_t id)
{
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
        if (streams[s].open && streams[s].id == id && streams[s].pid == sender)
            return &streams[s];
    return 0;
}

static void status(sound_status_t *answer)
{
    answer->master = master;
    answer->muted = master_muted;
    answer->playing = 0;
    answer->count = app_count;
    for (uint32_t i = 0; i < SOUND_APP_LIMIT; ++i)
        zero(&answer->apps[i], sizeof(answer->apps[i]));
    for (uint32_t i = 0; i < app_count; ++i)
    {
        copy_name(answer->apps[i].name, apps[i].name);
        answer->apps[i].volume = apps[i].volume;
        answer->apps[i].muted = apps[i].muted;
    }
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
    {
        stream_t *stream = &streams[s];
        if (!stream->open)
            continue;
        if (!stream->ring->paused && waiting(stream))
            ++answer->playing;
        for (uint32_t i = 0; i < app_count; ++i)
            if (same_name(apps[i].name, stream->name))
                ++answer->apps[i].streams;
    }
}

static int32_t set(sound_set_t *request)
{
    request->name[SOUND_NAME_CAPACITY - 1] = '\0';
    app_setting_t *app = 0;
    if (request->what >= SOUND_SET_APP_VOLUME)
    {
        app = find_app(request->name, request->what != SOUND_SET_FORGET);
        if (!app)
            return SOUND_INVALID;
    }
    switch (request->what)
    {
    case SOUND_SET_MASTER:
        master = clamp_volume(request->value);
        break;
    case SOUND_SET_MUTE:
        master_muted = request->value ? 1u : 0u;
        break;
    case SOUND_SET_APP_VOLUME:
        app->volume = clamp_volume(request->value);
        break;
    case SOUND_SET_APP_MUTE:
        app->muted = request->value ? 1u : 0u;
        break;
    case SOUND_SET_FORGET:
        for (uint32_t i = (uint32_t)(app - apps); i + 1 < app_count; ++i)
            apps[i] = apps[i + 1];
        --app_count;
        break;
    default:
        return SOUND_INVALID;
    }
    changed();
    return 0;
}

static void request(uint32_t sender, uint8_t *message, uint32_t size)
{
    static sound_status_t answer;
    sound_header_t *header = (sound_header_t *)message;
    if (size < sizeof(sound_header_t))
        return;
    uint32_t reply_size = sizeof(sound_header_t);
    void *reply = header;
    int32_t outcome = SOUND_INVALID;
    if (header->type == SOUND_OPEN && size == sizeof(sound_open_t))
    {
        outcome = open_stream(sender, (sound_open_t *)message);
        reply_size = sizeof(sound_open_t);
    }
    else if (header->type == SOUND_CLOSE && size == sizeof(sound_stream_t))
    {
        stream_t *stream = own_stream(sender, ((sound_stream_t *)message)->stream);
        if (stream)
        {
            close_stream(stream);
            outcome = 0;
        }
        reply_size = sizeof(sound_stream_t);
    }
    else if ((header->type == SOUND_STATUS && size == sizeof(sound_header_t)) ||
             (header->type == SOUND_SET && size == sizeof(sound_set_t)))
    {
        outcome = header->type == SOUND_SET ? set((sound_set_t *)message) : 0;
        answer.header = *header;
        status(&answer);
        reply = &answer;
        reply_size = sizeof(answer);
    }
    ((sound_header_t *)reply)->result = outcome;
    (void)app_api->msg_send(sender, reply, reply_size);
}

/* Streams of programs that ended go away. */
static void check_programs(void)
{
    static process_stats_t stats;
    for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
        if (streams[s].open && !app_api->process_stats(streams[s].pid, &stats))
            close_stream(&streams[s]);
}

static bool refused(uint32_t request_type, uint32_t a, uint32_t b)
{
    int32_t answer = app_api->driver_device(request_type, a, b, result);
    return answer == PROCESS_DENIED || answer == PROCESS_INVALID;
}

bool sounddrv_refused(uint32_t type, uint32_t a, uint32_t b)
{
    return refused(type, a, b);
}

/* The card's own refusals, buffers from kernel memory, descriptors that do not exist and the
   requests of other roles. */
static void selftest(void)
{
    bool passed = card->selftest() && refused(DRIVER_DEVICE_SOUND_FILL, 0, 0xC0100000u) &&
                  refused(DRIVER_DEVICE_SOUND_FILL, AC97_DESCRIPTORS, (uint32_t)(uintptr_t)period) &&
                  refused(DRIVER_DEVICE_NIC_SEND, (uint32_t)(uintptr_t)period, 64) &&
                  refused(DRIVER_DEVICE_PS2_COMMAND, 0xFE, 0);
    sounddrv_print(passed ? "SOUND: dangerous requests are refused.\n" : "SOUND: FAIL a dangerous request was allowed.\n");
}

int sounddrv_main(const sounddrv_card_t *the_card, int argc, char **argv)
{
    card = the_card;
    if (argc > 1 && same(argv[1], "selftest"))
        selftest();
    if (app_api->driver_device(DRIVER_DEVICE_SOUND_INFO, 0, 0, result) != 0 || result[2] != AC97_DESCRIPTORS ||
        result[3] != AC97_PERIOD_BYTES)
    {
        sounddrv_print(card->missing);
        return 1;
    }
    irq = result[1];
    if (!card->start(result[0]))
        return 1;
    load_settings();
    if (app_api->irq_enable(irq) != 0)
    {
        sounddrv_print("SOUND: the card's IRQ is not this driver's.\n");
        return 1;
    }
    checked_at = app_api->milliseconds();
    uint32_t polled_at = checked_at;
    for (;;)
    {
        static uint8_t message[MSG_SIZE_LIMIT];
        bool open = false;
        for (uint32_t s = 0; s < SOUND_STREAM_LIMIT; ++s)
            open = open || streams[s].open;
        uint32_t timeout = running ? AC97_PERIOD_FRAMES * 1000u / SOUND_RATE : open ? IDLE_POLL_MS : MSG_WAIT;
        if (dirty && timeout > SAVE_DELAY_MS)
            timeout = SAVE_DELAY_MS;
        if (card->poll && timeout > card->poll_ms)
            timeout = card->poll_ms;
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, timeout);
        const kernel_irq_t *interrupt = (const kernel_irq_t *)message;
        if (size == (int32_t)sizeof(kernel_irq_t) && !sender && interrupt->type == KERNEL_MSG_IRQ)
        {
            card->interrupt();
            (void)app_api->irq_enable(irq);
        }
        else if (size > 0 && sender)
            request(sender, message, (uint32_t)size);
        uint32_t now = app_api->milliseconds();
        if (now - checked_at >= CHECK_MS)
        {
            checked_at = now;
            check_programs();
        }
        if (card->poll && now - polled_at >= card->poll_ms)
        {
            polled_at = now;
            card->poll(running);
        }
        pump();
        if (dirty && now - dirty_at >= SAVE_DELAY_MS)
            save_settings();
    }
}
