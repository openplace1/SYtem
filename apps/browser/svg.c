#include "browser/engine.h"
#include "js/num.h"
#include "lib/heap.h"

/* Inline SVG: the shapes of an svg element are drawn into a picture of the size of its box,
   which is kept until the styles change. Geometry is computed with the script engine's
   software doubles, then the outlines go to a rasterizer like the one of the fonts: each cell
   gets the change of the area right of an edge, in 1/64 pixel, so shapes are anti-aliased.
   Fills follow fill-rule; strokes are made of quads, joins and caps of one orientation, so
   they overlap without holes. Gradients are painted with the color of their middle stop;
   image draws pictures of data: addresses, and clip-path clips with a mask of the shapes of a
   clipPath; text, masks and filters are not drawn. svg_decode draws SVG files of img elements
   the same way, styled by the default sheet only. */

#define CACHE_LIMIT 96u
#define SIDE_LIMIT 4096
#define DEPTH_LIMIT 24
#define POINT_LIMIT 200000u
#define CIRCLE_STEPS 32

typedef struct
{
    num_t a, b, c, d, e, f; /* x' = a x + c y + e, y' = b x + d y + f */
} matrix_t;

typedef struct
{
    int32_t x, y; /* 1/64 px of the picture */
} point_t;

typedef struct
{
    const node_t *node;
    int32_t width;
    int32_t height;
    picture_t picture;
} kept_t;

static kept_t kept[CACHE_LIMIT];
static uint32_t kept_count;

/* The outline being built: contours of points */
static point_t *points;
static uint32_t point_count, point_capacity;
static uint32_t *starts;
static bool *closed;
static uint32_t contour_count, contour_capacity;
static bool failed;

/* The picture being drawn: premultiplied pixels and the cells of the rasterizer */
static uint32_t *pixels;
static int32_t *cells;
static uint8_t *clip_mask; /* coverage 0 to 255 of each pixel, or 0 when nothing clips */
static int32_t width, height, stride;
static const node_t *root_document;

static num_t circle_cos[CIRCLE_STEPS], circle_sin[CIRCLE_STEPS];
static bool circle_ready;

/* Numbers */

static num_t N(int32_t value)
{
    return num_from_int(value);
}

static num_t mul(num_t a, num_t b)
{
    return num_mul(a, b);
}

static num_t add(num_t a, num_t b)
{
    return num_add(a, b);
}

static num_t sub(num_t a, num_t b)
{
    return num_sub(a, b);
}

static num_t quotient(num_t a, num_t b)
{
    return num_div(a, b);
}

static int32_t to_64(num_t value)
{
    num_t scaled = num_round(mul(value, N(64)));
    if (!num_is_finite(scaled))
        return 0;
    if (num_less(scaled, N(-(1 << 28))))
        return -(1 << 28);
    if (num_less(N(1 << 28), scaled))
        return 1 << 28;
    return num_to_int32(scaled);
}

static num_t pi(void)
{
    return num_mul(N(4), num_atan(NUM_ONE));
}

static bool separator(char c)
{
    return is_space(c) || c == ',';
}

/* A number at *p after spaces and a comma; false when none */
static bool number(const char **p, const char *end, num_t *out)
{
    while (*p < end && separator(**p))
        ++*p;
    if (*p >= end)
        return false;
    bool negative = false;
    const char *q = *p;
    if (*q == '-' || *q == '+')
        negative = *q++ == '-';
    uint32_t used = 0;
    num_t value = num_parse(q, (uint32_t)(end - q), &used);
    if (!used)
        return false;
    *p = q + used;
    *out = negative ? num_negate(value) : value;
    return true;
}

/* A flag of an arc: one digit, which may touch the next number */
static bool flag(const char **p, const char *end, bool *out)
{
    while (*p < end && separator(**p))
        ++*p;
    if (*p >= end || (**p != '0' && **p != '1'))
        return false;
    *out = **p == '1';
    ++*p;
    return true;
}

/* A length attribute in user units: a number with px, %, em, pt and the like */
static num_t length_of_text(const char *text, num_t reference, num_t fallback)
{
    if (!text)
        return fallback;
    const char *p = text, *end = text + text_size(text);
    num_t value;
    if (!number(&p, end, &value))
        return fallback;
    if (p < end && *p == '%')
        return quotient(mul(value, reference), N(100));
    if (p + 1 < end && ascii_lower(p[0]) == 'e' && ascii_lower(p[1]) == 'm')
        return mul(value, N(16));
    if (p + 1 < end && ascii_lower(p[0]) == 'p' && ascii_lower(p[1]) == 't')
        return quotient(mul(value, N(4)), N(3));
    if (p + 1 < end && ascii_lower(p[0]) == 'i' && ascii_lower(p[1]) == 'n')
        return mul(value, N(96));
    if (p + 1 < end && ascii_lower(p[0]) == 'c' && ascii_lower(p[1]) == 'm')
        return quotient(mul(value, N(96 * 100)), N(254));
    if (p + 1 < end && ascii_lower(p[0]) == 'm' && ascii_lower(p[1]) == 'm')
        return quotient(mul(value, N(96 * 10)), N(254));
    return value;
}

static num_t attribute_length(const node_t *n, const char *name, num_t reference, num_t fallback)
{
    return length_of_text(node_attribute_text(n, name), reference, fallback);
}

/* Matrices */

static matrix_t identity(void)
{
    return (matrix_t){NUM_ONE, 0, 0, NUM_ONE, 0, 0};
}

/* m then n: the matrix of n applied after m's coordinates, n * m */
static matrix_t multiply(const matrix_t *outer, const matrix_t *inner)
{
    return (matrix_t){add(mul(outer->a, inner->a), mul(outer->c, inner->b)),
                      add(mul(outer->b, inner->a), mul(outer->d, inner->b)),
                      add(mul(outer->a, inner->c), mul(outer->c, inner->d)),
                      add(mul(outer->b, inner->c), mul(outer->d, inner->d)),
                      add(add(mul(outer->a, inner->e), mul(outer->c, inner->f)), outer->e),
                      add(add(mul(outer->b, inner->e), mul(outer->d, inner->f)), outer->f)};
}

static point_t apply(const matrix_t *m, num_t x, num_t y)
{
    return (point_t){to_64(add(add(mul(m->a, x), mul(m->c, y)), m->e)),
                     to_64(add(add(mul(m->b, x), mul(m->d, y)), m->f))};
}

/* The scale of lengths such as stroke widths: the square root of the area factor */
static num_t scale_of(const matrix_t *m)
{
    return num_sqrt(num_abs(sub(mul(m->a, m->d), mul(m->b, m->c))));
}

static bool same_word(const char *p, const char *end, const char *word)
{
    uint32_t n = text_size(word);
    return (uint32_t)(end - p) >= n && same_nocase(p, n, word);
}

/* transform="translate(...) rotate(...) ..." */
static matrix_t parse_transform(const char *text)
{
    matrix_t result = identity();
    if (!text)
        return result;
    const char *p = text, *end = text + text_size(text);
    while (p < end)
    {
        while (p < end && separator(*p))
            ++p;
        const char *name = p;
        while (p < end && *p != '(')
            ++p;
        if (p >= end)
            break;
        const char *name_end = p++;
        while (name_end > name && is_space(name_end[-1]))
            --name_end;
        num_t v[6];
        unsigned count = 0;
        while (count < 6 && number(&p, end, &v[count]))
            ++count;
        while (p < end && *p != ')')
            ++p;
        if (p < end)
            ++p;
        matrix_t m = identity();
        uint32_t length = (uint32_t)(name_end - name);
        if (same_nocase(name, length, "matrix") && count == 6)
            m = (matrix_t){v[0], v[1], v[2], v[3], v[4], v[5]};
        else if (same_nocase(name, length, "translate") && count)
            m.e = v[0], m.f = count > 1 ? v[1] : 0;
        else if (same_nocase(name, length, "scale") && count)
            m.a = v[0], m.d = count > 1 ? v[1] : v[0];
        else if (same_nocase(name, length, "rotate") && count)
        {
            num_t angle = quotient(mul(v[0], pi()), N(180));
            num_t c = num_cos(angle), s = num_sin(angle);
            m = (matrix_t){c, s, num_negate(s), c, 0, 0};
            if (count == 3)
            {
                matrix_t to = {NUM_ONE, 0, 0, NUM_ONE, v[1], v[2]};
                matrix_t back = {NUM_ONE, 0, 0, NUM_ONE, num_negate(v[1]), num_negate(v[2])};
                matrix_t turned = multiply(&to, &m);
                m = multiply(&turned, &back);
            }
        }
        else if (same_nocase(name, length, "skewx") && count)
            m.c = num_tan(quotient(mul(v[0], pi()), N(180)));
        else if (same_nocase(name, length, "skewy") && count)
            m.b = num_tan(quotient(mul(v[0], pi()), N(180)));
        result = multiply(&result, &m);
    }
    return result;
}

/* The outline */

static bool grow(void **data, uint32_t *capacity, uint32_t needed, uint32_t item)
{
    if (needed <= *capacity)
        return true;
    uint32_t more = *capacity ? *capacity * 2 : 256;
    while (more < needed)
        more *= 2;
    void *bigger = heap_resize(*data, more * item);
    if (!bigger)
        return false;
    *data = bigger;
    *capacity = more;
    return true;
}

static void outline_reset(void)
{
    point_count = 0;
    contour_count = 0;
}

static void begin_contour(void)
{
    uint32_t capacity = contour_capacity;
    if (failed || !grow((void **)&starts, &capacity, contour_count + 1, sizeof(uint32_t)) ||
        !grow((void **)&closed, &contour_capacity, contour_count + 1, sizeof(bool)))
    {
        failed = true;
        return;
    }
    if (contour_count && starts[contour_count - 1] == point_count)
        --contour_count; /* an empty contour is replaced */
    starts[contour_count] = point_count;
    closed[contour_count] = false;
    ++contour_count;
}

static void add_point(point_t p)
{
    if (failed || !contour_count || point_count >= POINT_LIMIT ||
        !grow((void **)&points, &point_capacity, point_count + 1, sizeof(point_t)))
    {
        failed = true;
        return;
    }
    if (point_count > starts[contour_count - 1] && points[point_count - 1].x == p.x &&
        points[point_count - 1].y == p.y)
        return;
    points[point_count++] = p;
}

static void close_contour(void)
{
    if (contour_count)
        closed[contour_count - 1] = true;
}

static point_t last_point(void)
{
    return point_count ? points[point_count - 1] : (point_t){0, 0};
}

static int32_t absolute(int32_t value)
{
    return value < 0 ? -value : value;
}

/* A cubic Bézier in picture coordinates, in a power of two of steps */
static void cubic(point_t p0, point_t p1, point_t p2, point_t p3)
{
    int32_t deviation = absolute(p0.x - 2 * p1.x + p2.x) + absolute(p0.y - 2 * p1.y + p2.y) +
                        absolute(p1.x - 2 * p2.x + p3.x) + absolute(p1.y - 2 * p2.y + p3.y);
    int shift = 0;
    while (shift < 7 && 12 * (1 << (2 * shift)) < deviation)
        ++shift;
    int64_t n = 1 << shift;
    for (int64_t i = 1; i <= n; ++i)
    {
        int64_t j = n - i;
        int64_t a = j * j * j, b = 3 * j * j * i, c = 3 * j * i * i, d = i * i * i;
        point_t q = {(int32_t)((a * p0.x + b * p1.x + c * p2.x + d * p3.x) >> (3 * shift)),
                     (int32_t)((a * p0.y + b * p1.y + c * p2.y + d * p3.y) >> (3 * shift))};
        add_point(q);
    }
}

/* An elliptical arc in user space from (x1, y1) to (x2, y2), as the A command of paths */
static void arc(const matrix_t *m, num_t x1, num_t y1, num_t rx, num_t ry, num_t degrees,
                bool large, bool sweep, num_t x2, num_t y2)
{
    rx = num_abs(rx);
    ry = num_abs(ry);
    if (num_is_zero(rx) || num_is_zero(ry))
    {
        add_point(apply(m, x2, y2));
        return;
    }
    num_t phi = quotient(mul(degrees, pi()), N(180));
    num_t cs = num_cos(phi), sn = num_sin(phi);
    num_t hx = quotient(sub(x1, x2), N(2)), hy = quotient(sub(y1, y2), N(2));
    num_t x1p = add(mul(cs, hx), mul(sn, hy));
    num_t y1p = sub(mul(cs, hy), mul(sn, hx));
    num_t lambda = add(quotient(mul(x1p, x1p), mul(rx, rx)), quotient(mul(y1p, y1p), mul(ry, ry)));
    if (num_less(NUM_ONE, lambda))
    {
        num_t root = num_sqrt(lambda);
        rx = mul(rx, root);
        ry = mul(ry, root);
    }
    num_t rx2 = mul(rx, rx), ry2 = mul(ry, ry);
    num_t a = mul(rx2, mul(y1p, y1p)), b = mul(ry2, mul(x1p, x1p));
    num_t top = sub(sub(mul(rx2, ry2), a), b);
    num_t factor = num_is_negative(top) || num_is_zero(add(a, b))
                       ? 0
                       : num_sqrt(quotient(top, add(a, b)));
    if (large == sweep)
        factor = num_negate(factor);
    num_t cxp = mul(factor, quotient(mul(rx, y1p), ry));
    num_t cyp = num_negate(mul(factor, quotient(mul(ry, x1p), rx)));
    num_t cx = add(sub(mul(cs, cxp), mul(sn, cyp)), quotient(add(x1, x2), N(2)));
    num_t cy = add(add(mul(sn, cxp), mul(cs, cyp)), quotient(add(y1, y2), N(2)));
    num_t start = num_atan2(quotient(sub(y1p, cyp), ry), quotient(sub(x1p, cxp), rx));
    num_t stop = num_atan2(quotient(sub(num_negate(y1p), cyp), ry),
                           quotient(sub(num_negate(x1p), cxp), rx));
    num_t delta = sub(stop, start);
    num_t turn = mul(N(2), pi());
    if (!sweep && num_less(0, delta))
        delta = sub(delta, turn);
    else if (sweep && num_less(delta, 0))
        delta = add(delta, turn);
    /* Steps of about 2/r radians keep the chords within half a pixel. */
    num_t radius = mul(num_less(rx, ry) ? ry : rx, scale_of(m));
    int32_t steps = num_to_int32(num_ceil(mul(num_abs(delta), quotient(radius, N(2)))));
    steps = steps < 4 ? 4 : steps > 256 ? 256 : steps;
    for (int32_t i = 1; i <= steps; ++i)
    {
        num_t angle = add(start, quotient(mul(delta, N(i)), N(steps)));
        num_t c = num_cos(angle), s = num_sin(angle);
        num_t x = add(cx, sub(mul(mul(rx, cs), c), mul(mul(ry, sn), s)));
        num_t y = add(cy, add(mul(mul(rx, sn), c), mul(mul(ry, cs), s)));
        add_point(i == steps ? apply(m, x2, y2) : apply(m, x, y));
    }
}

/* Path data */
static void path_outline(const char *d, const matrix_t *m)
{
    if (!d)
        return;
    const char *p = d, *end = d + text_size(d);
    num_t x = 0, y = 0, start_x = 0, start_y = 0, cx = 0, cy = 0; /* cx, cy: last control */
    char command = 0, previous = 0;
    bool open = false;
    while (p < end && !failed)
    {
        while (p < end && separator(*p))
            ++p;
        if (p >= end)
            break;
        char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        {
            command = c;
            ++p;
        }
        else if (!command)
            return;
        bool relative = command >= 'a';
        char upper = (char)(relative ? command - 32 : command);
        num_t ox = relative ? x : 0, oy = relative ? y : 0;
        num_t v[7];
        switch (upper)
        {
        case 'M':
            if (!number(&p, end, &v[0]) || !number(&p, end, &v[1]))
                return;
            x = start_x = add(ox, v[0]);
            y = start_y = add(oy, v[1]);
            begin_contour();
            add_point(apply(m, x, y));
            open = true;
            command = relative ? 'l' : 'L'; /* pairs after a move are lines */
            break;
        case 'Z':
            close_contour();
            x = start_x;
            y = start_y;
            open = false;
            command = 0;
            break;
        case 'L':
        case 'H':
        case 'V':
        {
            bool ok = upper == 'L' ? number(&p, end, &v[0]) && number(&p, end, &v[1])
                                   : number(&p, end, &v[0]);
            if (!ok)
                return;
            if (!open)
            {
                begin_contour();
                add_point(apply(m, x, y));
                open = true;
            }
            if (upper != 'V')
                x = add(upper == 'H' ? (relative ? x : 0) : ox, v[0]);
            if (upper != 'H')
                y = add(upper == 'V' ? (relative ? y : 0) : oy, upper == 'V' ? v[0] : v[1]);
            add_point(apply(m, x, y));
            break;
        }
        case 'C':
        case 'S':
        case 'Q':
        case 'T':
        {
            unsigned need = upper == 'C' ? 6 : upper == 'T' ? 2 : 4;
            for (unsigned i = 0; i < need; ++i)
                if (!number(&p, end, &v[i]))
                    return;
            if (!open)
            {
                begin_contour();
                add_point(apply(m, x, y));
                open = true;
            }
            char last = (char)(previous >= 'a' ? previous - 32 : previous);
            num_t x1, y1, x2, y2, ex, ey;
            if (upper == 'C' || upper == 'S')
            {
                if (upper == 'C')
                    x1 = add(ox, v[0]), y1 = add(oy, v[1]), x2 = add(ox, v[2]), y2 = add(oy, v[3]),
                    ex = add(ox, v[4]), ey = add(oy, v[5]);
                else
                {
                    bool mirror = last == 'C' || last == 'S';
                    x1 = mirror ? sub(mul(N(2), x), cx) : x;
                    y1 = mirror ? sub(mul(N(2), y), cy) : y;
                    x2 = add(ox, v[0]), y2 = add(oy, v[1]), ex = add(ox, v[2]), ey = add(oy, v[3]);
                }
                cx = x2;
                cy = y2;
            }
            else
            {
                num_t qx, qy;
                if (upper == 'Q')
                    qx = add(ox, v[0]), qy = add(oy, v[1]), ex = add(ox, v[2]), ey = add(oy, v[3]);
                else
                {
                    bool mirror = last == 'Q' || last == 'T';
                    qx = mirror ? sub(mul(N(2), x), cx) : x;
                    qy = mirror ? sub(mul(N(2), y), cy) : y;
                    ex = add(ox, v[0]), ey = add(oy, v[1]);
                }
                cx = qx;
                cy = qy;
                /* The quadratic as a cubic */
                x1 = add(x, quotient(mul(N(2), sub(qx, x)), N(3)));
                y1 = add(y, quotient(mul(N(2), sub(qy, y)), N(3)));
                x2 = add(ex, quotient(mul(N(2), sub(qx, ex)), N(3)));
                y2 = add(ey, quotient(mul(N(2), sub(qy, ey)), N(3)));
            }
            cubic(last_point(), apply(m, x1, y1), apply(m, x2, y2), apply(m, ex, ey));
            x = ex;
            y = ey;
            break;
        }
        case 'A':
        {
            bool large, sweep;
            if (!number(&p, end, &v[0]) || !number(&p, end, &v[1]) || !number(&p, end, &v[2]) ||
                !flag(&p, end, &large) || !flag(&p, end, &sweep) || !number(&p, end, &v[3]) ||
                !number(&p, end, &v[4]))
                return;
            if (!open)
            {
                begin_contour();
                add_point(apply(m, x, y));
                open = true;
            }
            num_t ex = add(ox, v[3]), ey = add(oy, v[4]);
            arc(m, x, y, v[0], v[1], v[2], large, sweep, ex, ey);
            x = ex;
            y = ey;
            break;
        }
        default:
            return;
        }
        previous = upper == 'M' ? 'M' : (char)(relative ? upper + 32 : upper);
        if (upper == 'Z')
            previous = 'Z';
    }
}

static void ellipse_outline(const matrix_t *m, num_t cx, num_t cy, num_t rx, num_t ry)
{
    if (!num_less(0, rx) || !num_less(0, ry))
        return;
    begin_contour();
    add_point(apply(m, add(cx, rx), cy));
    arc(m, add(cx, rx), cy, rx, ry, 0, false, true, sub(cx, rx), cy);
    arc(m, sub(cx, rx), cy, rx, ry, 0, false, true, add(cx, rx), cy);
    close_contour();
}

static void rect_outline(const node_t *n, const matrix_t *m, num_t vw, num_t vh)
{
    num_t x = attribute_length(n, "x", vw, 0), y = attribute_length(n, "y", vh, 0);
    num_t w = attribute_length(n, "width", vw, 0), h = attribute_length(n, "height", vh, 0);
    if (!num_less(0, w) || !num_less(0, h))
        return;
    const char *rx_text = node_attribute_text(n, "rx"), *ry_text = node_attribute_text(n, "ry");
    num_t rx = length_of_text(rx_text, vw, 0), ry = length_of_text(ry_text, vh, 0);
    if (!rx_text)
        rx = ry;
    if (!ry_text)
        ry = rx;
    num_t half_w = quotient(w, N(2)), half_h = quotient(h, N(2));
    rx = num_less(half_w, rx) ? half_w : rx;
    ry = num_less(half_h, ry) ? half_h : ry;
    num_t right = add(x, w), bottom = add(y, h);
    begin_contour();
    if (!num_less(0, rx) || !num_less(0, ry))
    {
        add_point(apply(m, x, y));
        add_point(apply(m, right, y));
        add_point(apply(m, right, bottom));
        add_point(apply(m, x, bottom));
        close_contour();
        return;
    }
    add_point(apply(m, add(x, rx), y));
    add_point(apply(m, sub(right, rx), y));
    arc(m, sub(right, rx), y, rx, ry, 0, false, true, right, add(y, ry));
    add_point(apply(m, right, sub(bottom, ry)));
    arc(m, right, sub(bottom, ry), rx, ry, 0, false, true, sub(right, rx), bottom);
    add_point(apply(m, add(x, rx), bottom));
    arc(m, add(x, rx), bottom, rx, ry, 0, false, true, x, sub(bottom, ry));
    add_point(apply(m, x, add(y, ry)));
    arc(m, x, add(y, ry), rx, ry, 0, false, true, add(x, rx), y);
    close_contour();
}

static void points_outline(const node_t *n, const matrix_t *m, bool close)
{
    const char *text = node_attribute_text(n, "points");
    if (!text)
        return;
    const char *p = text, *end = text + text_size(text);
    num_t x, y;
    begin_contour();
    while (number(&p, end, &x) && number(&p, end, &y))
        add_point(apply(m, x, y));
    if (close)
        close_contour();
}

/* Rasterizing */

static int32_t clamp(int32_t value, int32_t low, int32_t high)
{
    return value < low ? low : value > high ? high : value;
}

static int32_t top_row, bottom_row; /* rows the cells were touched in */

/* a * b / c with a 64-bit product and a 32-bit quotient, without 64-bit division */
static int32_t muldiv(int32_t a, int32_t b, int32_t c)
{
    int64_t product = (int64_t)a * b;
    int32_t quotient_part, remainder;
    __asm__("idivl %4"
            : "=a"(quotient_part), "=d"(remainder)
            : "a"((int32_t)product), "d"((int32_t)(product >> 32)), "rm"(c));
    (void)remainder;
    return quotient_part;
}

/* As in the fonts: a cell gets the change of the area right of the line from the cell before;
   64 times the height covered in a row is a whole pixel. */
static void line(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    x0 = clamp(x0, 0, width * 64);
    x1 = clamp(x1, 0, width * 64);
    y0 = clamp(y0, 0, height * 64);
    y1 = clamp(y1, 0, height * 64);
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
    if ((y0 >> 6) < top_row)
        top_row = y0 >> 6;
    if (((y1 + 63) >> 6) > bottom_row)
        bottom_row = (y1 + 63) >> 6;
    int32_t dx = x1 - x0, dy = y1 - y0;
    for (int32_t row = y0 >> 6; row * 64 < y1 && row < height; ++row)
    {
        int32_t top = row * 64 > y0 ? row * 64 : y0,
                bottom = row * 64 + 64 < y1 ? row * 64 + 64 : y1;
        int32_t xa = x0 + muldiv(dx, top - y0, dy), xb = x0 + muldiv(dx, bottom - y0, dy);
        int32_t d = (bottom - top) * direction;
        int32_t lo = xa < xb ? xa : xb, hi = xa < xb ? xb : xa;
        int32_t *row_cells = cells + row * stride;
        int32_t c0 = lo >> 6, c1 = (hi + 63) >> 6;
        if (c1 <= c0 + 1)
        {
            int32_t middle = ((xa + xb) >> 1) - (c0 << 6);
            row_cells[c0] += d * (64 - middle);
            row_cells[c0 + 1] += d * middle;
            continue;
        }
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
            row_cells[c] += d * (area - previous);
            previous = area;
        }
        row_cells[c1] += d * (64 - previous);
    }
}

static void polygon(const point_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i)
    {
        const point_t *a = &p[i], *b = &p[(i + 1) % n];
        line(a->x, a->y, b->x, b->y);
    }
}

/* A polygon turned so that its area is positive, for strokes that must add up */
static void positive_polygon(point_t *p, uint32_t n)
{
    int64_t area = 0;
    for (uint32_t i = 0; i < n; ++i)
    {
        const point_t *a = &p[i], *b = &p[(i + 1) % n];
        area += (int64_t)a->x * b->y - (int64_t)b->x * a->y;
    }
    if (area < 0)
        for (uint32_t i = 0; i < n / 2; ++i)
        {
            point_t t = p[i];
            p[i] = p[n - 1 - i];
            p[n - 1 - i] = t;
        }
    polygon(p, n);
}

static void disc(point_t center, int32_t radius)
{
    point_t ring[CIRCLE_STEPS];
    num_t r = N(radius);
    for (unsigned i = 0; i < CIRCLE_STEPS; ++i)
        ring[i] = (point_t){center.x + num_to_int32(num_round(mul(r, circle_cos[i]))),
                            center.y + num_to_int32(num_round(mul(r, circle_sin[i])))};
    positive_polygon(ring, CIRCLE_STEPS);
}

static uint32_t isqrt64(uint64_t value)
{
    uint64_t root = 0, bit = 1ULL << 62;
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
    return (uint32_t)root;
}

/* The offset of half the stroke left of a segment, in 1/64 px */
static point_t normal(point_t a, point_t b, int32_t half)
{
    int32_t dx = b.x - a.x, dy = b.y - a.y;
    uint32_t length = isqrt64((uint64_t)((int64_t)dx * dx + (int64_t)dy * dy));
    if (!length)
        return (point_t){0, 0};
    return (point_t){muldiv(-dy, half, (int32_t)length), muldiv(dx, half, (int32_t)length)};
}

static void stroke_contour(const point_t *p, uint32_t n, bool is_closed, int32_t half,
                           const svg_paint_t *paint)
{
    if (n < 2)
    {
        if (n == 1 && paint->linecap == CAP_ROUND)
            disc(p[0], half);
        return;
    }
    uint32_t segments = is_closed ? n : n - 1;
    for (uint32_t i = 0; i < segments; ++i)
    {
        point_t a = p[i], b = p[(i + 1) % n];
        point_t o = normal(a, b, half);
        point_t quad[4] = {{a.x + o.x, a.y + o.y},
                           {b.x + o.x, b.y + o.y},
                           {b.x - o.x, b.y - o.y},
                           {a.x - o.x, a.y - o.y}};
        positive_polygon(quad, 4);
    }
    /* Joins at the inner points, and at every point of a closed contour */
    for (uint32_t i = is_closed ? 0 : 1; i < (is_closed ? n : n - 1); ++i)
    {
        point_t v = p[i], before = p[(i + n - 1) % n], after = p[(i + 1) % n];
        if (paint->round_join)
        {
            disc(v, half);
            continue;
        }
        point_t n1 = normal(before, v, half), n2 = normal(v, after, half);
        for (int side = -1; side <= 1; side += 2)
        {
            point_t wedge[4];
            wedge[0] = v;
            wedge[1] = (point_t){v.x + side * n1.x, v.y + side * n1.y};
            /* The miter point, when it is within four half widths of the point */
            num_t dot = add(mul(N(n1.x), N(n2.x)), mul(N(n1.y), N(n2.y)));
            num_t h2 = mul(N(half), N(half));
            uint32_t count = 3;
            /* (n1 + n2) * h2 / (h2 + dot) reaches the corner; past 4 half widths it is cut */
            if (num_less(quotient(h2, N(8)), add(h2, dot)))
            {
                num_t f = quotient(h2, add(h2, dot));
                point_t tip = {num_to_int32(num_round(mul(N(n1.x + n2.x), f))),
                               num_to_int32(num_round(mul(N(n1.y + n2.y), f)))};
                wedge[2] = (point_t){v.x + side * tip.x, v.y + side * tip.y};
                count = 4;
            }
            wedge[count - 1] = (point_t){v.x + side * n2.x, v.y + side * n2.y};
            positive_polygon(wedge, count);
        }
    }
    if (is_closed)
        return;
    for (int end = 0; end < 2; ++end)
    {
        point_t tip = end ? p[n - 1] : p[0], next = end ? p[n - 2] : p[1];
        if (paint->linecap == CAP_ROUND)
            disc(tip, half);
        else if (paint->linecap == CAP_SQUARE)
        {
            point_t o = normal(next, tip, half);
            point_t out = {-o.y, o.x}; /* along the segment, away from it */
            point_t quad[4] = {{tip.x + o.x, tip.y + o.y},
                               {tip.x + o.x + out.x, tip.y + o.y + out.y},
                               {tip.x - o.x + out.x, tip.y - o.y + out.y},
                               {tip.x - o.x, tip.y - o.y}};
            positive_polygon(quad, 4);
        }
    }
}

static uint32_t blend_channel(uint32_t source, uint32_t target, uint32_t alpha)
{
    return source + target * (255 - alpha) / 255;
}

/* Puts the cells on the picture in a color, then clears them. */
static void composite(uint32_t color, int32_t opacity, bool even_odd)
{
    uint32_t alpha = (color >> 24) * (uint32_t)opacity / 1000;
    int32_t first = clamp(top_row, 0, height), last = clamp(bottom_row, 0, height);
    for (int32_t y = first; y < last; ++y)
    {
        int32_t sum = 0;
        int32_t *row_cells = cells + y * stride;
        uint32_t *row = pixels + y * width;
        for (int32_t x = 0; x < width; ++x)
        {
            sum += row_cells[x];
            row_cells[x] = 0;
            int32_t coverage = sum < 0 ? -sum : sum;
            if (even_odd)
            {
                coverage &= 8191;
                if (coverage > 4096)
                    coverage = 8192 - coverage;
            }
            else if (coverage > 4096)
                coverage = 4096;
            if (!coverage)
                continue;
            uint32_t a = (alpha * (uint32_t)coverage + 2048) >> 12;
            if (clip_mask)
                a = a * clip_mask[y * width + x] / 255;
            if (!a)
                continue;
            uint32_t r = (color >> 16 & 255) * a / 255, g = (color >> 8 & 255) * a / 255,
                     b = (color & 255) * a / 255;
            uint32_t old = row[x];
            row[x] = blend_channel(a, old >> 24, a) << 24 |
                     blend_channel(r, old >> 16 & 255, a) << 16 |
                     blend_channel(g, old >> 8 & 255, a) << 8 | blend_channel(b, old & 255, a);
        }
        row_cells[width] = row_cells[width + 1] = 0;
    }
    top_row = height;
    bottom_row = 0;
}

/* Adds the shape in the cells to a clip mask, then clears them */
static void composite_mask(uint8_t *mask, bool even_odd)
{
    int32_t first = clamp(top_row, 0, height), last = clamp(bottom_row, 0, height);
    for (int32_t y = first; y < last; ++y)
    {
        int32_t sum = 0;
        int32_t *row_cells = cells + y * stride;
        uint8_t *row = mask + y * width;
        for (int32_t x = 0; x < width; ++x)
        {
            sum += row_cells[x];
            row_cells[x] = 0;
            int32_t coverage = sum < 0 ? -sum : sum;
            if (even_odd)
            {
                coverage &= 8191;
                if (coverage > 4096)
                    coverage = 8192 - coverage;
            }
            else if (coverage > 4096)
                coverage = 4096;
            uint32_t c = ((uint32_t)coverage * 255 + 2048) >> 12;
            row[x] = (uint8_t)(c + row[x] * (255 - c) / 255);
        }
        row_cells[width] = row_cells[width + 1] = 0;
    }
    top_row = height;
    bottom_row = 0;
}

/* Paint */

static bool named(const node_t *n, const char *name)
{
    return n->type == NODE_ELEMENT && n->name && same_nocase(n->name, text_size(n->name), name);
}

static const char *style_value(const char *style, const char *property)
{
    if (!style)
        return 0;
    uint32_t length = text_size(property);
    for (const char *p = style; *p; ++p)
        if (same_nocase(p, length, property) && (p == style || p[-1] == ';' || is_space(p[-1])))
        {
            const char *q = p + length;
            while (is_space(*q))
                ++q;
            if (*q == ':')
                return q + 1;
        }
    return 0;
}

/* The color of a stop: stop-color and stop-opacity, as attributes or in its style */
static uint32_t stop_color(const node_t *stop)
{
    const char *style = node_attribute_text(stop, "style");
    const char *text = style_value(style, "stop-color");
    if (!text)
        text = node_attribute_text(stop, "stop-color");
    uint32_t color = 0xFF000000u;
    if (text)
    {
        while (is_space(*text))
            ++text;
        uint32_t n = 0;
        while (text[n] && text[n] != ';')
            ++n;
        while (n && is_space(text[n - 1]))
            --n;
        if (!css_parse_color(text, n, &color))
            color = 0xFF000000u;
    }
    const char *opacity = style_value(style, "stop-opacity");
    if (!opacity)
        opacity = node_attribute_text(stop, "stop-opacity");
    num_t value;
    if (opacity && number(&opacity, opacity + text_size(opacity), &value))
    {
        int32_t a = num_to_int32(num_round(mul(value, N(255))));
        a = clamp(a, 0, 255);
        color = (color & 0xFFFFFFu) | (uint32_t)((int32_t)(color >> 24) * a / 255) << 24;
    }
    return color;
}

/* A gradient stands for the color of its middle stop; href of a gradient lends its stops. */
static bool gradient_color(const char *id, uint32_t *color)
{
    const node_t *g = id ? node_find_id((node_t *)root_document, id) : 0;
    for (int depth = 0; g && depth < 4; ++depth)
    {
        if (!named(g, "lineargradient") && !named(g, "radialgradient"))
            return false;
        const node_t *stops[64];
        uint32_t count = 0;
        for (const node_t *c = g->first; c && count < 64; c = c->next)
            if (named(c, "stop"))
                stops[count++] = c;
        if (count)
        {
            *color = stop_color(stops[count / 2]);
            return true;
        }
        const char *href = node_attribute_text(g, "href");
        if (!href)
            href = node_attribute_text(g, "xlink:href");
        g = href && *href == '#' ? node_find_id((node_t *)root_document, href + 1) : 0;
    }
    return false;
}

static bool paint_color(uint8_t kind, uint32_t color, const char *url, const style_t *s,
                        uint32_t *out)
{
    switch (kind)
    {
    case PAINT_COLOR:
        *out = color;
        return color >> 24 != 0;
    case PAINT_CURRENT:
        *out = s->color;
        return s->color >> 24 != 0;
    case PAINT_URL:
        if (gradient_color(url, out))
            return true;
        *out = color;
        return color >> 24 != 0;
    default:
        return false;
    }
}

/* Fills and strokes the outline built for a shape. */
static void paint_shape(const style_t *s, const matrix_t *m, int32_t opacity)
{
    const svg_paint_t *paint = s->svg;
    if (!paint || failed || s->hidden)
        return;
    uint32_t color;
    if (paint_color(paint->fill_kind, paint->fill, paint->fill_url, s, &color))
    {
        for (uint32_t c = 0; c < contour_count; ++c)
        {
            uint32_t first = starts[c], last = c + 1 < contour_count ? starts[c + 1] : point_count;
            if (last - first >= 3)
                polygon(points + first, last - first);
        }
        composite(color, opacity * paint->fill_opacity / 1000, paint->even_odd);
    }
    if (paint_color(paint->stroke_kind, paint->stroke, paint->stroke_url, s, &color) &&
        paint->stroke_width > 0)
    {
        int32_t half = to_64(quotient(mul(N(paint->stroke_width), scale_of(m)), N(128)));
        if (half < 8)
            half = 8; /* a hairline still shows */
        if (half > 256 * 64)
            half = 256 * 64;
        for (uint32_t c = 0; c < contour_count; ++c)
        {
            uint32_t first = starts[c], last = c + 1 < contour_count ? starts[c + 1] : point_count;
            stroke_contour(points + first, last - first, closed[c], half, paint);
        }
        composite(color, opacity * paint->stroke_opacity / 1000, false);
    }
}

/* viewBox="min-x min-y width height"; false without a valid one */
static bool view_box(const node_t *n, num_t box[4])
{
    const char *text = node_attribute_text(n, "viewbox");
    if (!text)
        return false;
    const char *p = text, *end = text + text_size(text);
    for (unsigned i = 0; i < 4; ++i)
        if (!number(&p, end, &box[i]))
            return false;
    return num_less(0, box[2]) && num_less(0, box[3]);
}

/* The matrix that fits a viewBox into a viewport, by preserveAspectRatio */
static matrix_t fit(const node_t *n, const num_t box[4], num_t x, num_t y, num_t w, num_t h)
{
    num_t sx = quotient(w, box[2]), sy = quotient(h, box[3]);
    const char *ratio = node_attribute_text(n, "preserveaspectratio");
    const char *end = ratio ? ratio + text_size(ratio) : 0;
    while (ratio && ratio < end && is_space(*ratio))
        ++ratio;
    if (ratio && same_word(ratio, end, "none"))
        return (matrix_t){sx, 0, 0, sy, sub(x, mul(box[0], sx)), sub(y, mul(box[1], sy))};
    bool slice = false;
    int align_x = 1, align_y = 1; /* 0 min, 1 mid, 2 max */
    if (ratio && ratio + 8 <= end && ascii_lower(ratio[0]) == 'x')
    {
        align_x = same_word(ratio + 1, end, "min") ? 0 : same_word(ratio + 1, end, "max") ? 2 : 1;
        align_y = same_word(ratio + 5, end, "min") ? 0 : same_word(ratio + 5, end, "max") ? 2 : 1;
        for (const char *p = ratio + 8; p + 5 <= end; ++p)
            if (same_word(p, end, "slice"))
                slice = true;
    }
    num_t s = num_less(sx, sy) != slice ? sx : sy;
    num_t extra_x = sub(w, mul(box[2], s)), extra_y = sub(h, mul(box[3], s));
    num_t tx = sub(add(x, quotient(mul(extra_x, N(align_x)), N(2))), mul(box[0], s));
    num_t ty = sub(add(y, quotient(mul(extra_y, N(align_y)), N(2))), mul(box[1], s));
    return (matrix_t){s, 0, 0, s, tx, ty};
}

/* The outline of a basic shape; false for elements that are not one */
static bool shape_outline(const node_t *n, const matrix_t *m, num_t vw, num_t vh)
{
    outline_reset();
    if (named(n, "path"))
        path_outline(node_attribute_text(n, "d"), m);
    else if (named(n, "rect"))
        rect_outline(n, m, vw, vh);
    else if (named(n, "circle"))
    {
        num_t diagonal = num_sqrt(quotient(add(mul(vw, vw), mul(vh, vh)), N(2)));
        num_t r = attribute_length(n, "r", diagonal, 0);
        ellipse_outline(m, attribute_length(n, "cx", vw, 0), attribute_length(n, "cy", vh, 0), r, r);
    }
    else if (named(n, "ellipse"))
        ellipse_outline(m, attribute_length(n, "cx", vw, 0), attribute_length(n, "cy", vh, 0),
                        attribute_length(n, "rx", vw, 0), attribute_length(n, "ry", vh, 0));
    else if (named(n, "line"))
    {
        begin_contour();
        add_point(apply(m, attribute_length(n, "x1", vw, 0), attribute_length(n, "y1", vh, 0)));
        add_point(apply(m, attribute_length(n, "x2", vw, 0), attribute_length(n, "y2", vh, 0)));
    }
    else if (named(n, "polyline") || named(n, "polygon"))
        points_outline(n, m, named(n, "polygon"));
    else
        return false; /* defs, gradients, text and the like */
    return true;
}

/* The element a url(#id) in a property names, as an attribute or in the style attribute */
static const node_t *referenced(const node_t *n, const char *property)
{
    const char *text = style_value(node_attribute_text(n, "style"), property);
    if (!text)
        text = node_attribute_text(n, property);
    if (!text)
        return 0;
    while (is_space(*text))
        ++text;
    if (!same_nocase(text, 4, "url("))
        return 0;
    text += 4;
    while (is_space(*text) || *text == '"' || *text == '\'')
        ++text;
    if (*text != '#')
        return 0;
    char id[64];
    unsigned k = 0;
    for (++text; *text && *text != ')' && *text != '"' && *text != '\'' && !is_space(*text) &&
                 k + 1 < sizeof(id);
         ++text)
        id[k++] = *text;
    id[k] = '\0';
    return k ? node_find_id((node_t *)root_document, id) : 0;
}

/* A mask of the shapes of a clipPath, within the mask of clip paths around it; 0 when it cannot
   be made */
static uint8_t *clip_of(const node_t *clip, const matrix_t *m, num_t vw, num_t vh)
{
    uint8_t *mask = heap_alloc((uint32_t)(width * height));
    if (!mask)
        return 0;
    memset(mask, 0, (uint32_t)(width * height));
    matrix_t own = parse_transform(node_attribute_text(clip, "transform"));
    matrix_t base = multiply(m, &own);
    for (const node_t *c = clip->first; c; c = c->next)
    {
        if (c->type != NODE_ELEMENT)
            continue;
        const node_t *shape = c;
        matrix_t place = identity();
        if (named(c, "use"))
        {
            const char *href = node_attribute_text(c, "href");
            if (!href)
                href = node_attribute_text(c, "xlink:href");
            shape = href && *href == '#' ? node_find_id((node_t *)root_document, href + 1) : 0;
            if (!shape)
                continue;
            place = (matrix_t){NUM_ONE, 0, 0, NUM_ONE, attribute_length(c, "x", vw, 0),
                               attribute_length(c, "y", vh, 0)};
        }
        matrix_t t = parse_transform(node_attribute_text(c, "transform"));
        matrix_t cm = multiply(&base, &t);
        cm = multiply(&cm, &place);
        if (shape != c)
        {
            matrix_t inner = parse_transform(node_attribute_text(shape, "transform"));
            cm = multiply(&cm, &inner);
        }
        failed = false;
        if (!shape_outline(shape, &cm, vw, vh) || failed)
            continue;
        for (uint32_t k = 0; k < contour_count; ++k)
        {
            uint32_t first = starts[k], last = k + 1 < contour_count ? starts[k + 1] : point_count;
            if (last - first >= 3)
                polygon(points + first, last - first);
        }
        const char *rule = style_value(node_attribute_text(shape, "style"), "clip-rule");
        if (!rule)
            rule = node_attribute_text(shape, "clip-rule");
        while (rule && is_space(*rule))
            ++rule;
        composite_mask(mask, rule && same_nocase(rule, 7, "evenodd"));
    }
    failed = false;
    if (clip_mask)
        for (int32_t i = 0; i < width * height; ++i)
            mask[i] = (uint8_t)(mask[i] * clip_mask[i] / 255);
    return mask;
}

/* The bytes of a data: address, base64 or with %XX escapes, in new memory */
static uint8_t *data_bytes(const char *text, uint32_t *size)
{
    if (!text || !same_nocase(text, 5, "data:"))
        return 0;
    const char *comma = text;
    bool base64 = false;
    for (; *comma && *comma != ','; ++comma)
        if (same_nocase(comma, 7, ";base64"))
            base64 = true;
    if (!*comma)
        return 0;
    uint8_t *data = heap_alloc(text_size(comma) + 1);
    if (!data)
        return 0;
    uint32_t used = 0, bits = 0, count = 0;
    for (const char *p = comma + 1; *p; ++p)
    {
        char c = *p;
        if (base64)
        {
            int value = c >= 'A' && c <= 'Z'   ? c - 'A'
                        : c >= 'a' && c <= 'z' ? c - 'a' + 26
                        : c >= '0' && c <= '9' ? c - '0' + 52
                        : c == '+' || c == '-' ? 62
                        : c == '/' || c == '_' ? 63
                                               : -1;
            if (value < 0)
                continue;
            bits = bits << 6 | (uint32_t)value;
            count += 6;
            if (count >= 8)
            {
                count -= 8;
                data[used++] = (uint8_t)(bits >> count);
            }
        }
        else if (c == '%' && p[1] && p[2])
        {
            int h = p[1], l = p[2];
            h = h <= '9' ? h - '0' : (h | 32) - 'a' + 10;
            l = l <= '9' ? l - '0' : (l | 32) - 'a' + 10;
            data[used++] = (uint8_t)(h << 4 | l);
            p += 2;
        }
        else
            data[used++] = (uint8_t)c;
    }
    *size = used;
    return data;
}

/* 16.16 fixed point of a number */
static int64_t fixed(num_t value)
{
    return (int64_t)num_to_int32(num_round(mul(value, N(65536))));
}

/* An image element with a picture of a data: address; other addresses are not fetched */
static void draw_image(const node_t *n, const matrix_t *m, int32_t opacity, num_t vw, num_t vh)
{
    const char *href = node_attribute_text(n, "href");
    if (!href)
        href = node_attribute_text(n, "xlink:href");
    uint32_t size = 0;
    uint8_t *data = data_bytes(href, &size);
    if (!data)
        return;
    picture_t picture;
    int32_t result = picture_decode(data, size, 1u << 22, &picture);
    heap_free(data);
    if (result != 0)
        return;
    num_t pw = N((int32_t)picture.width), ph = N((int32_t)picture.height);
    num_t x = attribute_length(n, "x", vw, 0), y = attribute_length(n, "y", vh, 0);
    num_t w = attribute_length(n, "width", vw, pw), h = attribute_length(n, "height", vh, ph);
    num_t box[4] = {0, 0, pw, ph};
    matrix_t placed = fit(n, box, x, y, w, h);
    matrix_t t = multiply(m, &placed); /* picture pixels to picture pixels of ours */
    num_t det = sub(mul(t.a, t.d), mul(t.b, t.c));
    if (num_is_zero(det))
    {
        picture_free(&picture);
        return;
    }
    /* the inverse, from our pixels to the picture's */
    num_t ia = quotient(t.d, det), ib = quotient(sub(0, t.b), det);
    num_t ic = quotient(sub(0, t.c), det), id = quotient(t.a, det);
    num_t ie = sub(0, add(mul(ia, t.e), mul(ic, t.f)));
    num_t jf = sub(0, add(mul(ib, t.e), mul(id, t.f)));
    int64_t fa = fixed(ia), fb = fixed(ib), fc = fixed(ic), fd = fixed(id), fe = fixed(ie),
            ff = fixed(jf);
    /* the rows and columns the picture covers */
    int32_t left = width, top = height, right = 0, bottom = 0;
    for (unsigned k = 0; k < 4; ++k)
    {
        point_t p = apply(&t, k & 1 ? pw : 0, k & 2 ? ph : 0);
        int32_t px0 = p.x >> 6, py0 = p.y >> 6, px1 = (p.x + 63) >> 6, py1 = (p.y + 63) >> 6;
        left = px0 < left ? px0 : left;
        top = py0 < top ? py0 : top;
        right = px1 > right ? px1 : right;
        bottom = py1 > bottom ? py1 : bottom;
    }
    left = clamp(left, 0, width);
    right = clamp(right, 0, width);
    top = clamp(top, 0, height);
    bottom = clamp(bottom, 0, height);
    int32_t pwi = (int32_t)picture.width, phi = (int32_t)picture.height;
    for (int32_t yy = top; yy < bottom; ++yy)
        for (int32_t xx = left; xx < right; ++xx)
        {
            int64_t cx = (int64_t)xx * 65536 + 32768, cy = (int64_t)yy * 65536 + 32768;
            /* 16.16 times 16.16 is 32.32; the offsets go up to it */
            int32_t u = (int32_t)((fa * cx + fc * cy + (fe << 16)) >> 32);
            int32_t v = (int32_t)((fb * cx + fd * cy + (ff << 16)) >> 32);
            if (u < 0 || v < 0 || u >= pwi || v >= phi)
                continue;
            uint32_t source = picture.pixels[v * pwi + u];
            uint32_t a = (source >> 24) * (uint32_t)opacity / 1000;
            if (clip_mask)
                a = a * clip_mask[yy * width + xx] / 255;
            if (!a)
                continue;
            uint32_t r = (source >> 16 & 255) * a / 255, g = (source >> 8 & 255) * a / 255,
                     b = (source & 255) * a / 255;
            uint32_t *target = &pixels[yy * width + xx], old = *target;
            *target = blend_channel(a, old >> 24, a) << 24 |
                      blend_channel(r, old >> 16 & 255, a) << 16 |
                      blend_channel(g, old >> 8 & 255, a) << 8 | blend_channel(b, old & 255, a);
        }
    picture_free(&picture);
}

static void draw_children(const node_t *parent, const matrix_t *m, int32_t opacity, num_t vw,
                          num_t vh, int depth);

static void draw_inside(const node_t *n, const matrix_t *m, int32_t opacity, num_t vw,
                        num_t vh, int depth);

static void draw_element(const node_t *n, const matrix_t *outer, int32_t opacity, num_t vw,
                         num_t vh, int depth)
{
    if (depth > DEPTH_LIMIT || n->type != NODE_ELEMENT || !n->style ||
        n->style->display == DISPLAY_NONE)
        return;
    matrix_t own = parse_transform(node_attribute_text(n, "transform"));
    matrix_t m = multiply(outer, &own);
    const node_t *clip = referenced(n, "clip-path");
    if (!clip || !named(clip, "clippath"))
    {
        draw_inside(n, &m, opacity, vw, vh, depth);
        return;
    }
    uint8_t *saved = clip_mask, *mask = clip_of(clip, &m, vw, vh);
    if (mask)
        clip_mask = mask;
    draw_inside(n, &m, opacity, vw, vh, depth);
    clip_mask = saved;
    heap_free(mask);
}

static void draw_inside(const node_t *n, const matrix_t *given, int32_t opacity, num_t vw,
                        num_t vh, int depth)
{
    if (depth > DEPTH_LIMIT || n->type != NODE_ELEMENT || !n->style ||
        n->style->display == DISPLAY_NONE)
        return;
    const style_t *s = n->style;
    matrix_t m = *given;
    opacity = opacity * s->opacity / 1000;
    if (!opacity)
        return;
    if (named(n, "g") || named(n, "a") || named(n, "switch"))
    {
        draw_children(n, &m, opacity, vw, vh, depth + 1);
        return;
    }
    if (named(n, "svg"))
    {
        num_t x = attribute_length(n, "x", vw, 0), y = attribute_length(n, "y", vh, 0);
        num_t w = attribute_length(n, "width", vw, vw), h = attribute_length(n, "height", vh, vh);
        num_t box[4];
        matrix_t inner = {NUM_ONE, 0, 0, NUM_ONE, x, y};
        if (view_box(n, box))
            inner = fit(n, box, x, y, w, h), vw = box[2], vh = box[3];
        else
            vw = w, vh = h;
        matrix_t combined = multiply(&m, &inner);
        draw_children(n, &combined, opacity, vw, vh, depth + 1);
        return;
    }
    if (named(n, "use"))
    {
        const char *href = node_attribute_text(n, "href");
        if (!href)
            href = node_attribute_text(n, "xlink:href");
        const node_t *target =
            href && *href == '#' ? node_find_id((node_t *)root_document, href + 1) : 0;
        if (!target || target == n)
            return;
        num_t x = attribute_length(n, "x", vw, 0), y = attribute_length(n, "y", vh, 0);
        matrix_t place = {NUM_ONE, 0, 0, NUM_ONE, x, y};
        matrix_t moved = multiply(&m, &place);
        if (named(target, "symbol"))
        {
            num_t w = attribute_length(n, "width", vw, vw), h = attribute_length(n, "height", vh, vh);
            num_t box[4];
            matrix_t inner = identity();
            if (view_box(target, box))
                inner = fit(target, box, 0, 0, w, h), vw = box[2], vh = box[3];
            matrix_t combined = multiply(&moved, &inner);
            draw_children(target, &combined, opacity, vw, vh, depth + 1);
        }
        else
            draw_element(target, &moved, opacity, vw, vh, depth + 1);
        return;
    }
    if (named(n, "image"))
    {
        draw_image(n, &m, opacity, vw, vh);
        return;
    }
    if (shape_outline(n, &m, vw, vh) && point_count && !failed)
        paint_shape(s, &m, opacity);
    failed = false;
}

static void draw_children(const node_t *parent, const matrix_t *m, int32_t opacity, num_t vw,
                          num_t vh, int depth)
{
    for (const node_t *c = parent->first; c; c = c->next)
        draw_element(c, m, opacity, vw, vh, depth);
}

/* Interface */

void svg_natural_size(const node_t *svg, int32_t *w, int32_t *h)
{
    num_t box[4];
    bool has_box = view_box(svg, box);
    const char *wt = node_attribute_text(svg, "width"), *ht = node_attribute_text(svg, "height");
    bool wp = wt && wt[0] && wt[text_size(wt) - 1] == '%', hp = ht && ht[0] && ht[text_size(ht) - 1] == '%';
    num_t width_value = wt && !wp ? length_of_text(wt, 0, 0) : 0;
    num_t height_value = ht && !hp ? length_of_text(ht, 0, 0) : 0;
    bool has_w = num_less(0, width_value), has_h = num_less(0, height_value);
    if (!has_w && !has_h)
    {
        width_value = N(300);
        height_value = has_box ? quotient(mul(N(300), box[3]), box[2]) : N(150);
    }
    else if (!has_h)
        height_value = has_box ? quotient(mul(width_value, box[3]), box[2]) : N(150);
    else if (!has_w)
        width_value = has_box ? quotient(mul(height_value, box[2]), box[3]) : N(300);
    *w = num_to_int32(num_round(width_value));
    *h = num_to_int32(num_round(height_value));
}

void svg_forget(void)
{
    for (uint32_t i = 0; i < kept_count; ++i)
        picture_free(&kept[i].picture);
    kept_count = 0;
}

static void prepare_circle(void)
{
    if (circle_ready)
        return;
    for (unsigned i = 0; i < CIRCLE_STEPS; ++i)
    {
        num_t angle = quotient(mul(mul(N(2), pi()), N((int32_t)i)), N(CIRCLE_STEPS));
        circle_cos[i] = num_cos(angle);
        circle_sin[i] = num_sin(angle);
    }
    circle_ready = true;
}

static bool render(const node_t *svg, int32_t w, int32_t h, picture_t *out);

const picture_t *svg_picture(const node_t *svg, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0 || w > SIDE_LIMIT || h > SIDE_LIMIT || !svg->style)
        return 0;
    for (uint32_t i = 0; i < kept_count; ++i)
        if (kept[i].node == svg && kept[i].width == w && kept[i].height == h)
            return kept[i].picture.pixels ? &kept[i].picture : 0;
    if (kept_count == CACHE_LIMIT)
    {
        picture_free(&kept[0].picture);
        for (uint32_t i = 1; i < kept_count; ++i)
            kept[i - 1] = kept[i];
        --kept_count;
    }
    kept_t *entry = &kept[kept_count++];
    *entry = (kept_t){.node = svg, .width = w, .height = h};
    return render(svg, w, h, &entry->picture) ? &entry->picture : 0;
}

/* Draws an svg element into a new picture; false when nothing shows or memory ran out */
static bool render(const node_t *svg, int32_t w, int32_t h, picture_t *out)
{
    *out = (picture_t){0};
    prepare_circle();
    width = w;
    height = h;
    stride = w + 2;
    pixels = heap_alloc((uint32_t)(w * h) * 4u);
    cells = heap_alloc((uint32_t)(stride * h) * 4u);
    if (!pixels || !cells)
    {
        heap_free(pixels);
        heap_free(cells);
        pixels = 0;
        cells = 0;
        return false;
    }
    clip_mask = 0;
    memset(pixels, 0, (uint32_t)(w * h) * 4u);
    memset(cells, 0, (uint32_t)(stride * h) * 4u);
    top_row = height;
    bottom_row = 0;
    failed = false;
    root_document = svg;
    while (root_document->parent)
        root_document = root_document->parent;
    num_t box[4];
    matrix_t m = identity();
    num_t vw = N(w), vh = N(h);
    if (view_box(svg, box))
    {
        m = fit(svg, box, 0, 0, N(w), N(h));
        vw = box[2];
        vh = box[3];
    }
    draw_children(svg, &m, 1000, vw, vh, 0);
    heap_free(cells);
    cells = 0;
    /* Back to straight alpha */
    bool any = false;
    for (int32_t i = 0; i < w * h; ++i)
    {
        uint32_t p = pixels[i], a = p >> 24;
        if (!a)
            continue;
        any = true;
        uint32_t r = (p >> 16 & 255) * 255 / a, g = (p >> 8 & 255) * 255 / a, b = (p & 255) * 255 / a;
        pixels[i] = a << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
    }
    if (!any)
    {
        heap_free(pixels);
        pixels = 0;
        return false;
    }
    *out = (picture_t){(uint32_t)w, (uint32_t)h, pixels};
    pixels = 0;
    return true;
}

/* Whether data starts like an SVG file: <svg, or <?xml, a comment or a doctype before it */
static bool looks_like_svg(const uint8_t *data, uint32_t size)
{
    uint32_t i = 0;
    if (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF)
        i = 3;
    while (i < size && is_space((char)data[i]))
        ++i;
    if (i + 4 > size || data[i] != '<')
        return false;
    if (same_nocase((const char *)data + i, 4, "<svg"))
        return true;
    if (data[i + 1] != '?' && data[i + 1] != '!')
        return false;
    uint32_t end = size < i + 4096 ? size : i + 4096;
    for (uint32_t k = i; k + 4 <= end; ++k)
        if (same_nocase((const char *)data + k, 4, "<svg"))
            return true;
    return false;
}

int32_t svg_decode(const uint8_t *data, uint32_t size, uint32_t pixel_limit, picture_t *picture)
{
    if (!data || !looks_like_svg(data, size))
        return PICTURE_UNKNOWN;
    if (!pixel_limit)
        return PICTURE_TOO_BIG;
    node_t *top = html_parse_fragment(0, (const char *)data, size);
    node_t *svg = top;
    while (svg && !(svg->type == NODE_ELEMENT && named(svg, "svg")))
    {
        if (svg->first)
            svg = svg->first;
        else
        {
            while (svg && !svg->next)
                svg = svg->parent;
            if (svg)
                svg = svg->next;
        }
    }
    if (!svg)
        return PICTURE_DAMAGED;
    css_style_alone(top);
    if (!svg->style)
        return PICTURE_NO_MEMORY;
    int32_t w, h;
    svg_natural_size(svg, &w, &h);
    if (w <= 0 || h <= 0)
        return PICTURE_DAMAGED;
    /* within the sides the pictures of inline svg have and the pixels allowed */
    while (w > SIDE_LIMIT || h > SIDE_LIMIT || (uint32_t)w * (uint32_t)h > pixel_limit)
    {
        w = (w + 1) / 2;
        h = (h + 1) / 2;
    }
    if (!render(svg, w, h, picture))
    {
        /* a file that draws nothing is a clear picture */
        picture->pixels = heap_alloc((uint32_t)(w * h) * 4u);
        if (!picture->pixels)
            return PICTURE_NO_MEMORY;
        memset(picture->pixels, 0, (uint32_t)(w * h) * 4u);
        picture->width = (uint32_t)w;
        picture->height = (uint32_t)h;
    }
    return 0;
}
