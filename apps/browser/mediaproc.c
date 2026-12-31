#include "runtime.h"
#include "browser/media.h"
#include "gui_api.h"
#include "lib/aac.h"
#include "lib/h264.h"
#include "lib/heap.h"
#include "lib/mp4.h"
#include "log_api.h"
#include "sound/client.h"

/* The media process of the browser (media.h): it keeps the MP4 data of one <video>, reads its
   boxes as they come, decodes the H.264 track and fills the ring of pictures. It talks only to
   the browser that started it and ends with it.

   The data comes in streams: a whole file is stream 0, and each SourceBuffer of a MediaSource
   is a stream of its own with an initialization segment (moov) and media segments (moof and
   mdat). The samples of the video and of the sound are kept apart, in the order of their
   decoding times, wherever their bytes are. A segment replaces the samples it overlaps, and
   remove() takes samples out; the bytes nothing uses any more are given back now and then. */

#define DATA_LIMIT (64u << 20)
#define CONFIG_LIMIT 8u

enum
{
    VIDEO,
    AUDIO,
    TRACKS
};

typedef struct
{
    uint32_t offset, size; /* in the data of the stream */
    int32_t time, dts;     /* milliseconds */
    uint32_t duration;
    uint8_t stream, config;
    bool sync;
} sample_t;

typedef struct
{
    uint8_t *data;
    uint32_t size, capacity, parsed;
    mp4_movie_t movie;
    bool have_movie;
    int32_t offset; /* timestampOffset in milliseconds */
    uint32_t video_id, audio_id; /* tracks of this stream's movie, 0 none */
    uint32_t video_scale, audio_scale;
    uint8_t video_config, audio_config;
} stream_t;

typedef struct
{
    sample_t *samples;
    uint32_t count, capacity;
    /* Decoder configurations (avcC or AudioSpecificConfig), one for each initialization
       segment that changed it */
    uint8_t *configs[CONFIG_LIMIT];
    uint32_t config_sizes[CONFIG_LIMIT];
    unsigned config_count;
} track_t;

static uint32_t parent;
static stream_t streams[MEDIA_STREAMS];
static track_t tracks[TRACKS];
static bool ended, failed, done_told, quit;
static h264_t *decoder;
static uint32_t length_size;
static int current_config = -1;
static uint32_t cursor[TRACKS];  /* the next sample of each track to decode */
static bool decoded_any;
static int32_t last_dts;         /* of the last video sample decoded */
static uint32_t frame_duration = 40;
static uint32_t generation, skip_before;
static bool seek_wanted;
static uint32_t seek_to, seek_generation;
static media_ring_t *ring;
static uint32_t ring_shm, ring_size;
static uint32_t info_size; /* width << 16 | height told */
/* Sound: AAC, or the PCM of a WAV file, is decoded into a stream of the sound driver as far
   as its ring has room; anchors tie places in the stream to times of the media, so the time
   heard goes to the browser, whose pictures follow it. Without a sound driver nothing is
   decoded and the browser keeps the time itself. */
#define SOUND_SECONDS_NUM 2u /* the ring holds 2 seconds: more than a slow picture takes */
#define SOUND_SECONDS_DEN 1u
#define AUDIO_BURST 128u /* sound samples decoded at most between two pictures */
#define LATE_MS 60       /* a picture this far behind the sound heard is not shown */
#define ANCHOR_LIMIT 16u
#define ANCHOR_SLACK 30 /* ms a sample may be off before it starts a new anchor */
#define WAV_BLOCK 1024u /* frames of a WAV file in one sample */
static aac_t *audio_decoder;
static int audio_config = -1;
static bool audio_follows;
static int32_t audio_last_dts;
static int16_t audio_pcm[AAC_FRAME * 2];
static sound_t sound;
static bool sound_failed, playing;
static uint32_t sound_rate, sound_channels, volume = SOUND_VOLUME_FULL;
static struct
{
    uint32_t frame;
    int32_t time;
} anchors[ANCHOR_LIMIT];
static unsigned anchor_count;
static uint32_t pending_frames, pending_done; /* decoded frames in audio_pcm not in the ring yet */
static int32_t pending_time;
static uint32_t skip_audio_before; /* after a seek: the sound before the time is not heard */
static bool shown_since_seek;      /* a picture of this generation went to the ring */
static uint32_t dropped;           /* pictures that came too late to be shown */
static uint32_t decoded;           /* pictures that came out of the decoder */
static bool skip_audio;
static media_clock_t *clock;
static uint32_t clock_shm;
/* A WAV file: its samples are pieces of the data chunk */
static bool wav;
static uint32_t wav_rate, wav_channels, wav_bits, wav_align;

static void send_to(uint32_t kind, uint32_t shm, uint32_t value, uint32_t width, uint32_t height,
                    uint32_t stream)
{
    media_message_t m = {kind, shm, 0, value, generation, (uint16_t)width, (uint16_t)height, stream, 0};
    (void)app_api->msg_send(parent, &m, sizeof(m));
}

static void send(uint32_t kind, uint32_t shm, uint32_t value, uint32_t width, uint32_t height)
{
    send_to(kind, shm, value, width, height, 0);
}

static void fail(uint32_t error)
{
    if (!failed)
        send(MEDIA_ERROR, 0, error, 0, 0);
    failed = true;
}

static bool parent_alive(void)
{
    process_stats_t stats;
    return app_api->process_stats(parent, &stats) && stats.state != PROCESS_STATE_EXITED;
}

static void other_message(uint32_t sender, const void *data, uint32_t size);
static bool decode_audio(void);
static void tell_clock(void);

static void copy(void *to, const void *from, uint32_t size)
{
    uint8_t *t = to;
    const uint8_t *f = from;
    for (uint32_t i = 0; i < size; ++i)
        t[i] = f[i];
}

/* Data */

static bool append(stream_t *st, const uint8_t *bytes, uint32_t size)
{
    if (size > DATA_LIMIT - st->size)
        return false;
    if (st->size + size > st->capacity)
    {
        uint32_t capacity = st->capacity ? st->capacity : (1u << 20);
        while (capacity < st->size + size)
            capacity = capacity < DATA_LIMIT / 2 ? capacity * 2 : DATA_LIMIT;
        uint8_t *bigger = heap_resize(st->data, capacity);
        if (!bigger)
            return false;
        st->data = bigger;
        st->capacity = capacity;
    }
    copy(st->data + st->size, bytes, size);
    st->size += size;
    return true;
}

/* Gives back the bytes no sample uses when they are most of a stream */
static void compact(unsigned index)
{
    stream_t *st = &streams[index];
    uint32_t used = st->size - st->parsed;
    for (unsigned t = 0; t < TRACKS; ++t)
        for (uint32_t i = 0; i < tracks[t].count; ++i)
            if (tracks[t].samples[i].stream == index)
                used += tracks[t].samples[i].size;
    if (st->size < (4u << 20) || used > st->size / 2)
        return;
    uint8_t *data = heap_alloc(used ? used : 1);
    if (!data)
        return;
    uint32_t at = 0;
    for (unsigned t = 0; t < TRACKS; ++t)
        for (uint32_t i = 0; i < tracks[t].count; ++i)
        {
            sample_t *s = &tracks[t].samples[i];
            if (s->stream != index)
                continue;
            copy(data + at, st->data + s->offset, s->size);
            s->offset = at;
            at += s->size;
        }
    copy(data + at, st->data + st->parsed, st->size - st->parsed);
    heap_free(st->data);
    st->data = data;
    st->parsed = at;
    st->size = st->capacity = used;
}

/* Samples */

/* Takes out the samples of a track whose time (by_dts: decoding time) is in [start, end), and
   for video the pictures after them up to the next sync sample, which depend on them. */
static void remove_samples(unsigned t, unsigned stream, int32_t start, int32_t end, bool by_dts)
{
    track_t *tr = &tracks[t];
    uint32_t kept = 0, new_cursor = cursor[t];
    bool dropping = false;
    for (uint32_t i = 0; i < tr->count; ++i)
    {
        sample_t *s = &tr->samples[i];
        int32_t when = by_dts ? s->dts : s->time;
        bool out = s->stream == stream && when >= start && when < end;
        if (t == VIDEO)
        {
            if (out)
                dropping = true;
            else if (dropping && !s->sync && s->stream == stream)
                out = true;
            else
                dropping = false;
        }
        if (out)
        {
            if (i < cursor[t])
                --new_cursor;
            continue;
        }
        tr->samples[kept++] = *s;
    }
    tr->count = kept;
    cursor[t] = new_cursor;
}

/* Puts a block of samples in decoding order where it belongs, after taking out the ones it
   overlaps */
static bool insert_samples(unsigned t, const sample_t *block, uint32_t n)
{
    if (!n)
        return true;
    track_t *tr = &tracks[t];
    int32_t low = block[0].dts, high = block[0].dts + (int32_t)block[0].duration;
    for (uint32_t i = 1; i < n; ++i)
    {
        if (block[i].dts < low)
            low = block[i].dts;
        if (block[i].dts + (int32_t)block[i].duration > high)
            high = block[i].dts + (int32_t)block[i].duration;
    }
    remove_samples(t, block[0].stream, low, high, true);
    if (tr->count + n > tr->capacity)
    {
        uint32_t capacity = tr->capacity ? tr->capacity : 1024;
        while (capacity < tr->count + n)
            capacity *= 2;
        sample_t *bigger = heap_resize(tr->samples, capacity * (uint32_t)sizeof(sample_t));
        if (!bigger)
            return false;
        tr->samples = bigger;
        tr->capacity = capacity;
    }
    uint32_t at = tr->count;
    while (at > 0 && tr->samples[at - 1].dts >= low)
        --at;
    for (uint32_t i = tr->count; i > at; --i)
        tr->samples[i - 1 + n] = tr->samples[i - 1];
    for (uint32_t i = 0; i < n; ++i)
        tr->samples[at + i] = block[i];
    tr->count += n;
    if (at < cursor[t])
        cursor[t] += n; /* the past: not decoded */
    return true;
}

/* A configuration of a track: the index of the same one or a new copy */
static int add_config(unsigned t, const uint8_t *config, uint32_t size)
{
    track_t *tr = &tracks[t];
    for (unsigned i = 0; i < tr->config_count; ++i)
    {
        bool same = tr->config_sizes[i] == size;
        for (uint32_t k = 0; same && k < size; ++k)
            same = tr->configs[i][k] == config[k];
        if (same)
            return (int)i;
    }
    if (tr->config_count == CONFIG_LIMIT)
    {
        /* The oldest goes; samples that still name it decode with the next one */
        heap_free(tr->configs[0]);
        for (unsigned i = 1; i < CONFIG_LIMIT; ++i)
        {
            tr->configs[i - 1] = tr->configs[i];
            tr->config_sizes[i - 1] = tr->config_sizes[i];
        }
        --tr->config_count;
        for (uint32_t i = 0; i < tr->count; ++i)
            if (tr->samples[i].config)
                --tr->samples[i].config;
        if (t == VIDEO && current_config >= 0)
            --current_config; /* -1 when it was the oldest: given again before the next sample */
    }
    uint8_t *own = heap_alloc(size ? size : 1);
    if (!own)
        return -1;
    copy(own, config, size);
    tr->configs[tr->config_count] = own;
    tr->config_sizes[tr->config_count] = size;
    return (int)tr->config_count++;
}

static sample_t *block;
static uint32_t block_count, block_capacity;

static void block_add(unsigned stream, uint32_t offset, const mp4_sample_t *m, uint32_t scale, uint8_t config,
                      bool sync)
{
    if (block_count == block_capacity)
    {
        uint32_t capacity = block_capacity ? block_capacity * 2 : 256;
        sample_t *bigger = heap_resize(block, capacity * (uint32_t)sizeof(sample_t));
        if (!bigger)
        {
            fail(MEDIA_ERR_DECODE);
            return;
        }
        block = bigger;
        block_capacity = capacity;
    }
    int32_t shift = streams[stream].offset;
    int64_t pts = m->pts < 0 ? 0 : m->pts, dts = m->dts < 0 ? 0 : m->dts;
    sample_t *s = &block[block_count++];
    s->offset = offset + m->offset;
    s->size = m->size;
    s->time = (int32_t)mp4_milliseconds(pts, scale) + shift;
    s->dts = (int32_t)mp4_milliseconds(dts, scale) + shift;
    s->duration = mp4_milliseconds(m->duration, scale);
    s->stream = (uint8_t)stream;
    s->config = config;
    s->sync = sync;
}

static uint32_t fragment_start;
static unsigned fragment_track;

static void fragment_sample(void *user, const mp4_track_t *track, const mp4_sample_t *sample)
{
    stream_t *st = &streams[(uintptr_t)user];
    unsigned index = (unsigned)(st - streams);
    if (track->id == st->video_id && fragment_track == VIDEO)
        block_add(index, fragment_start, sample, st->video_scale, st->video_config, sample->sync);
    else if (track->id == st->audio_id && fragment_track == AUDIO)
        block_add(index, fragment_start, sample, st->audio_scale, st->audio_config, true);
}

static bool video_codec(const char *codec)
{
    return codec[0] == 'a' && codec[1] == 'v' && codec[2] == 'c';
}

/* An initialization segment, or the movie box of a whole file */
static void movie_found(unsigned index)
{
    stream_t *st = &streams[index];
    const mp4_track_t *video = 0, *audio = 0;
    for (unsigned i = 0; i < st->movie.track_count; ++i)
    {
        const mp4_track_t *t = &st->movie.tracks[i];
        if (t->kind == MP4_VIDEO && !video)
            video = t;
        else if (t->kind == MP4_AUDIO && !audio)
            audio = t;
    }
    uint32_t duration = st->movie.timescale ? mp4_milliseconds((int64_t)st->movie.duration, st->movie.timescale) : 0;
    if (video && !video_codec(video->codec))
    {
        fail(MEDIA_ERR_SRC_NOT_SUPPORTED);
        return;
    }
    st->video_id = st->audio_id = 0;
    if (video)
    {
        int config = add_config(VIDEO, video->config, video->config_size);
        if (config < 0)
        {
            fail(MEDIA_ERR_DECODE);
            return;
        }
        if (!decoder && !(decoder = h264_open(MEDIA_PIXEL_LIMIT)))
        {
            fail(MEDIA_ERR_DECODE);
            return;
        }
        /* The parameter sets must be good before any sample counts on them */
        uint32_t ignored;
        h264_t *check = h264_open(16);
        int32_t error = check ? h264_avcc(check, video->config, video->config_size, &ignored) : H264_NO_MEMORY;
        h264_close(check);
        if (error && error != H264_TOO_BIG)
        {
            fail(MEDIA_ERR_SRC_NOT_SUPPORTED);
            return;
        }
        st->video_id = video->id;
        st->video_scale = video->timescale;
        st->video_config = (uint8_t)config;
        if (!duration)
            duration = mp4_milliseconds((int64_t)video->duration, video->timescale);
    }
    /* Sound the decoder cannot take is left out, as when there is no sound */
    if (audio && !audio_decoder)
        audio_decoder = aac_open();
    if (audio && audio_decoder && aac_config(audio_decoder, audio->config, audio->config_size) == AAC_OK)
    {
        audio_config = -1; /* the decoder has this configuration now, not the one of before */
        int config = add_config(AUDIO, audio->config, audio->config_size);
        if (config >= 0)
        {
            st->audio_id = audio->id;
            st->audio_scale = audio->timescale;
            st->audio_config = (uint8_t)config;
        }
    }
    /* The samples of a whole file */
    for (unsigned t = 0; t < TRACKS && !failed; ++t)
    {
        const mp4_track_t *track = t == VIDEO ? video : audio;
        if (!track || !track->sample_count || (t == VIDEO ? !st->video_id : !st->audio_id))
            continue;
        block_count = 0;
        for (uint32_t i = 0; i < track->sample_count && !failed; ++i)
            block_add(index, 0, &track->samples[i], track->timescale,
                      t == VIDEO ? st->video_config : st->audio_config, t == AUDIO || track->samples[i].sync);
        if (!failed && !insert_samples(t, block, block_count))
            fail(MEDIA_ERR_DECODE);
    }
    /* Whole files keep no sample tables beyond this */
    for (unsigned i = 0; i < st->movie.track_count; ++i)
    {
        heap_free(st->movie.tracks[i].samples);
        st->movie.tracks[i].samples = 0;
        st->movie.tracks[i].sample_count = 0;
    }
    send_to(MEDIA_INFO, 0, duration, video ? video->width : 0, video ? video->height : 0, index);
}

static uint32_t little32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint32_t little16(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

/* Milliseconds of frames at a rate, without overflow */
static int32_t frames_ms(uint32_t frames, uint32_t rate)
{
    return (int32_t)(frames / rate * 1000u + frames % rate * 1000u / rate);
}

/* A WAV file of PCM: 8, 16 or 24 bits, one or two channels, 8 to 48 kHz. Its samples are
   pieces of WAV_BLOCK frames of the data chunk; true when the stream is one. */
static bool parse_wav(unsigned index)
{
    stream_t *st = &streams[index];
    const uint8_t *d = st->data;
    if (index || st->size < 12 || little32(d) != 0x46464952u || little32(d + 8) != 0x45564157u)
        return false;
    if (wav || !ended)
        return true; /* read once, when the whole file is here */
    wav = true;
    uint32_t at = 12, data_at = 0, data_size = 0;
    bool format = false;
    while (at + 8 <= st->size)
    {
        uint32_t kind = little32(d + at), size = little32(d + at + 4);
        uint32_t body = at + 8, left = st->size - body;
        if (kind == 0x20746D66u && size >= 16 && size <= left) /* "fmt " */
        {
            uint32_t tag = little16(d + body);
            if (tag == 0xFFFEu && size >= 26)
                tag = little16(d + body + 24); /* WAVE_FORMAT_EXTENSIBLE: its sub-format */
            wav_channels = little16(d + body + 2);
            wav_rate = little32(d + body + 4);
            wav_align = little16(d + body + 12);
            wav_bits = little16(d + body + 14);
            format = tag == 1 && (wav_channels == 1 || wav_channels == 2) &&
                     (wav_bits == 8 || wav_bits == 16 || wav_bits == 24) && wav_rate >= SOUND_RATE_MINIMUM &&
                     wav_rate <= SOUND_RATE && wav_align == wav_channels * wav_bits / 8u;
        }
        else if (kind == 0x61746164u) /* "data" */
        {
            data_at = body;
            data_size = size < left ? size : left;
            break;
        }
        if (size > left)
            break;
        at = body + size + (size & 1u);
    }
    if (!format || !data_at)
    {
        fail(MEDIA_ERR_SRC_NOT_SUPPORTED);
        return true;
    }
    uint32_t frames = data_size / wav_align;
    block_count = 0;
    for (uint32_t first = 0; first < frames && !failed; first += WAV_BLOCK)
    {
        uint32_t count = frames - first < WAV_BLOCK ? frames - first : WAV_BLOCK;
        mp4_sample_t m = {.offset = data_at + first * wav_align, .size = count * wav_align,
                          .pts = (int64_t)first, .dts = (int64_t)first, .duration = count};
        block_add(index, 0, &m, wav_rate, 0, true);
    }
    if (!failed && !insert_samples(AUDIO, block, block_count))
        fail(MEDIA_ERR_DECODE);
    st->parsed = st->size;
    send_to(MEDIA_INFO, 0, (uint32_t)frames_ms(frames, wav_rate), 0, 0, index);
    return true;
}

/* Reads the top level boxes of a stream that came whole: moov, then moof with the box after it */
static void parse(unsigned index)
{
    stream_t *st = &streams[index];
    if (parse_wav(index))
        return;
    while (!failed && st->parsed < st->size)
    {
        uint32_t type, header, left = st->size - st->parsed;
        uint64_t length;
        if (!mp4_box(st->data + st->parsed, left, &type, &header, &length))
            return;
        if (!length)
        {
            if (!ended)
                return;
            length = left;
        }
        if (length > left)
        {
            /* A big mdat of a whole file: its samples say themselves whether they are here */
            if (type == MP4_TYPE('m', 'd', 'a', 't') && st->have_movie && !st->movie.fragmented &&
                length < 0xFFFFFFFFu - st->parsed)
            {
                st->parsed += (uint32_t)length;
                continue;
            }
            return;
        }
        if (type == MP4_TYPE('m', 'o', 'o', 'v'))
        {
            if (st->have_movie)
                mp4_free(&st->movie);
            st->have_movie = false;
            int32_t error = mp4_read_movie(&st->movie, st->data + st->parsed, (uint32_t)length);
            if (error)
            {
                fail(error == MP4_NO_MEMORY ? MEDIA_ERR_DECODE : MEDIA_ERR_SRC_NOT_SUPPORTED);
                return;
            }
            st->have_movie = true;
            movie_found(index);
        }
        else if (type == MP4_TYPE('m', 'o', 'o', 'f') && st->have_movie)
        {
            /* The mdat after it must be here too */
            uint32_t after = st->parsed + (uint32_t)length, next_type, next_header;
            uint64_t next_length;
            if (!mp4_box(st->data + after, st->size - after, &next_type, &next_header, &next_length) ||
                (next_length ? next_length > st->size - after : !ended))
                return;
            fragment_start = st->parsed;
            for (fragment_track = VIDEO; fragment_track < TRACKS && !failed; ++fragment_track)
            {
                block_count = 0;
                if (mp4_read_fragment(&st->movie, st->data + st->parsed, st->size - st->parsed,
                                      fragment_sample, (void *)(uintptr_t)index))
                    fail(MEDIA_ERR_DECODE);
                else if (!insert_samples(fragment_track, block, block_count))
                    fail(MEDIA_ERR_DECODE);
            }
        }
        st->parsed += (uint32_t)length;
    }
}

/* The times a stream has, as runs of samples that follow each other */
static void tell_ranges(unsigned index)
{
    static media_ranges_t r;
    r.kind = MEDIA_RANGES;
    r.stream = index;
    r.count = 0;
    /* The video of a stream when it has some, else its sound */
    unsigned t = VIDEO;
    bool any = false;
    for (uint32_t i = 0; i < tracks[VIDEO].count && !any; ++i)
        any = tracks[VIDEO].samples[i].stream == index;
    if (!any)
        t = AUDIO;
    const track_t *tr = &tracks[t];
    int32_t start = 0, end = 0, last_dts = 0;
    bool open = false;
    for (uint32_t i = 0; i < tr->count; ++i)
    {
        const sample_t *s = &tr->samples[i];
        if (s->stream != index || s->offset > streams[index].size ||
            s->size > streams[index].size - s->offset)
            continue;
        int32_t room = (int32_t)(s->duration ? s->duration : 40u);
        if (open && s->dts > last_dts + 2 * room)
        {
            if (r.count < MEDIA_RANGE_LIMIT)
            {
                r.ranges[r.count][0] = (uint32_t)start;
                r.ranges[r.count][1] = (uint32_t)end;
                ++r.count;
            }
            open = false;
        }
        int32_t s_end = s->time + room;
        if (!open)
        {
            start = s->time;
            end = s_end;
            open = true;
        }
        if (s->time < start)
            start = s->time;
        if (s_end > end)
            end = s_end;
        last_dts = s->dts;
    }
    if (open && r.count < MEDIA_RANGE_LIMIT)
    {
        r.ranges[r.count][0] = (uint32_t)(start < 0 ? 0 : start);
        r.ranges[r.count][1] = (uint32_t)end;
        ++r.count;
    }
    (void)app_api->msg_send(parent, &r, 12u + r.count * 8u);
}

/* Messages */

static void message(const media_message_t *m)
{
    unsigned index = m->stream < MEDIA_STREAMS ? m->stream : 0;
    stream_t *st = &streams[index];
    switch (m->kind)
    {
    case MEDIA_DATA:
    {
        uintptr_t address = 0;
        uint32_t size = 0;
        if (app_api->shm_map(m->shm, &address, &size) >= 0 && address)
        {
            if (m->size <= size && !append(st, (const uint8_t *)address, m->size))
                fail(MEDIA_ERR_DECODE);
            (void)app_api->shm_unmap(m->shm);
        }
        send(MEDIA_RELEASE, m->shm, 0, 0, 0);
        st->offset = m->extra;
        ended = false;
        done_told = false;
        parse(index);
        tell_ranges(index);
        send_to(MEDIA_APPENDED, 0, m->value, 0, 0, index);
        break;
    }
    case MEDIA_END:
        ended = true;
        for (unsigned i = 0; i < MEDIA_STREAMS; ++i)
            parse(i);
        break;
    case MEDIA_SEEK:
        seek_wanted = true;
        seek_to = m->value;
        seek_generation = m->generation;
        break;
    case MEDIA_REMOVE:
        for (unsigned t = 0; t < TRACKS; ++t)
            remove_samples(t, index, (int32_t)m->value, m->extra, false);
        compact(index);
        tell_ranges(index);
        send_to(MEDIA_APPENDED, 0, m->size, 0, 0, index);
        break;
    case MEDIA_ABORT:
        st->size = st->parsed;
        break;
    case MEDIA_RESET:
        quit = true;
        break;
    case MEDIA_PLAY:
        playing = m->value != 0;
        sound_pause(&sound, !playing);
        break;
    case MEDIA_VOLUME:
        volume = m->value > SOUND_VOLUME_FULL ? SOUND_VOLUME_FULL : m->value;
        sound_volume(&sound, volume);
        break;
    default:
        break;
    }
}

/* Messages of the browser that come while the sound driver answers */
static void other_message(uint32_t sender, const void *data, uint32_t size)
{
    if (sender == parent && size >= sizeof(media_message_t))
        message((const media_message_t *)data);
}

/* Waits up to timeout milliseconds for messages and handles them; false when the browser ended */
static bool receive(uint32_t timeout)
{
    static media_message_t m;
    for (;;)
    {
        uint32_t sender = 0;
        int32_t got = app_api->msg_receive(&m, sizeof(m), &sender, timeout);
        if (got < 0 || (got == 0 && timeout && !parent_alive()))
            return false;
        if (got == 0)
            return true;
        if (sender == parent && got >= (int32_t)sizeof(m))
            message(&m);
        timeout = 0;
    }
}

/* Pictures */

static bool make_ring(uint32_t width, uint32_t height)
{
    if (ring && ring->width == width && ring->height == height)
        return true;
    uint32_t frame_bytes = (width * height * 4u + 4095u) & ~4095u;
    if (!width || !height || width * height > MEDIA_PIXEL_LIMIT)
        return false;
    uint32_t slots = (MEDIA_RING_LIMIT - MEDIA_HEADER) / frame_bytes;
    if (slots > MEDIA_SLOTS)
        slots = MEDIA_SLOTS;
    if (slots < 2)
        return false;
    uintptr_t address = 0;
    uint32_t size = MEDIA_HEADER + slots * frame_bytes;
    int32_t id = app_api->shm_create(size, parent, &address);
    if (id < 0 || !address)
        return false;
    if (ring)
        (void)app_api->shm_unmap(ring_shm);
    ring = (media_ring_t *)address;
    ring_shm = (uint32_t)id;
    ring_size = size;
    ring->width = width;
    ring->height = height;
    ring->slots = slots;
    ring->frame_bytes = frame_bytes;
    for (uint32_t i = 0; i < MEDIA_SLOTS; ++i)
        ring->slot[i].state = 0;
    send(MEDIA_RING, ring_shm, 0, width, height);
    return true;
}

static uint8_t clamp(int32_t value)
{
    return value < 0 ? 0 : value > 255 ? 255 : (uint8_t)value;
}

/* BT.601 with studio range, in 1/256 */
static void convert(const h264_frame_t *f, uint32_t *out)
{
    for (uint32_t y = 0; y < f->height; ++y)
    {
        const uint8_t *py = f->y + y * f->stride_y;
        const uint8_t *pu = f->u + (y >> 1) * f->stride_c, *pv = f->v + (y >> 1) * f->stride_c;
        uint32_t *row = out + y * f->width;
        for (uint32_t x = 0; x < f->width; ++x)
        {
            int32_t c = 298 * ((int32_t)py[x] - 16) + 128;
            int32_t d = (int32_t)pu[x >> 1] - 128, e = (int32_t)pv[x >> 1] - 128;
            row[x] = 0xFF000000u | (uint32_t)clamp((c + 409 * e) >> 8) << 16 |
                     (uint32_t)clamp((c - 100 * d - 208 * e) >> 8) << 8 | clamp((c + 516 * d) >> 8);
        }
    }
}

/* What the colour conversion costs the processor (README: Grafika na GPU, G7): measured over the
   first CONVERT_MEASURED pictures, once per process, in cycles per 100 pixels, to compare with
   what the GPU takes for a picture of that size */
#define CONVERT_MEASURED 120u
static uint64_t convert_cycles, convert_pixels;
static uint32_t convert_count;

static uint64_t cycles_now(void)
{
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
}

static char *put_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    return out;
}

static char *put_number(char *out, uint64_t value)
{
    char digits[24];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10u);
    while ((value /= 10u) && n < 23);
    while (n)
        *out++ = digits[--n];
    return out;
}

static void convert_measured(const h264_frame_t *f, uint32_t *out)
{
    if (convert_count >= CONVERT_MEASURED)
    {
        convert(f, out);
        return;
    }
    uint64_t began = cycles_now();
    convert(f, out);
    convert_cycles += cycles_now() - began;
    convert_pixels += (uint64_t)f->width * f->height;
    if (++convert_count < CONVERT_MEASURED || !convert_pixels || app_api->version < 18 || !app_api->log)
        return;
    char line[160], *at = put_text(line, "Video: YUV to RGB by the processor: ");
    at = put_number(at, convert_cycles * 100u / convert_pixels);
    at = put_number(put_text(at, " cycles per 100 pixels, "), f->width);
    at = put_number(put_text(at, "x"), f->height);
    at = put_number(put_text(at, " in "), convert_cycles / CONVERT_MEASURED / 1000u);
    put_text(at, " thousand cycles a picture")[0] = '\0';
    (void)app_api->log(LOG_ADD, (uintptr_t)line, 0);
}

static int free_slot(void)
{
    for (uint32_t i = 0; i < ring->slots; ++i)
        if (!ring->slot[i].state)
            return (int)i;
    return -1;
}

/* The time the listener hears now, while the sound runs */
static bool heard_time(int32_t *out)
{
    if (!sound.ring || !anchor_count || !playing || sound.ring->write == sound_played(&sound))
        return false;
    uint32_t heard = sound_played(&sound);
    unsigned a = 0;
    while (a + 1 < anchor_count && (int32_t)(heard - anchors[a + 1].frame) >= 0)
        ++a;
    int32_t past = (int32_t)(heard - anchors[a].frame);
    *out = anchors[a].time + (past > 0 ? frames_ms((uint32_t)past, sound_rate) : 0);
    return true;
}

/* Puts a decoded picture into the ring, waiting for a free slot; false when a seek came or the
   browser ended meanwhile. The tag of a picture is its time. */
static bool show(const h264_frame_t *f, bool last)
{
    int32_t time = (int32_t)f->tag;
    if ((uint32_t)time + frame_duration <= skip_before && !last)
        return true;
    ++decoded;
    /* When the pictures fall behind the sound, as other browsers do, the late ones are dropped
       instead of being converted: the sound goes on and the pictures catch up */
    int32_t heard;
    if (!last && shown_since_seek && heard_time(&heard) && time + (int32_t)frame_duration + LATE_MS < heard)
    {
        ++dropped;
        return true;
    }
    if (!make_ring(f->width, f->height))
    {
        fail(MEDIA_ERR_DECODE);
        return false;
    }
    uint32_t size = f->width << 16 | f->height;
    if (size != info_size)
    {
        info_size = size;
        send(MEDIA_INFO, 0, 0, f->width, f->height);
    }
    int slot;
    while ((slot = free_slot()) < 0)
    {
        while (decode_audio())
            ;
        tell_clock();
        if (!receive(sound.ring && playing ? 10 : 20))
            quit = true;
        if (seek_wanted || failed || quit)
            return false;
    }
    convert_measured(f, (uint32_t *)((uint8_t *)ring + MEDIA_HEADER + (uint32_t)slot * ring->frame_bytes));
    media_slot_t *m = &ring->slot[slot];
    m->generation = generation;
    m->time = time;
    m->last = last;
    m->state = 1;
    shown_since_seek = true;
    return true;
}

static void seek(void)
{
    seek_wanted = false;
    generation = seek_generation;
    skip_before = seek_to;
    done_told = false;
    decoded_any = false;
    if (decoder)
        h264_reset(decoder);
    /* From the last sync sample at or before the time; without one, from where the time's
       samples will come */
    const track_t *tr = &tracks[VIDEO];
    uint32_t found = tr->count;
    for (uint32_t i = 0; i < tr->count; ++i)
        if (tr->samples[i].sync && tr->samples[i].time <= (int32_t)seek_to)
            found = i;
    if (found == tr->count)
        for (found = 0; found < tr->count && tr->samples[found].dts < (int32_t)seek_to; ++found)
            ;
    cursor[VIDEO] = found;
    /* Sound from the frame that holds the time */
    const track_t *at = &tracks[AUDIO];
    uint32_t heard = 0;
    while (heard + 1 < at->count && at->samples[heard + 1].time <= (int32_t)seek_to)
        ++heard;
    cursor[AUDIO] = heard;
    audio_follows = false;
    if (audio_decoder)
        aac_reset(audio_decoder);
    sound_flush(&sound);
    anchor_count = 0;
    pending_frames = pending_done = 0;
    skip_audio = true;
    skip_audio_before = seek_to;
    shown_since_seek = false;
}

/* The stream of the sound driver for the rate and channels of the sound */
static bool sound_ready(uint32_t rate, uint32_t channels)
{
    if (sound.ring && sound_rate == rate && sound_channels == channels)
        return true;
    if (sound_failed)
        return false;
    sound_close(&sound, other_message);
    anchor_count = 0;
    if (sound_open(&sound, rate, channels, rate * SOUND_SECONDS_NUM / SOUND_SECONDS_DEN, "Browser", other_message) < 0)
    {
        sound_failed = true; /* no sound driver: the browser keeps the time */
        return false;
    }
    sound_rate = rate;
    sound_channels = channels;
    sound_volume(&sound, volume);
    sound_pause(&sound, !playing);
    return true;
}

/* Copies what fits of the decoded frames into the ring; true when all of them went */
static bool write_pending(void)
{
    if (pending_done < pending_frames)
    {
        uint32_t frame = sound.ring->write;
        if (!pending_done)
        {
            /* A new anchor where the times stop following each other */
            int32_t expected = 0;
            if (anchor_count)
                expected = anchors[anchor_count - 1].time +
                           frames_ms(frame - anchors[anchor_count - 1].frame, sound_rate);
            int32_t off = pending_time - expected;
            if (!anchor_count || off > ANCHOR_SLACK || off < -ANCHOR_SLACK)
            {
                if (anchor_count == ANCHOR_LIMIT)
                {
                    for (unsigned i = 1; i < ANCHOR_LIMIT; ++i)
                        anchors[i - 1] = anchors[i];
                    --anchor_count;
                }
                anchors[anchor_count].frame = frame;
                anchors[anchor_count].time = pending_time;
                ++anchor_count;
            }
        }
        pending_done += sound_write(&sound, audio_pcm + pending_done * sound_channels, pending_frames - pending_done);
    }
    return pending_done >= pending_frames;
}

/* 8, 16 or 24-bit little-endian PCM to 16 bits */
static uint32_t wav_frames(const uint8_t *data, uint32_t size)
{
    uint32_t frames = size / wav_align;
    if (frames > WAV_BLOCK)
        frames = WAV_BLOCK;
    uint32_t values = frames * wav_channels;
    for (uint32_t i = 0; i < values; ++i)
    {
        const uint8_t *p = data + i * (wav_bits / 8u);
        audio_pcm[i] = wav_bits == 8 ? (int16_t)(((int32_t)p[0] - 128) << 8)
                       : wav_bits == 16 ? (int16_t)(p[0] | p[1] << 8)
                                        : (int16_t)(p[1] | p[2] << 8);
    }
    return frames;
}

/* Decodes the next sound sample when its data is here and the ring has room for it */
static bool decode_audio(void)
{
    track_t *tr = &tracks[AUDIO];
    if (sound.ring && !write_pending())
        return false;
    if (failed || (!audio_decoder && !wav) || cursor[AUDIO] >= tr->count)
        return false;
    if (sound_failed)
    {
        cursor[AUDIO] = tr->count; /* nobody would hear it */
        return false;
    }
    const sample_t *s = &tr->samples[cursor[AUDIO]];
    const stream_t *st = &streams[s->stream];
    if (s->offset > st->size || s->size > st->size - s->offset)
        return false;
    uint32_t frames, rate, channels;
    if (wav)
    {
        rate = wav_rate;
        channels = wav_channels;
    }
    else
    {
        if (s->config != audio_config && s->config < tr->config_count)
        {
            audio_config = s->config;
            audio_follows = false;
            if (aac_config(audio_decoder, tr->configs[s->config], tr->config_sizes[s->config]) != AAC_OK)
                audio_config = -1;
        }
        rate = aac_rate(audio_decoder);
        channels = aac_channels(audio_decoder);
    }
    if (rate < SOUND_RATE_MINIMUM || rate > SOUND_RATE || (channels != 1 && channels != 2))
    {
        ++cursor[AUDIO]; /* sound the driver cannot take stays silent */
        return true;
    }
    /* Opening the stream lets messages of the browser in, which may move the samples: the
       next call decodes */
    if (!sound.ring || sound_rate != rate || sound_channels != channels)
        return sound_ready(rate, channels);
    if (sound_space(&sound) < AAC_FRAME)
        return false;
    if (wav)
        frames = wav_frames(st->data + s->offset, s->size);
    else
    {
        /* A gap in the sound starts the filter bank again */
        if (audio_follows && (s->dts > audio_last_dts + 2 || s->dts < audio_last_dts - 2))
            aac_reset(audio_decoder);
        frames = AAC_FRAME;
        if (audio_config < 0 || aac_decode(audio_decoder, st->data + s->offset, s->size, audio_pcm) != AAC_OK)
        {
            aac_reset(audio_decoder); /* a broken frame is silence */
            for (uint32_t i = 0; i < AAC_FRAME * channels; ++i)
                audio_pcm[i] = 0;
        }
    }
    audio_last_dts = s->dts + (int32_t)s->duration;
    audio_follows = true;
    ++cursor[AUDIO];
    pending_frames = frames;
    pending_done = 0;
    pending_time = s->time;
    /* After a seek the sound starts at the time sought */
    if (skip_audio)
    {
        int32_t early = (int32_t)skip_audio_before - s->time;
        if (early >= frames_ms(frames, rate))
            pending_done = pending_frames;
        else
        {
            skip_audio = false;
            if (early > 0)
            {
                pending_done = (uint32_t)early * rate / 1000u;
                pending_time = s->time + early;
                /* The anchor goes where the first heard frame lands */
                for (uint32_t i = 0; i < (pending_frames - pending_done) * channels; ++i)
                    audio_pcm[i] = audio_pcm[i + pending_done * channels];
                pending_frames -= pending_done;
                pending_done = 0;
            }
        }
    }
    (void)write_pending();
    return true;
}

/* The time heard, for the browser's clock */
static void tell_clock(void)
{
    if (!clock)
    {
        uintptr_t address = 0;
        int32_t id = app_api->shm_create(4096, parent, &address);
        if (id < 0 || !address)
            return;
        clock = (media_clock_t *)address;
        clock_shm = (uint32_t)id;
        send(MEDIA_CLOCK, clock_shm, 0, 0, 0);
    }
    uint32_t state = MEDIA_CLOCK_NONE;
    int32_t time = 0;
    if (sound.ring && anchor_count)
    {
        uint32_t heard = sound_played(&sound);
        unsigned a = 0;
        while (a + 1 < anchor_count && (int32_t)(heard - anchors[a + 1].frame) >= 0)
            ++a;
        /* Anchors the listener has passed are not needed again */
        if (a)
        {
            for (unsigned i = a; i < anchor_count; ++i)
                anchors[i - a] = anchors[i];
            anchor_count -= a;
        }
        int32_t past = (int32_t)(heard - anchors[0].frame);
        time = anchors[0].time + (past > 0 ? frames_ms((uint32_t)past, sound_rate) : 0);
        bool more = cursor[AUDIO] < tracks[AUDIO].count || !ended || pending_done < pending_frames;
        state = sound.ring->write != heard ? MEDIA_CLOCK_RUNNING : more ? MEDIA_CLOCK_WAITING : MEDIA_CLOCK_NONE;
    }
    else if (sound.ring && cursor[AUDIO] < tracks[AUDIO].count)
        state = MEDIA_CLOCK_WAITING; /* after a seek, until the first sound is in the ring */
    uint32_t flags = (tracks[VIDEO].count ? MEDIA_CLOCK_VIDEO : 0u) |
                     (tracks[AUDIO].count && (audio_decoder || wav) ? MEDIA_CLOCK_AUDIO : 0u);
    ++clock->sequence;
    __asm__ volatile("" ::: "memory");
    clock->generation = generation;
    clock->time = time;
    clock->at = app_api->milliseconds();
    clock->state = state;
    clock->flags = flags;
    clock->decoded = decoded;
    clock->dropped = dropped;
    __asm__ volatile("" ::: "memory");
    ++clock->sequence;
}

static bool all_parsed(void)
{
    for (unsigned i = 0; i < MEDIA_STREAMS; ++i)
        if (streams[i].parsed < streams[i].size)
            return false;
    return true;
}

/* Decodes the next video sample when its data is here and the ring has room; false when there
   is nothing to do now */
static bool decode_next(void)
{
    track_t *tr = &tracks[VIDEO];
    if (failed || !decoder || cursor[VIDEO] >= tr->count || (ring && free_slot() < 0))
        return false;
    const sample_t *s = &tr->samples[cursor[VIDEO]];
    /* After a gap or a seek, decoding starts at a sync sample */
    bool follows = decoded_any && cursor[VIDEO] > 0 && tr->samples[cursor[VIDEO] - 1].dts == last_dts;
    if (!s->sync && !follows)
    {
        ++cursor[VIDEO];
        return true;
    }
    const stream_t *st = &streams[s->stream];
    if (s->offset > st->size || s->size > st->size - s->offset)
        return false;
    if (s->config != current_config && s->config < tr->config_count)
    {
        /* The pictures of the old configuration come out first */
        if (current_config >= 0)
        {
            h264_flush(decoder);
            h264_frame_t f;
            while (!failed && h264_next(decoder, &f))
                if (!show(&f, false))
                    break;
        }
        current_config = s->config;
        if (h264_avcc(decoder, tr->configs[s->config], tr->config_sizes[s->config], &length_size))
        {
            fail(MEDIA_ERR_DECODE);
            return false;
        }
    }
    if (s->duration)
        frame_duration = s->duration;
    int32_t error = h264_sample(decoder, st->data + s->offset, s->size, length_size,
                                (uint32_t)(s->time < 0 ? 0 : s->time));
    last_dts = s->dts;
    decoded_any = true;
    ++cursor[VIDEO];
    if (error == H264_UNSUPPORTED || error == H264_TOO_BIG || error == H264_NO_MEMORY)
        fail(MEDIA_ERR_DECODE);
    h264_frame_t f;
    while (!failed && h264_next(decoder, &f))
        if (!show(&f, false))
            break;
    return true;
}

/* The end of the stream: the pictures the decoder holds, the last one marked */
static void finish(void)
{
    h264_flush(decoder);
    h264_frame_t f, held;
    bool have = false, stopped = false;
    while (h264_next(decoder, &f))
    {
        if (have && !show(&held, false))
        {
            stopped = true;
            break;
        }
        held = f;
        have = true;
    }
    if (!stopped && have)
        stopped = !show(&held, true);
    if (!stopped)
    {
        done_told = true;
        send(MEDIA_DONE, 0, 0, 0, 0);
    }
}

int main(int argc, char **argv)
{
    (void)argc, (void)argv;
    process_stats_t self;
    if (!app_api->process_stats(app_api->get_pid(), &self))
        return 1;
    parent = self.parent;
    for (;;)
    {
        /* The sound first, as far ahead as its ring has room: it is cheap, and a picture that
           takes long to decode does not leave the listener without it */
        bool busy = false;
        for (unsigned i = 0; i < AUDIO_BURST && decode_audio(); ++i)
            busy = true;
        busy = decode_next() || busy;
        tell_clock();
        if (!busy && !failed && decoder && ended && !done_told && cursor[VIDEO] >= tracks[VIDEO].count &&
            all_parsed())
            finish();
        /* Sound alone ends when all of it is in the ring */
        if (!busy && !failed && !decoder && ended && !done_told && tracks[AUDIO].count &&
            cursor[AUDIO] >= tracks[AUDIO].count && pending_done >= pending_frames && all_parsed())
        {
            done_told = true;
            send(MEDIA_DONE, 0, 0, 0, 0);
        }
        if (quit || !receive(busy ? 0 : sound.ring && playing ? 10 : 200) || quit)
            return 0;
        if (seek_wanted)
            seek();
    }
}
