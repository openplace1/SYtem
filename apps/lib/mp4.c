#include "lib/mp4.h"
#include "lib/heap.h"

/* Boxes are read with bounds checked at every step; a box that ends early makes the whole
   reading fail rather than give half a movie. */

static uint32_t u16(const uint8_t *p)
{
    return (uint32_t)p[0] << 8 | p[1];
}

static uint32_t u32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t u64(const uint8_t *p)
{
    return (uint64_t)u32(p) << 32 | u32(p + 4);
}

bool mp4_box(const uint8_t *data, uint32_t size, uint32_t *type, uint32_t *header, uint64_t *box_size)
{
    if (size < 8)
        return false;
    uint64_t length = u32(data);
    *type = u32(data + 4);
    *header = 8;
    if (length == 1)
    {
        if (size < 16)
            return false;
        length = u64(data + 8);
        *header = 16;
    }
    if (*type == MP4_TYPE('u', 'u', 'i', 'd'))
        *header += 16;
    if (length && length < *header)
        return false;
    *box_size = length;
    return true;
}

/* The children of a box: calls each with its type and contents */
typedef struct
{
    const uint8_t *data;
    uint32_t size;
} span_t;

static bool child(span_t parent, uint32_t wanted, span_t *found)
{
    uint32_t at = 0;
    while (at < parent.size)
    {
        uint32_t type, header;
        uint64_t length;
        if (!mp4_box(parent.data + at, parent.size - at, &type, &header, &length))
            return false;
        if (!length || length > parent.size - at)
            length = parent.size - at;
        if (type == wanted)
        {
            found->data = parent.data + at + header;
            found->size = (uint32_t)length - header;
            return true;
        }
        at += (uint32_t)length;
    }
    return false;
}

static bool path(span_t box, const char *names, span_t *found)
{
    /* names: four letters for each level */
    span_t at = box;
    for (const char *n = names; *n; n += 4)
        if (!child(at, MP4_TYPE(n[0], n[1], n[2], n[3]), &at))
            return false;
    *found = at;
    return true;
}

static void hex2(char *p, unsigned value)
{
    static const char digits[] = "0123456789abcdef";
    p[0] = digits[value >> 4 & 15];
    p[1] = digits[value & 15];
}

static void append_number(char *p, unsigned value)
{
    char digits[12];
    int n = 0;
    do
        digits[n++] = (char)('0' + value % 10);
    while ((value /= 10) && n < 11);
    while (n)
        *p++ = digits[--n];
    *p = '\0';
}

static uint8_t *copy_out(const uint8_t *data, uint32_t size)
{
    uint8_t *copy = heap_alloc(size ? size : 1);
    if (copy)
        for (uint32_t i = 0; i < size; ++i)
            copy[i] = data[i];
    return copy;
}

/* MPEG-4 descriptors (14496-1): a tag and a length of up to four 7-bit bytes */
static bool descriptor(span_t *s, unsigned *tag, span_t *body)
{
    if (s->size < 2)
        return false;
    *tag = s->data[0];
    uint32_t length = 0, at = 1;
    for (int i = 0; i < 4 && at < s->size; ++i)
    {
        uint8_t b = s->data[at++];
        length = length << 7 | (b & 0x7F);
        if (!(b & 0x80))
            break;
    }
    if (length > s->size - at)
        return false;
    body->data = s->data + at;
    body->size = length;
    s->data += at + length;
    s->size -= at + length;
    return true;
}

static int32_t read_esds(mp4_track_t *t, span_t esds)
{
    if (esds.size < 4)
        return MP4_DAMAGED;
    span_t s = {esds.data + 4, esds.size - 4}, es, body;
    unsigned tag;
    if (!descriptor(&s, &tag, &es) || tag != 3 || es.size < 3)
        return MP4_DAMAGED;
    unsigned flags = es.data[2];
    uint32_t skip = 3 + (flags & 0x80 ? 2 : 0) + (flags & 0x20 ? 2 : 0);
    if (flags & 0x40)
    {
        if (es.size <= skip)
            return MP4_DAMAGED;
        skip += 1 + es.data[skip];
    }
    if (skip > es.size)
        return MP4_DAMAGED;
    es.data += skip;
    es.size -= skip;
    while (descriptor(&es, &tag, &body))
    {
        if (tag != 4 || body.size < 13)
            continue;
        unsigned object = body.data[0];
        span_t inner = {body.data + 13, body.size - 13}, info;
        while (descriptor(&inner, &tag, &info))
            if (tag == 5)
            {
                t->config = copy_out(info.data, info.size);
                if (!t->config)
                    return MP4_NO_MEMORY;
                t->config_size = info.size;
            }
        if (object == 0x40 || object == 0x66 || object == 0x67 || object == 0x68)
        {
            /* AAC: mp4a.40.<audio object type> */
            unsigned type = t->config_size ? t->config[0] >> 3 : 2;
            if (type == 31 && t->config_size > 1)
                type = 32 + ((t->config[0] & 7u) << 3 | t->config[1] >> 5);
            char *p = t->codec;
            const char *prefix = "mp4a.40.";
            while (*prefix)
                *p++ = *prefix++;
            append_number(p, type);
        }
        else if (object == 0x69 || object == 0x6B)
        {
            const char *name = "mp4a.6B";
            for (int i = 0; i < 8; ++i)
                t->codec[i] = name[i];
        }
        return MP4_OK;
    }
    return MP4_DAMAGED;
}

static int32_t read_sample_entry(mp4_track_t *t, span_t stsd)
{
    if (stsd.size < 8 || u32(stsd.data + 4) < 1)
        return MP4_DAMAGED;
    span_t entries = {stsd.data + 8, stsd.size - 8};
    uint32_t type, header;
    uint64_t length;
    if (!mp4_box(entries.data, entries.size, &type, &header, &length) || length > entries.size)
        return MP4_DAMAGED;
    span_t entry = {entries.data + header, (uint32_t)(length ? length : entries.size) - header};
    if (type == MP4_TYPE('a', 'v', 'c', '1') || type == MP4_TYPE('a', 'v', 'c', '3'))
    {
        if (entry.size < 78)
            return MP4_DAMAGED;
        t->kind = MP4_VIDEO;
        t->width = (uint16_t)u16(entry.data + 24);
        t->height = (uint16_t)u16(entry.data + 26);
        span_t children = {entry.data + 78, entry.size - 78}, avcc;
        if (!child(children, MP4_TYPE('a', 'v', 'c', 'C'), &avcc) || avcc.size < 4)
            return MP4_DAMAGED;
        t->config = copy_out(avcc.data, avcc.size);
        if (!t->config)
            return MP4_NO_MEMORY;
        t->config_size = avcc.size;
        t->codec[0] = 'a';
        t->codec[1] = 'v';
        t->codec[2] = 'c';
        t->codec[3] = type == MP4_TYPE('a', 'v', 'c', '1') ? '1' : '3';
        t->codec[4] = '.';
        hex2(t->codec + 5, avcc.data[1]);
        hex2(t->codec + 7, avcc.data[2]);
        hex2(t->codec + 9, avcc.data[3]);
        t->codec[11] = '\0';
        return MP4_OK;
    }
    if (type == MP4_TYPE('m', 'p', '4', 'a'))
    {
        if (entry.size < 28)
            return MP4_DAMAGED;
        t->kind = MP4_AUDIO;
        unsigned version = u16(entry.data + 8);
        t->channels = (uint16_t)u16(entry.data + 16);
        t->sample_rate = u32(entry.data + 24) >> 16;
        uint32_t skip = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
        if (skip > entry.size)
            return MP4_DAMAGED;
        span_t children = {entry.data + skip, entry.size - skip}, esds;
        if (!child(children, MP4_TYPE('e', 's', 'd', 's'), &esds))
            return MP4_DAMAGED;
        return read_esds(t, esds);
    }
    /* Other kinds stay with an empty codec */
    t->kind = type == MP4_TYPE('h', 'v', 'c', '1') || type == MP4_TYPE('v', 'p', '0', '9') ||
                      type == MP4_TYPE('a', 'v', '0', '1') || type == MP4_TYPE('e', 'n', 'c', 'v')
                  ? MP4_VIDEO
                  : MP4_OTHER;
    return MP4_OK;
}

/* The sample tables of a track in a file that is not fragmented (8.6, 8.7) */
static int32_t read_samples(mp4_track_t *t, span_t stbl)
{
    span_t stsz, stsc, stts, chunks, ctts, stss;
    bool wide = false;
    if (!child(stbl, MP4_TYPE('s', 't', 's', 'z'), &stsz) || stsz.size < 12)
        return MP4_OK; /* no samples here: perhaps a fragmented file */
    uint32_t fixed = u32(stsz.data + 4), count = u32(stsz.data + 8);
    if (!count)
        return MP4_OK;
    if (count > 4000000 || (!fixed && (stsz.size - 12) / 4 < count))
        return MP4_DAMAGED;
    if (!child(stbl, MP4_TYPE('s', 't', 's', 'c'), &stsc) || stsc.size < 8 ||
        !child(stbl, MP4_TYPE('s', 't', 't', 's'), &stts) || stts.size < 8)
        return MP4_DAMAGED;
    if (!child(stbl, MP4_TYPE('s', 't', 'c', 'o'), &chunks))
    {
        if (!child(stbl, MP4_TYPE('c', 'o', '6', '4'), &chunks))
            return MP4_DAMAGED;
        wide = true;
    }
    if (chunks.size < 8)
        return MP4_DAMAGED;
    uint32_t chunk_count = u32(chunks.data + 4);
    if ((chunks.size - 8) / (wide ? 8u : 4u) < chunk_count)
        return MP4_DAMAGED;
    t->samples = heap_alloc(count * (uint32_t)sizeof(mp4_sample_t));
    if (!t->samples)
        return MP4_NO_MEMORY;
    t->sample_count = count;
    /* Sizes and places */
    uint32_t entries = u32(stsc.data + 4);
    if ((stsc.size - 8) / 12 < entries)
        return MP4_DAMAGED;
    uint32_t sample = 0;
    for (uint32_t e = 0; e < entries && sample < count; ++e)
    {
        const uint8_t *p = stsc.data + 8 + e * 12;
        uint32_t first = u32(p), per_chunk = u32(p + 4);
        uint32_t last = e + 1 < entries ? u32(p + 12) : chunk_count + 1;
        if (first < 1 || last < first || last > chunk_count + 1)
            return MP4_DAMAGED;
        for (uint32_t chunk = first; chunk < last && sample < count; ++chunk)
        {
            uint64_t offset = wide ? u64(chunks.data + 8 + (chunk - 1) * 8) : u32(chunks.data + 8 + (chunk - 1) * 4);
            for (uint32_t k = 0; k < per_chunk && sample < count; ++k, ++sample)
            {
                uint32_t size = fixed ? fixed : u32(stsz.data + 12 + sample * 4);
                if (offset > 0xFFFFFFFFu)
                    return MP4_UNSUPPORTED;
                t->samples[sample].offset = (uint32_t)offset;
                t->samples[sample].size = size;
                offset += size;
            }
        }
    }
    if (sample < count)
        return MP4_DAMAGED;
    /* Times */
    entries = u32(stts.data + 4);
    if ((stts.size - 8) / 8 < entries)
        return MP4_DAMAGED;
    int64_t time = 0;
    sample = 0;
    for (uint32_t e = 0; e < entries; ++e)
    {
        uint32_t n = u32(stts.data + 8 + e * 8), delta = u32(stts.data + 12 + e * 8);
        for (uint32_t k = 0; k < n && sample < count; ++k, ++sample)
        {
            t->samples[sample].dts = t->samples[sample].pts = time;
            t->samples[sample].duration = delta;
            time += delta;
        }
    }
    for (; sample < count; ++sample)
    {
        t->samples[sample].dts = t->samples[sample].pts = time;
        t->samples[sample].duration = 0;
    }
    if (child(stbl, MP4_TYPE('c', 't', 't', 's'), &ctts) && ctts.size >= 8)
    {
        bool signed_offsets = ctts.data[0] >= 1;
        entries = u32(ctts.data + 4);
        if ((ctts.size - 8) / 8 < entries)
            return MP4_DAMAGED;
        sample = 0;
        for (uint32_t e = 0; e < entries; ++e)
        {
            uint32_t n = u32(ctts.data + 8 + e * 8), raw = u32(ctts.data + 12 + e * 8);
            int64_t offset = signed_offsets ? (int64_t)(int32_t)raw : (int64_t)raw;
            for (uint32_t k = 0; k < n && sample < count; ++k, ++sample)
                t->samples[sample].pts = t->samples[sample].dts + offset;
        }
    }
    if (child(stbl, MP4_TYPE('s', 't', 's', 's'), &stss) && stss.size >= 8)
    {
        for (uint32_t i = 0; i < count; ++i)
            t->samples[i].sync = false;
        entries = u32(stss.data + 4);
        if ((stss.size - 8) / 4 < entries)
            return MP4_DAMAGED;
        for (uint32_t e = 0; e < entries; ++e)
        {
            uint32_t n = u32(stss.data + 8 + e * 4);
            if (n >= 1 && n <= count)
                t->samples[n - 1].sync = true;
        }
    }
    else
        for (uint32_t i = 0; i < count; ++i)
            t->samples[i].sync = true;
    return MP4_OK;
}

static int32_t read_track(mp4_movie_t *movie, span_t trak)
{
    if (movie->track_count >= MP4_TRACK_LIMIT)
        return MP4_OK;
    mp4_track_t *t = &movie->tracks[movie->track_count];
    span_t tkhd, mdhd, stbl, stsd;
    if (!child(trak, MP4_TYPE('t', 'k', 'h', 'd'), &tkhd) || tkhd.size < 20 ||
        !path(trak, "mdiamdhd", &mdhd) || mdhd.size < 24 || !path(trak, "mdiaminfstbl", &stbl) ||
        !child(stbl, MP4_TYPE('s', 't', 's', 'd'), &stsd))
        return MP4_DAMAGED;
    t->id = tkhd.data[0] == 1 ? u32(tkhd.data + 20) : u32(tkhd.data + 12);
    if (mdhd.data[0] == 1)
    {
        if (mdhd.size < 36)
            return MP4_DAMAGED;
        t->timescale = u32(mdhd.data + 20);
        t->duration = u64(mdhd.data + 24);
    }
    else
    {
        t->timescale = u32(mdhd.data + 12);
        t->duration = u32(mdhd.data + 16);
    }
    if (!t->timescale)
        return MP4_DAMAGED;
    ++movie->track_count;
    span_t elst;
    if (path(trak, "edtselst", &elst) && elst.size >= 8)
    {
        /* The first edit that is not empty; an empty one before it only delays the start */
        bool wide = elst.data[0] == 1;
        uint32_t entries = u32(elst.data + 4), step = wide ? 20u : 12u;
        for (uint32_t e = 0; e < entries && 8 + (e + 1) * step <= elst.size; ++e)
        {
            const uint8_t *p = elst.data + 8 + e * step;
            int64_t media_time = wide ? (int64_t)u64(p + 8) : (int64_t)(int32_t)u32(p + 4);
            if (media_time >= 0)
            {
                t->edit_start = media_time;
                break;
            }
        }
    }
    int32_t error = read_sample_entry(t, stsd);
    if (!error)
        error = read_samples(t, stbl);
    if (!error && t->edit_start)
        for (uint32_t i = 0; i < t->sample_count; ++i)
        {
            t->samples[i].pts -= t->edit_start;
            t->samples[i].dts -= t->edit_start;
        }
    return error;
}

int32_t mp4_read_movie(mp4_movie_t *movie, const uint8_t *moov, uint32_t size)
{
    uint8_t *raw = (uint8_t *)movie;
    for (uint32_t i = 0; i < sizeof(*movie); ++i)
        raw[i] = 0;
    uint32_t type, header;
    uint64_t length;
    if (!mp4_box(moov, size, &type, &header, &length) || type != MP4_TYPE('m', 'o', 'o', 'v') ||
        length > size)
        return MP4_DAMAGED;
    span_t box = {moov + header, (uint32_t)(length ? length : size) - header}, mvhd;
    if (child(box, MP4_TYPE('m', 'v', 'h', 'd'), &mvhd) && mvhd.size >= 20)
    {
        if (mvhd.data[0] == 1 && mvhd.size >= 32)
        {
            movie->timescale = u32(mvhd.data + 20);
            movie->duration = u64(mvhd.data + 24);
        }
        else
        {
            movie->timescale = u32(mvhd.data + 12);
            movie->duration = u32(mvhd.data + 16);
        }
    }
    span_t mvex;
    movie->fragmented = child(box, MP4_TYPE('m', 'v', 'e', 'x'), &mvex);
    uint32_t at = 0;
    while (at < box.size)
    {
        uint32_t t;
        uint64_t l;
        if (!mp4_box(box.data + at, box.size - at, &t, &header, &l))
            break;
        if (!l || l > box.size - at)
            l = box.size - at;
        if (t == MP4_TYPE('t', 'r', 'a', 'k'))
        {
            span_t trak = {box.data + at + header, (uint32_t)l - header};
            int32_t error = read_track(movie, trak);
            if (error)
            {
                mp4_free(movie);
                return error;
            }
        }
        at += (uint32_t)l;
    }
    if (movie->fragmented)
    {
        at = 0;
        while (at < mvex.size)
        {
            uint32_t t;
            uint64_t l;
            if (!mp4_box(mvex.data + at, mvex.size - at, &t, &header, &l))
                break;
            if (!l || l > mvex.size - at)
                l = mvex.size - at;
            if (t == MP4_TYPE('t', 'r', 'e', 'x') && l - header >= 24)
            {
                const uint8_t *p = mvex.data + at + header;
                mp4_track_t *track = mp4_track(movie, u32(p + 4));
                if (track)
                {
                    track->default_duration = u32(p + 12);
                    track->default_size = u32(p + 16);
                    track->default_flags = u32(p + 20);
                }
            }
            at += (uint32_t)l;
        }
    }
    return movie->track_count ? MP4_OK : MP4_DAMAGED;
}

void mp4_free(mp4_movie_t *movie)
{
    for (unsigned i = 0; i < movie->track_count; ++i)
    {
        heap_free(movie->tracks[i].config);
        heap_free(movie->tracks[i].samples);
        movie->tracks[i].config = 0;
        movie->tracks[i].samples = 0;
    }
    movie->track_count = 0;
}

mp4_track_t *mp4_track(mp4_movie_t *movie, uint32_t id)
{
    for (unsigned i = 0; i < movie->track_count; ++i)
        if (movie->tracks[i].id == id)
            return &movie->tracks[i];
    return 0;
}

uint32_t mp4_milliseconds(int64_t time, uint32_t timescale)
{
    if (time <= 0 || !timescale)
        return 0;
    /* time * 1000 / timescale by long division, one bit at a time */
    uint64_t n = (uint64_t)time * 1000u, quotient = 0, remainder = 0;
    for (int bit = 63; bit >= 0; --bit)
    {
        remainder = remainder << 1 | (n >> bit & 1u);
        if (remainder >= timescale)
        {
            remainder -= timescale;
            quotient |= (uint64_t)1 << bit;
        }
    }
    return quotient > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)quotient;
}

/* Movie fragments (8.8) */

static bool sync_of(uint32_t flags)
{
    /* sample_is_non_sync_sample */
    return !(flags & 0x10000);
}

int32_t mp4_read_fragment(mp4_movie_t *movie, const uint8_t *moof, uint32_t size,
                          void (*found)(void *user, const mp4_track_t *track, const mp4_sample_t *sample),
                          void *user)
{
    uint32_t type, header;
    uint64_t length;
    if (!mp4_box(moof, size, &type, &header, &length) || type != MP4_TYPE('m', 'o', 'o', 'f') ||
        length > size || !length)
        return MP4_DAMAGED;
    span_t box = {moof + header, (uint32_t)length - header};
    uint32_t at = 0;
    uint64_t next_base = 0; /* data of a traf without a base starts after the one before */
    bool first_traf = true;
    while (at < box.size)
    {
        uint32_t t;
        uint64_t l;
        if (!mp4_box(box.data + at, box.size - at, &t, &header, &l))
            break;
        if (!l || l > box.size - at)
            l = box.size - at;
        if (t != MP4_TYPE('t', 'r', 'a', 'f'))
        {
            at += (uint32_t)l;
            continue;
        }
        span_t traf = {box.data + at + header, (uint32_t)l - header}, tfhd, tfdt;
        at += (uint32_t)l;
        if (!child(traf, MP4_TYPE('t', 'f', 'h', 'd'), &tfhd) || tfhd.size < 8)
            return MP4_DAMAGED;
        uint32_t flags = u32(tfhd.data) & 0xFFFFFF, p = 8;
        mp4_track_t *track = mp4_track(movie, u32(tfhd.data + 4));
        if (!track)
            continue;
        uint64_t base = first_traf ? 0 : next_base;
        if (flags & 1)
        {
            if (tfhd.size < p + 8)
                return MP4_DAMAGED;
            base = u64(tfhd.data + p); /* from the file's start: taken as from the moof's */
            p += 8;
        }
        else if (flags & 0x20000)
            base = 0; /* default-base-is-moof */
        uint32_t duration = track->default_duration, sample_size = track->default_size;
        uint32_t sample_flags = track->default_flags;
        if (flags & 2)
            p += 4;
        if (flags & 8)
        {
            if (tfhd.size < p + 4)
                return MP4_DAMAGED;
            duration = u32(tfhd.data + p);
            p += 4;
        }
        if (flags & 0x10)
        {
            if (tfhd.size < p + 4)
                return MP4_DAMAGED;
            sample_size = u32(tfhd.data + p);
            p += 4;
        }
        if (flags & 0x20)
        {
            if (tfhd.size < p + 4)
                return MP4_DAMAGED;
            sample_flags = u32(tfhd.data + p);
        }
        int64_t time = 0;
        if (child(traf, MP4_TYPE('t', 'f', 'd', 't'), &tfdt) && tfdt.size >= 8)
            time = tfdt.data[0] == 1 && tfdt.size >= 12 ? (int64_t)u64(tfdt.data + 4) : (int64_t)u32(tfdt.data + 4);
        first_traf = false;
        /* The runs */
        uint32_t k = 0;
        uint64_t data_end = base;
        while (k < traf.size)
        {
            uint32_t rt;
            uint64_t rl;
            uint32_t rh;
            if (!mp4_box(traf.data + k, traf.size - k, &rt, &rh, &rl))
                break;
            if (!rl || rl > traf.size - k)
                rl = traf.size - k;
            if (rt != MP4_TYPE('t', 'r', 'u', 'n'))
            {
                k += (uint32_t)rl;
                continue;
            }
            const uint8_t *r = traf.data + k + rh;
            uint32_t rsize = (uint32_t)rl - rh;
            k += (uint32_t)rl;
            if (rsize < 8)
                return MP4_DAMAGED;
            uint32_t version = r[0], tflags = u32(r) & 0xFFFFFF, count = u32(r + 4), q = 8;
            uint64_t offset = data_end;
            if (tflags & 1)
            {
                if (rsize < q + 4)
                    return MP4_DAMAGED;
                offset = base + (uint64_t)(int64_t)(int32_t)u32(r + q);
                q += 4;
            }
            uint32_t first_flags = sample_flags;
            bool has_first = false;
            if (tflags & 4)
            {
                if (rsize < q + 4)
                    return MP4_DAMAGED;
                first_flags = u32(r + q);
                has_first = true;
                q += 4;
            }
            uint32_t per = ((tflags & 0x100) ? 4 : 0) + ((tflags & 0x200) ? 4 : 0) +
                           ((tflags & 0x400) ? 4 : 0) + ((tflags & 0x800) ? 4 : 0);
            if (per && (rsize - q) / per < count)
                return MP4_DAMAGED;
            for (uint32_t s = 0; s < count; ++s)
            {
                mp4_sample_t sample;
                sample.duration = duration;
                sample.size = sample_size;
                uint32_t sflags = s == 0 && has_first ? first_flags : sample_flags;
                int64_t composition = 0;
                if (tflags & 0x100)
                {
                    sample.duration = u32(r + q);
                    q += 4;
                }
                if (tflags & 0x200)
                {
                    sample.size = u32(r + q);
                    q += 4;
                }
                if (tflags & 0x400)
                {
                    sflags = u32(r + q);
                    if (s == 0 && has_first)
                        sflags = first_flags;
                    q += 4;
                }
                if (tflags & 0x800)
                {
                    uint32_t raw = u32(r + q);
                    composition = version ? (int64_t)(int32_t)raw : (int64_t)raw;
                    q += 4;
                }
                if (offset > size || sample.size > size - offset)
                    return MP4_DAMAGED;
                sample.offset = (uint32_t)offset;
                sample.dts = time;
                sample.pts = time + composition;
                sample.sync = track->kind == MP4_AUDIO || sync_of(sflags);
                found(user, track, &sample);
                offset += sample.size;
                time += sample.duration;
            }
            data_end = offset;
        }
        next_base = data_end;
    }
    return MP4_OK;
}
