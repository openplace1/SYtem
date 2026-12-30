#ifndef SYTEM_SOUND_API_H
#define SYTEM_SOUND_API_H
#include <stdint.h>

/*
 * The sound driver (ROLE=SOUND in DRIVERS.CFG) mixes what programs play and sends it to the
 * card at 48 kHz. Programs send it requests as messages, msg_send to the PID that driver_info
 * shows, and get one reply for each, with the same type and id. apps/lib/sound.c does this
 * for C programs.
 *
 * A program plays through a stream: shared memory it creates with the driver's PID as peer,
 * a sound_ring_t followed by its samples. The program writes 16-bit samples (stereo ones
 * interleaved, left first) at any rate from 8 to 48 kHz and moves write forward; the driver
 * takes them, changes their rate to 48 kHz and moves read forward. played tells how far the
 * listener has heard, so pictures can follow the sound.
 *
 * Volumes run from 0 to 100: the driver multiplies the stream's own volume, the volume the
 * listener set for the program and the master volume. The listener's settings stay in
 * SOUND_SETTINGS_PATH.
 */

#define SOUND_RATE 48000u
#define SOUND_RATE_MINIMUM 8000u
#define SOUND_VOLUME_FULL 100u
#define SOUND_NAME_CAPACITY 24u
#define SOUND_STREAM_LIMIT 16u  /* streams open at once, of all programs */
#define SOUND_APP_LIMIT 16u     /* programs the settings remember */
#define SOUND_SETTINGS_PATH "/GUI/SOUND.CFG"

/* Requests */
enum
{
    SOUND_OPEN = 1, /* sound_open_t: the driver maps the ring; the reply names the stream */
    SOUND_CLOSE,    /* sound_stream_t: the driver lets go of the ring */
    SOUND_STATUS,   /* sound_header_t; reply: sound_status_t */
    SOUND_SET       /* sound_set_t; reply: sound_status_t */
};

enum
{
    SOUND_INVALID = -60,   /* the request makes no sense */
    SOUND_BUSY = -61,      /* too many streams are open */
    SOUND_NO_DRIVER = -62, /* no sound driver runs (the client library adds it) */
    SOUND_TIMEOUT = -63
};

typedef struct
{
    uint32_t type;
    uint32_t id;    /* chosen by the program and copied into the reply */
    int32_t result; /* replies: 0 or a SOUND_* error */
} sound_header_t;

#define SOUND_RING_MAGIC 0x444E5353u /* "SSND" */

typedef struct
{
    uint32_t magic;    /* SOUND_RING_MAGIC */
    uint32_t rate;     /* samples per second of each channel */
    uint32_t channels; /* 1 or 2 */
    uint32_t capacity; /* frames (samples of all channels at one moment) the ring holds */
    /* Moved by the program */
    volatile uint32_t write;   /* frames written since the stream opened */
    volatile uint32_t volume;  /* 0..SOUND_VOLUME_FULL */
    volatile uint32_t paused;  /* 1: the driver takes nothing and plays silence for it */
    volatile uint32_t flush;   /* count up to drop what waits up to flush_to */
    volatile uint32_t flush_to; /* write when the program flushed; set before flush */
    /* Moved by the driver */
    volatile uint32_t read;      /* frames taken */
    volatile uint32_t played;    /* frames the listener has heard */
    volatile uint32_t played_ms; /* milliseconds since boot when played was set */
    volatile uint32_t flushed;   /* the last flush the driver followed */
    volatile uint32_t underruns; /* times the ring ran dry while playing */
    uint32_t reserved[2];
    /* int16_t samples[capacity * channels] follow */
} sound_ring_t;

typedef struct
{
    sound_header_t header;
    uint32_t shm;    /* the ring's shared memory, peer: the driver */
    uint32_t stream; /* reply: the stream */
    char name[SOUND_NAME_CAPACITY]; /* how the volume settings list the program; empty: the
                                       name of its file */
} sound_open_t;

typedef struct
{
    sound_header_t header;
    uint32_t stream;
} sound_stream_t;

typedef struct
{
    char name[SOUND_NAME_CAPACITY];
    uint32_t volume;  /* 0..SOUND_VOLUME_FULL */
    uint32_t muted;
    uint32_t streams; /* open now */
} sound_app_t;

typedef struct
{
    sound_header_t header;
    uint32_t master; /* 0..SOUND_VOLUME_FULL */
    uint32_t muted;
    uint32_t playing; /* streams that have samples waiting */
    uint32_t count;
    sound_app_t apps[SOUND_APP_LIMIT];
} sound_status_t;

enum
{
    SOUND_SET_MASTER = 1, /* value: 0..SOUND_VOLUME_FULL */
    SOUND_SET_MUTE,       /* value: 0 or 1 */
    SOUND_SET_APP_VOLUME, /* name, value */
    SOUND_SET_APP_MUTE,   /* name, value */
    SOUND_SET_FORGET      /* name: the program goes from the settings */
};

typedef struct
{
    sound_header_t header;
    uint32_t what; /* SOUND_SET_* */
    uint32_t value;
    char name[SOUND_NAME_CAPACITY];
} sound_set_t;

#endif
