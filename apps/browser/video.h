#ifndef BROWSER_VIDEO_H
#define BROWSER_VIDEO_H

/* <video> and <audio> elements of the page (media.h tells how the media process works). DOM.JS gives the
   data and asks for the state through n.video; the browser passes messages and ended children,
   ticks the clocks and paints the picture of the moment. */

#include "browser/engine.h"

enum
{
    VIDEO_OPEN,    /* a new media process for the element, forgetting the old one */
    VIDEO_DATA,    /* bytes of stream a with timestampOffset b ms; gives the append's number */
    VIDEO_END,     /* the data is whole (endOfStream) */
    VIDEO_PLAY,    /* a: 1 to play, 0 to pause */
    VIDEO_SEEK,    /* a: milliseconds */
    VIDEO_LOOP,    /* a: 1 to start again at the end */
    VIDEO_CLOSE,   /* stops the media process */
    VIDEO_FAIL,    /* a: a MEDIA_ERR_* the page found, such as a failed fetch */
    VIDEO_REMOVE,  /* stream a from b to c ms; gives a number as VIDEO_DATA does */
    VIDEO_ABORT,   /* stream a forgets bytes it has not read */
    VIDEO_SET_DURATION, /* a: the duration in ms set by a MediaSource, -1 unknown */
    VIDEO_VOLUME   /* a: 0..100, 0 when muted */
};

enum
{
    VIDEO_READY_STATE,
    VIDEO_DURATION, /* milliseconds, -1 unknown */
    VIDEO_TIME,
    VIDEO_WIDTH,
    VIDEO_HEIGHT,
    VIDEO_PAUSED,
    VIDEO_ENDED,
    VIDEO_ERROR,
    VIDEO_BUFFERED,
    VIDEO_SEEKING,
    VIDEO_APPENDED, /* the last number of VIDEO_DATA or VIDEO_REMOVE stream a has done */
    VIDEO_DECODED,  /* pictures decoded */
    VIDEO_DROPPED   /* of them, pictures dropped because they came late */
};

/* The operations above; 0 when there is no room for another video or no memory. */
int32_t video_do(node_t *node, int operation, int32_t a, int32_t b, int32_t c, const uint8_t *data,
                 uint32_t size);
int32_t video_get(const node_t *node, int field, int32_t a);
/* The time ranges of a stream as "start,end;start,end" in milliseconds */
#define MEDIA_RANGE_TEXT 1600u
void video_ranges(const node_t *node, uint32_t stream, char *out, uint32_t capacity);

bool video_message(uint32_t sender, const void *data, uint32_t size);
bool video_child_ended(uint32_t pid);
/* Moves the clocks and shows new pictures; true while a video plays. */
bool video_tick(uint32_t now);
/* Stops every video, as when the page goes. */
void video_clear(void);
/* For layout and paint: the size of the pictures and the picture to show now. */
bool video_size(const node_t *node, int32_t *width, int32_t *height);
const picture_t *video_picture(const node_t *node);
/* For painting the controls: the share of the time played, in 1/1000. */
int32_t video_progress(const node_t *node, bool *playing);

#endif
