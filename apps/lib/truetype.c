#include "lib/truetype.h"
#include "lib/heap.h"

/* Outlines are scaled to 1/64 pixel and cut into lines; each line adds the area it covers in
   every pixel of its rows to an accumulator, and running sums along each row give the
   coverage (nonzero winding). Only 32-bit arithmetic is used. */

#define FONT_LIMIT 48u
#define LATIN 0x250u          /* characters with a glyph table of their own */
#define CACHE_BYTES 0x300000u /* pictures kept for all fonts together */
#define SLOTS 2048u           /* per font; a power of two */
#define DEPTH_LIMIT 6u        /* nested composite glyphs */
#define COMPONENT_LIMIT 256u  /* components in one glyph, nested ones included */
#define SIDE_LIMIT 512        /* pixels across a picture; keeps products in 32 bits */
#define SIZE_LIMIT (256 * 64) /* the largest size, 256 pixels */
#define CURVE_STEPS 16

typedef struct
{
    uint32_t glyph;
    int32_t size;
    tt_picture_t *picture;
} slot_t;

typedef struct
{
    int32_t x;
    int32_t y;
    bool on;
} point_t;

struct tt_font
{
    const uint8_t *data;
    uint32_t size;
    uint32_t cmap;
    uint16_t cmap_format;
    uint32_t loca;
    bool long_loca;
    uint32_t glyf;
    uint32_t glyf_size;
    uint32_t hmtx;
    uint16_t metrics_count;
    uint16_t glyph_count;
    int32_t units;
    int32_t ascent;
    int32_t descent;
    int32_t gap;
    uint16_t latin[LATIN];
    slot_t *slots;
    uint32_t used;
    uint32_t bytes; /* in the pictures kept */
    point_t *points;
    uint32_t point_limit;
    uint16_t *ends;
    uint32_t end_limit;
};

static tt_font_t *fonts[FONT_LIMIT];
static uint32_t cached;

static void *zeroed(uint32_t size)
{
    uint8_t *block = heap_alloc(size);
    for (uint32_t i = 0; block && i < size; ++i)
        block[i] = 0;
    return block;
}

static uint32_t u8(const tt_font_t *font, uint32_t at)
{
    return at < font->size ? font->data[at] : 0;
}

static uint32_t u16(const tt_font_t *font, uint32_t at)
{
    return at <= font->size - 2 && font->size >= 2
               ? (uint32_t)font->data[at] << 8 | font->data[at + 1]
               : 0;
}

static int32_t i16(const tt_font_t *font, uint32_t at)
{
    return (int16_t)u16(font, at);
}

static uint32_t u32(const tt_font_t *font, uint32_t at)
{
    return u16(font, at) << 16 | u16(font, at + 2);
}

/* The offset of a table, 0 when it is missing or does not fit. */
static uint32_t table(const tt_font_t *font, const char *tag, uint32_t *length)
{
    uint32_t count = u16(font, 4);
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t record = 12 + 16 * i;
        if (u8(font, record) == (uint8_t)tag[0] && u8(font, record + 1) == (uint8_t)tag[1] &&
            u8(font, record + 2) == (uint8_t)tag[2] && u8(font, record + 3) == (uint8_t)tag[3])
        {
            uint32_t offset = u32(font, record + 8), size = u32(font, record + 12);
            if (offset >= font->size || size > font->size - offset)
                return 0;
            if (length)
                *length = size;
            return offset;
        }
    }
    return 0;
}

/* Format 12 (all of Unicode) is preferred to format 4 (the first 65536 characters). */
static bool find_cmap(tt_font_t *font)
{
    uint32_t cmap = table(font, "cmap", 0);
    if (!cmap)
        return false;
    uint32_t count = u16(font, cmap + 2);
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t platform = u16(font, cmap + 4 + 8 * i), encoding = u16(font, cmap + 6 + 8 * i);
        uint32_t at = cmap + u32(font, cmap + 8 + 8 * i);
        uint32_t format = u16(font, at);
        bool unicode = platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10));
        if (!unicode || (format != 4 && format != 12))
            continue;
        if (!font->cmap || (format == 12 && font->cmap_format == 4))
        {
            font->cmap = at;
            font->cmap_format = (uint16_t)format;
        }
    }
    return font->cmap != 0;
}

static uint32_t lookup(const tt_font_t *font, uint32_t character)
{
    uint32_t at = font->cmap;
    if (font->cmap_format == 12)
    {
        /* no more groups than the font has room for, and a middle that cannot wrap around:
           a count near 2^32 made low + high overflow and the search go on forever */
        uint32_t low = 0, high = u32(font, at + 12);
        uint32_t room = at + 16 < font->size ? (font->size - at - 16) / 12 : 0;
        high = high < room ? high : room;
        while (low < high)
        {
            uint32_t middle = low + (high - low) / 2, group = at + 16 + 12 * middle;
            if (character < u32(font, group))
                high = middle;
            else if (character > u32(font, group + 4))
                low = middle + 1;
            else
                return u32(font, group + 8) + character - u32(font, group);
        }
        return 0;
    }
    if (character > 0xFFFF)
        return 0;
    uint32_t segments = u16(font, at + 6) / 2;
    uint32_t ends = at + 14, starts = ends + 2 * segments + 2, deltas = starts + 2 * segments,
             ranges = deltas + 2 * segments;
    uint32_t low = 0, high = segments;
    while (low < high)
    {
        uint32_t middle = (low + high) / 2;
        if (character > u16(font, ends + 2 * middle))
            low = middle + 1;
        else
            high = middle;
    }
    if (low >= segments || character < u16(font, starts + 2 * low))
        return 0;
    uint32_t delta = u16(font, deltas + 2 * low), range = u16(font, ranges + 2 * low);
    if (!range)
        return (character + delta) & 0xFFFF;
    uint32_t glyph =
        u16(font, ranges + 2 * low + range + 2 * (character - u16(font, starts + 2 * low)));
    return glyph ? (glyph + delta) & 0xFFFF : 0;
}

tt_font_t *tt_open(const uint8_t *data, uint32_t size)
{
    unsigned place = 0;
    while (place < FONT_LIMIT && fonts[place])
        ++place;
    if (place == FONT_LIMIT || size < 12)
        return 0;
    tt_font_t *font = zeroed(sizeof(tt_font_t));
    if (!font)
        return 0;
    font->data = data;
    font->size = size;
    uint32_t head = table(font, "head", 0), maxp = table(font, "maxp", 0),
             hhea = table(font, "hhea", 0);
    font->loca = table(font, "loca", 0);
    font->glyf = table(font, "glyf", &font->glyf_size);
    font->hmtx = table(font, "hmtx", 0);
    font->units = (int32_t)u16(font, head + 18);
    font->long_loca = u16(font, head + 50) != 0;
    font->glyph_count = (uint16_t)u16(font, maxp + 4);
    font->metrics_count = (uint16_t)u16(font, hhea + 34);
    font->ascent = i16(font, hhea + 4);
    font->descent = -i16(font, hhea + 6);
    font->gap = i16(font, hhea + 8);
    uint32_t points = u16(font, maxp + 6), contours = u16(font, maxp + 8);
    uint32_t composite_points = u16(font, maxp + 10), composite_contours = u16(font, maxp + 12);
    font->point_limit = (points > composite_points ? points : composite_points) + 16;
    font->end_limit = (contours > composite_contours ? contours : composite_contours) + 4;
    font->points = heap_alloc(font->point_limit * sizeof(point_t));
    font->ends = heap_alloc(font->end_limit * sizeof(uint16_t));
    font->slots = zeroed(SLOTS * sizeof(slot_t));
    if (!head || !maxp || !hhea || !font->loca || !font->glyf || !font->hmtx ||
        !font->metrics_count || font->units < 16 || font->units > 16384 || !find_cmap(font) ||
        !font->points || !font->ends || !font->slots)
    {
        heap_free(font->points);
        heap_free(font->ends);
        heap_free(font->slots);
        heap_free(font);
        return 0;
    }
    for (uint32_t c = 0; c < LATIN; ++c)
        font->latin[c] = (uint16_t)lookup(font, c);
    fonts[place] = font;
    return font;
}

static void forget(tt_font_t *font)
{
    for (uint32_t i = 0; i < SLOTS; ++i)
        if (font->slots[i].picture)
        {
            heap_free(font->slots[i].picture);
            font->slots[i].picture = 0;
        }
    cached -= font->bytes;
    font->used = font->bytes = 0;
}

void tt_close(tt_font_t *font)
{
    if (!font)
        return;
    forget(font);
    for (unsigned i = 0; i < FONT_LIMIT; ++i)
        if (fonts[i] == font)
            fonts[i] = 0;
    heap_free(font->points);
    heap_free(font->ends);
    heap_free(font->slots);
    heap_free(font);
}

uint32_t tt_glyph(const tt_font_t *font, uint32_t character)
{
    uint32_t glyph = character < LATIN ? font->latin[character] : lookup(font, character);
    return glyph < font->glyph_count ? glyph : 0;
}

static int32_t clamp_size(int32_t size)
{
    return size < 1 ? 1 : size > SIZE_LIMIT ? SIZE_LIMIT : size;
}

int32_t tt_advance(const tt_font_t *font, uint32_t glyph, int32_t size)
{
    size = clamp_size(size);
    uint32_t index = glyph < font->metrics_count ? glyph : font->metrics_count - 1u;
    return (int32_t)u16(font, font->hmtx + 4 * index) * size / font->units;
}

void tt_metrics(const tt_font_t *font, int32_t size, int32_t *ascent, int32_t *descent,
                int32_t *gap)
{
    size = clamp_size(size);
    *ascent = font->ascent * size / font->units;
    *descent = font->descent * size / font->units;
    *gap = font->gap * size / font->units;
}

/* Outlines */

typedef struct
{
    uint32_t points;
    uint32_t contours;
    uint32_t components;
} outline_t;

static bool glyph_data(const tt_font_t *font, uint32_t glyph, uint32_t *at, uint32_t *length)
{
    if (glyph >= font->glyph_count)
        return false;
    uint32_t start, end;
    if (font->long_loca)
    {
        start = u32(font, font->loca + 4 * glyph);
        end = u32(font, font->loca + 4 * glyph + 4);
    }
    else
    {
        start = 2 * u16(font, font->loca + 2 * glyph);
        end = 2 * u16(font, font->loca + 2 * glyph + 2);
    }
    if (end < start || end > font->glyf_size)
        return false;
    *at = font->glyf + start;
    *length = end - start;
    return true;
}

/* Coordinates stay in 16 bits, as in the font, and scales below 2. */
static int32_t limit16(int32_t value)
{
    return value < -32767 ? -32767 : value > 32767 ? 32767 : value;
}

/* x * a + y * b with a and b in 2.14. */
static int32_t apply(int32_t x, int32_t a, int32_t y, int32_t b)
{
    return limit16(x * a / 16384 + y * b / 16384);
}

/* Adds the points of a glyph, moved by the 2.14 matrix and the offset, to the outline. */
static bool add_glyph(tt_font_t *font, uint32_t glyph, const int32_t matrix[4], int32_t dx,
                      int32_t dy, outline_t *outline, unsigned depth)
{
    uint32_t at, length;
    if (!glyph_data(font, glyph, &at, &length))
        return false;
    if (!length)
        return true;
    int32_t contours = i16(font, at);
    if (contours >= 0)
    {
        uint32_t first = outline->points;
        if (outline->contours + (uint32_t)contours > font->end_limit)
            return false;
        uint32_t count = 0;
        for (int32_t i = 0; i < contours; ++i)
        {
            uint32_t end = u16(font, at + 10 + 2 * (uint32_t)i) + 1;
            if (end < count)
                return false;
            count = end;
            font->ends[outline->contours + (uint32_t)i] = (uint16_t)(first + end);
        }
        if (first + count > font->point_limit)
            return false;
        uint32_t cursor = at + 10 + 2 * (uint32_t)contours;
        cursor += 2 + u16(font, cursor);
        /* Flags, then the x and y deltas; a point keeps its flag in x, then in y, until the
           coordinates replace it. */
        point_t *points = font->points + first;
        for (uint32_t i = 0; i < count;)
        {
            uint32_t flag = u8(font, cursor++), repeat = flag & 8 ? u8(font, cursor++) + 1 : 1;
            for (; repeat && i < count; --repeat)
            {
                points[i].on = flag & 1;
                points[i++].x = (int32_t)flag;
            }
        }
        int32_t value = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t flag = (uint32_t)points[i].x;
            if (flag & 2)
                value += flag & 16 ? (int32_t)u8(font, cursor++) : -(int32_t)u8(font, cursor++);
            else if (!(flag & 16))
            {
                value += i16(font, cursor);
                cursor += 2;
            }
            value = limit16(value);
            points[i].y = (int32_t)flag;
            points[i].x = value;
        }
        value = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t flag = (uint32_t)points[i].y;
            if (flag & 4)
                value += flag & 32 ? (int32_t)u8(font, cursor++) : -(int32_t)u8(font, cursor++);
            else if (!(flag & 32))
            {
                value += i16(font, cursor);
                cursor += 2;
            }
            value = limit16(value);
            int32_t x = points[i].x, y = value;
            points[i].x = limit16(apply(x, matrix[0], y, matrix[2]) + dx);
            points[i].y = limit16(apply(x, matrix[1], y, matrix[3]) + dy);
        }
        if (cursor > at + length)
            return false;
        outline->points += count;
        outline->contours += (uint32_t)contours;
        return true;
    }
    if (depth >= DEPTH_LIMIT)
        return false;
    uint32_t cursor = at + 10, flags;
    do
    {
        if (++outline->components > COMPONENT_LIMIT)
            return false;
        flags = u16(font, cursor);
        uint32_t component = u16(font, cursor + 2);
        cursor += 4;
        int32_t a, b;
        if (flags & 1)
        {
            a = i16(font, cursor);
            b = i16(font, cursor + 2);
            cursor += 4;
        }
        else
        {
            a = (int8_t)u8(font, cursor);
            b = (int8_t)u8(font, cursor + 1);
            cursor += 2;
        }
        int32_t local[4] = {16384, 0, 0, 16384};
        if (flags & 8)
        {
            local[0] = local[3] = i16(font, cursor);
            cursor += 2;
        }
        else if (flags & 0x40)
        {
            local[0] = i16(font, cursor);
            local[3] = i16(font, cursor + 2);
            cursor += 4;
        }
        else if (flags & 0x80)
        {
            local[0] = i16(font, cursor);
            local[1] = i16(font, cursor + 2);
            local[2] = i16(font, cursor + 4);
            local[3] = i16(font, cursor + 6);
            cursor += 8;
        }
        /* Point-matched components are rare; they keep their place. */
        int32_t offset_x = flags & 2 ? a : 0, offset_y = flags & 2 ? b : 0;
        int32_t combined[4] = {apply(matrix[0], local[0], matrix[2], local[1]),
                               apply(matrix[1], local[0], matrix[3], local[1]),
                               apply(matrix[0], local[2], matrix[2], local[3]),
                               apply(matrix[1], local[2], matrix[3], local[3])};
        int32_t moved_x = limit16(apply(offset_x, matrix[0], offset_y, matrix[2]) + dx);
        int32_t moved_y = limit16(apply(offset_x, matrix[1], offset_y, matrix[3]) + dy);
        if (!add_glyph(font, component, combined, moved_x, moved_y, outline, depth + 1))
            return false;
    } while (flags & 0x20);
    return true;
}

/* Rasterizing */

typedef struct
{
    int32_t *cells; /* stride per row */
    int32_t stride;
    int32_t width;
    int32_t height;
} raster_t;

static int32_t clamp(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : value > high ? high : value;
}

/* A line in 1/64 pixel inside the picture. A cell gets the change of the area right of the
   line from the cell before; 64 times the height covered in the row is a whole pixel. */
static void line(raster_t *r, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    x0 = clamp(x0, 0, r->width * 64);
    x1 = clamp(x1, 0, r->width * 64);
    y0 = clamp(y0, 0, r->height * 64);
    y1 = clamp(y1, 0, r->height * 64);
    if (y0 == y1)
        return;
    int32_t direction = 1;
    if (y0 > y1)
    {
        int32_t t = x0;
        x0 = x1;
        x1 = t;
        t = y0;
        y0 = y1;
        y1 = t;
        direction = -1;
    }
    int32_t dx = x1 - x0, dy = y1 - y0;
    for (int32_t row = y0 >> 6; row * 64 < y1 && row < r->height; ++row)
    {
        int32_t top = row * 64 > y0 ? row * 64 : y0,
                bottom = row * 64 + 64 < y1 ? row * 64 + 64 : y1;
        int32_t xa = x0 + dx * (top - y0) / dy, xb = x0 + dx * (bottom - y0) / dy;
        int32_t d = (bottom - top) * direction;
        int32_t lo = xa < xb ? xa : xb, hi = xa < xb ? xb : xa;
        int32_t *cells = r->cells + row * r->stride;
        int32_t c0 = lo >> 6, c1 = (hi + 63) >> 6;
        if (c1 <= c0 + 1)
        {
            int32_t middle = ((xa + xb) >> 1) - (c0 << 6);
            cells[c0] += d * (64 - middle);
            cells[c0 + 1] += d * middle;
            continue;
        }
        /* The line crosses cells c0 to c1 - 1; each area is right of the line in its cell. */
        int32_t w = hi - lo, previous = 0;
        for (int32_t c = c0; c < c1; ++c)
        {
            int32_t area;
            if (c == c0)
                area = (64 - (lo - (c0 << 6))) * (64 - (lo - (c0 << 6))) / (2 * w);
            else if (c == c1 - 1)
                area = 64 - (hi - (c << 6)) * (hi - (c << 6)) / (2 * w);
            else
                area = 64 * ((c << 6) + 32 - lo) / w;
            cells[c] += d * (area - previous);
            previous = area;
        }
        cells[c1] += d * (64 - previous);
    }
}

static void curve(raster_t *r, point_t from, point_t control, point_t to)
{
    int32_t ex = from.x - 2 * control.x + to.x, ey = from.y - 2 * control.y + to.y;
    int32_t deviation = (ex < 0 ? -ex : ex) + (ey < 0 ? -ey : ey);
    int32_t steps = 1;
    while (steps < CURVE_STEPS && 25 * steps * steps < deviation)
        ++steps;
    int32_t square = steps * steps;
    point_t previous = from;
    for (int32_t i = 1; i <= steps; ++i)
    {
        int32_t a = (steps - i) * (steps - i), b = 2 * i * (steps - i), c = i * i;
        point_t next = {(a * from.x + b * control.x + c * to.x) / square,
                        (a * from.y + b * control.y + c * to.y) / square, true};
        line(r, previous.x, previous.y, next.x, next.y);
        previous = next;
    }
}

static point_t middle(point_t a, point_t b)
{
    return (point_t){(a.x + b.x) / 2, (a.y + b.y) / 2, true};
}

/* Walks one contour; off-curve points between two others imply an on-curve point midway. */
static void contour(raster_t *r, const point_t *p, uint32_t n)
{
    if (n < 2)
        return;
    uint32_t first = 0;
    while (first < n && !p[first].on)
        ++first;
    point_t start;
    uint32_t begin, count;
    if (first < n)
    {
        start = p[first];
        begin = first + 1;
        count = n - 1;
    }
    else
    {
        start = middle(p[n - 1], p[0]);
        begin = 0;
        count = n;
    }
    point_t current = start, control = start;
    bool pending = false;
    for (uint32_t k = 0; k < count; ++k)
    {
        point_t q = p[(begin + k) % n];
        if (q.on)
        {
            if (pending)
                curve(r, current, control, q);
            else
                line(r, current.x, current.y, q.x, q.y);
            current = q;
            pending = false;
        }
        else
        {
            if (pending)
            {
                point_t m = middle(control, q);
                curve(r, current, control, m);
                current = m;
            }
            control = q;
            pending = true;
        }
    }
    if (pending)
        curve(r, current, control, start);
    else
        line(r, current.x, current.y, start.x, start.y);
}

static tt_picture_t *draw(tt_font_t *font, uint32_t glyph, int32_t size)
{
    static const int32_t identity[4] = {16384, 0, 0, 16384};
    outline_t outline = {0, 0, 0};
    if (!add_glyph(font, glyph, identity, 0, 0, &outline, 0) || !outline.points)
        return zeroed(sizeof(tt_picture_t));
    point_t *points = font->points;
    int32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
    for (uint32_t i = 0; i < outline.points; ++i)
    {
        points[i].x = points[i].x * size / font->units;
        points[i].y = -points[i].y * size / font->units;
        if (!i || points[i].x < min_x)
            min_x = points[i].x;
        if (!i || points[i].x > max_x)
            max_x = points[i].x;
        if (!i || points[i].y < min_y)
            min_y = points[i].y;
        if (!i || points[i].y > max_y)
            max_y = points[i].y;
    }
    int32_t left = min_x >> 6, top = min_y >> 6;
    int32_t width = ((max_x + 63) >> 6) - left, height = ((max_y + 63) >> 6) - top;
    if (width <= 0 || height <= 0 || width > SIDE_LIMIT || height > SIDE_LIMIT)
        return zeroed(sizeof(tt_picture_t));
    raster_t r = {zeroed((uint32_t)((width + 2) * height) * sizeof(int32_t)), width + 2, width,
                  height};
    tt_picture_t *picture = heap_alloc(sizeof(tt_picture_t) + (uint32_t)(width * height));
    if (!r.cells || !picture)
    {
        heap_free(r.cells);
        heap_free(picture);
        return 0;
    }
    for (uint32_t i = 0; i < outline.points; ++i)
    {
        points[i].x -= left * 64;
        points[i].y -= top * 64;
    }
    uint32_t start = 0;
    for (uint32_t c = 0; c < outline.contours; ++c)
    {
        uint32_t end = font->ends[c];
        if (end > start && end <= outline.points)
            contour(&r, points + start, end - start);
        start = end;
    }
    picture->left = (int16_t)left;
    picture->top = (int16_t)top;
    picture->width = (uint16_t)width;
    picture->height = (uint16_t)height;
    for (int32_t y = 0; y < height; ++y)
    {
        int32_t sum = 0;
        for (int32_t x = 0; x < width; ++x)
        {
            sum += r.cells[y * r.stride + x];
            int32_t coverage = sum < 0 ? -sum : sum;
            coverage = coverage > 4096 ? 4096 : coverage;
            picture->alpha[y * width + x] = (uint8_t)((coverage * 255 + 2048) >> 12);
        }
    }
    heap_free(r.cells);
    return picture;
}

const tt_picture_t *tt_render(tt_font_t *font, uint32_t glyph, int32_t size)
{
    size = clamp_size(size);
    uint32_t slot = (glyph * 2654435761u ^ (uint32_t)size * 40503u) & (SLOTS - 1);
    while (font->slots[slot].picture)
    {
        if (font->slots[slot].glyph == glyph && font->slots[slot].size == size)
            return font->slots[slot].picture;
        slot = (slot + 1) & (SLOTS - 1);
    }
    if (cached > CACHE_BYTES || font->used >= SLOTS * 3 / 4)
    {
        bool all = cached > CACHE_BYTES;
        for (unsigned i = 0; i < FONT_LIMIT; ++i)
            if (fonts[i] && (all || fonts[i] == font))
                forget(fonts[i]);
        slot = (glyph * 2654435761u ^ (uint32_t)size * 40503u) & (SLOTS - 1);
    }
    tt_picture_t *picture = draw(font, glyph, size);
    if (!picture)
        return 0;
    font->slots[slot] = (slot_t){glyph, size, picture};
    uint32_t bytes = sizeof(tt_picture_t) + (uint32_t)picture->width * picture->height;
    ++font->used;
    font->bytes += bytes;
    cached += bytes;
    return picture;
}
