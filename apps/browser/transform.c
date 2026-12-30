#include "browser/engine.h"
#include "js/num.h"

/* CSS transforms of boxes: the functions of the list multiplied about the transform-origin.
   They are composed with the script engine's software doubles; painting and hit testing get
   them in fixed point. */

typedef struct
{
    num_t a, b, c, d, e, f;
} matrix_t;

static num_t N(int32_t value)
{
    return num_from_int(value);
}

static matrix_t multiply(const matrix_t *outer, const matrix_t *inner)
{
    return (matrix_t){
        num_add(num_mul(outer->a, inner->a), num_mul(outer->c, inner->b)),
        num_add(num_mul(outer->b, inner->a), num_mul(outer->d, inner->b)),
        num_add(num_mul(outer->a, inner->c), num_mul(outer->c, inner->d)),
        num_add(num_mul(outer->b, inner->c), num_mul(outer->d, inner->d)),
        num_add(num_add(num_mul(outer->a, inner->e), num_mul(outer->c, inner->f)), outer->e),
        num_add(num_add(num_mul(outer->b, inner->e), num_mul(outer->d, inner->f)), outer->f)};
}

static num_t radians(int32_t hundredths)
{
    num_t pi = num_mul(N(4), num_atan(NUM_ONE));
    return num_div(num_mul(N(hundredths), pi), N(18000));
}

static num_t fraction(int32_t value, int32_t whole)
{
    return num_div(N(value), N(whole));
}

static matrix_t matrix_of(const transform_t *t, int32_t width, int32_t height)
{
    matrix_t m = {NUM_ONE, 0, 0, NUM_ONE, 0, 0};
    switch (t->kind)
    {
    case XF_TRANSLATE:
        m.e = N(length_of(&(length_t){t->v[0], t->percent[0], LENGTH_FIXED}, width));
        m.f = N(length_of(&(length_t){t->v[1], t->percent[1], LENGTH_FIXED}, height));
        break;
    case XF_SCALE:
        m.a = fraction(t->v[0], 10000);
        m.d = fraction(t->v[1], 10000);
        break;
    case XF_ROTATE:
    {
        num_t angle = radians(t->v[0]);
        m.a = m.d = num_cos(angle);
        m.b = num_sin(angle);
        m.c = num_negate(m.b);
        break;
    }
    case XF_SKEW:
        m.c = num_tan(radians(t->v[0]));
        m.b = num_tan(radians(t->v[1]));
        break;
    case XF_ROTATE_X:
        m.d = num_cos(radians(t->v[0]));
        break;
    case XF_ROTATE_Y:
        m.a = num_cos(radians(t->v[0]));
        break;
    case XF_MATRIX:
        m = (matrix_t){fraction(t->v[0], 65536),
                       fraction(t->v[1], 65536),
                       fraction(t->v[2], 65536),
                       fraction(t->v[3], 65536),
                       N(t->v[4]),
                       N(t->v[5])};
        break;
    default:
        break;
    }
    return m;
}

static int32_t fixed(num_t value, int32_t unit)
{
    num_t scaled = num_round(num_mul(value, N(unit)));
    if (!num_is_finite(scaled))
        return 0;
    if (num_less(scaled, N(-(1 << 30))))
        return -(1 << 30);
    if (num_less(N(1 << 30), scaled))
        return 1 << 30;
    return num_to_int32(scaled);
}

static affine_t to_affine(const matrix_t *m)
{
    return (affine_t){fixed(m->a, 65536), fixed(m->b, 65536), fixed(m->c, 65536),
                      fixed(m->d, 65536), fixed(m->e, 64),    fixed(m->f, 64)};
}

static matrix_t from_affine(const affine_t *m)
{
    return (matrix_t){fraction(m->a, 65536), fraction(m->b, 65536), fraction(m->c, 65536),
                      fraction(m->d, 65536), fraction(m->e, 64),    fraction(m->f, 64)};
}

bool transform_of(const box_t *box, affine_t *out)
{
    const style_t *s = box->style;
    if (!s->transform_count || box->type == BOX_TEXT || box->type == BOX_INLINE)
        return false;
    int32_t x = box->x + length_of(&s->transform_origin[0], box->w);
    int32_t y = box->y + length_of(&s->transform_origin[1], box->h);
    matrix_t m = {NUM_ONE, 0, 0, NUM_ONE, N(x), N(y)};
    for (unsigned i = 0; i < s->transform_count; ++i)
    {
        matrix_t step = matrix_of(&s->transform[i], box->w, box->h);
        m = multiply(&m, &step);
    }
    matrix_t back = {NUM_ONE, 0, 0, NUM_ONE, N(-x), N(-y)};
    m = multiply(&m, &back);
    *out = to_affine(&m);
    return true;
}

bool transform_invert(const affine_t *affine, affine_t *inverse)
{
    matrix_t m = from_affine(affine);
    num_t det = num_sub(num_mul(m.a, m.d), num_mul(m.b, m.c));
    if (num_less(num_abs(det), num_div(NUM_ONE, N(1 << 20))))
        return false;
    matrix_t i = {num_div(m.d, det),
                  num_div(num_negate(m.b), det),
                  num_div(num_negate(m.c), det),
                  num_div(m.a, det),
                  0,
                  0};
    i.e = num_negate(num_add(num_mul(i.a, m.e), num_mul(i.c, m.f)));
    i.f = num_negate(num_add(num_mul(i.b, m.e), num_mul(i.d, m.f)));
    *inverse = to_affine(&i);
    return true;
}

static int32_t whole(int64_t value) /* 1/65536 to a whole number, rounded */
{
    return (int32_t)((value + 32768) >> 16);
}

void transform_point(const affine_t *m, int32_t x, int32_t y, int32_t *out_x, int32_t *out_y)
{
    *out_x = whole((int64_t)m->a * x + (int64_t)m->c * y + ((int64_t)m->e << 10));
    *out_y = whole((int64_t)m->b * x + (int64_t)m->d * y + ((int64_t)m->f << 10));
}

void transform_area(const affine_t *m, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                    int32_t out[4])
{
    int32_t xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
    for (unsigned i = 0; i < 4; ++i)
    {
        int32_t x, y;
        transform_point(m, xs[i], ys[i], &x, &y);
        if (!i || x < out[0])
            out[0] = x;
        if (!i || y < out[1])
            out[1] = y;
        if (!i || x > out[2])
            out[2] = x;
        if (!i || y > out[3])
            out[3] = y;
    }
}
