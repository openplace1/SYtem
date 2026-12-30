#include "gui.h"
#include "lib/region.h"
#include "browser/media.h"
#include "lib/mp3.h"
#include "sound/client.h"

/* /GUI/Apps/Player.bin [file]: plays WAV (PCM), MP3 (lib/mp3.c), MP4 with H.264 and AAC (in
   the media process /GUI/Media.bin, as the Browser does) and screen recordings (.svr, svr.c).
   The other media files of the folder make the playlist, which goes on to the next one at the
   end. Space plays and pauses, Left and Right go 5 s, Up and Down change the volume, F or F11
   (or a double click on the picture) toggle fullscreen, Esc leaves it, Page Up and Page Down
   go through the list. R goes through Repeat off, all (after the last file the first) and one
   (the file again), S turns Shuffle on and off (the next file is any other of the list). The
   volume, the list's visibility, Repeat and Shuffle stay in /GUI/PLAYER.CFG. */

#define WIDTH 720
#define HEIGHT 460
#define CONTROLS 64
#define LIST_WIDTH 230
#define ROW 24
#define LIST_LIMIT 256u
#define CONFIG_PATH "/GUI/PLAYER.CFG"
#define MP3_BUFFER (128u * 1024u)
#define FILE_LIMIT (64u << 20) /* MP4 files go to the media process whole */
#define SVR_FILE_LIMIT (15u << 20)
#define CHUNK (12u << 20)
#define HIDE_MS 2500u
#define TICK_MS 20u

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "Player",
    .keys = "dbwl",
    .colors = {0x2D3748u, 0x3B82F6u, 0xFFFFFFu, 0x93C5FDu},
    .pixels = {
        "                                ",
        "                                ",
        "           dddddddddd           ",
        "         dddddddddddddd         ",
        "       ddddbbbbbbbbbbdddd       ",
        "      dddbbbbbbbbbbbbbbddd      ",
        "     ddbbbbbbbbbbbbbbbbbbdd     ",
        "    ddbbbbbbbbbbbbbbbbbbbbdd    ",
        "    dbbbbbbbbbbbbbbbbbbbbbbd    ",
        "   ddbbbbbbbwwbbbbbbbbbbbbbdd   ",
        "   dbbbbbbbbwwwwbbbbbbbbbbbbd   ",
        "  ddbbbbbbbbwwwwwwbbbbbbbbbbdd  ",
        "  dbbbbbbbbbwwwwwwwwbbbbbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwbbbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwwwbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwwwwbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwwwwbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwwwbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwwwbbbbbbbd  ",
        "  dbbbbbbbbbwwwwwwwwbbbbbbbbbd  ",
        "  ddbbbbbbbbwwwwwwbbbbbbbbbbdd  ",
        "   dbbbbbbbbwwwwbbbbbbbbbbbbd   ",
        "   ddbbbbbbbwwbbbbbbbbbbbbbdd   ",
        "    dbbbbbbbbbbbbbbbbbbbbbbd    ",
        "    ddbbbbbbbbbbbbbbbbbbbbdd    ",
        "     ddbbbbbbbbbbbbbbbbbbdd     ",
        "      dddbbbbbbbbbbbbbbddd      ",
        "       ddddbbbbbbbbbbdddd       ",
        "         dddddddddddddd         ",
        "           dddddddddd           ",
        "                                ",
        "                                ",
    },
};

enum
{
    NONE,
    WAV,
    MP3,
    MP4,
    SVR
};

/* ------------------------------------------------------------------ state */

static char path[PATH_CAPACITY];
static char folder[PATH_CAPACITY];
static char names[LIST_LIMIT][NAME_CAPACITY];
static unsigned list_count;
static int current = -1;
static int list_first; /* the first row shown */
static bool list_shown = true;
static bool full;
static uint32_t volume = 80;
enum
{
    REPEAT_OFF,
    REPEAT_ALL,
    REPEAT_ONE
};
static uint32_t repeat = REPEAT_OFF;
static bool shuffle;
static uint32_t shuffle_seed;
static bool controls_visible = true;
static uint32_t moved_at;

static int kind;
static bool playing, ended, source_done;
static uint32_t length_ms;
static char problem[96];
static char details[96];

/* Sound of WAV and MP3 files */
static sound_t sound;
static bool sound_ready;
static uint32_t sound_rate, sound_channels;
static uint32_t base_ms, played_at_base, paused_ms;

static uint32_t wav_at, wav_size, wav_read, wav_bits, wav_align;

static uint8_t *mp3_data;
static uint32_t mp3_shm;
static uint32_t mp3_have, mp3_pos, mp3_file_at, mp3_file_size, mp3_start;
static mp3_t decoder;
static int16_t pcm[MP3_FRAME_SAMPLES * 2];
static uint32_t pcm_count, pcm_at; /* frames of pcm not yet written */

/* Screen recordings */
static uint8_t *svr_data;
static uint32_t svr_shm, svr_size;
static svr_info_t svr;
static uint32_t *svr_frame;
static uint32_t svr_frame_shm;
static uint32_t svr_next_at; /* the offset of the next frame */
static uint32_t svr_next;   /* its number */
static uint32_t clock_ms, clock_at;

/* MP4 through the media process */
static uint32_t media_pid;
static uint32_t media_generation;
static media_ring_t *ring;
static uint32_t ring_shm;
static media_clock_t *media_clock;
static uint32_t media_clock_shm;
static uint32_t ring_width, ring_height;
static int shown_slot = -1;
static bool media_done, seeking, first_shown;
static uint32_t sent_shm[4];
static uint32_t media_file_at, media_file_size, media_append;

/* The picture that shows and its copy at the size of the screen area */
static const uint32_t *picture;
static int picture_w, picture_h, picture_stride;
static uint32_t *scaled;
static uint32_t scaled_shm;
static int scaled_w, scaled_h, scaled_capacity;
static bool picture_changed;

static rect_t screen_area, controls_area, list_area, bar_area, play_area, previous_area, next_area, volume_area,
    list_button, full_button;
static bool dragging_bar, dragging_volume;
static uint32_t drag_ms;
static uint32_t told_at;

static void *allocate(uint32_t size, uint32_t *shm)
{
    uintptr_t address = 0;
    int32_t id = size ? app_api->shm_create(size, 0, &address) : -1;
    if (id < 0 || !address)
        return 0;
    *shm = (uint32_t)id;
    return (void *)address;
}

static void release_memory(void **memory, uint32_t *shm)
{
    if (*memory)
        (void)app_api->shm_unmap(*shm);
    *memory = 0;
    *shm = 0;
}

static const char *extension(const char *name)
{
    const char *dot = 0;
    for (; *name; ++name)
        if (*name == '.')
            dot = name + 1;
    return dot ? dot : "";
}

static int kind_of(const char *name)
{
    const char *type = extension(name);
    if (text_same_nocase(type, "WAV"))
        return WAV;
    if (text_same_nocase(type, "MP3"))
        return MP3;
    if (text_same_nocase(type, "MP4") || text_same_nocase(type, "M4A") || text_same_nocase(type, "M4V"))
        return MP4;
    if (text_same_nocase(type, "SVR"))
        return SVR;
    return NONE;
}

/* ------------------------------------------------------------------ settings */

static void config_line(char *line)
{
    uint32_t value = 0;
    char *equal = line;
    while (*equal && *equal != '=')
        ++equal;
    if (line[0] == '#' || !*equal || !text_parse_number(equal + 1, &value))
        return;
    *equal = '\0';
    if (text_same(line, "VOLUME") && value <= 100)
        volume = value;
    else if (text_same(line, "LIST"))
        list_shown = value != 0;
    else if (text_same(line, "REPEAT") && value <= REPEAT_ONE)
        repeat = value;
    else if (text_same(line, "SHUFFLE"))
        shuffle = value != 0;
}

static void save_settings(void)
{
    char data[128];
    char *end = text_append(data, "# Player\n");
    end = text_append(text_append_number(text_append(end, "VOLUME="), volume), "\n");
    end = text_append(text_append(end, "LIST="), list_shown ? "1\n" : "0\n");
    end = text_append(text_append_number(text_append(end, "REPEAT="), repeat), "\n");
    end = text_append(text_append(end, "SHUFFLE="), shuffle ? "1\n" : "0\n");
    (void)app_api->write_file(CONFIG_PATH, (const uint8_t *)data, text_length(data));
}

/* ------------------------------------------------------------------ time */

static uint32_t now_ms(void)
{
    return app_api->milliseconds();
}

static uint32_t sound_position(void)
{
    if (!sound_ready || !sound_rate)
        return base_ms;
    uint32_t frames = sound_played(&sound) - played_at_base;
    return base_ms + (uint32_t)((uint64_t)frames * 1000u / sound_rate);
}

static bool read_media_clock(media_clock_t *out)
{
    if (!media_clock)
        return false;
    for (unsigned tries = 0; tries < 4; ++tries)
    {
        uint32_t before = media_clock->sequence;
        __asm__ volatile("" ::: "memory");
        out->generation = media_clock->generation;
        out->time = media_clock->time;
        out->at = media_clock->at;
        out->state = media_clock->state;
        out->flags = media_clock->flags;
        __asm__ volatile("" ::: "memory");
        if (!(before & 1u) && media_clock->sequence == before)
            return true;
    }
    return false;
}

static uint32_t own_clock(void)
{
    if (!playing || ended || seeking || (kind == MP4 && !first_shown))
        return clock_ms;
    return clock_ms + (now_ms() - clock_at);
}

static void set_clock(uint32_t ms)
{
    clock_ms = ms;
    clock_at = now_ms();
}

static uint32_t position(void)
{
    uint32_t at;
    if (kind == WAV || kind == MP3)
        at = playing ? sound_position() : paused_ms;
    else if (kind == MP4)
    {
        media_clock_t c;
        at = own_clock();
        if (playing && first_shown && !seeking && read_media_clock(&c) && c.generation == media_generation &&
            c.state == MEDIA_CLOCK_RUNNING)
        {
            int32_t since = (int32_t)(now_ms() - c.at);
            int32_t time = c.time + (since > 0 ? (since < 100 ? since : 100) : 0);
            at = time < 0 ? 0u : (uint32_t)time;
            clock_ms = at;
            clock_at = now_ms();
        }
    }
    else
        at = own_clock();
    return length_ms && at > length_ms ? length_ms : at;
}

/* ------------------------------------------------------------------ closing a file */

static void stop_media(void)
{
    if (media_pid)
        (void)app_api->kill((int32_t)media_pid);
    media_pid = 0;
    if (ring)
    {
        gfx_gpu_forget(ring);
        (void)app_api->shm_unmap(ring_shm);
    }
    ring = 0;
    if (media_clock)
        (void)app_api->shm_unmap(media_clock_shm);
    media_clock = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (sent_shm[i])
        {
            (void)app_api->shm_unmap(sent_shm[i]);
            sent_shm[i] = 0;
        }
    shown_slot = -1;
}

static void close_file(void)
{
    stop_media();
    if (sound_ready)
        sound_close(&sound, 0);
    sound_ready = false;
    release_memory((void **)&mp3_data, &mp3_shm);
    release_memory((void **)&svr_data, &svr_shm);
    release_memory((void **)&svr_frame, &svr_frame_shm);
    kind = NONE;
    playing = ended = source_done = false;
    length_ms = 0;
    picture = 0;
    picture_changed = true;
    problem[0] = details[0] = '\0';
    base_ms = paused_ms = played_at_base = 0;
    pcm_count = pcm_at = 0;
    clock_ms = 0;
}

static void fail(const char *text)
{
    text_copy(problem, text, sizeof(problem));
    playing = false;
    gui_refresh();
}

/* ------------------------------------------------------------------ sound files */

static bool open_sound(uint32_t rate, uint32_t channels)
{
    int32_t opened = sound_open(&sound, rate, channels, rate / 2u, "Player", 0);
    if (opened < 0)
    {
        fail(sound_error(opened));
        return false;
    }
    sound_ready = true;
    sound_rate = rate;
    sound_channels = channels;
    sound_volume(&sound, volume);
    played_at_base = sound_played(&sound);
    return true;
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static bool load_wav(uint32_t size)
{
    uint8_t head[12];
    uint32_t count = 0;
    if (app_api->read_at(path, 0, head, 12, &count) != FAT32_OK || count < 12 || head[0] != 'R' || head[1] != 'I' ||
        head[8] != 'W' || head[9] != 'A')
    {
        fail(tr("This is not a WAV file."));
        return false;
    }
    uint32_t at = 12, rate = 0, channels = 0, format = 0;
    wav_at = wav_size = 0;
    while (at + 8 <= size)
    {
        uint8_t chunk[24];
        if (app_api->read_at(path, at, chunk, sizeof(chunk), &count) != FAT32_OK || count < 8)
            break;
        uint32_t length = read_u32(chunk + 4);
        if (chunk[0] == 'f' && chunk[1] == 'm' && chunk[2] == 't' && count >= 24)
        {
            format = (uint32_t)chunk[8] | (uint32_t)chunk[9] << 8;
            channels = (uint32_t)chunk[10] | (uint32_t)chunk[11] << 8;
            rate = read_u32(chunk + 12);
            wav_bits = (uint32_t)chunk[22] | (uint32_t)chunk[23] << 8;
        }
        else if (chunk[0] == 'd' && chunk[1] == 'a' && chunk[2] == 't' && chunk[3] == 'a')
        {
            wav_at = at + 8;
            wav_size = length < size - wav_at ? length : size - wav_at;
            break;
        }
        at += 8 + length + (length & 1u);
    }
    if (format != 1 || (channels != 1 && channels != 2) || (wav_bits != 8 && wav_bits != 16) || rate < 4000 ||
        rate > 96000 || !wav_at)
    {
        fail(tr("Only PCM WAV files of 8 or 16 bits play."));
        return false;
    }
    wav_align = channels * wav_bits / 8u;
    wav_read = 0;
    length_ms = (uint32_t)((uint64_t)(wav_size / wav_align) * 1000u / rate);
    char *end = text_append(details, "WAV - ");
    end = text_append(text_append_number(end, rate), " Hz - ");
    end = text_append(text_append_number(end, wav_bits), channels == 2 ? " bit - stereo" : " bit - mono");
    return open_sound(rate, channels);
}

static void feed_wav(void)
{
    static int16_t block[2048 * 2];
    static uint8_t bytes[2048 * 4];
    unsigned rounds = 0;
    while (!source_done && rounds++ < 8)
    {
        uint32_t space = sound_space(&sound);
        if (space < 256)
            return;
        uint32_t frames = space < 2048 ? space : 2048;
        uint32_t left = (wav_size - wav_read) / wav_align;
        if (frames > left)
            frames = left;
        if (!frames)
        {
            source_done = true;
            return;
        }
        uint32_t count = 0;
        if (app_api->read_at(path, wav_at + wav_read, bytes, frames * wav_align, &count) != FAT32_OK || !count)
        {
            source_done = true;
            return;
        }
        frames = count / wav_align;
        uint32_t samples = frames * sound_channels;
        for (uint32_t i = 0; i < samples; ++i)
            block[i] = wav_bits == 8 ? (int16_t)(((int)bytes[i] - 128) << 8)
                                     : (int16_t)((uint16_t)bytes[2 * i] | (uint16_t)bytes[2 * i + 1] << 8);
        (void)sound_write(&sound, block, frames);
        wav_read += frames * wav_align;
    }
}

/* Fills the window of the MP3 file from mp3_file_at on */
static void mp3_refill(void)
{
    if (mp3_pos)
    {
        memmove(mp3_data, mp3_data + mp3_pos, mp3_have - mp3_pos);
        mp3_have -= mp3_pos;
        mp3_pos = 0;
    }
    if (mp3_file_at >= mp3_file_size || mp3_have >= MP3_BUFFER)
        return;
    uint32_t count = 0;
    if (app_api->read_at(path, mp3_file_at, mp3_data + mp3_have, MP3_BUFFER - mp3_have, &count) == FAT32_OK)
    {
        mp3_have += count;
        mp3_file_at += count;
    }
}

/* The next frame of PCM; false at the end */
static bool mp3_frame(mp3_frame_t *frame)
{
    for (unsigned tries = 0; tries < 64; ++tries)
    {
        if (mp3_have - mp3_pos < 4096 && mp3_file_at < mp3_file_size)
            mp3_refill();
        *frame = mp3_decode(&decoder, mp3_data + mp3_pos, mp3_have - mp3_pos, pcm);
        if (!frame->used)
        {
            if (mp3_file_at >= mp3_file_size)
                return false;
            mp3_refill();
            if (mp3_have - mp3_pos >= MP3_BUFFER - 16)
                mp3_pos += 1; /* no frame in a full window: step over it */
            continue;
        }
        mp3_pos += frame->used;
        if (frame->samples)
            return true;
    }
    return false;
}

static bool load_mp3(uint32_t size)
{
    mp3_data = allocate(MP3_BUFFER, &mp3_shm);
    if (!mp3_data)
    {
        fail(tr("There is not enough memory."));
        return false;
    }
    mp3_file_size = size;
    mp3_file_at = mp3_have = mp3_pos = 0;
    mp3_refill();
    mp3_start = mp3_id3_size(mp3_data, mp3_have);
    if (mp3_start >= mp3_have)
    {
        /* a tag larger than the window: read on after it */
        mp3_file_at = mp3_start;
        mp3_have = mp3_pos = 0;
        mp3_refill();
    }
    else
        mp3_pos = mp3_start;
    uint32_t first = mp3_find(mp3_data, mp3_have, mp3_pos);
    if (first >= mp3_have)
    {
        fail(tr("No MPEG audio frame was found."));
        return false;
    }
    mp3_start = mp3_file_at - mp3_have + first;
    length_ms = mp3_length_ms(mp3_data + first, size - mp3_start);
    mp3_pos = first;
    mp3_init(&decoder);
    mp3_frame_t frame;
    if (!mp3_frame(&frame))
    {
        fail(tr("The MP3 file is damaged."));
        return false;
    }
    pcm_count = frame.samples;
    pcm_at = 0;
    char *end = text_append(details, "MP3 - ");
    end = text_append(text_append_number(end, frame.rate), " Hz - ");
    end = text_append(text_append_number(end, frame.kbps), frame.channels == 2 ? " kbit/s - stereo" : " kbit/s - mono");
    return open_sound(frame.rate, frame.channels);
}

static void feed_mp3(void)
{
    unsigned frames_done = 0;
    while (!source_done && frames_done < 6)
    {
        if (!pcm_count)
        {
            mp3_frame_t frame;
            if (!mp3_frame(&frame))
            {
                source_done = true;
                return;
            }
            ++frames_done;
            if (frame.channels != sound_channels || frame.rate != sound_rate)
                continue; /* a frame of another kind of stream: left out */
            pcm_count = frame.samples;
            pcm_at = 0;
        }
        uint32_t written = sound_write(&sound, pcm + pcm_at * sound_channels, pcm_count);
        pcm_at += written;
        pcm_count -= written;
        if (pcm_count)
            return; /* the ring is full */
    }
}

/* ------------------------------------------------------------------ screen recordings */

static bool svr_step(void)
{
    if (svr_next >= svr.frames || svr_next_at + 8 > svr_size)
        return false;
    uint32_t size = svr_get32(svr_data + svr_next_at);
    if (size > svr_size - svr_next_at - 8)
        return false;
    if (!svr_decode(svr_data + svr_next_at + 8, size, svr_frame, svr.width * svr.height))
        return false;
    svr_next_at += 8 + size;
    ++svr_next;
    picture_changed = true;
    return true;
}

static uint32_t svr_time_of_next(void)
{
    return svr_next < svr.frames && svr_next_at + 8 <= svr_size ? svr_get32(svr_data + svr_next_at + 4) : 0xFFFFFFFFu;
}

static void svr_rewind(void)
{
    svr_next = 0;
    svr_next_at = SVR_HEADER;
    for (uint32_t i = 0; i < svr.width * svr.height; ++i)
        svr_frame[i] = 0;
}

static void svr_show(uint32_t ms)
{
    while (svr_time_of_next() <= ms)
        if (!svr_step())
        {
            source_done = true;
            break;
        }
    if (svr_next >= svr.frames)
        source_done = true;
}

static bool load_svr(uint32_t size)
{
    if (size > SVR_FILE_LIMIT)
    {
        fail(tr("The recording is too large."));
        return false;
    }
    svr_data = allocate(size, &svr_shm);
    if (!svr_data)
    {
        fail(tr("There is not enough memory."));
        return false;
    }
    for (uint32_t at = 0; at < size;)
    {
        uint32_t count = 0;
        if (app_api->read_at(path, at, svr_data + at, size - at, &count) != FAT32_OK || !count)
        {
            fail(tr("The recording cannot be read."));
            return false;
        }
        at += count;
    }
    svr_size = size;
    if (!svr_header(svr_data, size, &svr))
    {
        fail(tr("This is not a screen recording."));
        return false;
    }
    svr_frame = allocate(svr.width * svr.height * 4u, &svr_frame_shm);
    if (!svr_frame)
    {
        fail(tr("There is not enough memory."));
        return false;
    }
    length_ms = svr.length_ms;
    svr_rewind();
    (void)svr_step();
    picture = svr_frame;
    picture_w = picture_stride = (int)svr.width;
    picture_h = (int)svr.height;
    char *end = text_append(details, tr("Screen recording - "));
    end = text_append(text_append_number(end, svr.width), "x");
    end = text_append(text_append_number(end, svr.height), " - ");
    text_append(text_append_number(end, svr.frames), tr(" frames"));
    return true;
}

/* ------------------------------------------------------------------ MP4 */

static void media_send(uint32_t kind_of_message, uint32_t shm, uint32_t size, uint32_t value)
{
    if (!media_pid)
        return;
    media_message_t m = {kind_of_message, shm, size, value, media_generation, 0, 0, 0, 0};
    (void)app_api->msg_send(media_pid, &m, sizeof(m));
}

/* Sends the next part of the file while there is a free place for it */
static void media_feed(void)
{
    while (media_pid && media_file_at < media_file_size)
    {
        unsigned i = 0;
        while (i < 4 && sent_shm[i])
            ++i;
        if (i == 4)
            return;
        uint32_t part = media_file_size - media_file_at < CHUNK ? media_file_size - media_file_at : CHUNK;
        uintptr_t address = 0;
        int32_t id = app_api->shm_create(part, media_pid, &address);
        if (id < 0 || !address)
            return;
        uint32_t done = 0;
        while (done < part)
        {
            uint32_t count = 0;
            if (app_api->read_at(path, media_file_at + done, (uint8_t *)address + done, part - done, &count) !=
                    FAT32_OK ||
                !count)
                break;
            done += count;
        }
        sent_shm[i] = (uint32_t)id;
        media_send(MEDIA_DATA, (uint32_t)id, done, ++media_append);
        media_file_at += part;
        if (media_file_at >= media_file_size)
            media_send(MEDIA_END, 0, 0, 0);
    }
}

static bool load_mp4(uint32_t size)
{
    if (size > FILE_LIMIT)
    {
        fail(tr("The video is larger than 64 MB."));
        return false;
    }
    int32_t pid = app_api->spawn(MEDIA_PROGRAM, MEDIA_PROGRAM, SPAWN_NOTIFY);
    if (pid <= 0)
    {
        fail(gui_error_text(pid));
        return false;
    }
    media_pid = (uint32_t)pid;
    media_generation = 0;
    media_done = seeking = first_shown = false;
    media_file_at = 0;
    media_file_size = size;
    media_append = 0;
    ring_width = ring_height = 0;
    text_copy(details, tr("MP4 video"), sizeof(details));
    media_feed();
    media_send(MEDIA_VOLUME, 0, 0, volume);
    return true;
}

static void take_ring(uint32_t shm)
{
    uintptr_t address = 0;
    uint32_t size = 0;
    if (app_api->shm_map(shm, &address, &size) < 0 || !address)
        return;
    const media_ring_t *r = (const media_ring_t *)address;
    uint32_t w = r->width, h = r->height, slots = r->slots, bytes = r->frame_bytes;
    if (size < MEDIA_HEADER || !w || !h || w > 4096 || h > 4096 || w * h > MEDIA_PIXEL_LIMIT || !slots ||
        slots > MEDIA_SLOTS || bytes < w * h * 4u || bytes > MEDIA_RING_LIMIT ||
        slots * (uint64_t)bytes > size - MEDIA_HEADER)
    {
        (void)app_api->shm_unmap(shm);
        return;
    }
    if (ring)
    {
        gfx_gpu_forget(ring);
        (void)app_api->shm_unmap(ring_shm);
    }
    ring = (media_ring_t *)address;
    ring_shm = shm;
    gfx_gpu_surface(ring, size, shm); /* the GPU may stretch its pictures (G7) */
    ring_width = w;
    ring_height = h;
    shown_slot = -1;
    picture = 0;
}

/* Shows the picture of the time and gives the older ones back */
static void media_choose(uint32_t t)
{
    if (!ring)
        return;
    int best = -1;
    int32_t best_time = 0;
    bool freed = false, earliest = seeking || !first_shown;
    for (uint32_t i = 0; i < MEDIA_SLOTS && i < ring->slots; ++i)
    {
        media_slot_t *s = &ring->slot[i];
        if (!s->state)
            continue;
        if (s->generation != media_generation)
        {
            if ((int)i != shown_slot || seeking)
            {
                s->state = 0;
                freed = true;
                if ((int)i == shown_slot)
                    shown_slot = -1;
            }
            continue;
        }
        int32_t time = s->time;
        if (earliest ? best < 0 || time < best_time : time <= (int32_t)t && (best < 0 || time > best_time))
        {
            best = (int)i;
            best_time = time;
        }
    }
    if (best >= 0 && best != shown_slot)
    {
        shown_slot = best;
        picture = (const uint32_t *)((const uint8_t *)ring + MEDIA_HEADER + (uint32_t)best * ring->frame_bytes);
        picture_w = picture_stride = (int)ring_width;
        picture_h = (int)ring_height;
        picture_changed = true;
        if (seeking || !first_shown)
        {
            seeking = false;
            first_shown = true;
            set_clock((uint32_t)(best_time < 0 ? 0 : best_time));
        }
    }
    if (shown_slot >= 0)
    {
        int32_t shown_time = ring->slot[shown_slot].time;
        for (uint32_t i = 0; i < MEDIA_SLOTS && i < ring->slots; ++i)
            if ((int)i != shown_slot && ring->slot[i].state && ring->slot[i].generation == media_generation &&
                ring->slot[i].time < shown_time)
            {
                ring->slot[i].state = 0;
                freed = true;
            }
    }
    if (freed)
        media_send(MEDIA_FREED, 0, 0, 0);
}

static bool media_has_newer(void)
{
    if (!ring || shown_slot < 0)
        return false;
    for (uint32_t i = 0; i < MEDIA_SLOTS && i < ring->slots; ++i)
        if (ring->slot[i].state && ring->slot[i].generation == media_generation &&
            ring->slot[i].time > ring->slot[shown_slot].time)
            return true;
    return false;
}

static void media_message(const void *data, uint32_t size)
{
    if (size < sizeof(media_message_t) || *(const uint32_t *)data == MEDIA_RANGES)
        return;
    const media_message_t *m = data;
    switch (m->kind)
    {
    case MEDIA_RELEASE:
        for (unsigned i = 0; i < 4; ++i)
            if (sent_shm[i] && sent_shm[i] == m->shm)
            {
                (void)app_api->shm_unmap(m->shm);
                sent_shm[i] = 0;
            }
        media_feed();
        break;
    case MEDIA_INFO:
        if (m->value)
            length_ms = m->value & 0x7FFFFFFFu;
        if (m->width && m->height)
        {
            char *end = text_append(details, "MP4 - ");
            end = text_append(text_append_number(end, m->width), "x");
            text_append(text_append_number(end, m->height), " - H.264");
        }
        if (playing)
            media_send(MEDIA_PLAY, 0, 0, 1);
        gui_refresh();
        break;
    case MEDIA_RING:
        take_ring(m->shm);
        break;
    case MEDIA_CLOCK:
    {
        uintptr_t address = 0;
        uint32_t got = 0;
        if (media_clock || app_api->shm_map(m->shm, &address, &got) < 0 || !address)
            break;
        if (got < sizeof(media_clock_t))
        {
            (void)app_api->shm_unmap(m->shm);
            break;
        }
        media_clock = (media_clock_t *)address;
        media_clock_shm = m->shm;
        break;
    }
    case MEDIA_ERROR:
        fail(m->value == MEDIA_ERR_SRC_NOT_SUPPORTED ? "This video's format is not supported." : "The video is damaged.");
        stop_media();
        break;
    case MEDIA_DONE:
        if (m->generation == media_generation)
            media_done = true;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ playing */

static void seek_to(uint32_t ms);

static void play(bool on)
{
    if (kind == NONE || problem[0])
        return;
    if (on && ended)
    {
        /* from the start again */
        ended = false;
        seek_to(0);
    }
    if (on == playing)
        return;
    if (kind == WAV || kind == MP3)
    {
        if (!on)
            paused_ms = sound_position();
        else
        {
            base_ms = paused_ms;
            played_at_base = sound_played(&sound);
        }
        sound_pause(&sound, !on);
    }
    else
        set_clock(position());
    playing = on;
    if (kind == MP4)
        media_send(MEDIA_PLAY, 0, 0, on ? 1u : 0u);
    gui_refresh();
}

static void seek_to(uint32_t ms)
{
    if (length_ms && ms > length_ms)
        ms = length_ms;
    ended = false;
    source_done = false;
    if (kind == WAV)
    {
        uint32_t frames = (uint32_t)((uint64_t)ms * sound_rate / 1000u);
        wav_read = frames * wav_align;
        if (wav_read > wav_size)
            wav_read = wav_size - wav_size % wav_align;
    }
    else if (kind == MP3)
    {
        uint32_t span = mp3_file_size - mp3_start;
        mp3_file_at = mp3_start + (length_ms ? (uint32_t)((uint64_t)ms * span / length_ms) : 0u);
        if (mp3_file_at > mp3_file_size)
            mp3_file_at = mp3_file_size;
        mp3_have = mp3_pos = 0;
        mp3_refill();
        mp3_pos = mp3_find(mp3_data, mp3_have, 0);
        if (mp3_pos > mp3_have)
            mp3_pos = mp3_have;
        mp3_init(&decoder);
        pcm_count = pcm_at = 0;
    }
    else if (kind == SVR)
    {
        if (ms < own_clock() || !svr_next)
            svr_rewind();
        set_clock(ms);
        svr_show(ms);
        source_done = false;
    }
    else if (kind == MP4)
    {
        ++media_generation;
        seeking = true;
        media_done = false;
        set_clock(ms);
        media_send(MEDIA_SEEK, 0, 0, ms);
        media_send(MEDIA_FREED, 0, 0, 0);
    }
    if (kind == WAV || kind == MP3)
    {
        sound_flush(&sound);
        base_ms = paused_ms = ms;
        played_at_base = sound_played(&sound);
    }
    set_clock(ms);
    gui_refresh();
}

static void open_path(const char *file);

static void go_to(int index)
{
    if (index < 0 || index >= (int)list_count)
        return;
    char next[PATH_CAPACITY];
    if (path_child(next, folder, names[index]))
        open_path(next);
}

/* The other media files of the folder, by name */
static void list_visit(const file_entry_t *entry)
{
    if (entry->directory || list_count >= LIST_LIMIT || kind_of(entry->name) == NONE)
        return;
    unsigned at = list_count++;
    while (at && text_compare_nocase(names[at - 1], entry->name) > 0)
    {
        text_copy(names[at], names[at - 1], NAME_CAPACITY);
        --at;
    }
    text_copy(names[at], entry->name, NAME_CAPACITY);
}

static void read_list(void)
{
    char parent[PATH_CAPACITY];
    text_copy(parent, path, sizeof(parent));
    path_parent(parent);
    if (!text_same_nocase(parent, folder) || !list_count)
    {
        text_copy(folder, parent, sizeof(folder));
        list_count = 0;
        (void)file_list(folder, list_visit);
    }
    current = -1;
    for (unsigned i = 0; i < list_count; ++i)
        if (text_same_nocase(names[i], path_name(path)))
            current = (int)i;
}

static void open_path(const char *file)
{
    close_file();
    text_copy(path, file, sizeof(path));
    fat32_entry_t entry;
    gui_set_title(path_name(path));
    bool found = app_api->stat(path, &entry) == FAT32_OK;
    if (found && entry.directory)
    {
        /* a folder: its media files are the playlist, the first one plays */
        text_copy(folder, file, sizeof(folder));
        list_count = 0;
        (void)file_list(folder, list_visit);
        current = -1;
        if (list_count)
        {
            char first[PATH_CAPACITY];
            if (path_child(first, folder, names[0]))
            {
                open_path(first);
                return;
            }
        }
        gui_refresh();
        return;
    }
    if (!found)
    {
        read_list();
        fail(tr("The file cannot be found."));
        return;
    }
    gui_recent_note(path);
    read_list();
    kind = kind_of(path);
    bool ok = false;
    switch (kind)
    {
    case WAV:
        ok = load_wav(entry.size);
        break;
    case MP3:
        ok = load_mp3(entry.size);
        break;
    case MP4:
        ok = load_mp4(entry.size);
        break;
    case SVR:
        ok = load_svr(entry.size);
        break;
    default:
        fail(tr("The Player plays WAV, MP3, MP4 and SVR files."));
        break;
    }
    if (!ok)
    {
        playing = false;
        return;
    }
    set_clock(0);
    playing = true;
    if (kind == MP4)
        media_send(MEDIA_PLAY, 0, 0, 1);
    picture_changed = true;
    gui_refresh();
}

/* The file after (step 1) or before (-1) the current one: with Shuffle any other one going
   forward, with Repeat all the list goes round; -1 when there is none */
static int following(int step)
{
    if (!list_count)
        return -1;
    if (shuffle && step > 0 && list_count > 1)
    {
        if (!shuffle_seed)
            shuffle_seed = app_api->milliseconds() | 1u;
        shuffle_seed ^= shuffle_seed << 13;
        shuffle_seed ^= shuffle_seed >> 17;
        shuffle_seed ^= shuffle_seed << 5;
        int other = (int)(shuffle_seed % (list_count - 1));
        return current >= 0 && other >= current ? other + 1 : other;
    }
    int index = current + step;
    if (repeat != REPEAT_OFF && index >= (int)list_count)
        index = 0;
    else if (repeat != REPEAT_OFF && index < 0)
        index = (int)list_count - 1;
    return index >= 0 && index < (int)list_count ? index : -1;
}

static void next_file(int step)
{
    int index = following(step);
    if (index >= 0)
        go_to(index);
}

/* ------------------------------------------------------------------ drawing */

static void arrange(void)
{
    int w = gui_width(), h = gui_height();
    bool controls = !full || controls_visible;
    int list_w = list_shown && !full && w >= 2 * LIST_WIDTH ? LIST_WIDTH : 0;
    controls_area = controls ? (rect_t){0, h - CONTROLS, w, CONTROLS} : (rect_t){0, h, w, 0};
    screen_area = (rect_t){0, 0, w - list_w, full ? h : h - CONTROLS};
    list_area = list_w ? (rect_t){w - list_w, 0, list_w, h - CONTROLS} : (rect_t){0, 0, 0, 0};
    int y = controls_area.y;
    bar_area = (rect_t){16, y + 8, w - 32, 14};
    int row = y + 28;
    previous_area = (rect_t){12, row, 30, 30};
    play_area = (rect_t){46, row - 2, 34, 34};
    next_area = (rect_t){84, row, 30, 30};
    full_button = (rect_t){w - 42, row, 30, 30};
    list_button = (rect_t){w - 76, row, 30, 30};
    volume_area = (rect_t){w - 186, row + 9, 96, 12};
}

static void triangle(int x, int y, int size, bool right, uint32_t color)
{
    for (int i = 0; i < size; ++i)
    {
        int length = (i < size / 2 ? i : size - 1 - i) + 1;
        if (right)
            gfx_fill(x, y + i, length, 1, color);
        else
            gfx_fill(x + size / 2 - length, y + i, length, 1, color);
    }
}

static char *time_text(char *out, uint32_t ms)
{
    uint32_t seconds = ms / 1000u;
    if (seconds >= 3600)
        out = text_append(text_append_number(out, seconds / 3600u), ":");
    uint32_t minutes = seconds / 60u % 60u, rest = seconds % 60u;
    if (seconds >= 3600 && minutes < 10)
        out = text_append(out, "0");
    out = text_append(text_append_number(out, minutes), rest < 10 ? ":0" : ":");
    return text_append_number(out, rest);
}

/* The picture scaled into the screen area, keeping its shape */
static gfx_gpu_choice_t stretch_choice = {.name = "video pictures in the Player"};

static void draw_picture(void)
{
    int area_w = screen_area.w, area_h = screen_area.h;
    if (!picture || picture_w <= 0 || picture_h <= 0 || area_w <= 0 || area_h <= 0)
        return;
    int w = area_w, h = (int)((int64_t)area_w * picture_h / picture_w);
    if (h > area_h)
    {
        h = area_h;
        w = (int)((int64_t)area_h * picture_w / picture_h);
    }
    if (w < 1 || h < 1)
        return;
    int left = screen_area.x + (area_w - w) / 2, top = screen_area.y + (area_h - h) / 2;
    /* A video's pictures (alpha 255, in the media process's ring) may be stretched by the GPU,
       bilinear, where it is faster on this computer (README: Grafika na GPU) */
    uint64_t began = gfx_cycles();
    bool video = kind == MP4 && ring && gfx_gpu_choose(&stretch_choice);
    if (video && gfx_stretch_opaque(left, top, w, h, picture, picture_w, picture_h, picture_stride))
    {
        gfx_gpu_measured(&stretch_choice, true, gfx_cycles() - began, (uint64_t)w * (uint64_t)h);
        scaled_w = 0; /* the processor's scaled copy is of an older picture now */
        return;
    }
    video = kind == MP4 && ring && !video && gfx_gpu();
    began = gfx_cycles();
    if (w * h > scaled_capacity)
    {
        release_memory((void **)&scaled, &scaled_shm);
        scaled = allocate((uint32_t)(w * h) * 4u, &scaled_shm);
        scaled_capacity = scaled ? w * h : 0;
        picture_changed = true;
    }
    if (!scaled)
        return;
    if (picture_changed || w != scaled_w || h != scaled_h)
    {
        for (int y = 0; y < h; ++y)
        {
            const uint32_t *source = picture + (int64_t)(y * picture_h / h) * picture_stride;
            uint32_t *target = scaled + y * w;
            for (int x = 0; x < w; ++x)
                target[x] = source[x * picture_w / w] & 0xFFFFFFu;
        }
        scaled_w = w;
        scaled_h = h;
        picture_changed = false;
    }
    gfx_blit(left, top, scaled, w, h, w);
    if (video)
        gfx_gpu_measured(&stretch_choice, false, gfx_cycles() - began, (uint64_t)w * (uint64_t)h);
}

static void draw_screen(void)
{
    gfx_fill(screen_area.x, screen_area.y, screen_area.w, screen_area.h, 0x101317u);
    /* Shown now: the tick refreshes the screen again only for a new picture. Before a video's
       first picture there is none to draw, and a change left standing refreshed it every tick,
       a repaint of the window each time that took the media process's time to decode. */
    if (picture)
        draw_picture();
    picture_changed = false;
    if (picture)
        return;
    int cx = screen_area.x + screen_area.w / 2, cy = screen_area.y + screen_area.h / 2 - 20;
    if (kind == WAV || kind == MP3)
    {
        /* a note */
        gfx_round_box(cx - 40, cy - 40, 80, 80, 40, COLOR_ACCENT, COLOR_ACCENT);
        gfx_fill(cx + 2, cy - 22, 5, 36, 0xFFFFFFu);
        gfx_round_box(cx - 12, cy + 6, 18, 14, 7, 0xFFFFFFu, 0xFFFFFFu);
        gfx_fill(cx + 2, cy - 22, 16, 5, 0xFFFFFFu);
    }
    const char *title = problem[0] ? problem : kind == NONE ? tr("Open a media file") : path_name(path);
    int width = gfx_text_width(title);
    if (width > screen_area.w - 24)
        width = screen_area.w - 24;
    gfx_text_fit(cx - width / 2, cy + 52, title, screen_area.w - 24, problem[0] ? COLOR_ERROR : 0xE8EAEDu);
    if (details[0] && !problem[0])
    {
        int dw = gfx_text_width(details);
        gfx_text_fit(cx - dw / 2, cy + 74, details, screen_area.w - 24, 0x9AA0A6u);
    }
    if (kind == NONE && !problem[0])
    {
        const char *hint = tr("Drop a file here, or right-click for Open.");
        gfx_text(cx - gfx_text_width(hint) / 2, cy + 74, hint, 0x9AA0A6u);
    }
}

static void draw_list(void)
{
    if (!list_area.w)
        return;
    gfx_fill(list_area.x, list_area.y, list_area.w, list_area.h, COLOR_PANEL);
    gfx_fill(list_area.x, list_area.y, 1, list_area.h, COLOR_LINE);
    gfx_text(list_area.x + 12, list_area.y + 8, tr("Playlist"), COLOR_MUTED);
    /* the way the list goes on, small at the right of the heading */
    const char *mode = shuffle ? "Shuffle" : repeat == REPEAT_ALL ? "Repeat all" : repeat == REPEAT_ONE ? "Repeat one" : 0;
    if (mode)
    {
        const char *shown = tr(mode);
        gfx_text(list_area.x + list_area.w - 12 - gfx_text_width(shown), list_area.y + 8, shown, COLOR_MUTED);
    }
    int rows = (list_area.h - 32) / ROW;
    if (list_first > (int)list_count - rows)
        list_first = (int)list_count - rows;
    if (list_first < 0)
        list_first = 0;
    for (int i = 0; i < rows && list_first + i < (int)list_count; ++i)
    {
        int index = list_first + i, y = list_area.y + 30 + i * ROW;
        if (index == current)
            gfx_round_box(list_area.x + 6, y, list_area.w - 12, ROW - 2, 6, COLOR_ACCENT, COLOR_ACCENT);
        gfx_text_fit(list_area.x + 14, y + 4, names[index], list_area.w - 28, index == current ? COLOR_ON_ACCENT : COLOR_TEXT);
    }
    if (!list_count)
        gfx_text(list_area.x + 12, list_area.y + 32, tr("No media files here"), COLOR_MUTED);
}

static void draw_controls(void)
{
    if (!controls_area.h)
        return;
    rect_t c = controls_area;
    if (full)
        gfx_blend(c.x, c.y, c.w, c.h, 0x000000u, 160);
    else
    {
        gfx_fill(c.x, c.y, c.w, c.h, COLOR_WINDOW);
        gfx_fill(c.x, c.y, c.w, 1, COLOR_LINE);
    }
    uint32_t text = full ? 0xFFFFFFu : COLOR_TEXT, muted = full ? 0xC0C4C8u : COLOR_MUTED;
    uint32_t at = dragging_bar ? drag_ms : position();
    int filled = length_ms ? (int)((uint64_t)at * (uint32_t)bar_area.w / length_ms) : 0;
    int bar_y = bar_area.y + 5;
    gfx_round_box(bar_area.x, bar_y, bar_area.w, 4, 2, full ? 0x5F6368u : COLOR_LINE, full ? 0x5F6368u : COLOR_LINE);
    if (filled > 0)
        gfx_round_box(bar_area.x, bar_y, filled, 4, 2, COLOR_ACCENT, COLOR_ACCENT);
    gfx_round_box(bar_area.x + filled - 6, bar_y - 4, 12, 12, 6, COLOR_ACCENT, 0xFFFFFFu);
    /* the buttons */
    rect_t p = previous_area, n = next_area, b = play_area;
    gfx_fill(p.x + 8, p.y + 8, 2, 14, text);
    triangle(p.x + 10, p.y + 8, 14, false, text);
    triangle(n.x + 8, n.y + 8, 14, true, text);
    gfx_fill(n.x + 20, n.y + 8, 2, 14, text);
    gfx_round_box(b.x, b.y, b.w, b.h, b.w / 2, COLOR_ACCENT, COLOR_ACCENT);
    if (playing)
    {
        gfx_fill(b.x + 11, b.y + 10, 4, 14, COLOR_ON_ACCENT);
        gfx_fill(b.x + 19, b.y + 10, 4, 14, COLOR_ON_ACCENT);
    }
    else
        triangle(b.x + 13, b.y + 9, 16, true, COLOR_ON_ACCENT);
    char times[48];
    char *end = time_text(times, at);
    end = text_append(end, " / ");
    time_text(end, length_ms);
    gfx_text(n.x + n.w + 14, p.y + 7, times, muted);
    /* the volume */
    rect_t v = volume_area;
    gfx_fill(v.x - 26, v.y + 2, 5, 8, text);
    triangle(v.x - 24, v.y - 2, 16, false, text);
    gfx_round_box(v.x, v.y + 4, v.w, 4, 2, full ? 0x5F6368u : COLOR_LINE, full ? 0x5F6368u : COLOR_LINE);
    int level = (int)(volume * (uint32_t)v.w / 100u);
    if (level > 0)
        gfx_round_box(v.x, v.y + 4, level, 4, 2, COLOR_ACCENT, COLOR_ACCENT);
    gfx_round_box(v.x + level - 5, v.y + 1, 10, 10, 5, COLOR_ACCENT, 0xFFFFFFu);
    /* the list and fullscreen */
    rect_t l = list_button, f = full_button;
    for (int i = 0; i < 3; ++i)
        gfx_fill(l.x + 7, l.y + 9 + 5 * i, 16, 2, list_shown && !full ? COLOR_ACCENT : text);
    int x0 = f.x + 7, y0 = f.y + 7, s = 16;
    gfx_fill(x0, y0, 5, 2, text), gfx_fill(x0, y0, 2, 5, text);
    gfx_fill(x0 + s - 5, y0, 5, 2, text), gfx_fill(x0 + s - 2, y0, 2, 5, text);
    gfx_fill(x0, y0 + s - 2, 5, 2, text), gfx_fill(x0, y0 + s - 5, 2, 5, text);
    gfx_fill(x0 + s - 5, y0 + s - 2, 5, 2, text), gfx_fill(x0 + s - 2, y0 + s - 5, 2, 5, text);
}

static void paint(void)
{
    arrange();
    draw_screen();
    draw_list();
    draw_controls();
}

/* ------------------------------------------------------------------ input */

static uint32_t bar_time(int x)
{
    int offset = x - bar_area.x;
    offset = offset < 0 ? 0 : offset > bar_area.w ? bar_area.w : offset;
    return bar_area.w ? (uint32_t)((uint64_t)length_ms * (uint32_t)offset / (uint32_t)bar_area.w) : 0u;
}

static void set_volume(uint32_t value)
{
    volume = value > 100 ? 100 : value;
    if (sound_ready)
        sound_volume(&sound, volume);
    if (kind == MP4)
        media_send(MEDIA_VOLUME, 0, 0, volume);
    gui_refresh_rect(&controls_area);
}

static void volume_at(int x)
{
    int offset = x - volume_area.x;
    offset = offset < 0 ? 0 : offset > volume_area.w ? volume_area.w : offset;
    set_volume((uint32_t)offset * 100u / (uint32_t)volume_area.w);
}

static void toggle_full(void)
{
    full = !full;
    controls_visible = true;
    moved_at = now_ms();
    gui_fullscreen(full);
}

static void change_repeat(uint32_t mode)
{
    repeat = mode;
    save_settings();
    gui_refresh();
}

static void toggle_shuffle(void)
{
    shuffle = !shuffle;
    save_settings();
    gui_refresh();
}

static void toggle_list(void)
{
    list_shown = !list_shown;
    save_settings();
    gui_refresh();
}

static void show_controls(void)
{
    moved_at = now_ms();
    if (full && !controls_visible)
    {
        controls_visible = true;
        gui_refresh();
    }
}

static void ask_open(void)
{
    char file[PATH_CAPACITY];
    text_copy(file, path[0] ? path : "/Music/", sizeof(file));
    if (gui_prompt("Open", "The file to play:", file, sizeof(file)) && file[0])
        open_path(file);
}

static void key(uint8_t key, uint8_t mods)
{
    show_controls();
    if (mods & KEY_MOD_CTRL)
    {
        if (key == 'o')
            ask_open();
        return;
    }
    switch (key)
    {
    case ' ':
    case 'k':
        play(!playing);
        break;
    case KEY_LEFT:
        seek_to(position() > 5000 ? position() - 5000 : 0);
        break;
    case KEY_RIGHT:
        seek_to(position() + 5000);
        break;
    case KEY_UP:
        set_volume(volume + 5);
        break;
    case KEY_DOWN:
        set_volume(volume > 5 ? volume - 5 : 0);
        break;
    case 'f':
    case KEY_F11:
        toggle_full();
        break;
    case 27:
        if (full)
            toggle_full();
        break;
    case KEY_PAGE_UP:
    case 'p':
        next_file(-1);
        break;
    case KEY_PAGE_DOWN:
    case 'n':
        next_file(1);
        break;
    case 'l':
        toggle_list();
        break;
    case 'r':
        change_repeat((repeat + 1) % 3);
        break;
    case 's':
        toggle_shuffle();
        break;
    default:
        break;
    }
}

static void press(int x, int y, bool twice)
{
    show_controls();
    if (rect_contains(&controls_area, x, y))
    {
        if (rect_contains(&bar_area, x, y))
        {
            dragging_bar = true;
            drag_ms = bar_time(x);
            gui_refresh_rect(&controls_area);
        }
        else if (rect_contains(&volume_area, x, y) || (x >= volume_area.x - 6 && x < volume_area.x + volume_area.w + 6 &&
                                                       y >= volume_area.y - 8 && y < volume_area.y + volume_area.h + 8))
        {
            dragging_volume = true;
            volume_at(x);
        }
        else if (rect_contains(&play_area, x, y))
            play(!playing);
        else if (rect_contains(&previous_area, x, y))
        {
            if (position() > 3000 || current <= 0)
                seek_to(0);
            else
                next_file(-1);
        }
        else if (rect_contains(&next_area, x, y))
            next_file(1);
        else if (rect_contains(&list_button, x, y))
            toggle_list();
        else if (rect_contains(&full_button, x, y))
            toggle_full();
        return;
    }
    if (list_area.w && rect_contains(&list_area, x, y))
    {
        int row = (y - list_area.y - 30) / ROW;
        if (y >= list_area.y + 30 && list_first + row < (int)list_count)
            go_to(list_first + row);
        return;
    }
    if (rect_contains(&screen_area, x, y))
    {
        if (twice)
            toggle_full();
        else if (kind != NONE)
            play(!playing);
    }
}

static void drag(int x, int y)
{
    (void)y;
    if (dragging_bar)
    {
        drag_ms = bar_time(x);
        gui_refresh_rect(&controls_area);
    }
    else if (dragging_volume)
        volume_at(x);
}

static void let_go(int x, int y)
{
    (void)y;
    if (dragging_bar)
    {
        dragging_bar = false;
        seek_to(bar_time(x));
    }
    if (dragging_volume)
    {
        dragging_volume = false;
        save_settings();
    }
}

static void moved(int x, int y)
{
    (void)x, (void)y;
    show_controls();
}

static void wheel(int steps)
{
    if (list_area.w)
    {
        list_first += steps * 3;
        gui_refresh_rect(&list_area);
    }
}

static void context(int x, int y)
{
    gui_menu_item_t items[] = {
        {"Open a file...", 0},
        {"Playlist", list_shown ? MENU_CHECKED : 0},
        {"Fullscreen", full ? MENU_CHECKED : 0},
        {"Repeat all\tR", MENU_SEPARATOR | (repeat == REPEAT_ALL ? MENU_CHECKED : 0)},
        {"Repeat one\tR", repeat == REPEAT_ONE ? MENU_CHECKED : 0},
        {"Shuffle\tS", shuffle ? MENU_CHECKED : 0},
        {"Show in Files", MENU_SEPARATOR | (path[0] ? 0 : MENU_DISABLED)},
    };
    switch (gui_menu(x, y, items, 7))
    {
    case 0:
        ask_open();
        break;
    case 1:
        toggle_list();
        break;
    case 2:
        toggle_full();
        break;
    case 3:
        change_repeat(repeat == REPEAT_ALL ? REPEAT_OFF : REPEAT_ALL);
        break;
    case 4:
        change_repeat(repeat == REPEAT_ONE ? REPEAT_OFF : REPEAT_ONE);
        break;
    case 5:
        toggle_shuffle();
        break;
    case 6:
        (void)gui_launch(GUI_FILES, path);
        break;
    default:
        break;
    }
}

static void drop(const gui_drop_t *dropped)
{
    if (dropped->kind != GUI_ITEMS_FILES)
        return;
    char where[PATH_CAPACITY], name[PATH_CAPACITY], file[PATH_CAPACITY];
    const char *next = items_next(dropped->data, where, sizeof(where));
    if (next && items_next(next, name, sizeof(name)) && path_child(file, where, name))
        open_path(file);
}

static void message(uint32_t sender, const void *data, uint32_t size)
{
    if (media_pid && sender == media_pid)
        media_message(data, size);
}

static void child(uint32_t pid, int32_t code)
{
    (void)code;
    (void)app_api->wait((int32_t)pid, 0);
    if (pid == media_pid)
    {
        media_pid = 0;
        if (!media_done && !problem[0] && kind == MP4)
            fail(tr("The video could not be played."));
    }
}

static void finished(void)
{
    ended = true;
    playing = false;
    int index = repeat == REPEAT_ONE ? current : following(1);
    if (index >= 0)
        go_to(index);
    else
        gui_refresh();
}

static void tick(uint32_t now)
{
    if (full && controls_visible && !dragging_bar && !dragging_volume && now - moved_at >= HIDE_MS)
    {
        controls_visible = false;
        gui_refresh();
    }
    if (!playing || problem[0])
        return;
    switch (kind)
    {
    case WAV:
        feed_wav();
        if (source_done && !sound_queued(&sound))
            finished();
        break;
    case MP3:
        feed_mp3();
        if (source_done && !sound_queued(&sound))
            finished();
        break;
    case SVR:
        gui_keep_awake(); /* someone watches: the screens stay lit */
        svr_show(own_clock());
        if (picture_changed)
            gui_refresh_rect(&screen_area);
        if (source_done && own_clock() >= length_ms)
            finished();
        break;
    case MP4:
    {
        gui_keep_awake();
        uint32_t t = position();
        media_choose(t);
        if (picture_changed)
            gui_refresh_rect(&screen_area);
        bool at_end = length_ms ? t >= length_ms : !media_has_newer();
        if (media_done && at_end && !seeking)
            finished();
        break;
    }
    default:
        break;
    }
    if (now - told_at >= 250u)
    {
        told_at = now;
        gui_refresh_rect(&controls_area);
    }
}

static void resized(void)
{
    picture_changed = true;
}

static void closing(void)
{
    close_file();
    save_settings();
    gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 18)
        return -1;
    app_bind(api);
    if (!gui_connect())
        return 1;
    (void)gui_data_lines(CONFIG_PATH, config_line);
    gui_spec_t spec = {.title = app_info.name,
                       .width = WIDTH,
                       .height = HEIGHT,
                       .min_width = 380,
                       .min_height = 240,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    const char *argument = text_arguments();
    if (argument[0])
        open_path(argument);
    gui_run(&(gui_handlers_t){.paint = paint,
                              .key = key,
                              .press = press,
                              .drag = drag,
                              .release = let_go,
                              .move = moved,
                              .wheel = wheel,
                              .context = context,
                              .drop = drop,
                              .message = message,
                              .child = child,
                              .close = closing,
                              .resize = resized,
                              .tick = tick,
                              .tick_ms = TICK_MS});
    close_file();
    return 0;
}
