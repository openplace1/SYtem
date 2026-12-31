#ifndef BROWSER_MEDIA_H
#define BROWSER_MEDIA_H
#include <stdbool.h>
#include <stdint.h>

/* Video and sound of the browser. Each <video> and <audio> with data gets its own media process (/GUI/Media.bin),
   which reads the MP4 data the page gives, decodes H.264 and puts the pictures, as 0xFFRRGGBB
   pixels, into a ring of slots in shared memory that it creates for the browser. The browser
   keeps the clock: it shows the slot whose time has come and frees the ones before it. A
   broken or hostile stream can only make the media process fail; the browser checks every
   number it reads from the ring. */

#define MEDIA_PROGRAM "/GUI/Media.bin"
#define MEDIA_SLOTS 6u
#define MEDIA_RING_LIMIT (15u << 20)  /* bytes of a ring, below SHM_MAX_SIZE */
#define MEDIA_PIXEL_LIMIT (1920u * 1088u)
#define MEDIA_HEADER 4096u            /* the pixels of slot i start at MEDIA_HEADER + i * frame_bytes */
#define MEDIA_STREAMS 2u              /* SourceBuffers of a MediaSource; a plain file is stream 0 */
#define MEDIA_RANGE_LIMIT 64u

enum
{
    /* To the media process */
    MEDIA_DATA = 0x4D454431u, /* shm: bytes of the stream that follow the ones before; value:
                                 the number of this append; extra: timestampOffset in ms */
    MEDIA_END,                /* no more data comes (endOfStream) */
    MEDIA_SEEK,               /* value: the time in milliseconds; generation: the new one */
    MEDIA_FREED,              /* the browser freed slots */
    MEDIA_RESET,              /* forget all data, as for a new address; generation: the new one */
    MEDIA_REMOVE,             /* pictures and sound of the stream from value to extra ms go */
    MEDIA_ABORT,              /* the bytes of the stream not read yet go (SourceBuffer.abort) */
    /* To the browser */
    MEDIA_RELEASE,  /* shm: the data was read */
    MEDIA_INFO,     /* value: duration in milliseconds (0 unknown); width, height of the video */
    MEDIA_RING,     /* shm: a new ring of pictures */
    MEDIA_BUFFERED, /* value: the end of the data in milliseconds */
    MEDIA_ERROR,    /* value: MEDIA_ERR_* */
    MEDIA_DONE,     /* generation: every picture up to the end is in the ring or was */
    MEDIA_APPENDED, /* stream, value: the append that was read; its ranges came before */
    MEDIA_RANGES,   /* media_ranges_t: the times the stream has */
    /* Sound */
    MEDIA_PLAY,     /* to the media process; value: 1 plays, 0 pauses */
    MEDIA_VOLUME,   /* to the media process; value: 0..100, 0 also when muted */
    MEDIA_CLOCK     /* to the browser; shm: the media_clock_t of the sound */
};

enum
{
    MEDIA_ERR_NETWORK = 2,
    MEDIA_ERR_DECODE = 3,
    MEDIA_ERR_SRC_NOT_SUPPORTED = 4
};

typedef struct
{
    uint32_t kind;
    uint32_t shm;
    uint32_t size;
    uint32_t value;
    uint32_t generation;
    uint16_t width, height;
    uint32_t stream;
    int32_t extra;
} media_message_t;

typedef struct
{
    uint32_t kind; /* MEDIA_RANGES */
    uint32_t stream;
    uint32_t count;
    uint32_t ranges[MEDIA_RANGE_LIMIT][2]; /* start and end in milliseconds, in order */
} media_ranges_t;

typedef struct
{
    volatile uint32_t state; /* 0 free for the media process, 1 a picture for the browser */
    volatile uint32_t generation;
    volatile int32_t time;   /* milliseconds */
    volatile uint32_t last;  /* 1: the last picture of the stream */
} media_slot_t;

typedef struct
{
    uint32_t width, height, slots, frame_bytes;
    media_slot_t slot[MEDIA_SLOTS];
} media_ring_t;

/* The sound plays through the sound driver (sound_api.h), and while it plays the pictures
   follow it: the media process tells in a page of shared memory which time of the media the
   listener hears. */
enum
{
    MEDIA_CLOCK_NONE,    /* no sound: the browser keeps the time itself */
    MEDIA_CLOCK_RUNNING, /* the sound is heard; time is what is heard at the moment at */
    MEDIA_CLOCK_WAITING  /* the sound ran dry and more comes: the time waits */
};

#define MEDIA_CLOCK_VIDEO 1u /* flags: the media has pictures */
#define MEDIA_CLOCK_AUDIO 2u /* the media has sound the process can decode */

typedef struct
{
    volatile uint32_t sequence; /* odd while the media process changes the fields below */
    volatile uint32_t generation;
    volatile int32_t time; /* milliseconds of the media */
    volatile uint32_t at;  /* milliseconds since boot */
    volatile uint32_t state;
    volatile uint32_t flags;
    volatile uint32_t decoded; /* pictures decoded since the media opened */
    volatile uint32_t dropped; /* of them, those that came too late to be shown */
} media_clock_t;

#endif
