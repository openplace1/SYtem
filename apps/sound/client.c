#include "client.h"
#include "runtime.h"

#define REPLY_WAIT_MS 2000u
/* The driver updates played at least once a period; between updates the client counts on. */
#define CATCH_UP_LIMIT_MS 100u

int32_t sound_driver(void)
{
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.role == DRIVER_ROLE_SOUND && info.pid)
            return (int32_t)info.pid;
    return SOUND_NO_DRIVER;
}

int32_t sound_call(void *request, uint32_t size, void *reply, uint32_t capacity, sound_other_t other)
{
    static uint32_t last_id;
    static uint8_t message[MSG_SIZE_LIMIT];
    int32_t pid = sound_driver();
    if (pid < 0)
        return pid;
    sound_header_t *header = request;
    uint32_t id = ++last_id;
    uint32_t type = header->type;
    header->id = id;
    header->result = 0;
    if (app_api->msg_send((uint32_t)pid, request, size) < 0)
        return SOUND_NO_DRIVER;
    uint32_t start = app_api->milliseconds();
    for (;;)
    {
        uint32_t waited = app_api->milliseconds() - start;
        if (waited >= REPLY_WAIT_MS)
            return SOUND_TIMEOUT;
        uint32_t sender = 0;
        int32_t got = app_api->msg_receive(message, sizeof(message), &sender, REPLY_WAIT_MS - waited);
        if (got < 0)
            return got;
        const sound_header_t *answer = (const sound_header_t *)message;
        if (got >= (int32_t)sizeof(sound_header_t) && sender == (uint32_t)pid && answer->id == id &&
            answer->type == type)
        {
            uint32_t length = (uint32_t)got < capacity ? (uint32_t)got : capacity;
            for (uint32_t i = 0; i < length; ++i)
                ((uint8_t *)reply)[i] = message[i];
            return answer->result < 0 ? answer->result : got;
        }
        if (got > 0 && other)
            other(sender, message, (uint32_t)got);
    }
}

const char *sound_error(int32_t code)
{
    switch (code)
    {
    case SOUND_INVALID:
        return "the sound driver refused the request";
    case SOUND_BUSY:
        return "too many sounds play at once";
    case SOUND_NO_DRIVER:
        return "no sound driver runs";
    case SOUND_TIMEOUT:
        return "the sound driver does not answer";
    default:
        return "error";
    }
}

static void copy_name(char *target, const char *source)
{
    unsigned i = 0;
    for (; source && source[i] && i + 1 < SOUND_NAME_CAPACITY; ++i)
        target[i] = source[i];
    target[i] = '\0';
}

int32_t sound_open(sound_t *sound, uint32_t rate, uint32_t channels, uint32_t capacity, const char *name,
                   sound_other_t other)
{
    *sound = (sound_t){0};
    int32_t pid = sound_driver();
    if (pid < 0)
        return pid;
    if (rate < SOUND_RATE_MINIMUM || rate > SOUND_RATE || (channels != 1 && channels != 2) || capacity < 2)
        return SOUND_INVALID;
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create((uint32_t)sizeof(sound_ring_t) + capacity * channels * 2u, (uint32_t)pid,
                                      &address);
    if (shm < 0)
        return SOUND_INVALID;
    sound_ring_t *ring = (sound_ring_t *)(uintptr_t)address;
    ring->magic = SOUND_RING_MAGIC;
    ring->rate = rate;
    ring->channels = channels;
    ring->capacity = capacity;
    ring->volume = SOUND_VOLUME_FULL;
    static sound_open_t open;
    open = (sound_open_t){.header.type = SOUND_OPEN, .shm = (uint32_t)shm};
    copy_name(open.name, name);
    int32_t got = sound_call(&open, sizeof(open), &open, sizeof(open), other);
    if (got < 0 || got != (int32_t)sizeof(open) || !open.stream)
    {
        (void)app_api->shm_unmap((uint32_t)shm);
        return got < 0 ? got : SOUND_INVALID;
    }
    sound->driver = (uint32_t)pid;
    sound->shm = (uint32_t)shm;
    sound->stream = open.stream;
    sound->ring = ring;
    sound->samples = (int16_t *)(ring + 1);
    sound->rate = rate;
    sound->channels = channels;
    sound->capacity = capacity;
    return 0;
}

void sound_close(sound_t *sound, sound_other_t other)
{
    if (!sound->ring)
        return;
    sound_stream_t close = {.header.type = SOUND_CLOSE, .stream = sound->stream};
    (void)sound_call(&close, sizeof(close), &close, sizeof(close), other);
    (void)app_api->shm_unmap(sound->shm);
    *sound = (sound_t){0};
}

uint32_t sound_space(const sound_t *sound)
{
    if (!sound->ring)
        return 0;
    uint32_t used = sound->ring->write - sound->ring->read;
    return used >= sound->capacity ? 0 : sound->capacity - used;
}

uint32_t sound_write(sound_t *sound, const int16_t *samples, uint32_t frames)
{
    uint32_t space = sound_space(sound);
    if (frames > space)
        frames = space;
    uint32_t write = sound->ring->write;
    for (uint32_t i = 0; i < frames; ++i)
    {
        uint32_t slot = (write + i) % sound->capacity * sound->channels;
        for (uint32_t c = 0; c < sound->channels; ++c)
            sound->samples[slot + c] = samples[i * sound->channels + c];
    }
    __asm__ volatile("" ::: "memory");
    sound->ring->write = write + frames;
    return frames;
}

uint32_t sound_played(const sound_t *sound)
{
    if (!sound->ring)
        return 0;
    const sound_ring_t *ring = sound->ring;
    uint32_t played = ring->played;
    uint32_t read = ring->read;
    uint32_t since = app_api->milliseconds() - ring->played_ms;
    if (ring->paused || read == played)
        return played;
    if (since > CATCH_UP_LIMIT_MS)
        since = CATCH_UP_LIMIT_MS;
    uint32_t estimate = played + since * sound->rate / 1000u;
    return estimate - played > read - played ? read : estimate;
}

uint32_t sound_queued(const sound_t *sound)
{
    return sound->ring ? sound->ring->write - sound_played(sound) : 0;
}

void sound_pause(sound_t *sound, bool paused)
{
    if (sound->ring)
        sound->ring->paused = paused ? 1u : 0u;
}

void sound_flush(sound_t *sound)
{
    if (!sound->ring)
        return;
    sound->ring->flush_to = sound->ring->write;
    __asm__ volatile("" ::: "memory");
    ++sound->ring->flush;
}

void sound_volume(sound_t *sound, uint32_t volume)
{
    if (sound->ring)
        sound->ring->volume = volume > SOUND_VOLUME_FULL ? SOUND_VOLUME_FULL : volume;
}

int32_t sound_status(sound_status_t *status, sound_other_t other)
{
    sound_header_t request = {.type = SOUND_STATUS};
    int32_t got = sound_call(&request, sizeof(request), status, sizeof(*status), other);
    return got < 0 ? got : got == (int32_t)sizeof(*status) ? 0 : SOUND_INVALID;
}

int32_t sound_set(uint32_t what, uint32_t value, const char *name, sound_status_t *status, sound_other_t other)
{
    static sound_set_t request;
    request = (sound_set_t){.header.type = SOUND_SET, .what = what, .value = value};
    copy_name(request.name, name);
    int32_t got = sound_call(&request, sizeof(request), status, sizeof(*status), other);
    return got < 0 ? got : got == (int32_t)sizeof(*status) ? 0 : SOUND_INVALID;
}
