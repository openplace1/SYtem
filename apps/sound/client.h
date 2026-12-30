#ifndef SYTEM_SOUND_CLIENT_H
#define SYTEM_SOUND_CLIENT_H
#include "sound_api.h"
#include <stdbool.h>
#include <stdint.h>

/* For programs: plays samples through the sound driver (sound_api.h). */

/* What to do with other messages that come while a call waits for the driver's reply; 0
   drops them. */
typedef void (*sound_other_t)(uint32_t sender, const void *message, uint32_t size);

typedef struct
{
    uint32_t driver;
    uint32_t shm;
    uint32_t stream;
    sound_ring_t *ring;
    int16_t *samples;
    uint32_t rate;
    uint32_t channels;
    uint32_t capacity;
} sound_t;

/* The sound driver's PID, or SOUND_NO_DRIVER. */
int32_t sound_driver(void);
/* Sends a request and waits for its reply: returns the reply's size or a SOUND_* error, also
   when the reply carries one. */
int32_t sound_call(void *request, uint32_t size, void *reply, uint32_t capacity, sound_other_t other);
const char *sound_error(int32_t code);

/* Opens a stream of rate samples per second and 1 or 2 channels whose ring holds capacity
   frames; name is how the volume settings list it (0: the program's file name). */
int32_t sound_open(sound_t *sound, uint32_t rate, uint32_t channels, uint32_t capacity, const char *name,
                   sound_other_t other);
void sound_close(sound_t *sound, sound_other_t other);
/* Frames that fit into the ring now. */
uint32_t sound_space(const sound_t *sound);
/* Copies up to frames frames (interleaved when stereo) and returns how many fit. */
uint32_t sound_write(sound_t *sound, const int16_t *samples, uint32_t frames);
/* Frames the listener has heard since the stream opened, between the driver's updates too. */
uint32_t sound_played(const sound_t *sound);
/* Frames written but not heard yet. */
uint32_t sound_queued(const sound_t *sound);
void sound_pause(sound_t *sound, bool paused);
/* Drops what waits; the next samples written play at once. */
void sound_flush(sound_t *sound);
void sound_volume(sound_t *sound, uint32_t volume);

/* The volumes: the reply of SOUND_STATUS or SOUND_SET. */
int32_t sound_status(sound_status_t *status, sound_other_t other);
int32_t sound_set(uint32_t what, uint32_t value, const char *name, sound_status_t *status, sound_other_t other);

#endif
