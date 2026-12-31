#include "gui.h"
#include "browser/dom.h"
#include "browser/frames.h"
#include "browser/media.h"
#include "browser/video.h"
#include "lib/heap.h"

#define VIDEO_LIMIT 4u
#define CHUNK (12u << 20)     /* bytes of one MEDIA_DATA; four may wait to be read */
#define TIMEUPDATE_MS 250u
#define STALL_MS 120u         /* the clock waits when no picture came this long after the last */

enum
{
    /* Events owed to the page, sent when no script runs */
    E_DURATION = 1u << 0,
    E_METADATA = 1u << 1,
    E_LOADED = 1u << 2,
    E_CANPLAY = 1u << 3,
    E_PLAYING = 1u << 4,
    E_TIME = 1u << 5,
    E_SEEKED = 1u << 6,
    E_ENDED = 1u << 7,
    E_ERROR = 1u << 8,
    E_PROGRESS = 1u << 9,
    E_WAITING = 1u << 10,
    E_PAUSE = 1u << 11,
    E_RESIZE = 1u << 12
};

typedef struct
{
    uint32_t shm;
    uint8_t *address;
} sent_t;

typedef struct
{
    uint32_t next, done; /* numbers of appends and removals */
    uint32_t count;
    uint32_t ranges[MEDIA_RANGE_LIMIT][2];
} stream_state_t;

typedef struct
{
    node_t *node;
    uint32_t pid;
    stream_state_t streams[MEDIA_STREAMS];
    bool duration_set;
    uint32_t generation;
    int32_t duration; /* -1 unknown */
    uint32_t width, height;
    uint32_t buffered;
    uint8_t ready_state;
    bool paused, ended, seeking, loop, done, stalled, first_shown;
    uint32_t error;
    /* The clock: time at the moment clock_at, moving while it plays */
    uint32_t clock_time, clock_at;
    uint32_t time; /* the current time */
    /* The ring */
    media_ring_t *ring;
    uint32_t ring_shm, ring_size;
    int shown; /* slot, -1 none */
    picture_t picture;
    uint32_t last_change; /* when the picture changed */
    uint32_t told_time;
    uint32_t events;
    sent_t sent[4];
    /* The sound's clock, which the pictures follow while it runs */
    media_clock_t *clock;
    uint32_t clock_shm;
    bool following;
    uint32_t volume;
} video_t;

static video_t videos[VIDEO_LIMIT];

static uint32_t now(void)
{
    return app_api->milliseconds();
}

static video_t *video_of(const node_t *node)
{
    for (unsigned i = 0; i < VIDEO_LIMIT; ++i)
        if (node && videos[i].node == node)
            return &videos[i];
    return 0;
}

static video_t *video_of_pid(uint32_t pid)
{
    for (unsigned i = 0; i < VIDEO_LIMIT; ++i)
        if (pid && videos[i].pid == pid)
            return &videos[i];
    return 0;
}

static void send_stream(video_t *v, uint32_t kind, uint32_t shm, uint32_t size, uint32_t value,
                        uint32_t stream, int32_t extra)
{
    if (!v->pid)
        return;
    media_message_t m = {kind, shm, size, value, v->generation, 0, 0, stream, extra};
    (void)app_api->msg_send(v->pid, &m, sizeof(m));
}

static void send(video_t *v, uint32_t kind, uint32_t shm, uint32_t size, uint32_t value)
{
    send_stream(v, kind, shm, size, value, 0, 0);
}

static void drop_ring(video_t *v)
{
    if (v->ring)
    {
        gfx_gpu_forget(v->ring);
        (void)app_api->shm_unmap(v->ring_shm);
    }
    v->ring = 0;
    v->shown = -1;
    v->picture = (picture_t){0};
}

static void stop(video_t *v)
{
    if (v->pid)
        (void)app_api->kill((int32_t)v->pid);
    v->pid = 0;
    drop_ring(v);
    if (v->clock)
        (void)app_api->shm_unmap(v->clock_shm);
    v->clock = 0;
    v->following = false;
    for (unsigned i = 0; i < 4; ++i)
        if (v->sent[i].shm)
        {
            (void)app_api->shm_unmap(v->sent[i].shm);
            v->sent[i].shm = 0;
        }
}

static uint32_t current(const video_t *v, uint32_t at)
{
    if (v->paused || v->ended || v->seeking || v->stalled || !v->first_shown)
        return v->clock_time;
    /* A tick may carry a moment from before the clock was set */
    int32_t passed = (int32_t)(at - v->clock_at);
    uint32_t t = v->clock_time + (passed > 0 ? (uint32_t)passed : 0u);
    return v->duration >= 0 && t > (uint32_t)v->duration ? (uint32_t)v->duration : t;
}

static void set_clock(video_t *v, uint32_t time)
{
    v->clock_time = time;
    v->clock_at = now();
    v->time = time;
}

static void repaint(video_t *v)
{
    browser_frame_repaint(v->node);
}

int32_t video_do(node_t *node, int operation, int32_t a, int32_t b, int32_t c, const uint8_t *data,
                 uint32_t size)
{
    video_t *v = video_of(node);
    if (operation == VIDEO_OPEN)
    {
        if (!v)
        {
            for (unsigned i = 0; i < VIDEO_LIMIT && !v; ++i)
                if (!videos[i].node)
                    v = &videos[i];
            if (!v)
                return false;
        }
        else
            stop(v);
        *v = (video_t){.node = node, .duration = -1, .paused = true, .shown = -1, .volume = 100};
        int32_t pid = app_api->spawn(MEDIA_PROGRAM, MEDIA_PROGRAM, SPAWN_NOTIFY);
        if (pid <= 0)
        {
            v->node = 0;
            return false;
        }
        v->pid = (uint32_t)pid; /* generation 0, as the media process starts */
        return true;
    }
    if (!v)
        return false;
    uint32_t stream = a >= 0 && (uint32_t)a < MEDIA_STREAMS ? (uint32_t)a : 0;
    stream_state_t *st = &v->streams[stream];
    switch (operation)
    {
    case VIDEO_DATA:
        if (!v->pid)
            return 0;
        v->done = false;
        if (!size)
        {
            st->done = ++st->next;
            return (int32_t)st->next;
        }
        /* Each part counts as an append; the page waits for the number of the last */
        do
        {
            uint32_t part = size < CHUNK ? size : CHUNK;
            unsigned i = 0;
            while (i < 4 && v->sent[i].shm)
                ++i;
            uintptr_t address = 0;
            int32_t id = i < 4 ? app_api->shm_create(part, v->pid, &address) : -1;
            if (id < 0 || !address)
                return false;
            memcpy((void *)address, data, part);
            v->sent[i] = (sent_t){(uint32_t)id, (uint8_t *)address};
            send_stream(v, MEDIA_DATA, (uint32_t)id, part, ++st->next, stream, b);
            data += part;
            size -= part;
        } while (size);
        return (int32_t)st->next;
    case VIDEO_REMOVE:
        if (!v->pid)
            return 0;
        send_stream(v, MEDIA_REMOVE, 0, ++st->next, (uint32_t)(b < 0 ? 0 : b), stream, c);
        return (int32_t)st->next;
    case VIDEO_ABORT:
        send_stream(v, MEDIA_ABORT, 0, 0, 0, stream, 0);
        return true;
    case VIDEO_SET_DURATION:
        v->duration = a;
        v->duration_set = true;
        v->events |= E_DURATION;
        return true;
    case VIDEO_END:
        send(v, MEDIA_END, 0, 0, 0);
        return true;
    case VIDEO_PLAY:
        if (a && v->paused)
        {
            if (v->ended)
            {
                v->ended = false;
                video_do(node, VIDEO_SEEK, 0, 0, 0, 0, 0);
            }
            v->paused = false;
            set_clock(v, v->time);
            v->events |= v->first_shown ? E_PLAYING : E_WAITING;
            send(v, MEDIA_PLAY, 0, 0, 1);
        }
        else if (!a && !v->paused)
        {
            set_clock(v, current(v, now()));
            v->paused = true;
            v->events |= E_TIME;
            send(v, MEDIA_PLAY, 0, 0, 0);
        }
        return true;
    case VIDEO_VOLUME:
        v->volume = a < 0 ? 0 : a > 100 ? 100 : (uint32_t)a;
        send(v, MEDIA_VOLUME, 0, 0, v->volume);
        return true;
    case VIDEO_SEEK:
    {
        uint32_t to = a < 0 ? 0 : (uint32_t)a;
        if (v->duration >= 0 && to > (uint32_t)v->duration)
            to = (uint32_t)v->duration;
        ++v->generation;
        v->seeking = true;
        v->ended = false;
        v->done = false;
        set_clock(v, to);
        send(v, MEDIA_SEEK, 0, 0, to);
        send(v, MEDIA_FREED, 0, 0, 0);
        return true;
    }
    case VIDEO_LOOP:
        v->loop = a != 0;
        return true;
    case VIDEO_CLOSE:
        stop(v);
        v->node = 0;
        return true;
    case VIDEO_FAIL:
        v->error = (uint32_t)a;
        v->events |= E_ERROR;
        stop(v);
        return true;
    default:
        return false;
    }
}

int32_t video_get(const node_t *node, int field, int32_t a)
{
    const video_t *v = video_of(node);
    if (v && field == VIDEO_APPENDED)
        return a >= 0 && (uint32_t)a < MEDIA_STREAMS ? (int32_t)v->streams[a].done : 0;
    if (!v)
        return field == VIDEO_PAUSED ? 1 : field == VIDEO_DURATION ? -1 : 0;
    switch (field)
    {
    case VIDEO_READY_STATE:
        return v->ready_state;
    case VIDEO_DURATION:
        return v->duration;
    case VIDEO_TIME:
        return (int32_t)current(v, now());
    case VIDEO_WIDTH:
        return (int32_t)v->width;
    case VIDEO_HEIGHT:
        return (int32_t)v->height;
    case VIDEO_PAUSED:
        return v->paused;
    case VIDEO_ENDED:
        return v->ended;
    case VIDEO_ERROR:
        return (int32_t)v->error;
    case VIDEO_BUFFERED:
        return (int32_t)v->buffered;
    case VIDEO_SEEKING:
        return v->seeking;
    case VIDEO_DECODED:
        return v->clock ? (int32_t)v->clock->decoded : 0;
    case VIDEO_DROPPED:
        return v->clock ? (int32_t)v->clock->dropped : 0;
    default:
        return 0;
    }
}

/* Maps a new ring after checking every number in it */
static void take_ring(video_t *v, uint32_t shm)
{
    uintptr_t address = 0;
    uint32_t size = 0;
    if (app_api->shm_map(shm, &address, &size) < 0 || !address)
        return;
    const media_ring_t *r = (const media_ring_t *)address;
    uint32_t w = r->width, h = r->height, slots = r->slots, bytes = r->frame_bytes;
    if (size < MEDIA_HEADER || !w || !h || w > 4096 || h > 4096 || w * h > MEDIA_PIXEL_LIMIT ||
        !slots || slots > MEDIA_SLOTS || bytes < w * h * 4u || bytes > MEDIA_RING_LIMIT ||
        slots * (uint64_t)bytes > size - MEDIA_HEADER)
    {
        (void)app_api->shm_unmap(shm);
        return;
    }
    drop_ring(v);
    v->ring = (media_ring_t *)address;
    v->ring_shm = shm;
    v->ring_size = size;
    gfx_gpu_surface(v->ring, size, shm); /* the GPU may stretch its pictures (G7) */
    /* The checked numbers, so the media process cannot change them under the browser */
    v->picture.width = w;
    v->picture.height = h;
    if (v->width != w || v->height != h)
    {
        v->width = w;
        v->height = h;
        v->events |= E_RESIZE;
        browser_dom_changed();
    }
}

static char *number(char *p, uint32_t value)
{
    char digits[12];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) && n < 11);
    while (n)
        *p++ = digits[--n];
    return p;
}

void video_ranges(const node_t *node, uint32_t stream, char *out, uint32_t capacity)
{
    const video_t *v = video_of(node);
    out[0] = '\0';
    if (!v || stream >= MEDIA_STREAMS || capacity < 32)
        return;
    const stream_state_t *st = &v->streams[stream];
    char *p = out, *limit = out + capacity - 24;
    for (uint32_t i = 0; i < st->count && p < limit; ++i)
    {
        if (i)
            *p++ = ';';
        p = number(p, st->ranges[i][0]);
        *p++ = ',';
        p = number(p, st->ranges[i][1]);
    }
    *p = '\0';
}

bool video_message(uint32_t sender, const void *data, uint32_t size)
{
    video_t *v = video_of_pid(sender);
    if (!v)
        return false;
    if (size >= 12 && *(const uint32_t *)data == MEDIA_RANGES)
    {
        const media_ranges_t *r = data;
        if (r->stream < MEDIA_STREAMS && r->count <= MEDIA_RANGE_LIMIT && size >= 12u + r->count * 8u)
        {
            stream_state_t *st = &v->streams[r->stream];
            st->count = r->count;
            for (uint32_t i = 0; i < r->count; ++i)
            {
                st->ranges[i][0] = r->ranges[i][0] & 0x7FFFFFFFu;
                st->ranges[i][1] = r->ranges[i][1] & 0x7FFFFFFFu;
            }
            v->events |= E_PROGRESS;
        }
        return true;
    }
    if (size < sizeof(media_message_t))
        return true;
    const media_message_t *m = data;
    switch (m->kind)
    {
    case MEDIA_RELEASE:
        for (unsigned i = 0; i < 4; ++i)
            if (v->sent[i].shm && v->sent[i].shm == m->shm)
            {
                (void)app_api->shm_unmap(m->shm);
                v->sent[i].shm = 0;
            }
        break;
    case MEDIA_APPENDED:
        if (m->stream < MEDIA_STREAMS)
            v->streams[m->stream].done = m->value;
        break;
    case MEDIA_INFO:
        if (m->value && !v->duration_set)
        {
            v->duration = (int32_t)(m->value & 0x7FFFFFFFu);
            v->events |= E_DURATION;
        }
        if (m->width && m->height && m->width <= 4096 && m->height <= 4096 &&
            (m->width != v->width || m->height != v->height))
        {
            if (v->width)
                v->events |= E_RESIZE;
            v->width = m->width;
            v->height = m->height;
            browser_dom_changed();
        }
        if (v->ready_state < 1)
        {
            v->ready_state = 1;
            v->events |= E_METADATA;
        }
        break;
    case MEDIA_RING:
        take_ring(v, m->shm);
        break;
    case MEDIA_CLOCK:
    {
        uintptr_t address = 0;
        uint32_t size = 0;
        if (v->clock || app_api->shm_map(m->shm, &address, &size) < 0 || !address)
            break;
        if (size < sizeof(media_clock_t))
        {
            (void)app_api->shm_unmap(m->shm);
            break;
        }
        v->clock = (media_clock_t *)address;
        v->clock_shm = m->shm;
        break;
    }
    case MEDIA_BUFFERED:
        v->buffered = m->value & 0x7FFFFFFFu;
        v->events |= E_PROGRESS;
        break;
    case MEDIA_ERROR:
        v->error = m->value == MEDIA_ERR_SRC_NOT_SUPPORTED ? MEDIA_ERR_SRC_NOT_SUPPORTED : MEDIA_ERR_DECODE;
        v->events |= E_ERROR;
        break;
    case MEDIA_DONE:
        if (m->generation == v->generation)
            v->done = true;
        break;
    default:
        break;
    }
    return true;
}

bool video_child_ended(uint32_t pid)
{
    video_t *v = video_of_pid(pid);
    if (!v)
        return false;
    v->pid = 0;
    if (!v->error && !v->done)
    {
        v->error = MEDIA_ERR_DECODE;
        v->events |= E_ERROR;
    }
    return true;
}

/* Chooses the picture for the current time and frees the slots before it */
static bool choose(video_t *v, uint32_t t)
{
    media_ring_t *r = v->ring;
    if (!r)
        return false;
    uint32_t slots = v->picture.width ? r->slots : 0;
    if (slots > MEDIA_SLOTS)
        slots = MEDIA_SLOTS;
    int best = -1;
    int32_t best_time = 0;
    bool freed = false;
    /* After a seek and at the start the earliest picture shows; then the latest that is due */
    bool first = v->seeking || !v->first_shown;
    for (uint32_t i = 0; i < slots; ++i)
    {
        media_slot_t *s = &r->slot[i];
        if (!s->state)
            continue;
        if (s->generation != v->generation)
        {
            if ((int)i != v->shown || v->seeking)
            {
                s->state = 0;
                freed = true;
                if ((int)i == v->shown)
                    v->shown = -1;
            }
            continue;
        }
        int32_t time = s->time;
        if (first ? best < 0 || time < best_time : time <= (int32_t)t && (best < 0 || time > best_time))
        {
            best = (int)i;
            best_time = time;
        }
    }
    bool changed = false;
    if (best >= 0 && best != v->shown)
    {
        v->shown = best;
        v->picture.pixels = (uint32_t *)((uint8_t *)r + MEDIA_HEADER + (uint32_t)best * r->frame_bytes);
        v->last_change = now();
        changed = true;
        if (v->seeking)
        {
            v->seeking = false;
            set_clock(v, v->clock_time);
            v->events |= E_SEEKED | E_TIME;
        }
        if (!v->first_shown)
        {
            v->first_shown = true;
            set_clock(v, v->clock_time);
            v->ready_state = 4;
            v->events = (v->events & ~E_WAITING) | E_LOADED | E_CANPLAY | (v->paused ? 0 : E_PLAYING);
        }
    }
    /* Pictures older than the one shown go back to the media process */
    if (v->shown >= 0)
    {
        int32_t shown_time = r->slot[v->shown].time;
        for (uint32_t i = 0; i < slots; ++i)
            if ((int)i != v->shown && r->slot[i].state && r->slot[i].generation == v->generation &&
                r->slot[i].time < shown_time)
            {
                r->slot[i].state = 0;
                freed = true;
            }
    }
    if (freed)
        send(v, MEDIA_FREED, 0, 0, 0);
    return changed;
}

static bool has_newer(const video_t *v)
{
    const media_ring_t *r = v->ring;
    if (!r || v->shown < 0)
        return false;
    for (uint32_t i = 0; i < r->slots && i < MEDIA_SLOTS; ++i)
        if (r->slot[i].state && r->slot[i].generation == v->generation &&
            r->slot[i].time > r->slot[v->shown].time)
            return true;
    return false;
}

static void fire(video_t *v)
{
    static const struct
    {
        uint32_t bit;
        const char *names[3];
    } order[] = {
        {E_ERROR, {"error", 0, 0}},
        {E_DURATION, {"durationchange", 0, 0}},
        {E_RESIZE, {"resize", 0, 0}},
        {E_METADATA, {"loadedmetadata", 0, 0}},
        {E_LOADED, {"loadeddata", 0, 0}},
        {E_CANPLAY, {"canplay", "canplaythrough", 0}},
        {E_PROGRESS, {"progress", 0, 0}},
        {E_PLAYING, {"playing", 0, 0}},
        {E_WAITING, {"waiting", 0, 0}},
        {E_SEEKED, {"seeked", 0, 0}},
        {E_TIME, {"timeupdate", 0, 0}},
        {E_PAUSE, {"pause", 0, 0}},
        {E_ENDED, {"ended", 0, 0}},
    };
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]) && v->node; ++i)
        if (v->events & order[i].bit)
        {
            v->events &= ~order[i].bit;
            for (unsigned k = 0; k < 3 && order[i].names[k] && v->node; ++k)
                dom_dispatch(v->node, order[i].names[k], 0);
        }
}

/* Reads the sound's clock: the time, its state and what the media has */
static bool read_clock(const video_t *v, media_clock_t *out)
{
    const media_clock_t *c = v->clock;
    if (!c)
        return false;
    for (unsigned tries = 0; tries < 4; ++tries)
    {
        uint32_t before = c->sequence;
        __asm__ volatile("" ::: "memory");
        out->generation = c->generation;
        out->time = c->time;
        out->at = c->at;
        out->state = c->state;
        out->flags = c->flags;
        __asm__ volatile("" ::: "memory");
        if (!(before & 1u) && c->sequence == before)
            return true;
    }
    return false;
}

/* While the sound plays, the clock is the time the listener hears; it waits when the sound
   runs dry. Sound alone is ready to play once its first samples are known. */
static void follow_sound(video_t *v, uint32_t at)
{
    media_clock_t c;
    if (!read_clock(v, &c))
        return;
    bool sound_only = (c.flags & MEDIA_CLOCK_AUDIO) && !(c.flags & MEDIA_CLOCK_VIDEO);
    if (sound_only && !v->first_shown && v->ready_state >= 1 && !v->seeking)
    {
        v->first_shown = true;
        set_clock(v, v->clock_time);
        v->ready_state = 4;
        v->events = (v->events & ~E_WAITING) | E_LOADED | E_CANPLAY | (v->paused ? 0 : E_PLAYING);
    }
    if (sound_only && v->seeking && c.generation == v->generation && c.state != MEDIA_CLOCK_WAITING)
    {
        v->seeking = false;
        set_clock(v, v->clock_time);
        v->events |= E_SEEKED | E_TIME;
    }
    bool follow = !v->paused && !v->ended && !v->seeking && v->first_shown && c.generation == v->generation &&
                  c.state != MEDIA_CLOCK_NONE;
    if (!follow)
    {
        if (v->following)
        {
            /* The sound ended or stopped: the clock goes on from where it was */
            v->following = false;
            v->stalled = false;
            set_clock(v, current(v, at));
        }
        return;
    }
    v->following = true;
    if (c.state == MEDIA_CLOCK_WAITING)
    {
        if (!v->stalled)
        {
            set_clock(v, current(v, at));
            v->stalled = true;
            v->events |= E_WAITING;
        }
        return;
    }
    int32_t since = (int32_t)(at - c.at);
    int32_t time = c.time + (since > 0 ? (since < 100 ? since : 100) : 0);
    if (v->stalled)
    {
        v->stalled = false;
        v->events |= E_PLAYING;
    }
    v->clock_time = time < 0 ? 0u : (uint32_t)time;
    v->clock_at = at;
}

bool video_tick(uint32_t at)
{
    bool playing = false;
    for (unsigned i = 0; i < VIDEO_LIMIT; ++i)
    {
        video_t *v = &videos[i];
        if (!v->node)
            continue;
        follow_sound(v, at);
        uint32_t t = current(v, at);
        if (choose(v, t))
            repaint(v);
        if (!v->paused && !v->ended && !v->seeking)
        {
            playing = true;
            /* a video with its sound on keeps the screens lit, as one in other browsers does;
               a muted one in the background of a page does not */
            if (v->first_shown && !v->stalled && v->volume > 0)
                gui_keep_awake();
            /* Waits for pictures that are late, and goes on when they come; while the sound
               runs, the pictures keep up with it instead */
            bool late = v->first_shown && !v->done && !has_newer(v) && at - v->last_change > STALL_MS &&
                        v->shown >= 0 && (int32_t)t > v->ring->slot[v->shown].time + (int32_t)STALL_MS &&
                        !v->following;
            if (late && !v->stalled)
            {
                set_clock(v, t);
                v->stalled = true;
                v->events |= E_WAITING;
            }
            else if (v->stalled && !v->following && has_newer(v))
            {
                v->stalled = false;
                set_clock(v, v->clock_time);
                v->events |= E_PLAYING;
            }
            t = current(v, at);
            v->time = t;
            /* The end: every picture came and the clock reached the duration or the last one */
            bool at_end = v->duration >= 0 ? t >= (uint32_t)v->duration : !has_newer(v);
            if (v->done && at_end)
            {
                if (v->loop)
                    video_do(v->node, VIDEO_SEEK, 0, 0, 0, 0, 0);
                else
                {
                    v->ended = true;
                    v->paused = true;
                    set_clock(v, t);
                    v->events |= E_TIME | E_PAUSE | E_ENDED;
                }
            }
            if (at - v->told_time >= TIMEUPDATE_MS)
            {
                v->told_time = at;
                v->events |= E_TIME;
                repaint(v); /* the controls */
            }
        }
        if (v->events && !dom_busy())
            fire(v);
    }
    return playing;
}

void video_clear(void)
{
    for (unsigned i = 0; i < VIDEO_LIMIT; ++i)
    {
        stop(&videos[i]);
        videos[i].node = 0;
    }
}

bool video_size(const node_t *node, int32_t *width, int32_t *height)
{
    const video_t *v = video_of(node);
    if (!v || !v->width || !v->height)
        return false;
    *width = (int32_t)v->width;
    *height = (int32_t)v->height;
    return true;
}

const picture_t *video_picture(const node_t *node)
{
    const video_t *v = video_of(node);
    return v && v->ring && v->shown >= 0 && v->picture.pixels ? &v->picture : 0;
}

int32_t video_progress(const node_t *node, bool *playing)
{
    const video_t *v = video_of(node);
    *playing = v && !v->paused;
    if (!v || v->duration <= 0)
        return 0;
    uint32_t t = current(v, now());
    uint32_t d = (uint32_t)v->duration;
    return (int32_t)(d > 2000000u ? t / (d / 1000u) : t * 1000u / d);
}
