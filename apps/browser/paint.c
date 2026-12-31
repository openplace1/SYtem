#include "browser/engine.h"
#include "lib/heap.h"

/* Painting the boxes into pixels: backgrounds, borders, text, list markers and form fields.
   Boxes are painted in the order of the tree, but floats come after the flow around them and
   positioned boxes after that, each painted whole. There is no z-index. A box with a transform
   is painted whole too: moved, or into a picture of its own that is turned and scaled onto the
   page. */

#define DEFER_LIMIT 4096u
#define PICTURE_LIMIT (1024u * 1024u) /* pixels of a transformed box's picture */
#define UNSEEN_OPACITY 10             /* thousandths: boxes this faint are not painted */

typedef struct
{
    int32_t x0;
    int32_t y0;
    int32_t x1;
    int32_t y1;
} area_t;

picture_of_t paint_picture;
picture_of_t paint_background;
picture_of_t paint_mask;
const picture_t *(*paint_frame)(const node_t *iframe);
const picture_t *(*paint_video)(const node_t *video);
void (*paint_video_draw)(const canvas_t *canvas, const picture_t *picture, const int32_t clip[4], int32_t x,
                         int32_t y, int32_t w, int32_t h);
int32_t (*paint_video_progress)(const node_t *video, bool *playing);

static const canvas_t *canvas;
static int32_t opacity = 1000; /* thousandths, of the boxes being painted */
static box_t *floats[DEFER_LIMIT];
static unsigned float_count;
static box_t *positioned[DEFER_LIMIT];
static unsigned positioned_count;
static const box_t *propagated; /* the body whose background the canvas took */
static const box_t *transforming; /* the box painted into its own picture or moved */
static area_t limit;              /* where boxes painted alone may draw */
static const box_t *fixing;       /* the fixed box being painted where the window shows it */
static const box_t *scrolling;    /* the box whose content is painted moved by its scrolling */
static int32_t scrolling_opacity; /* the opacity there */
static const box_t *masking;      /* the box painted into a picture for its mask-image */

static int32_t larger(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

static int32_t smaller(int32_t a, int32_t b)
{
    return a < b ? a : b;
}

static area_t meet(area_t a, area_t b)
{
    return (area_t){larger(a.x0, b.x0), larger(a.y0, b.y0), smaller(a.x1, b.x1),
                    smaller(a.y1, b.y1)};
}

/* Pixels */

static uint32_t mix(uint32_t under, uint32_t over, uint32_t alpha)
{
    if (alpha >= 255)
        return over & 0xFFFFFFu;
    uint32_t keep = 255 - alpha;
    uint32_t rb = (over & 0xFF00FFu) * alpha + (under & 0xFF00FFu) * keep;
    uint32_t g = (over & 0x00FF00u) * alpha + (under & 0x00FF00u) * keep;
    rb = (rb + 0x800080u + (rb >> 8 & 0xFF00FFu)) >> 8 & 0xFF00FFu;
    g = (g + 0x8000u + (g >> 8 & 0xFF00u)) >> 8 & 0xFF00u;
    return rb | g;
}

static uint32_t alpha_of(uint32_t color)
{
    uint32_t alpha = color >> 24;
    return opacity < 1000 ? alpha * (uint32_t)opacity / 1000 : alpha;
}

static void fill(const area_t *clip, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t color)
{
    uint32_t alpha = alpha_of(color);
    if (!alpha || w <= 0 || h <= 0)
        return;
    int32_t x0 = larger(x, clip->x0), y0 = larger(y, clip->y0);
    int32_t x1 = smaller(x + w, clip->x1), y1 = smaller(y + h, clip->y1);
    if (x0 >= x1 || y0 >= y1)
        return;
    for (int32_t py = y0; py < y1; ++py)
    {
        uint32_t *row =
            canvas->pixels + (py - canvas->scroll_y) * canvas->stride + (x0 - canvas->scroll_x);
        if (alpha >= 255)
            for (int32_t i = 0; i < x1 - x0; ++i)
                row[i] = color & 0xFFFFFFu;
        else
            for (int32_t i = 0; i < x1 - x0; ++i)
                row[i] = mix(row[i], color, alpha);
    }
}

static void put(const area_t *clip, int32_t x, int32_t y, uint32_t color, uint32_t coverage)
{
    if (x < clip->x0 || x >= clip->x1 || y < clip->y0 || y >= clip->y1 || !coverage)
        return;
    uint32_t *pixel =
        canvas->pixels + (y - canvas->scroll_y) * canvas->stride + (x - canvas->scroll_x);
    *pixel = mix(*pixel, color, alpha_of(color) * coverage / 255);
}

/* Shapes: rectangles with rounded corners, drawn with smooth edges */

typedef struct
{
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    int32_t rx[4]; /* corners from the top left clockwise */
    int32_t ry[4];
    bool round;
} shape_t;

static uint32_t root_of(uint32_t value)
{
    uint32_t root = 0, bit = 1u << 30;
    while (bit > value)
        bit >>= 2;
    while (bit)
    {
        if (value >= root + bit)
        {
            value -= root + bit;
            root = (root >> 1) + bit;
        }
        else
            root >>= 1;
        bit >>= 2;
    }
    return root;
}

/* The radii of a box's corners, made smaller together when they do not fit, as CSS says. */
static shape_t shape_of(const style_t *s, int32_t x, int32_t y, int32_t w, int32_t h)
{
    shape_t shape = {x, y, w, h, {0}, {0}, false};
    if (w <= 0 || h <= 0)
        return shape;
    for (unsigned i = 0; i < 4; ++i)
    {
        shape.rx[i] = larger(length_of(&s->radius[i], w), 0);
        shape.ry[i] = larger(length_of(&s->radius_y[i], h), 0);
        if (!shape.rx[i] || !shape.ry[i])
            shape.rx[i] = shape.ry[i] = 0;
        shape.round = shape.round || shape.rx[i];
    }
    if (!shape.round)
        return shape;
    /* The smallest of side / sum of its radii, in 1/4096 */
    int32_t factor = 4096;
    int32_t sums[4] = {shape.rx[0] + shape.rx[1], shape.ry[1] + shape.ry[2],
                       shape.rx[2] + shape.rx[3], shape.ry[3] + shape.ry[0]};
    int32_t sides[4] = {w, h, w, h};
    for (unsigned i = 0; i < 4; ++i)
        if (sums[i] > sides[i])
            factor = smaller(factor, smaller(sides[i], 400000) * 4096 / sums[i]);
    if (factor < 4096)
        for (unsigned i = 0; i < 4; ++i)
        {
            shape.rx[i] = shape.rx[i] * factor / 4096;
            shape.ry[i] = shape.ry[i] * factor / 4096;
        }
    return shape;
}

/* A shape grown by an amount on every side, or made smaller when it is negative; rounded
   corners keep their centers. */
static shape_t grow_shape(const shape_t *s, int32_t top, int32_t right, int32_t bottom,
                          int32_t left)
{
    shape_t g = {s->x - left, s->y - top, s->w + left + right, s->h + top + bottom, {0},
                 {0},         false};
    for (unsigned i = 0; i < 4; ++i)
    {
        if (!s->rx[i])
            continue;
        int32_t across = i == 0 || i == 3 ? left : right, down = i < 2 ? top : bottom;
        g.rx[i] = larger(s->rx[i] + across, 0);
        g.ry[i] = larger(s->ry[i] + down, 0);
        if (!g.rx[i] || !g.ry[i])
            g.rx[i] = g.ry[i] = 0;
        g.round = g.round || g.rx[i];
    }
    return g;
}

/* The corner a pixel is in, with the center of its curve; -1 in the straight part. */
static int corner_at(const shape_t *s, int32_t px, int32_t py, int32_t *cx, int32_t *cy)
{
    if (px < s->x + s->rx[0] && py < s->y + s->ry[0])
        return *cx = s->x + s->rx[0], *cy = s->y + s->ry[0], 0;
    if (px >= s->x + s->w - s->rx[1] && py < s->y + s->ry[1])
        return *cx = s->x + s->w - s->rx[1], *cy = s->y + s->ry[1], 1;
    if (px >= s->x + s->w - s->rx[2] && py >= s->y + s->h - s->ry[2])
        return *cx = s->x + s->w - s->rx[2], *cy = s->y + s->h - s->ry[2], 2;
    if (px < s->x + s->rx[3] && py >= s->y + s->h - s->ry[3])
        return *cx = s->x + s->rx[3], *cy = s->y + s->h - s->ry[3], 3;
    return -1;
}

/* How much of a pixel the shape covers, 0 to 255, from 16 samples in the corners. */
static uint32_t coverage(const shape_t *s, int32_t px, int32_t py)
{
    if (px < s->x || py < s->y || px >= s->x + s->w || py >= s->y + s->h)
        return 0;
    int32_t cx, cy;
    int corner = s->round ? corner_at(s, px, py, &cx, &cy) : -1;
    if (corner < 0)
        return 255;
    int64_t rx = s->rx[corner], ry = s->ry[corner];
    int64_t limit = rx * ry * 8;
    limit *= limit;
    /* A pixel whose four corners are all inside the curve, or all outside, needs no samples */
    int64_t x0 = (int64_t)(px - cx) * 8, y0 = (int64_t)(py - cy) * 8;
    int64_t xa = x0 * x0 * ry * ry, xb = (x0 + 8) * (x0 + 8) * ry * ry;
    int64_t ya = y0 * y0 * rx * rx, yb = (y0 + 8) * (y0 + 8) * rx * rx;
    unsigned corners = (xa + ya <= limit) + (xa + yb <= limit) + (xb + ya <= limit) + (xb + yb <= limit);
    if (corners == 4)
        return 255;
    if (corners == 0 && rx > 2 && ry > 2)
        return 0;
    uint32_t inside = 0;
    for (int32_t sy = 0; sy < 4; ++sy)
    {
        int64_t dy = (int64_t)(py - cy) * 8 + sy * 2 + 1;
        int64_t yy = dy * dy * rx * rx;
        for (int32_t sx = 0; sx < 4; ++sx)
        {
            int64_t dx = (int64_t)(px - cx) * 8 + sx * 2 + 1;
            inside += dx * dx * ry * ry + yy <= limit;
        }
    }
    return inside * 255 / 16;
}

/* Rows of a shape where a corner may cut the pixels: the others are covered from side to side. */
static bool curved_row(const shape_t *s, int32_t py)
{
    return s->round && (py < s->y + larger(s->ry[0], s->ry[1]) ||
                        py >= s->y + s->h - larger(s->ry[2], s->ry[3]));
}

static void put_alpha(int32_t px, int32_t py, uint32_t color, uint32_t alpha)
{
    if (!alpha)
        return;
    uint32_t *pixel =
        canvas->pixels + (py - canvas->scroll_y) * canvas->stride + (px - canvas->scroll_x);
    *pixel = mix(*pixel, color, alpha);
}

/* Fills a shape with a color, leaving out the inner shape if there is one: borders. side
   colors, when given, color each part by the side it is nearest to. */
static void fill_shape(const area_t *clip, const shape_t *s, const shape_t *hole, uint32_t color,
                       const uint32_t *side_colors, const int16_t *widths)
{
    if (!s->round && !hole && !side_colors)
    {
        fill(clip, s->x, s->y, s->w, s->h, color);
        return;
    }
    int32_t x0 = larger(s->x, clip->x0), y0 = larger(s->y, clip->y0);
    int32_t x1 = smaller(s->x + s->w, clip->x1), y1 = smaller(s->y + s->h, clip->y1);
    for (int32_t py = y0; py < y1; ++py)
    {
        bool curved = curved_row(s, py) ||
                      (hole && (curved_row(hole, py) || py < hole->y || py >= hole->y + hole->h));
        int32_t hole0 = hole ? hole->x : 0, hole1 = hole ? hole->x + hole->w : 0;
        for (int32_t px = x0; px < x1; ++px)
        {
            if (hole && !curved && px >= hole0 + hole->rx[0] + hole->rx[3] &&
                px < hole1 - hole->rx[1] - hole->rx[2])
            {
                px = hole1 - hole->rx[1] - hole->rx[2] - 1;
                continue;
            }
            uint32_t cover = curved || px < s->x + s->rx[0] + s->rx[3] ||
                                     px >= s->x + s->w - s->rx[1] - s->rx[2] || hole
                                 ? coverage(s, px, py)
                                 : 255;
            if (hole && cover)
            {
                uint32_t inner = coverage(hole, px, py);
                cover = cover > inner ? cover - inner : 0;
            }
            if (!cover)
                continue;
            uint32_t c = color;
            if (side_colors)
            {
                /* The side: the band it is in, split along the diagonals in the corners */
                int32_t top = py - s->y, bottom = s->y + s->h - 1 - py, left = px - s->x,
                        right = s->x + s->w - 1 - px;
                int32_t wt = larger(widths[TOP], 1), wr = larger(widths[RIGHT], 1),
                        wb = larger(widths[BOTTOM], 1), wl = larger(widths[LEFT], 1);
                int side = TOP;
                int32_t best = top * wl * wr * wb;
                if (right * wt * wl * wb < best)
                    best = right * wt * wl * wb, side = RIGHT;
                if (bottom * wt * wl * wr < best)
                    best = bottom * wt * wl * wr, side = BOTTOM;
                if (left * wt * wr * wb < best)
                    side = LEFT;
                c = side_colors[side];
            }
            put_alpha(px, py, c, alpha_of(c) * cover / 255);
        }
    }
}

/* Shadows: a shape blurred into its surroundings. The signed distance of a pixel from the edge
   of the shape, in half pixels, positive outside. */
static int32_t distance_to(const shape_t *s, int32_t px, int32_t py)
{
    int32_t x = 2 * px + 1, y = 2 * py + 1;
    int32_t left = 2 * s->x, top = 2 * s->y, right = 2 * (s->x + s->w), bottom = 2 * (s->y + s->h);
    for (unsigned i = 0; s->round && i < 4; ++i)
    {
        int32_t r = s->rx[i] + s->ry[i]; /* twice the mean radius, in half pixels */
        if (!r)
            continue;
        int32_t cx = i == 0 || i == 3 ? left + r : right - r;
        int32_t cy = i < 2 ? top + r : bottom - r;
        bool in_x = i == 0 || i == 3 ? x < cx : x >= cx, in_y = i < 2 ? y < cy : y >= cy;
        if (in_x && in_y)
        {
            int32_t dx = smaller(x > cx ? x - cx : cx - x, 30000),
                    dy = smaller(y > cy ? y - cy : cy - y, 30000);
            return (int32_t)root_of((uint32_t)(dx * dx + dy * dy)) - r;
        }
    }
    return larger(larger(left - x, x - right), larger(top - y, y - bottom));
}

/* How much of the blurred shape is at a distance, 0 to 255: half at the edge, none blur pixels
   out. */
static uint32_t blurred(int32_t distance, int32_t blur)
{
    if (!blur)
        return distance <= 0 ? 255 : 0;
    int32_t t = (2 * blur - distance) * 256 / (4 * blur); /* 0 outside to 256 inside */
    if (t <= 0)
        return 0;
    if (t >= 256)
        return 255;
    return (uint32_t)(t * t * (768 - 2 * t) / 65536); /* smooth at both ends */
}

static void outer_shadow(const area_t *clip, const shape_t *box, const shadow_t *shadow)
{
    shape_t s = grow_shape(box, shadow->spread, shadow->spread, shadow->spread, shadow->spread);
    s.x += shadow->x;
    s.y += shadow->y;
    if (s.w <= 0 || s.h <= 0)
        return;
    int32_t blur = shadow->blur;
    int32_t x0 = larger(s.x - blur, clip->x0), y0 = larger(s.y - blur, clip->y0);
    int32_t x1 = smaller(s.x + s.w + blur, clip->x1), y1 = smaller(s.y + s.h + blur, clip->y1);
    for (int32_t py = y0; py < y1; ++py)
    {
        /* The box hides the shadow under it: rows across it skip its straight part. */
        bool across = py >= box->y && py < box->y + box->h && !curved_row(box, py);
        int32_t skip0 = box->x + box->rx[0] + box->rx[3],
                skip1 = box->x + box->w - box->rx[1] - box->rx[2];
        for (int32_t px = x0; px < x1; ++px)
        {
            if (across && px >= skip0 && px < skip1)
            {
                px = skip1 - 1;
                continue;
            }
            uint32_t under = coverage(box, px, py);
            if (under == 255)
                continue;
            uint32_t a = blurred(distance_to(&s, px, py), blur);
            if (a)
                put_alpha(px, py, shadow->color,
                          alpha_of(shadow->color) * a / 255 * (255 - under) / 255);
        }
    }
}

static void inner_shadow(const area_t *clip, const shape_t *inside, const shadow_t *shadow)
{
    shape_t hole =
        grow_shape(inside, -shadow->spread, -shadow->spread, -shadow->spread, -shadow->spread);
    hole.x += shadow->x;
    hole.y += shadow->y;
    int32_t blur = shadow->blur;
    int32_t x0 = larger(inside->x, clip->x0), y0 = larger(inside->y, clip->y0);
    int32_t x1 = smaller(inside->x + inside->w, clip->x1),
            y1 = smaller(inside->y + inside->h, clip->y1);
    for (int32_t py = y0; py < y1; ++py)
    {
        /* Deep inside the hole there is no shadow. */
        bool middle = py >= hole.y + blur + larger(hole.ry[0], hole.ry[1]) &&
                      py < hole.y + hole.h - blur - larger(hole.ry[2], hole.ry[3]);
        int32_t skip0 = hole.x + blur + larger(hole.rx[0], hole.rx[3]),
                skip1 = hole.x + hole.w - blur - larger(hole.rx[1], hole.rx[2]);
        for (int32_t px = x0; px < x1; ++px)
        {
            if (middle && px >= skip0 && px < skip1)
            {
                px = skip1 - 1;
                continue;
            }
            uint32_t cover = coverage(inside, px, py);
            if (!cover)
                continue;
            uint32_t a =
                hole.w > 0 && hole.h > 0 ? 255 - blurred(distance_to(&hole, px, py), blur) : 255;
            if (a)
                put_alpha(px, py, shadow->color, alpha_of(shadow->color) * a / 255 * cover / 255);
        }
    }
}

/* Gradients */

#define RAMP_SIZE 1024

static const int16_t sines[91] = {
    0,     286,   572,   857,   1143,  1428,  1713,  1997,  2280,  2563,  2845,  3126,  3406,
    3686,  3964,  4240,  4516,  4790,  5063,  5334,  5604,  5872,  6138,  6402,  6664,  6924,
    7182,  7438,  7692,  7943,  8192,  8438,  8682,  8923,  9162,  9397,  9630,  9860,  10087,
    10311, 10531, 10749, 10963, 11174, 11381, 11585, 11786, 11982, 12176, 12365, 12551, 12733,
    12911, 13085, 13255, 13421, 13583, 13741, 13894, 14044, 14189, 14330, 14466, 14598, 14726,
    14849, 14968, 15082, 15191, 15296, 15396, 15491, 15582, 15668, 15749, 15826, 15897, 15964,
    16026, 16083, 16135, 16182, 16225, 16262, 16294, 16322, 16344, 16362, 16374, 16382, 16384};

/* The sine of an angle in tenths of a degree, in 1/16384. */
static int32_t sine(int32_t tenths)
{
    tenths %= 3600;
    if (tenths < 0)
        tenths += 3600;
    int32_t sign = 1;
    if (tenths >= 1800)
        tenths -= 1800, sign = -1;
    if (tenths > 900)
        tenths = 1800 - tenths;
    int32_t degree = tenths / 10, part = tenths % 10;
    int32_t value =
        sines[degree] + (degree < 90 ? (sines[degree + 1] - sines[degree]) * part / 10 : 0);
    return sign * value;
}

/* An angle in tenths of a degree from a direction, clockwise from up, with a cheap arctangent. */
static int32_t angle_to(int32_t dx, int32_t dy)
{
    int32_t ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    if (!ax && !ay)
        return 0;
    /* atan(z) in tenths of a degree for z = small / big in 1/4096 */
    bool steep = ay > ax;
    int32_t small = steep ? ax : ay, big = steep ? ay : ax;
    int32_t z = smaller(small, 400000) * 4096 / big;
    int32_t a = (z * 450 + z * (4096 - z) / 4096 * 156) / 4096; /* 0 to 450 */
    int32_t from_x = steep ? 900 - a : a; /* angle from the x axis, 0 to 900 */
    /* Clockwise from up: right is 900, down 1800 */
    if (dx >= 0 && dy < 0)
        return 900 - from_x;
    if (dx >= 0)
        return 900 + from_x;
    if (dy >= 0)
        return 2700 - from_x;
    return 2700 + from_x;
}

typedef struct
{
    uint32_t ramp[RAMP_SIZE];
    int32_t start; /* the ramp covers start to start + span along the gradient, in px */
    int32_t span;
} ramp_t;

static uint32_t blend_colors(uint32_t a, uint32_t b, int32_t f) /* f in 1/256 of the way to b */
{
    int32_t aa = (int32_t)(a >> 24), ba = (int32_t)(b >> 24);
    int32_t alpha = aa + (ba - aa) * f / 256;
    if (!alpha)
        return 0;
    uint32_t out = (uint32_t)alpha << 24;
    for (int shift = 0; shift < 24; shift += 8)
    {
        /* premultiplied, so that transparent ends do not darken the colors */
        int32_t ca = (int32_t)(a >> shift & 255) * aa, cb = (int32_t)(b >> shift & 255) * ba;
        int32_t value = (ca + (cb - ca) * f / 256) / alpha;
        out |= (uint32_t)(value < 0 ? 0 : value > 255 ? 255 : value) << shift;
    }
    return out;
}

/* The colors along a gradient line of length px: stop places resolved, made to go forward,
   the missing ones spread out between the others. */
static void make_ramp(const layer_t *layer, int32_t length, ramp_t *ramp)
{
    int32_t places[STOP_LIMIT] = {0};
    unsigned count = layer->stop_count;
    length = larger(length, 1);
    for (unsigned i = 0; i < count; ++i)
    {
        const stop_t *stop = &layer->stops[i];
        places[i] = stop->at.kind == LENGTH_AUTO ? -1000000 : length_of(&stop->at, length);
    }
    if (places[0] == -1000000)
        places[0] = 0;
    if (count > 1 && places[count - 1] == -1000000)
        places[count - 1] = length;
    for (unsigned i = 1; i < count; ++i)
        if (places[i] != -1000000 && places[i] < places[i - 1])
            places[i] = places[i - 1];
    for (unsigned i = 1; i < count; ++i)
        if (places[i] == -1000000)
        {
            unsigned next = i;
            while (places[next] == -1000000)
                ++next;
            if (places[next] < places[i - 1])
                places[next] = places[i - 1];
            for (unsigned k = i; k < next; ++k)
                places[k] = places[i - 1] + (places[next] - places[i - 1]) * (int32_t)(k - i + 1) /
                                                (int32_t)(next - i + 1);
            i = next;
        }
    int32_t first = places[0], last = places[count - 1];
    if (layer->repeating && last > first)
        ramp->start = first, ramp->span = last - first;
    else
        ramp->start = smaller(first, 0), ramp->span = larger(last, length) - ramp->start;
    ramp->span = larger(ramp->span, 1);
    unsigned stop = 0;
    for (int32_t i = 0; i < RAMP_SIZE; ++i)
    {
        /* the place of the entry, in 1/256 px */
        int32_t whole = ramp->span * 256;
        int32_t at = ramp->start * 256 + whole / (RAMP_SIZE - 1) * i +
                     whole % (RAMP_SIZE - 1) * i / (RAMP_SIZE - 1);
        while (stop + 1 < count && places[stop + 1] * 256 <= at)
            ++stop;
        if (stop + 1 >= count || at <= places[stop] * 256)
            ramp->ramp[i] =
                at <= places[0] * 256 ? layer->stops[0].color : layer->stops[stop].color;
        else
        {
            int32_t gap = (places[stop + 1] - places[stop]) * 256;
            int32_t f = gap ? (at - places[stop] * 256) * 256 / gap : 256;
            ramp->ramp[i] = blend_colors(layer->stops[stop].color, layer->stops[stop + 1].color, f);
        }
    }
}

/* The ramp entry for a place along the line in 1/16 px. */
static uint32_t ramp_color(const ramp_t *ramp, bool repeating, int32_t at16)
{
    int32_t from = at16 - ramp->start * 16, span16 = ramp->span * 16;
    if (repeating)
    {
        from %= span16;
        if (from < 0)
            from += span16;
    }
    else if (from <= 0)
        return ramp->ramp[0];
    else if (from >= span16)
        return ramp->ramp[RAMP_SIZE - 1];
    int32_t index = from / span16 * (RAMP_SIZE - 1) + from % span16 * (RAMP_SIZE - 1) / span16;
    return ramp->ramp[index];
}

static ramp_t gradient_ramp;

/* Paints one tile of a gradient layer at x, y of w by h, inside a shape and the clip. */
static void paint_gradient(const area_t *clip, const shape_t *shape, const layer_t *layer,
                           int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0 || !layer->stop_count)
        return;
    int32_t x0 = larger(larger(x, clip->x0), shape->x), y0 = larger(larger(y, clip->y0), shape->y);
    int32_t x1 = smaller(smaller(x + w, clip->x1), shape->x + shape->w),
            y1 = smaller(smaller(y + h, clip->y1), shape->y + shape->h);
    if (x0 >= x1 || y0 >= y1)
        return;
    w = smaller(w, 8192);
    h = smaller(h, 8192);
    ramp_t *ramp = &gradient_ramp;
    int32_t dx = 0, dy = 0, length = 1, cx = 0, cy = 0, rx = 1, ry = 1;
    if (layer->kind == LAYER_LINEAR)
    {
        if (layer->corner)
        {
            /* Toward a corner: perpendicular to the diagonal between the other two */
            int32_t norm = (int32_t)root_of((uint32_t)(w * w + h * h));
            dx = h * 16384 / norm * (layer->corner <= 2 ? 1 : -1);
            dy = w * 16384 / norm * (layer->corner == 2 || layer->corner == 3 ? 1 : -1);
        }
        else
        {
            dx = sine(layer->angle);
            dy = -sine(layer->angle + 900);
        }
        length = ((w * (dx < 0 ? -dx : dx)) + (h * (dy < 0 ? -dy : dy))) / 16384;
        make_ramp(layer, larger(length, 1), ramp);
    }
    else
    {
        cx = length_of(&layer->center[0], w);
        cy = length_of(&layer->center[1], h);
        int32_t near_x = smaller(cx < 0 ? -cx : cx, w - cx < 0 ? cx - w : w - cx),
                far_x = larger(cx < 0 ? -cx : cx, w - cx < 0 ? cx - w : w - cx);
        int32_t near_y = smaller(cy < 0 ? -cy : cy, h - cy < 0 ? cy - h : h - cy),
                far_y = larger(cy < 0 ? -cy : cy, h - cy < 0 ? cy - h : h - cy);
        switch (layer->extent)
        {
        case EXTENT_CLOSEST_SIDE:
            rx = near_x, ry = near_y;
            if (layer->circle)
                rx = ry = smaller(near_x, near_y);
            break;
        case EXTENT_FARTHEST_SIDE:
            rx = far_x, ry = far_y;
            if (layer->circle)
                rx = ry = larger(far_x, far_y);
            break;
        case EXTENT_CLOSEST_CORNER:
            if (layer->circle)
                rx = ry = (int32_t)root_of((uint32_t)(near_x * near_x + near_y * near_y));
            else
                rx = near_x * 23170 / 16384, ry = near_y * 23170 / 16384;
            break;
        case EXTENT_LENGTH:
            rx = length_of(&layer->size[0], w);
            ry = layer->circle ? rx : length_of(&layer->size[1], h);
            break;
        default:
            if (layer->circle)
                rx = ry = (int32_t)root_of((uint32_t)(far_x * far_x + far_y * far_y));
            else
                rx = far_x * 23170 / 16384, ry = far_y * 23170 / 16384;
            break;
        }
        rx = larger(rx, 1);
        ry = larger(ry, 1);
        length = layer->kind == LAYER_CONIC ? 360 : rx;
        make_ramp(layer, length, ramp);
    }
    for (int32_t py = y0; py < y1; ++py)
    {
        bool curved = curved_row(shape, py);
        int32_t hy = 2 * (py - y) + 1 - h; /* twice the place from the middle, in px */
        for (int32_t px = x0; px < x1; ++px)
        {
            uint32_t cover = curved || px < shape->x + shape->rx[0] + shape->rx[3] ||
                                     px >= shape->x + shape->w - shape->rx[1] - shape->rx[2]
                                 ? coverage(shape, px, py)
                                 : 255;
            if (!cover)
                continue;
            int32_t at16;
            if (layer->kind == LAYER_LINEAR)
            {
                int32_t hx = 2 * (px - x) + 1 - w;
                /* the place along the line from its start, in 1/16 px */
                at16 = (hx * dx + hy * dy) / 2048 + length * 8;
            }
            else
            {
                int32_t ex = 2 * (px - x - cx) + 1, ey = 2 * (py - y - cy) + 1;
                if (layer->kind == LAYER_CONIC)
                    at16 = (angle_to(ex, ey) - layer->angle + 3600) % 3600 * 16 / 10;
                else
                {
                    /* the distance in units of the ray, in 1/4096, made a place in 1/16 px */
                    int32_t fx = ex * 2048 / rx, fy = ey * 2048 / ry;
                    fx = fx < -32767 ? -32767 : fx > 32767 ? 32767 : fx;
                    fy = fy < -32767 ? -32767 : fy > 32767 ? 32767 : fy;
                    uint32_t d = root_of((uint32_t)(fx * fx) + (uint32_t)(fy * fy));
                    at16 = (int32_t)d * (rx / 16) + (int32_t)d * (rx % 16) / 16;
                    at16 /= 16;
                }
            }
            uint32_t color = ramp_color(ramp, layer->repeating, at16);
            put_alpha(px, py, color, alpha_of(color) * cover / 255);
        }
    }
}

/* A picture in a box of w by h pixels; one of another size is sampled. A mask, when given, is
   the shape it is cut to. */
static void picture(const area_t *clip, const picture_t *p, int32_t x, int32_t y, int32_t w,
                    int32_t h, const shape_t *mask)
{
    int32_t x0 = larger(x, clip->x0), y0 = larger(y, clip->y0);
    int32_t x1 = smaller(x + w, clip->x1), y1 = smaller(y + h, clip->y1);
    if (x0 >= x1 || y0 >= y1 || !p->width || !p->height)
        return;
    bool exact = p->width == (uint32_t)w && p->height == (uint32_t)h;
    /* Steps through the picture in 1/65536 of its pixels; its sides are at most 32768. */
    uint32_t step_x = (p->width << 16) / (uint32_t)w, step_y = (p->height << 16) / (uint32_t)h;
    for (int32_t py = y0; py < y1; ++py)
    {
        uint32_t sy = exact ? (uint32_t)(py - y) : ((uint32_t)(py - y) * step_y + step_y / 2) >> 16;
        const uint32_t *source = p->pixels + (sy < p->height ? sy : p->height - 1) * p->width;
        uint32_t *row =
            canvas->pixels + (py - canvas->scroll_y) * canvas->stride - canvas->scroll_x;
        for (int32_t px = x0; px < x1; ++px)
        {
            uint32_t sx =
                exact ? (uint32_t)(px - x) : ((uint32_t)(px - x) * step_x + step_x / 2) >> 16;
            uint32_t color = source[sx < p->width ? sx : p->width - 1];
            uint32_t alpha = alpha_of(color);
            if (alpha && mask && mask->round)
                alpha = alpha * coverage(mask, px, py) / 255;
            if (alpha)
                row[px] = mix(row[px], color, alpha);
        }
    }
}

void paint_video_picture(const picture_t *p, const int32_t clip[4], int32_t x, int32_t y, int32_t w, int32_t h)
{
    picture(&(area_t){clip[0], clip[1], clip[2], clip[3]}, p, x, y, w, h, 0);
}

/* A disc or a ring with smooth edges, centred in a square of size pixels. */
static void disc(const area_t *clip, int32_t x, int32_t y, int32_t size, uint32_t color, bool ring)
{
    int32_t r = size * 4, inner = ring ? larger(r - 8 - size / 2, 0) : 0; /* eighths of a pixel */
    int32_t r2 = r * r, inner2 = inner * inner;
    for (int32_t row = 0; row < size; ++row)
        for (int32_t column = 0; column < size; ++column)
        {
            uint32_t covered = 0;
            for (int32_t sy = 0; sy < 4; ++sy)
                for (int32_t sx = 0; sx < 4; ++sx)
                {
                    int32_t dx = column * 8 + sx * 2 + 1 - r, dy = row * 8 + sy * 2 + 1 - r;
                    int32_t d = dx * dx + dy * dy;
                    covered += d <= r2 && (!ring || d >= inner2);
                }
            put(clip, x + column, y + row, color, covered * 255 / 16);
        }
}

/* A line from one point to another, width pixels thick. */
static void stroke(const area_t *clip, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                   int32_t width, uint32_t color)
{
    int32_t dx = x1 - x0, dy = y1 - y0;
    int32_t steps = larger(dx < 0 ? -dx : dx, dy < 0 ? -dy : dy);
    for (int32_t i = 0; i <= steps; ++i)
    {
        int32_t x = steps ? x0 + dx * i / steps : x0, y = steps ? y0 + dy * i / steps : y0;
        fill(clip, x, y, width, width, color);
    }
}

/* Text */

static void glyph(const area_t *clip, const tt_picture_t *picture, int32_t x, int32_t y,
                  uint32_t color)
{
    uint32_t alpha = alpha_of(color);
    int32_t left = x + picture->left, top = y + picture->top;
    int32_t x0 = larger(left, clip->x0), y0 = larger(top, clip->y0);
    int32_t x1 = smaller(left + picture->width, clip->x1),
            y1 = smaller(top + picture->height, clip->y1);
    for (int32_t py = y0; py < y1; ++py)
    {
        uint32_t *row =
            canvas->pixels + (py - canvas->scroll_y) * canvas->stride - canvas->scroll_x;
        const uint8_t *coverage = picture->alpha + (py - top) * picture->width - left;
        for (int32_t px = x0; px < x1; ++px)
        {
            uint32_t a = coverage[px];
            if (!a)
                continue;
            row[px] = mix(row[px], color, alpha >= 255 ? a : a * alpha / 255);
        }
    }
}

/* An emoji in its colors, or in one color for a shadow */
static void emoji_glyph(const area_t *clip, const emoji_picture_t *picture, int32_t x, int32_t y,
                        uint32_t color, bool shadow)
{
    uint32_t alpha = shadow ? alpha_of(color) : alpha_of(0xFF000000u);
    int32_t left = x + picture->left, top = y + picture->top;
    int32_t x0 = larger(left, clip->x0), y0 = larger(top, clip->y0);
    int32_t x1 = smaller(left + picture->width, clip->x1),
            y1 = smaller(top + picture->height, clip->y1);
    for (int32_t py = y0; py < y1; ++py)
    {
        uint32_t *row =
            canvas->pixels + (py - canvas->scroll_y) * canvas->stride - canvas->scroll_x;
        const uint32_t *source = picture->pixels + (py - top) * picture->width - left;
        for (int32_t px = x0; px < x1; ++px)
        {
            uint32_t a = source[px] >> 24;
            if (!a)
                continue;
            row[px] = mix(row[px], shadow ? color : source[px], alpha >= 255 ? a : a * alpha / 255);
        }
    }
}

static bool shadow_text; /* draw_text draws a text-shadow */

static int32_t draw_text(const area_t *clip, const style_t *style, int32_t x64, int32_t baseline,
                         const char *text, uint32_t length, uint32_t color)
{
    tt_font_t *font = font_of(style);
    if (!font)
        return x64 + (int32_t)length * style->font_size / 2;
    int32_t size = style->font_size;
    const char *p = text, *end = text + length;
    while (p < end)
    {
        uint32_t found;
        uint32_t character = font_next(&p, end, &found);
        if (found)
        {
            const emoji_picture_t *picture =
                x64 >> 6 < clip->x1 ? emoji_render(found, size) : 0;
            if (picture)
                emoji_glyph(clip, picture, (x64 + 32) >> 6, baseline, color, shadow_text);
            x64 += emoji_advance(found, size) + style->letter_spacing;
            continue;
        }
        if (font_invisible(character))
            continue;
        if (character == 0xA0)
            character = ' ';
        if (character != ' ' && x64 >> 6 < clip->x1)
        {
            tt_font_t *used;
            uint32_t index = font_glyph(font, character, &used);
            const tt_picture_t *picture = tt_render(used, index, size);
            if (picture)
                glyph(clip, picture, (x64 + 32) >> 6, baseline, color);
        }
        x64 += font_advance(font, size, character) + style->letter_spacing;
    }
    return x64;
}

int32_t paint_text(const canvas_t *target, const style_t *style, int32_t x64, int32_t baseline,
                   const char *text, uint32_t length, uint32_t color)
{
    canvas = target;
    area_t clip = {target->scroll_x, target->scroll_y, target->scroll_x + target->width,
                   target->scroll_y + target->height};
    return draw_text(&clip, style, x64, baseline, text, length, color | 0xFF000000u);
}

static void decorations(const area_t *clip, const style_t *s, int32_t x, int32_t w,
                        int32_t baseline)
{
    if (!s->decoration || w <= 0)
        return;
    int32_t em = s->font_size >> 6, thick = larger(em / 14, 1);
    int32_t ascent, descent;
    font_metrics(s, &ascent, &descent);
    uint32_t color = s->decoration_color;
    if (s->decoration & DECORATION_UNDERLINE)
        fill(clip, x, baseline + larger(em / 10, 1), w, thick, color);
    if (s->decoration & DECORATION_OVERLINE)
        fill(clip, x, baseline - ((ascent + 32) >> 6), w, thick, color);
    if (s->decoration & DECORATION_THROUGH)
        fill(clip, x, baseline - em * 3 / 10, w, thick, color);
}

/* Backgrounds and borders */

static void border_side(const area_t *clip, uint8_t kind, int32_t x, int32_t y, int32_t w,
                        int32_t h, uint32_t color, bool across)
{
    if (w <= 0 || h <= 0)
        return;
    int32_t thick = across ? h : w, length = across ? w : h;
    switch (kind)
    {
    case BORDER_DOUBLE:
        if (thick >= 3)
        {
            int32_t part = (thick + 1) / 3;
            if (across)
            {
                fill(clip, x, y, w, part, color);
                fill(clip, x, y + h - part, w, part, color);
            }
            else
            {
                fill(clip, x, y, part, h, color);
                fill(clip, x + w - part, y, part, h, color);
            }
            return;
        }
        break;
    case BORDER_DOTTED:
    case BORDER_DASHED:
    {
        int32_t dash = kind == BORDER_DOTTED ? thick : larger(thick * 3, 3);
        for (int32_t at = 0; at < length; at += dash * 2)
        {
            int32_t part = smaller(dash, length - at);
            if (across)
                fill(clip, x + at, y, part, h, color);
            else
                fill(clip, x, y + at, w, part, color);
        }
        return;
    }
    default:
        break;
    }
    fill(clip, x, y, w, h, color);
}

static void borders(const area_t *clip, const style_t *s, int32_t x, int32_t y, int32_t w,
                    int32_t h, const int16_t *width, bool left_edge, bool right_edge)
{
    int32_t top = s->border_style[TOP] ? width[TOP] : 0,
            bottom = s->border_style[BOTTOM] ? width[BOTTOM] : 0;
    int32_t left = left_edge && s->border_style[LEFT] ? width[LEFT] : 0;
    int32_t right = right_edge && s->border_style[RIGHT] ? width[RIGHT] : 0;
    if (top)
        border_side(clip, s->border_style[TOP], x, y, w, top, s->border_color[TOP], true);
    if (bottom)
        border_side(clip, s->border_style[BOTTOM], x, y + h - bottom, w, bottom,
                    s->border_color[BOTTOM], true);
    if (left)
        border_side(clip, s->border_style[LEFT], x, y + top, left, h - top - bottom,
                    s->border_color[LEFT], false);
    if (right)
        border_side(clip, s->border_style[RIGHT], x + w - right, y + top, right, h - top - bottom,
                    s->border_color[RIGHT], false);
}

/* The layers of background-image, the bottom one first. Each is laid in tiles from its place
   in the padding box, as background-size and background-repeat say, and cut to the shape. */
/* a * b / c for sides of pictures and boxes, all positive; close when the product is large. */
static int32_t scale_side(int32_t a, int32_t b, int32_t c)
{
    uint64_t n = (uint64_t)(uint32_t)a * (uint32_t)b;
    uint32_t d = (uint32_t)c;
    while (n > 0xFFFFFFFFu && d > 1)
        n >>= 1, d >>= 1;
    return d ? (int32_t)((uint32_t)n / d) : 0;
}

static void background_layers(const area_t *clip, const box_t *b, const shape_t *shape)
{
    const style_t *s = b->style;
    int32_t ax = b->x + b->border[LEFT], ay = b->y + b->border[TOP];
    int32_t aw = b->w - b->border[LEFT] - b->border[RIGHT],
            ah = b->h - b->border[TOP] - b->border[BOTTOM];
    if (aw <= 0 || ah <= 0)
        return;
    area_t inside =
        meet(*clip, (area_t){shape->x, shape->y, shape->x + shape->w, shape->y + shape->h});
    if (inside.x0 >= inside.x1 || inside.y0 >= inside.y1)
        return;
    for (unsigned i = s->layer_count; i-- > 0;)
    {
        const layer_t *layer = &s->layers[i];
        const picture_t *own = 0;
        if (layer->kind == LAYER_URL)
        {
            /* The browser loads the first picture of a box */
            own = layer->url == s->background_image && b->node && paint_background
                      ? paint_background(b->node, 0, 0)
                      : 0;
            if (!own || !own->width || !own->height)
                continue;
        }
        int32_t tw = aw, th = ah;
        if (own)
        {
            int32_t nw = (int32_t)own->width, nh = (int32_t)own->height;
            tw = nw, th = nh;
            if (s->background_size_kind == BACKGROUND_SIZE_COVER ||
                s->background_size_kind == BACKGROUND_SIZE_CONTAIN)
            {
                /* The scale that fits each side, the larger for cover */
                bool by_width = ((int64_t)aw * nh >= (int64_t)ah * nw) ==
                                (s->background_size_kind == BACKGROUND_SIZE_COVER);
                tw = by_width ? aw : scale_side(nw, ah, nh);
                th = by_width ? scale_side(nh, aw, nw) : ah;
            }
            else if (s->background_size_kind == BACKGROUND_SIZE_LENGTH)
            {
                bool w_auto = s->background_size[0].kind == LENGTH_AUTO,
                     h_auto = s->background_size[1].kind == LENGTH_AUTO;
                if (!w_auto)
                    tw = length_of(&s->background_size[0], aw);
                if (!h_auto)
                    th = length_of(&s->background_size[1], ah);
                if (w_auto && !h_auto)
                    tw = scale_side(nw, th, nh);
                else if (h_auto && !w_auto)
                    th = scale_side(nh, tw, nw);
            }
        }
        else if (s->background_size_kind == BACKGROUND_SIZE_LENGTH)
        {
            if (s->background_size[0].kind != LENGTH_AUTO)
                tw = length_of(&s->background_size[0], aw);
            if (s->background_size[1].kind != LENGTH_AUTO)
                th = length_of(&s->background_size[1], ah);
        }
        if (tw <= 0 || th <= 0)
            continue;
        const picture_t *shown = own ? paint_background(b->node, tw, th) : 0;
        if (own && !shown)
            continue;
        int32_t tx = ax + length_of(&s->background_position[0], aw - tw),
                ty = ay + length_of(&s->background_position[1], ah - th);
        int32_t x0 = tx, x1 = tx + tw, y0 = ty, y1 = ty + th;
        if (s->background_repeat & REPEAT_X)
        {
            while (x0 > inside.x0)
                x0 -= tw;
            x1 = inside.x1;
        }
        if (s->background_repeat & REPEAT_Y)
        {
            while (y0 > inside.y0)
                y0 -= th;
            y1 = inside.y1;
        }
        if (x0 < inside.x0 - tw)
            x0 += (inside.x0 - x0) / tw * tw;
        if (y0 < inside.y0 - th)
            y0 += (inside.y0 - y0) / th * th;
        unsigned tiles = 0;
        for (int32_t y = y0; y < y1 && y < inside.y1; y += th)
            for (int32_t x = x0; x < x1 && x < inside.x1 && tiles < 4096; x += tw, ++tiles)
                if (shown)
                    picture(&inside, shown, x, y, tw, th, shape);
                else
                    paint_gradient(&inside, shape, layer, x, y, tw, th);
    }
}

static void rounded_borders(const area_t *clip, const box_t *b, const shape_t *shape)
{
    const style_t *s = b->style;
    shape_t inner =
        grow_shape(shape, -b->border[TOP], -b->border[RIGHT], -b->border[BOTTOM], -b->border[LEFT]);
    int16_t widths[4];
    uint32_t colors[4];
    bool same = true;
    for (unsigned i = 0; i < 4; ++i)
    {
        widths[i] = s->border_style[i] ? b->border[i] : 0;
        colors[i] = widths[i] ? s->border_color[i] : 0;
        same = same && colors[i] == colors[0] && (widths[i] > 0) == (widths[0] > 0);
    }
    if (!widths[0] && !widths[1] && !widths[2] && !widths[3])
        return;
    fill_shape(clip, shape, &inner, colors[0], same ? 0 : colors, widths);
}

/* backdrop-filter: what is painted under the box so far, blurred (three box blurs, about a
   gaussian of the given deviation), saturated and brightened, inside the box's shape */

#define BACKDROP_LIMIT (4096u * 2048u) /* pixels */

static void blur_run(uint32_t *p, int32_t count, int32_t step, int32_t radius, uint32_t *line)
{
    for (int32_t i = 0; i < count; ++i)
        line[i] = p[i * step];
    for (int pass = 0; pass < 3; ++pass)
    {
        uint32_t r = 0, g = 0, b = 0, width = (uint32_t)(2 * radius + 1);
        for (int32_t k = -radius; k <= radius; ++k)
        {
            uint32_t c = line[k < 0 ? 0 : k >= count ? count - 1 : k];
            r += c >> 16 & 255u, g += c >> 8 & 255u, b += c & 255u;
        }
        for (int32_t i = 0; i < count; ++i)
        {
            p[i * step] = (r / width) << 16 | (g / width) << 8 | b / width;
            int32_t out = i - radius, in = i + radius + 1;
            uint32_t o = line[out < 0 ? 0 : out], n = line[in >= count ? count - 1 : in];
            r += (n >> 16 & 255u) - (o >> 16 & 255u);
            g += (n >> 8 & 255u) - (o >> 8 & 255u);
            b += (n & 255u) - (o & 255u);
        }
        if (pass < 2)
            for (int32_t i = 0; i < count; ++i)
                line[i] = p[i * step];
    }
}

static uint32_t tone(uint32_t c, const style_t *s)
{
    int32_t r = (int32_t)(c >> 16 & 255u), g = (int32_t)(c >> 8 & 255u), b = (int32_t)(c & 255u);
    if (s->backdrop_saturate && s->backdrop_saturate != 1001)
    {
        int32_t f = s->backdrop_saturate - 1, gray = (r * 213 + g * 715 + b * 72) / 1000;
        r = gray + (r - gray) * f / 1000, g = gray + (g - gray) * f / 1000, b = gray + (b - gray) * f / 1000;
    }
    if (s->backdrop_brightness && s->backdrop_brightness != 1001)
    {
        int32_t f = s->backdrop_brightness - 1;
        r = r * f / 1000, g = g * f / 1000, b = b * f / 1000;
    }
    r = r < 0 ? 0 : r > 255 ? 255 : r, g = g < 0 ? 0 : g > 255 ? 255 : g, b = b < 0 ? 0 : b > 255 ? 255 : b;
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

static void backdrop(const area_t *clip, const box_t *b, const shape_t *shape)
{
    const style_t *s = b->style;
    area_t screen = {canvas->scroll_x, canvas->scroll_y, canvas->scroll_x + canvas->width,
                     canvas->scroll_y + canvas->height};
    area_t a = meet(meet(*clip, screen), (area_t){b->x, b->y, b->x + b->w, b->y + b->h});
    int32_t w = a.x1 - a.x0, h = a.y1 - a.y0;
    if (w <= 0 || h <= 0 || (uint32_t)w * (uint32_t)h > BACKDROP_LIMIT)
        return;
    uint32_t *copy = heap_alloc((uint32_t)(w * h + (w > h ? w : h)) * 4u);
    if (!copy)
        return;
    uint32_t *line = copy + w * h;
    for (int32_t y = 0; y < h; ++y)
        memcpy(copy + y * w,
               canvas->pixels + (a.y0 + y - canvas->scroll_y) * canvas->stride + (a.x0 - canvas->scroll_x),
               (uint32_t)w * 4u);
    int32_t radius = s->backdrop_blur;
    if (radius > 0)
    {
        for (int32_t y = 0; y < h; ++y)
            blur_run(copy + y * w, w, 1, radius, line);
        for (int32_t x = 0; x < w; ++x)
            blur_run(copy + x, h, w, radius, line);
    }
    uint32_t fade = alpha_of(0xFF000000u);
    for (int32_t y = 0; y < h; ++y)
    {
        uint32_t *row = canvas->pixels + (a.y0 + y - canvas->scroll_y) * canvas->stride + (a.x0 - canvas->scroll_x);
        bool curved = shape->round && curved_row(shape, a.y0 + y);
        for (int32_t x = 0; x < w; ++x)
        {
            uint32_t alpha = curved ? fade * coverage(shape, a.x0 + x, a.y0 + y) / 255 : fade;
            if (alpha)
                row[x] = mix(row[x], tone(copy[y * w + x], s), alpha);
        }
    }
    heap_free(copy);
}

static void box_decoration(const area_t *clip, const box_t *b)
{
    const style_t *s = b->style;
    if (s->hidden)
        return;
    shape_t shape = shape_of(s, b->x, b->y, b->w, b->h);
    for (unsigned i = s->shadow_count; i-- > 0;)
        if (!s->shadows[i].inset)
            outer_shadow(clip, &shape, &s->shadows[i]);
    if (b != propagated && b->parent)
    {
        if (s->backdrop_blur || s->backdrop_saturate || s->backdrop_brightness)
            backdrop(clip, b, &shape);
        fill_shape(clip, &shape, 0, s->background, 0, 0);
        if (s->layer_count)
            background_layers(clip, b, &shape);
    }
    if (s->shadow_count)
    {
        shape_t inside = grow_shape(&shape, -b->border[TOP], -b->border[RIGHT], -b->border[BOTTOM],
                                    -b->border[LEFT]);
        for (unsigned i = s->shadow_count; i-- > 0;)
            if (s->shadows[i].inset)
                inner_shadow(clip, &inside, &s->shadows[i]);
    }
    if (b->type == BOX_TABLE && s->collapse)
        borders(clip, s, b->x, b->y, b->w, b->h, s->border_width, true, true);
    else if (shape.round)
        rounded_borders(clip, b, &shape);
    else
        borders(clip, s, b->x, b->y, b->w, b->h, b->border, true, true);
}

/* The outline goes around the border, over what is next to it. */
static void outline(const area_t *clip, const box_t *b)
{
    const style_t *s = b->style;
    int32_t width = s->outline_width, offset = s->outline_offset;
    if (width <= 0 || s->hidden || !(s->outline_color >> 24))
        return;
    shape_t shape = shape_of(s, b->x, b->y, b->w, b->h);
    shape_t inner = grow_shape(&shape, offset, offset, offset, offset);
    shape_t outer = grow_shape(&inner, width, width, width, width);
    if (outer.round)
    {
        fill_shape(clip, &outer, &inner, s->outline_color, 0, 0);
        return;
    }
    style_t lines = {
        .border_style = {s->outline_style, s->outline_style, s->outline_style, s->outline_style},
        .border_color = {s->outline_color, s->outline_color, s->outline_color, s->outline_color}};
    int16_t widths[4] = {(int16_t)width, (int16_t)width, (int16_t)width, (int16_t)width};
    borders(clip, &lines, outer.x, outer.y, outer.w, outer.h, widths, true, true);
}

/* Markers and form fields */

/* The triangle of a summary: pointing right when closed, down when open, smooth at the edges. */
static void disclosure(const area_t *clip, int32_t x, int32_t y, int32_t size, uint32_t color,
                       bool open)
{
    int32_t s4 = size * 4;
    for (int32_t row = 0; row < size; ++row)
        for (int32_t column = 0; column < size; ++column)
        {
            uint32_t covered = 0;
            for (int32_t sy = 0; sy < 4; ++sy)
                for (int32_t sx = 0; sx < 4; ++sx)
                {
                    /* Along the point and across it, in quarters of a pixel */
                    int32_t along = (open ? row : column) * 4 + (open ? sy : sx);
                    int32_t across = (open ? column : row) * 4 + (open ? sx : sy);
                    int32_t half = (s4 - along) / 2; /* the half width at that place */
                    covered += across >= s4 / 2 - half && across < s4 / 2 + half;
                }
            if (covered)
            {
                area_t one =
                    meet(*clip, (area_t){x + column, y + row, x + column + 1, y + row + 1});
                if (one.x0 < one.x1 && one.y0 < one.y1)
                    put_alpha(x + column, y + row, color, alpha_of(color) * covered / 16);
            }
        }
}

static void marker(const area_t *clip, const box_t *b)
{
    if (b->marker == LIST_NONE || !b->marker_y || b->style->hidden)
        return;
    const style_t *s = b->style;
    int32_t em = s->font_size >> 6;
    int32_t content = b->x + b->border[LEFT] + b->padding[LEFT];
    uint32_t color = s->color;
    if (b->marker == LIST_DISC || b->marker == LIST_CIRCLE || b->marker == LIST_SQUARE)
    {
        int32_t size = larger(em * 5 / 16, 3);
        int32_t x = content - em * 7 / 16 - size, y = b->marker_y - em * 5 / 16 - size / 2;
        if (b->marker == LIST_SQUARE)
            fill(clip, x, y, size, size, color);
        else
            disc(clip, x, y, size, color, b->marker == LIST_CIRCLE);
        return;
    }
    if (b->marker == LIST_DISCLOSURE_CLOSED || b->marker == LIST_DISCLOSURE_OPEN)
    {
        int32_t size = larger(em * 9 / 16, 4);
        int32_t x = b->marker_inside ? content + em / 16 : content - em * 5 / 16 - size;
        disclosure(clip, x, b->marker_y - em * 5 / 16 - size / 2, size, color,
                   b->marker == LIST_DISCLOSURE_OPEN);
        return;
    }
    char text[40];
    uint32_t length = layout_marker(b, text);
    text[length++] = ' ';
    int32_t width = text_advance(s, text, length);
    draw_text(clip, s, content * 64 - width, b->marker_y, text, length, color);
}

static const char *field_text(const node_t *n, uint32_t *length)
{
    static char buffer[4096];
    if (n->value)
    {
        *length = text_size(n->value);
        return n->value;
    }
    if (n->tag == TAG_TEXTAREA)
    {
        uint32_t used = 0;
        for (const node_t *c = n->first; c; c = c->next)
            if (c->type == NODE_TEXT)
                for (uint32_t i = 0; i < c->length && used + 1 < sizeof(buffer); ++i)
                    buffer[used++] = c->text[i];
        /* A newline right after the start tag is not part of the text. */
        uint32_t skip = used && buffer[0] == '\n' ? 1 : 0;
        *length = used - skip;
        return buffer + skip;
    }
    const char *value = node_attribute_text(n, "value");
    *length = value ? text_size(value) : 0;
    return value ? value : "";
}

static bool input_type(const node_t *n, const char *type)
{
    const char *value = node_attribute_text(n, "type");
    return value && same_nocase(value, text_size(value), type);
}

static void text_field(const area_t *clip, const box_t *b, int32_t x, int32_t y, int32_t w,
                       int32_t h)
{
    const node_t *n = b->node;
    const style_t *s = b->style;
    uint32_t length;
    const char *text = field_text(n, &length);
    uint32_t color = s->color;
    char masked[1024];
    bool focused = canvas->focus == n;
    if (input_type(n, "password"))
    {
        uint32_t count = 0, used = 0;
        for (const char *p = text, *end = text + length; p < end && used + 3 < sizeof(masked);
             ++count)
        {
            utf8_next(&p, end);
            used += utf8_put(masked + used, 0x2022);
        }
        text = masked;
        length = used;
        (void)count;
    }
    if (!length && !focused)
    {
        const char *placeholder = node_attribute_text(n, "placeholder");
        if (placeholder)
        {
            text = placeholder;
            length = text_size(placeholder);
            color = 0xFF757575u;
        }
    }
    int32_t ascent, descent;
    font_metrics(s, &ascent, &descent);
    int32_t a = (ascent + 32) >> 6, d = (descent + 32) >> 6;
    area_t inner = {larger(x, clip->x0), larger(y, clip->y0), smaller(x + w, clip->x1),
                    smaller(y + h, clip->y1)};
    if (inner.x0 >= inner.x1 || inner.y0 >= inner.y1)
        return;
    if (n->tag == TAG_TEXTAREA)
    {
        int32_t line = line_height_of(s), baseline = y + (line - a - d) / 2 + a;
        uint32_t caret = focused && n->value ? n->caret : 0xFFFFFFFFu;
        const char *p = text, *end = text + length;
        while (true)
        {
            const char *stop = p;
            while (stop < end && *stop != '\n')
                ++stop;
            draw_text(&inner, s, x * 64, baseline, p, (uint32_t)(stop - p), color);
            if (caret != 0xFFFFFFFFu && canvas->caret && caret >= (uint32_t)(p - text) &&
                caret <= (uint32_t)(stop - text))
            {
                int32_t at = x + ((text_advance(s, p, caret - (uint32_t)(p - text)) + 32) >> 6);
                fill(&inner, at, baseline - a, 1, a + d, s->color);
            }
            if (stop >= end)
                break;
            p = stop + 1;
            baseline += line;
            if (baseline - a > inner.y1)
                break;
        }
        return;
    }
    int32_t baseline = y + (h - a - d) / 2 + a;
    int32_t shift = 0;
    if (focused && n->value)
    {
        uint32_t caret = n->caret < length ? n->caret : length;
        int32_t at = (text_advance(s, text, caret) + 32) >> 6;
        if (at > w - 2)
            shift = at - (w - 2);
        if (canvas->caret)
            fill(&inner, x + at - shift, baseline - a, 1, a + d, s->color);
    }
    draw_text(&inner, s, (x - shift) * 64, baseline, text, length, color);
}

static void option_text(const node_t *option, char *text, uint32_t capacity)
{
    const char *label = node_attribute_text(option, "label");
    if (label && *label)
    {
        uint32_t i = 0;
        for (; label[i] && i + 1 < capacity; ++i)
            text[i] = label[i];
        text[i] = 0;
        return;
    }
    node_text(option, text, capacity);
}

static const node_t *next_option(const node_t *select, const node_t *option)
{
    const node_t *n = option ? option : select;
    do
    {
        if (n->first && (n == select || n->tag == TAG_OPTGROUP))
            n = n->first;
        else
        {
            while (n != select && !n->next)
                n = n->parent;
            if (n == select)
                return 0;
            n = n->next;
        }
    } while (n->type != NODE_ELEMENT || n->tag != TAG_OPTION);
    return n;
}

static void select_field(const area_t *clip, const box_t *b, int32_t x, int32_t y, int32_t w,
                         int32_t h)
{
    const node_t *n = b->node;
    const style_t *s = b->style;
    area_t inner = {larger(x, clip->x0), larger(y, clip->y0), smaller(x + w, clip->x1),
                    smaller(y + h, clip->y1)};
    if (inner.x0 >= inner.x1 || inner.y0 >= inner.y1)
        return;
    int32_t ascent, descent;
    font_metrics(s, &ascent, &descent);
    int32_t a = (ascent + 32) >> 6, d = (descent + 32) >> 6, line = line_height_of(s);
    char text[200];
    int32_t rows = 0;
    const char *size = node_attribute_text(n, "size");
    for (const char *p = size; p && *p >= '0' && *p <= '9' && rows < 100; ++p)
        rows = rows * 10 + (*p - '0');
    if (rows > 1)
    {
        int32_t top = y;
        for (const node_t *o = next_option(n, 0); o && top < inner.y1; o = next_option(n, o))
        {
            if (o->checked)
                fill(&inner, x, top, w, line, 0xFF0075FFu);
            option_text(o, text, sizeof(text));
            draw_text(&inner, s, (x + 2) * 64, top + (line - a - d) / 2 + a, text, text_size(text),
                      o->checked ? 0xFFFFFFFFu : s->color);
            top += line;
        }
        return;
    }
    const node_t *chosen = 0;
    for (const node_t *o = next_option(n, 0); o; o = next_option(n, o))
    {
        if (!chosen)
            chosen = o;
        if (o->checked)
        {
            chosen = o;
            break;
        }
    }
    int32_t arrow = larger((s->font_size >> 6) / 2, 4);
    if (chosen)
    {
        option_text(chosen, text, sizeof(text));
        area_t room = inner;
        room.x1 = smaller(room.x1, x + w - arrow - 4);
        draw_text(&room, s, x * 64, y + (h - a - d) / 2 + a, text, text_size(text), s->color);
    }
    int32_t ax = x + w - arrow - 2, ay = y + (h - arrow / 2) / 2;
    for (int32_t row = 0; row < arrow / 2 + 1; ++row)
        fill(&inner, ax + row, ay + row, arrow - row * 2, 1, s->color);
}

static void control(const area_t *clip, const box_t *b, int32_t x, int32_t y, int32_t w, int32_t h)
{
    const node_t *n = b->node;
    const style_t *s = b->style;
    if (input_type(n, "checkbox") || input_type(n, "radio"))
    {
        int32_t size = smaller(w, h);
        bool radio = input_type(n, "radio");
        uint32_t edge = n->checked ? 0xFF0075FFu : 0xFF767676u;
        if (radio)
        {
            disc(clip, x, y, size, 0xFFFFFFFFu, false);
            disc(clip, x, y, size, edge, true);
            if (n->checked)
            {
                int32_t dot = larger(size / 2, 2);
                disc(clip, x + (size - dot) / 2, y + (size - dot) / 2, dot, edge, false);
            }
            return;
        }
        fill(clip, x, y, size, size, n->checked ? edge : 0xFFFFFFFFu);
        if (!n->checked)
        {
            borders(
                clip,
                &(style_t){.border_style = {BORDER_SOLID, BORDER_SOLID, BORDER_SOLID, BORDER_SOLID},
                           .border_color = {edge, edge, edge, edge}},
                x, y, size, size, (const int16_t[]){1, 1, 1, 1}, true, true);
            return;
        }
        int32_t pen = larger(size / 7, 1);
        stroke(clip, x + size / 5, y + size / 2, x + size * 2 / 5, y + size * 7 / 10, pen,
               0xFFFFFFFFu);
        stroke(clip, x + size * 2 / 5, y + size * 7 / 10, x + size * 4 / 5 - pen / 2, y + size / 4,
               pen, 0xFFFFFFFFu);
        return;
    }
    if (input_type(n, "submit") || input_type(n, "button") || input_type(n, "reset"))
    {
        uint32_t length;
        const char *text = field_text(n, &length);
        if (!node_attribute_text(n, "value"))
        {
            text = input_type(n, "reset") ? "Reset" : input_type(n, "submit") ? "Submit" : "";
            length = text_size(text);
        }
        int32_t ascent, descent;
        font_metrics(s, &ascent, &descent);
        int32_t a = (ascent + 32) >> 6, d = (descent + 32) >> 6;
        int32_t width = (text_advance(s, text, length) + 32) >> 6;
        area_t inner = {larger(b->x, clip->x0), larger(b->y, clip->y0),
                        smaller(b->x + b->w, clip->x1), smaller(b->y + b->h, clip->y1)};
        draw_text(&inner, s, (x + (w - width) / 2) * 64, y + (h - a - d) / 2 + a, text, length,
                  s->color);
        return;
    }
    if (input_type(n, "range"))
    {
        int32_t middle = y + h / 2;
        fill(clip, x, middle - 2, w, 4, 0xFFC0C0C0u);
        int32_t knob = smaller(h, 16);
        disc(clip, x + (w - knob) / 2, middle - knob / 2, knob, 0xFF0075FFu, false);
        return;
    }
    if (input_type(n, "color"))
    {
        uint32_t color = 0xFF000000u;
        const char *value = node_attribute_text(n, "value");
        if (value)
            css_parse_color(value, text_size(value), &color);
        fill(clip, x + 2, y + 2, w - 4, h - 4, color | 0xFF000000u);
        return;
    }
    if (input_type(n, "image"))
    {
        const picture_t *shown = paint_picture ? paint_picture(n, w, h) : 0;
        if (shown)
            picture(clip, shown, x, y, w, h, 0);
        return;
    }
    text_field(clip, b, x, y, w, h);
}

static void replaced_content(const area_t *clip, const box_t *b)
{
    const node_t *n = b->node;
    const style_t *s = b->style;
    int32_t x = b->x + b->border[LEFT] + b->padding[LEFT],
            y = b->y + b->border[TOP] + b->padding[TOP];
    int32_t w = b->w - b->border[LEFT] - b->border[RIGHT] - b->padding[LEFT] - b->padding[RIGHT];
    int32_t h = b->h - b->border[TOP] - b->border[BOTTOM] - b->padding[TOP] - b->padding[BOTTOM];
    if (w <= 0 || h <= 0)
        return;
    switch (n->tag)
    {
    case TAG_INPUT:
        control(clip, b, x, y, w, h);
        return;
    case TAG_TEXTAREA:
        text_field(clip, b, x, y, w, h);
        return;
    case TAG_SVG:
    {
        const picture_t *shown = svg_picture(n, w, h);
        if (shown)
        {
            area_t box_clip = meet(*clip, (area_t){x, y, x + w, y + h});
            picture(&box_clip, shown, x, y, w, h, 0);
        }
        return;
    }
    case TAG_SELECT:
        select_field(clip, b, x, y, w, h);
        return;
    case TAG_IFRAME:
    {
        const picture_t *p = paint_frame ? paint_frame(n) : 0;
        if (!p)
            return;
        int32_t x0 = larger(x, clip->x0), y0 = larger(y, clip->y0);
        int32_t x1 = smaller(x + smaller(w, (int32_t)p->width), clip->x1);
        int32_t y1 = smaller(y + smaller(h, (int32_t)p->height), clip->y1);
        for (int32_t py = y0; py < y1; ++py)
        {
            const uint32_t *source = p->pixels + (py - y) * (int32_t)p->width - x;
            uint32_t *row =
                canvas->pixels + (py - canvas->scroll_y) * canvas->stride - canvas->scroll_x;
            for (int32_t px = x0; px < x1; ++px)
                row[px] = source[px] & 0xFFFFFFu;
        }
        return;
    }
    case TAG_VIDEO:
    case TAG_AUDIO:
    {
        /* The picture fits in the box keeping its shape (object-fit: contain) */
        const picture_t *p = paint_video && n->tag == TAG_VIDEO ? paint_video(n) : 0;
        if (p && p->width && p->height)
        {
            int32_t nw = (int32_t)p->width, nh = (int32_t)p->height, pw = w, ph = h;
            if ((int64_t)w * nh >= (int64_t)h * nw)
                pw = scale_side(nw, h, nh);
            else
                ph = scale_side(nh, w, nw);
            area_t box_clip = meet(*clip, (area_t){x, y, x + w, y + h});
            const int32_t video_clip[4] = {box_clip.x0, box_clip.y0, box_clip.x1, box_clip.y1};
            if (opacity >= 1000 && paint_video_draw)
                paint_video_draw(canvas, p, video_clip, x + (w - pw) / 2, y + (h - ph) / 2, pw, ph);
            else
                picture(&box_clip, p, x + (w - pw) / 2, y + (h - ph) / 2, pw, ph, 0);
        }
        if (node_attribute_text(n, "controls") && paint_video_progress && w >= 40 && h >= 20)
        {
            /* A bar at the bottom (all of an <audio>): a triangle or two lines, and the time
               played */
            bool playing;
            int32_t share = paint_video_progress(n, &playing);
            area_t box_clip = meet(*clip, (area_t){x, y, x + w, y + h});
            int32_t bar = 20, top = y + h - bar;
            if (n->tag == TAG_AUDIO)
            {
                fill(&box_clip, x, y, w, h, 0xFF303030u);
                top = y + (h - bar) / 2;
            }
            fill(&box_clip, x, top, w, bar, 0xB0202020u);
            if (playing)
            {
                fill(&box_clip, x + 7, top + 5, 3, 10, 0xFFFFFFFFu);
                fill(&box_clip, x + 13, top + 5, 3, 10, 0xFFFFFFFFu);
            }
            else
                for (int32_t i = 0; i < 10; ++i)
                    fill(&box_clip, x + 7, top + 5 + i, 1 + (i < 5 ? i : 9 - i) * 2, 1, 0xFFFFFFFFu);
            int32_t track = w - 34;
            fill(&box_clip, x + 26, top + 9, track, 2, 0xFF808080u);
            fill(&box_clip, x + 26, top + 9, track * share / 1000, 2, 0xFFFFFFFFu);
        }
        return;
    }
    case TAG_IMG:
    {
        const picture_t *own =
            s->object_fit != OBJECT_FILL && paint_picture ? paint_picture(n, 0, 0) : 0;
        int32_t pw = w, ph = h, px = x, py = y;
        if (own && own->width && own->height)
        {
            /* object-fit: the size of the picture in the box, placed by object-position */
            int32_t nw = (int32_t)own->width, nh = (int32_t)own->height;
            bool wide = (int64_t)w * nh >= (int64_t)h * nw;
            uint8_t fit = s->object_fit;
            if (fit == OBJECT_SCALE_DOWN)
                fit = nw <= w && nh <= h ? OBJECT_NONE : OBJECT_CONTAIN;
            if (fit == OBJECT_NONE)
                pw = nw, ph = nh;
            else if ((fit == OBJECT_CONTAIN) == wide)
                pw = scale_side(nw, h, nh), ph = h;
            else
                pw = w, ph = scale_side(nh, w, nw);
            px = x + length_of(&s->object_position[0], w - pw);
            py = y + length_of(&s->object_position[1], h - ph);
        }
        const picture_t *shown = paint_picture ? paint_picture(n, pw, ph) : 0;
        if (shown)
        {
            shape_t outer = shape_of(s, b->x, b->y, b->w, b->h);
            shape_t inner = grow_shape(&outer, -(y - b->y), -(b->x + b->w - x - w),
                                       -(b->y + b->h - y - h), -(x - b->x));
            area_t box_clip = meet(*clip, (area_t){x, y, x + w, y + h});
            picture(&box_clip, shown, px, py, pw, ph, inner.round ? &inner : 0);
            return;
        }
        /* While the picture loads, or when it cannot be shown: a frame with the alternative
           text. */
        area_t inner = {larger(x, clip->x0), larger(y, clip->y0), smaller(x + w, clip->x1),
                        smaller(y + h, clip->y1)};
        if (inner.x0 >= inner.x1 || inner.y0 >= inner.y1)
            return;
        if (w >= 8 && h >= 8)
            borders(
                &inner,
                &(style_t){.border_style = {BORDER_SOLID, BORDER_SOLID, BORDER_SOLID, BORDER_SOLID},
                           .border_color = {0xFFC8CCD1u, 0xFFC8CCD1u, 0xFFC8CCD1u, 0xFFC8CCD1u}},
                x, y, w, h, (const int16_t[]){1, 1, 1, 1}, true, true);
        const char *alt = node_attribute_text(n, "alt");
        if (alt && *alt)
        {
            int32_t ascent, descent;
            font_metrics(s, &ascent, &descent);
            int32_t a = (ascent + 32) >> 6;
            draw_text(&inner, s, (x + 1) * 64, y + smaller(a + 1, h), alt, text_size(alt),
                      s->color);
        }
        return;
    }
    default:
        return;
    }
}

/* Boxes */

static area_t padding_area(const box_t *b)
{
    return (area_t){b->x + b->border[LEFT], b->y + b->border[TOP], b->x + b->w - b->border[RIGHT],
                    b->y + b->h - b->border[BOTTOM]};
}

static bool positioned_box(const box_t *b)
{
    return b->style->position != POSITION_STATIC && b->type != BOX_INLINE && b->type != BOX_TEXT;
}

/* The clip and opacity of a box painted on its own: those of the boxes around it. Absolute
   boxes escape the clips of the boxes between them and their containing block. */
static area_t clip_of(const box_t *b, area_t screen, int32_t *alpha)
{
    area_t clip = screen;
    *alpha = 1000;
    const box_t *current = b;
    while (current)
    {
        const box_t *p = current->parent;
        if (current->style->position == POSITION_FIXED && (current->flags & BOX_ABSOLUTE))
            break;
        if (current->flags & BOX_ABSOLUTE)
            while (p && p->style->position == POSITION_STATIC && p != transforming)
            {
                if (p->style->opacity < 1000)
                    *alpha = *alpha * p->style->opacity / 1000;
                p = p->parent;
            }
        if (!p)
            break;
        if (p == scrolling && p == transforming)
        {
            /* limit is its padding box already, where the content moved to */
            *alpha = *alpha * scrolling_opacity / 1000;
            break;
        }
        if (p->style->clip || p->style->scrolls)
            clip = meet(clip, padding_area(p));
        if (p->style->opacity < 1000)
            *alpha = *alpha * p->style->opacity / 1000;
        if (p == transforming)
            break;
        current = p;
    }
    return clip;
}

static void paint_box(box_t *b, area_t clip, bool alone, unsigned depth);

static void defer(box_t *b, bool is_float, const area_t *clip, unsigned depth)
{
    if (is_float && float_count < DEFER_LIMIT)
        floats[float_count++] = b;
    else if (!is_float && positioned_count < DEFER_LIMIT)
        positioned[positioned_count++] = b;
    else
        paint_box(b, *clip, true, depth + 1);
}

static void paint_transformed(box_t *b, const affine_t *m, area_t clip, unsigned depth);
static void paint_masked(box_t *b, area_t clip, unsigned depth);

static void paint_deferred(unsigned first_float, unsigned first_positioned, unsigned depth, bool keep_raised);
static void paint_alone(box_t *b, area_t clip, unsigned depth);

/* Paints through a canvas that starts dx and dy further, as if the boxes were moved by them */
static void paint_moved(box_t *b, area_t clip, int32_t dx, int32_t dy, unsigned depth)
{
    const canvas_t *outer_canvas = canvas;
    area_t outer_limit = limit;
    canvas_t moved = *canvas;
    moved.scroll_x -= dx;
    moved.scroll_y -= dy;
    area_t inside = {clip.x0 - dx, clip.y0 - dy, clip.x1 - dx, clip.y1 - dy};
    canvas = &moved;
    limit = (area_t){limit.x0 - dx, limit.y0 - dy, limit.x1 - dx, limit.y1 - dy};
    paint_alone(b, inside, depth + 1);
    canvas = outer_canvas;
    limit = outer_limit;
}

/* A box painted whole: its flow, then its floats, then its positioned boxes. */
static void paint_alone(box_t *b, area_t clip, unsigned depth)
{
    if (b->style->position == POSITION_FIXED && (b->flags & BOX_ABSOLUTE) && !fixing &&
        (canvas->view_x || canvas->view_y))
    {
        /* Laid out in the window, it stays where the window is */
        fixing = b;
        paint_moved(b, clip, canvas->view_x, canvas->view_y, depth);
        fixing = 0;
        return;
    }
    affine_t m;
    if (b != transforming && depth < 200 && b->style->transform_count && transform_of(b, &m))
    {
        paint_transformed(b, &m, clip, depth);
        return;
    }
    if (b != masking && depth < 200 && b->style->mask_count && b->type != BOX_INLINE &&
        b->type != BOX_TEXT)
    {
        paint_masked(b, clip, depth);
        return;
    }
    /* Inline boxes are not masked: one with a mask picture (an icon) is not drawn at all */
    if (b->type == BOX_INLINE && b->style->mask_image)
        return;
    /* A relative or absolute box with z-index auto and nothing else that stacks is no stacking
       context: what is raised inside it is ordered with the boxes around it */
    const style_t *s = b->style;
    bool context = s->z_index || s->opacity < 1000 || s->position == POSITION_FIXED ||
                   s->position == POSITION_STATIC || s->transform_count || s->mask_count;
    unsigned first_float = float_count, first_positioned = positioned_count;
    paint_box(b, clip, true, depth);
    paint_deferred(first_float, first_positioned, depth, !context);
}

/* The floats and positioned boxes put off since the counts were these. With keep_raised, those
   with a z-index above 0 are left in the list for the stacking context around. */
static void paint_deferred(unsigned first_float, unsigned first_positioned, unsigned depth, bool keep_raised)
{
    area_t screen = limit;
    int32_t saved = opacity;
    for (unsigned i = first_float; i < float_count; ++i)
    {
        int32_t alpha;
        area_t own = clip_of(floats[i], screen, &alpha);
        opacity = alpha;
        paint_alone(floats[i], own, depth + 1);
    }
    float_count = first_float;
    unsigned next = first_positioned;
    if (keep_raised)
    {
        /* The raised ones go first, to stay */
        for (unsigned i = first_positioned; i < positioned_count; ++i)
            if (positioned[i]->style->z_index > 0)
            {
                box_t *b = positioned[i];
                for (unsigned k = i; k > next; --k)
                    positioned[k] = positioned[k - 1];
                positioned[next++] = b;
            }
    }
    unsigned kept = next;
    /* Higher z-index on top; boxes of one z-index in the order of the page. Painting one may
       leave more behind, raised inside it, which are ordered with the rest. */
    while (next < positioned_count)
    {
        unsigned best = next;
        for (unsigned k = next + 1; k < positioned_count; ++k)
            if (positioned[k]->style->z_index < positioned[best]->style->z_index)
                best = k;
        box_t *b = positioned[best];
        for (unsigned k = best; k > next; --k)
            positioned[k] = positioned[k - 1];
        positioned[next++] = b;
        int32_t alpha;
        area_t own = clip_of(b, screen, &alpha);
        opacity = alpha;
        paint_alone(b, own, depth + 1);
    }
    positioned_count = kept;
    opacity = saved;
}

/* Text cut at an edge with an ellipsis after it: text-overflow. Returns false when nothing of
   it is left to draw. */
static bool cut_text(const style_t *s, int32_t x, int32_t edge, const char *text, uint32_t *length,
                     int32_t *ellipsis_x)
{
    static const char dots[] = "\xE2\x80\xA6";
    int32_t room = (edge - x) * 64 - text_advance(s, dots, 3);
    tt_font_t *font = font_of(s);
    const char *p = text, *end = text + *length, *fits = text;
    int32_t pen = 0;
    while (p < end && font)
    {
        const char *before = p;
        uint32_t found;
        uint32_t character = font_next(&p, end, &found);
        pen += found ? emoji_advance(found, s->font_size) + s->letter_spacing
               : font_invisible(character)
                   ? 0
                   : font_advance(font, s->font_size, character) + s->letter_spacing;
        if (pen > room)
        {
            p = before;
            break;
        }
        fits = p;
    }
    *length = (uint32_t)(fits - text);
    *ellipsis_x = x * 64 + text_advance(s, text, *length);
    return room > 0 || *length;
}

static void paint_lines(box_t *b, const area_t *clip, unsigned depth)
{
    /* text-overflow: ellipsis, in a box that hides what overflows */
    const style_t *own = b->style;
    bool cut = own->ellipsis && own->clip;
    int32_t edge = b->x + b->w - b->border[RIGHT] - b->padding[RIGHT];
    for (line_t *l = b->lines; l; l = l->next)
    {
        bool line_cut = false;
        bool shown = l->y + l->h + 64 > clip->y0 && l->y - 64 < clip->y1;
        for (fragment_t *f = l->first; f; f = f->next)
        {
            box_t *box = f->box;
            const style_t *s = box->style;
            if (f->kind == FRAGMENT_BOX)
            {
                if (f->length == 0xFFFF)
                    defer(box, (box->flags & BOX_FLOAT) != 0, clip, depth);
                else if (positioned_box(box))
                    defer(box, false, clip, depth);
                else if (shown)
                    paint_alone(box, *clip, depth + 1);
                continue;
            }
            if (!shown || s->hidden)
                continue;
            if (f->kind == FRAGMENT_SPAN)
            {
                fill(clip, f->x, f->y, f->w, f->h, s->background);
                borders(clip, s, f->x, f->y, f->w, f->h, box->border, !(f->offset & 1u),
                        !(f->length & 1u));
                continue;
            }
            if (line_cut)
                continue;
            uint32_t length = f->length;
            int32_t dots_x = 0;
            bool overflows = cut && f->x + f->w > edge;
            if (overflows)
            {
                line_cut = true;
                if (!cut_text(s, f->x, edge, box->text + f->offset, &length, &dots_x))
                    continue;
            }
            const shadow_t *shadow = s->text_shadow;
            if (shadow && shadow->color >> 24)
            {
                uint32_t color = shadow->color;
                if (shadow->blur)
                    color = (color & 0xFFFFFFu) |
                            ((color >> 24) * 16 / (16 + (uint32_t)shadow->blur)) << 24;
                shadow_text = true;
                draw_text(clip, s, (f->x + shadow->x) * 64, f->baseline + shadow->y,
                          box->text + f->offset, length, color);
                shadow_text = false;
            }
            draw_text(clip, s, f->x * 64, f->baseline, box->text + f->offset, length, s->color);
            if (overflows)
                draw_text(clip, s, dots_x, f->baseline, "\xE2\x80\xA6", 3, s->color);
            decorations(clip, s, f->x, overflows ? ((dots_x + 32) >> 6) - f->x : f->w, f->baseline);
        }
    }
}

/* What a scrolled box holds, moved by its scrolling: with the floats and positioned boxes
   inside it, which do not wait for the boxes around */
static void paint_scrolled(box_t *b, area_t clip, unsigned depth)
{
    int32_t sx = b->node->scroll_x, sy = b->node->scroll_y;
    const canvas_t *outer_canvas = canvas;
    const box_t *outer = transforming, *outer_scrolling = scrolling;
    int32_t outer_opacity = scrolling_opacity;
    area_t outer_limit = limit;
    canvas_t moved = *canvas;
    moved.scroll_x += sx;
    moved.scroll_y += sy;
    area_t inside = {clip.x0 + sx, clip.y0 + sy, clip.x1 + sx, clip.y1 + sy};
    canvas = &moved;
    transforming = scrolling = b;
    scrolling_opacity = opacity;
    limit = inside;
    unsigned first_float = float_count, first_positioned = positioned_count;
    if (b->flags & BOX_LIST_ITEM)
        marker(&inside, b);
    if (b->flags & BOX_INLINE_CONTENT)
        paint_lines(b, &inside, depth);
    else
        for (box_t *c = b->first; c; c = c->next)
            paint_box(c, inside, false, depth + 1);
    paint_deferred(first_float, first_positioned, depth, false);
    canvas = outer_canvas;
    transforming = outer;
    scrolling = outer_scrolling;
    scrolling_opacity = outer_opacity;
    limit = outer_limit;
}

/* A thin bar at the right of a box that scrolls up and down, when it has more to show */
static void scroll_mark(const box_t *b, const area_t *clip)
{
    int32_t most_x, most_y;
    layout_scroll_room(b, &most_x, &most_y);
    area_t room = padding_area(b);
    int32_t height = room.y1 - room.y0;
    if (most_y <= 0 || height < 24)
        return;
    int32_t thumb = larger(smaller(height, 4096) * height / (height + most_y), 16);
    int32_t top = room.y0 + (height - thumb) * smaller(b->node->scroll_y, most_y) / most_y;
    shape_t bar = {room.x1 - 6, top + 2, 4, thumb - 4, {2, 2, 2, 2}, {2, 2, 2, 2}, true};
    fill_shape(clip, &bar, 0, 0x66000000u, 0, 0);
}

/* Paints a box and what is inside it, except the floats and positioned boxes, which wait. A
   box painted alone is not put off again. */
/* A box that clips is out of the area: absolute boxes inside it whose containing block is
   outside it may still be in it */
static void defer_escaping(box_t *b, unsigned depth)
{
    for (box_t *c = b->first; c && depth < 400; c = c->next)
        if ((c->flags & BOX_ABSOLUTE) && positioned_box(c))
            defer(c, false, &limit, depth + 1);
        else if (c->style->position == POSITION_STATIC && !c->style->transform_count)
            defer_escaping(c, depth + 1);
}

static void paint_box(box_t *b, area_t clip, bool alone, unsigned depth)
{
    if (depth > 400 || clip.x0 >= clip.x1 || clip.y0 >= clip.y1)
        return;
    if (!alone && (b->flags & BOX_FLOAT))
    {
        defer(b, true, &clip, depth);
        return;
    }
    if (!alone && positioned_box(b))
    {
        defer(b, false, &clip, depth);
        return;
    }
    if (!alone && (b->style->transform_count || b->style->mask_count) && b->type != BOX_INLINE &&
        b->type != BOX_TEXT)
    {
        paint_alone(b, clip, depth);
        return;
    }
    int32_t saved = opacity;
    if (b->style->opacity < 1000)
        opacity = opacity * b->style->opacity / 1000;
    if (opacity <= UNSEEN_OPACITY)
    {
        opacity = saved;
        return;
    }
    area_t outer = clip;
    box_decoration(&clip, b);
    if (b->type == BOX_REPLACED)
    {
        if (!b->style->hidden)
            replaced_content(&clip, b);
        outline(&outer, b);
        opacity = saved;
        return;
    }
    if (b->style->clip || b->style->scrolls)
        clip = meet(clip, padding_area(b));
    const node_t *n = b->node;
    bool scrolled = (b->style->clip || b->style->scrolls) && n && n->box == b &&
                    (n->scroll_x || n->scroll_y);
    if (scrolled && clip.x0 < clip.x1 && clip.y0 < clip.y1)
        paint_scrolled(b, clip, depth);
    else if (clip.x0 < clip.x1 && clip.y0 < clip.y1)
    {
        if (b->flags & BOX_LIST_ITEM)
            marker(&clip, b);
        if (b->flags & BOX_INLINE_CONTENT)
            paint_lines(b, &clip, depth);
        else
            for (box_t *c = b->first; c; c = c->next)
                paint_box(c, clip, false, depth + 1);
    }
    else if ((b->style->clip || b->style->scrolls) && !positioned_box(b) &&
             !b->style->transform_count)
        defer_escaping(b, depth);
    if (b->style->scrolls & SCROLLS_Y)
        scroll_mark(b, &clip);
    outline(&outer, b);
    opacity = saved;
}

/* Transforms */

/* What a box and the boxes inside it cover, with room for shadows and outlines */
static area_t extent_of(const box_t *b)
{
    area_t a = {b->x, b->y, b->x + b->w, b->y + b->h};
    unsigned seen = 0;
    for (const box_t *c = b->first; c && seen < 8192; ++seen)
    {
        if (c->type != BOX_TEXT && c->type != BOX_INLINE)
        {
            a.x0 = smaller(a.x0, c->x), a.y0 = smaller(a.y0, c->y);
            a.x1 = larger(a.x1, c->x + c->w), a.y1 = larger(a.y1, c->y + c->h);
        }
        if (c->first)
            c = c->first;
        else
        {
            while (c && c != b && !c->next)
                c = c->parent;
            c = c && c != b ? c->next : 0;
        }
    }
    return (area_t){a.x0 - 24, a.y0 - 24, a.x1 + 24, a.y1 + 24};
}

/* A pixel of a premultiplied picture, transparent outside it */
static uint32_t texel(const uint32_t *pixels, int32_t w, int32_t h, int32_t x, int32_t y)
{
    return x >= 0 && y >= 0 && x < w && y < h ? pixels[y * w + x] : 0;
}

static uint32_t weigh(uint32_t color, uint32_t weight) /* weight 0 to 256 */
{
    uint32_t rb = ((color & 0x00FF00FFu) * weight >> 8) & 0x00FF00FFu;
    uint32_t ag = ((color >> 8 & 0x00FF00FFu) * weight) & 0xFF00FF00u;
    return rb | ag;
}

static void paint_transformed(box_t *b, const affine_t *m, area_t clip, unsigned depth)
{
    area_t source = extent_of(b);
    int32_t out[4];
    transform_area(m, source.x0, source.y0, source.x1, source.y1, out);
    area_t target = meet(clip, (area_t){out[0], out[1], out[2] + 1, out[3] + 1});
    if (target.x0 >= target.x1 || target.y0 >= target.y1)
        return;
    const box_t *outer = transforming;
    const canvas_t *outer_canvas = canvas;
    area_t outer_limit = limit;
    int32_t outer_opacity = opacity;
    if (m->a == 65536 && !m->b && !m->c && m->d == 65536)
    {
        /* Only moved: painted through a canvas that starts elsewhere */
        int32_t dx = (m->e + 32) >> 6, dy = (m->f + 32) >> 6;
        canvas_t moved = *canvas;
        moved.scroll_x -= dx;
        moved.scroll_y -= dy;
        area_t inside = {clip.x0 - dx, clip.y0 - dy, clip.x1 - dx, clip.y1 - dy};
        canvas = &moved;
        transforming = b;
        limit = inside;
        paint_alone(b, inside, depth + 1);
        canvas = outer_canvas;
        transforming = outer;
        limit = outer_limit;
        return;
    }
    /* The part of the box that reaches the target, painted over black and over white: the
       difference gives its alpha */
    affine_t inverse;
    if (!transform_invert(m, &inverse))
        return;
    int32_t need[4];
    transform_area(&inverse, target.x0, target.y0, target.x1, target.y1, need);
    area_t part = meet(source, (area_t){need[0] - 2, need[1] - 2, need[2] + 2, need[3] + 2});
    int32_t w = part.x1 - part.x0, h = part.y1 - part.y0;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || (uint32_t)(w * h) > PICTURE_LIMIT)
        return;
    uint32_t *black = heap_alloc((uint32_t)(w * h) * 4u);
    uint32_t *white = heap_alloc((uint32_t)(w * h) * 4u);
    if (!black || !white)
    {
        heap_free(black);
        heap_free(white);
        return;
    }
    for (int pass = 0; pass < 2; ++pass)
    {
        uint32_t *pixels = pass ? white : black;
        memset(pixels, pass ? 0xFF : 0, (uint32_t)(w * h) * 4u);
        /* fixed boxes inside stay with the transformed box */
        canvas_t own = {pixels,  w, w, h, part.x0, part.y0, outer_canvas->focus,
                        outer_canvas->caret, 0, 0, 0};
        canvas = &own;
        transforming = b;
        limit = part;
        opacity = 1000;
        paint_alone(b, part, depth + 1);
    }
    canvas = outer_canvas;
    transforming = outer;
    limit = outer_limit;
    opacity = outer_opacity;
    for (int32_t i = 0; i < w * h; ++i)
    {
        uint32_t k = black[i] & 0xFFFFFFu, s = white[i] & 0xFFFFFFu;
        int32_t alpha = 255 - (int32_t)((s >> 8 & 255) - (k >> 8 & 255));
        alpha = alpha < 0 ? 0 : alpha > 255 ? 255 : alpha;
        black[i] = (uint32_t)alpha << 24 | k;
    }
    heap_free(white);
    /* Each target pixel takes the picture at its centre through the inverse, weighing the four
       pixels around */
    uint32_t fade = (uint32_t)(outer_opacity < 1000 ? outer_opacity * 256 / 1000 : 256);
    for (int32_t y = target.y0; y < target.y1; ++y)
    {
        int64_t sx = (int64_t)inverse.a * target.x0 + (int64_t)inverse.c * y +
                     ((int64_t)inverse.e << 10) + (inverse.a + inverse.c) / 2 -
                     ((int64_t)part.x0 << 16) - 32768;
        int64_t sy = (int64_t)inverse.b * target.x0 + (int64_t)inverse.d * y +
                     ((int64_t)inverse.f << 10) + (inverse.b + inverse.d) / 2 -
                     ((int64_t)part.y0 << 16) - 32768;
        uint32_t *row =
            canvas->pixels + (y - canvas->scroll_y) * canvas->stride - canvas->scroll_x;
        for (int32_t x = target.x0; x < target.x1; ++x, sx += inverse.a, sy += inverse.b)
        {
            if (sx < -65536 || sy < -65536 || sx >= (int64_t)w << 16 || sy >= (int64_t)h << 16)
                continue;
            int32_t ix = (int32_t)(sx >> 16), iy = (int32_t)(sy >> 16);
            uint32_t fx = (uint32_t)(sx >> 8) & 255, fy = (uint32_t)(sy >> 8) & 255;
            uint32_t top = weigh(texel(black, w, h, ix, iy), 256 - fx) +
                           weigh(texel(black, w, h, ix + 1, iy), fx);
            uint32_t bottom = weigh(texel(black, w, h, ix, iy + 1), 256 - fx) +
                              weigh(texel(black, w, h, ix + 1, iy + 1), fx);
            uint32_t color = weigh(weigh(top, 256 - fy) + weigh(bottom, fy), fade);
            uint32_t alpha = color >> 24;
            if (!alpha)
                continue;
            row[x] = (color & 0xFFFFFFu) + weigh(row[x], 256 - alpha - (alpha >> 7));
        }
    }
    heap_free(black);
}

/* mask-image of gradients: the box is painted over black and over white for its alpha, the
   mask in black over white for what it lets through. Each layer is the size of the border box,
   repeated; they add up. */
/* The picture of mask-image over the mask (0 lets the box through, 255 hides it): its alpha
   lets through, at mask-size, mask-position and mask-repeat in the border box */
static void mask_picture(const box_t *b, const area_t *target, uint32_t *mask, int32_t w)
{
    const style_t *s = b->style;
    const picture_t *own = b->node && paint_mask ? paint_mask(b->node, 0, 0) : 0;
    if (!own || !own->width || !own->height || b->w <= 0 || b->h <= 0)
        return;
    int32_t aw = b->w, ah = b->h, nw = (int32_t)own->width, nh = (int32_t)own->height;
    int32_t tw = nw, th = nh;
    if (s->mask_size_kind == BACKGROUND_SIZE_COVER || s->mask_size_kind == BACKGROUND_SIZE_CONTAIN)
    {
        bool by_width = ((int64_t)aw * nh >= (int64_t)ah * nw) == (s->mask_size_kind == BACKGROUND_SIZE_COVER);
        tw = by_width ? aw : scale_side(nw, ah, nh);
        th = by_width ? scale_side(nh, aw, nw) : ah;
    }
    else if (s->mask_size_kind == BACKGROUND_SIZE_LENGTH)
    {
        bool w_auto = s->mask_size[0].kind == LENGTH_AUTO, h_auto = s->mask_size[1].kind == LENGTH_AUTO;
        if (!w_auto)
            tw = length_of(&s->mask_size[0], aw);
        if (!h_auto)
            th = length_of(&s->mask_size[1], ah);
        if (w_auto && !h_auto)
            tw = scale_side(nw, th, nh);
        else if (h_auto && !w_auto)
            th = scale_side(nh, tw, nw);
    }
    if (tw <= 0 || th <= 0)
        return;
    const picture_t *shown = paint_mask(b->node, tw, th);
    if (!shown || !shown->width || !shown->height)
        return;
    int32_t tx = b->x + length_of(&s->mask_position[0], aw - tw),
            ty = b->y + length_of(&s->mask_position[1], ah - th);
    int32_t x0 = tx, x1 = tx + tw, y0 = ty, y1 = ty + th;
    if (s->mask_repeat & REPEAT_X)
    {
        x0 -= (x0 - target->x0 + tw - 1) / tw * tw;
        x1 = target->x1;
    }
    if (s->mask_repeat & REPEAT_Y)
    {
        y0 -= (y0 - target->y0 + th - 1) / th * th;
        y1 = target->y1;
    }
    unsigned tiles = 0;
    for (int32_t y = y0; y < y1 && y < target->y1; y += th)
        for (int32_t x = x0; x < x1 && x < target->x1 && tiles < 4096; x += tw, ++tiles)
        {
            int32_t left = larger(x, target->x0), right = x + tw < target->x1 ? x + tw : target->x1;
            int32_t top = larger(y, target->y0), bottom = y + th < target->y1 ? y + th : target->y1;
            for (int32_t py = top; py < bottom; ++py)
            {
                const uint32_t *source = shown->pixels + (uint32_t)((py - y) * (int32_t)shown->height / th) * shown->width;
                uint32_t *row = mask + (py - target->y0) * w;
                for (int32_t px = left; px < right; ++px)
                {
                    uint32_t a = source[(px - x) * (int32_t)shown->width / tw] >> 24;
                    uint32_t *m = &row[px - target->x0];
                    uint32_t g = (*m & 255u) * (255u - a) / 255u;
                    *m = g * 0x010101u;
                }
            }
        }
}

static void paint_masked(box_t *b, area_t clip, unsigned depth)
{
    area_t target = meet(clip, extent_of(b));
    int32_t w = target.x1 - target.x0, h = target.y1 - target.y0;
    if (w <= 0 || h <= 0)
        return;
    const box_t *outer_masking = masking;
    uint32_t *black = 0, *white = 0, *mask = 0;
    if (w <= 4096 && h <= 4096 && (uint32_t)(w * h) <= PICTURE_LIMIT)
    {
        black = heap_alloc((uint32_t)(w * h) * 4u);
        white = heap_alloc((uint32_t)(w * h) * 4u);
        mask = heap_alloc((uint32_t)(w * h) * 4u);
    }
    if (!black || !white || !mask)
    {
        /* Too large: painted without its mask */
        heap_free(black);
        heap_free(white);
        heap_free(mask);
        masking = b;
        paint_alone(b, clip, depth + 1);
        masking = outer_masking;
        return;
    }
    const box_t *outer = transforming;
    const canvas_t *outer_canvas = canvas;
    area_t outer_limit = limit;
    int32_t outer_opacity = opacity;
    for (int pass = 0; pass < 2; ++pass)
    {
        uint32_t *pixels = pass ? white : black;
        memset(pixels, pass ? 0xFF : 0, (uint32_t)(w * h) * 4u);
        canvas_t own = {pixels,   w, w, h, target.x0, target.y0, outer_canvas->focus,
                        outer_canvas->caret, 0, 0, 0};
        canvas = &own;
        transforming = masking = b;
        limit = target;
        opacity = 1000;
        paint_alone(b, target, depth + 1);
    }
    memset(mask, 0xFF, (uint32_t)(w * h) * 4u);
    canvas_t own = {mask, w, w, h, target.x0, target.y0, 0, false, 0, 0, 0};
    canvas = &own;
    shape_t shape = {target.x0, target.y0, w, h, {0}, {0}, false};
    int32_t bw = larger(b->w, 1), bh = larger(b->h, 1);
    for (int i = (int)b->style->mask_count - 1; i >= 0; --i)
    {
        layer_t layer = b->style->masks[i];
        if (layer.kind == LAYER_URL)
        {
            /* The first picture; until it comes nothing of the box shows */
            if (layer.url == b->style->mask_image)
                mask_picture(b, &target, mask, w);
            continue;
        }
        for (unsigned k = 0; k < layer.stop_count; ++k)
            layer.stops[k].color &= 0xFF000000u; /* only the alpha counts */
        int32_t x0 = b->x, y0 = b->y;
        if (x0 > target.x0)
            x0 -= (x0 - target.x0 + bw - 1) / bw * bw;
        if (y0 > target.y0)
            y0 -= (y0 - target.y0 + bh - 1) / bh * bh;
        unsigned tiles = 0;
        for (int32_t y = y0; y < target.y1; y += bh)
            for (int32_t x = x0; x < target.x1 && tiles < 4096; x += bw, ++tiles)
                if (x + bw > target.x0 && y + bh > target.y0)
                    paint_gradient(&target, &shape, &layer, x, y, bw, bh);
    }
    canvas = outer_canvas;
    transforming = outer;
    masking = outer_masking;
    limit = outer_limit;
    opacity = outer_opacity;
    uint32_t fade = (uint32_t)(outer_opacity < 1000 ? outer_opacity * 256 / 1000 : 256);
    for (int32_t y = 0; y < h; ++y)
    {
        uint32_t *row = canvas->pixels + (target.y0 + y - canvas->scroll_y) * canvas->stride +
                        (target.x0 - canvas->scroll_x);
        for (int32_t x = 0; x < w; ++x)
        {
            int32_t i = y * w + x;
            uint32_t k = black[i] & 0xFFFFFFu, s = white[i] & 0xFFFFFFu;
            int32_t alpha = 255 - (int32_t)((s >> 8 & 255) - (k >> 8 & 255));
            uint32_t through = 255u - (mask[i] >> 8 & 255u);
            if (alpha <= 0 || !through)
                continue;
            alpha = alpha > 255 ? 255 : alpha;
            uint32_t weight = (through + (through >> 7)) * fade >> 8;
            uint32_t color = weigh((uint32_t)alpha << 24 | k, weight);
            uint32_t a = color >> 24;
            row[x] = (color & 0xFFFFFFu) + weigh(row[x], 256 - a - (a >> 7));
        }
    }
    heap_free(black);
    heap_free(white);
    heap_free(mask);
}

static const box_t *find_body(const box_t *root)
{
    for (const box_t *c = root->first; c; c = c->next)
        if (c->node && c->node->tag == TAG_BODY && !(c->flags & BOX_ANONYMOUS))
            return c;
    return 0;
}

void paint_page(box_t *root, const canvas_t *target)
{
    canvas = target;
    opacity = 1000;
    float_count = positioned_count = 0;
    transforming = fixing = scrolling = 0;
    area_t screen = {target->scroll_x, target->scroll_y, target->scroll_x + target->width,
                     target->scroll_y + target->height};
    limit = screen;
    /* The canvas takes the background of the root, or else of the body. */
    uint32_t page = target->page_color & 0xFFFFFFu;
    propagated = 0;
    const box_t *source = root;
    if (root)
    {
        const box_t *body = find_body(root);
        if (!(root->style->background >> 24) && !root->style->layer_count && body)
            source = propagated = body;
        uint32_t background = source->style->background;
        if (background >> 24)
            page = mix(page, background, background >> 24);
    }
    for (int32_t y = 0; y < target->height; ++y)
    {
        uint32_t *row = target->pixels + y * target->stride;
        for (int32_t x = 0; x < target->width; ++x)
            row[x] = page;
    }
    if (source && source->style->layer_count && !source->style->hidden)
    {
        /* The pictures and gradients of the canvas, from the top of the page */
        static const style_t square = {0};
        box_t whole = *source;
        whole.x = whole.y = 0;
        whole.w = larger(root->x + root->w, screen.x1);
        whole.h = larger(root->y + root->h, target->height);
        whole.border[TOP] = whole.border[RIGHT] = whole.border[BOTTOM] = whole.border[LEFT] = 0;
        shape_t shape = shape_of(&square, 0, 0, whole.w, larger(whole.h, screen.y1));
        background_layers(&screen, &whole, &shape);
    }
    if (root)
        paint_alone(root, screen, 0);
}
