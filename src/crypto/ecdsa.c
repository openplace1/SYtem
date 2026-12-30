#include "bignum.h"
#include "crypto.h"

/* ECDSA verification on P-256 and P-384 (FIPS 186-4). Points use Jacobian coordinates, so
   only the end needs no inversion at all: the x coordinate is compared as r Z^2. Both curves
   have a = -3. */

#define CURVE_LIMBS 12u

typedef struct
{
    uint32_t limbs;
    uint32_t bytes;
    const char *p, *n, *b, *gx, *gy; /* big-endian hex */
} curve_t;

static const curve_t curves[] = {
    {8, 32, "FFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF",
     "FFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551",
     "5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B",
     "6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296",
     "4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5"},
    {12, 48,
     "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFFFF0000000000000000FFFFF"
     "FFF",
     "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFC7634D81F4372DDF581A0DB248B0A77AECEC196ACCC52"
     "973",
     "B3312FA7E23EE7E4988E056BE3F82D19181D9C6EFE8141120314088F5013875AC656398D8A2ED19D2A85C8EDD3EC2"
     "AEF",
     "AA87CA22BE8B05378EB1C71EF320AD746E1D3B628BA79B9859F741E082542A385502F25DBF55296C3A545E3872760"
     "AB7",
     "3617DE4A96262C6F5D9E98BF9292DC29F8F41DBD289A147CE9DA3113B5F0B8C00A60B1CE1D7E819D7A431D7C90EA0"
     "E5F"}};

typedef struct
{
    uint32_t x[CURVE_LIMBS], y[CURVE_LIMBS], z[CURVE_LIMBS]; /* Montgomery form; z = 0: infinity */
} point_t;

typedef struct
{
    const curve_t *curve;
    montgomery_t field;
    uint32_t b[CURVE_LIMBS];
} context_t;

static void read_hex(uint32_t *number, uint32_t limbs, const char *hex)
{
    uint8_t bytes[4 * CURVE_LIMBS];
    uint32_t length = 0;
    for (const char *c = hex; c[0] && c[1]; c += 2)
    {
        unsigned high = c[0] <= '9' ? (unsigned)(c[0] - '0') : (unsigned)(c[0] - 'A' + 10);
        unsigned low = c[1] <= '9' ? (unsigned)(c[1] - '0') : (unsigned)(c[1] - 'A' + 10);
        bytes[length++] = (uint8_t)(high << 4 | low);
    }
    (void)bignum_read(number, limbs, bytes, length);
}

static void field_multiply(const context_t *c, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    montgomery_multiply(&c->field, out, a, b);
}

static void field_add(const context_t *c, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    modular_add(&c->field, out, a, b);
}

static void field_subtract(const context_t *c, uint32_t *out, const uint32_t *a, const uint32_t *b)
{
    modular_subtract(&c->field, out, a, b);
}

static void copy(uint32_t *out, const uint32_t *a, uint32_t limbs)
{
    for (uint32_t i = 0; i < limbs; ++i)
        out[i] = a[i];
}

/* dbl-2001-b */
static void point_double(const context_t *c, point_t *out, const point_t *p)
{
    uint32_t limbs = c->curve->limbs;
    if (bignum_is_zero(p->z, limbs))
    {
        *out = *p;
        return;
    }
    uint32_t delta[CURVE_LIMBS], gamma[CURVE_LIMBS], beta[CURVE_LIMBS], alpha[CURVE_LIMBS];
    uint32_t t1[CURVE_LIMBS], t2[CURVE_LIMBS];
    field_multiply(c, delta, p->z, p->z);
    field_multiply(c, gamma, p->y, p->y);
    field_multiply(c, beta, p->x, gamma);
    field_subtract(c, t1, p->x, delta);
    field_add(c, t2, p->x, delta);
    field_multiply(c, alpha, t1, t2);
    field_add(c, t1, alpha, alpha);
    field_add(c, alpha, t1, alpha); /* 3 (X - delta)(X + delta) */
    point_t r;
    /* Z3 = (Y + Z)^2 - gamma - delta */
    field_add(c, t1, p->y, p->z);
    field_multiply(c, t1, t1, t1);
    field_subtract(c, t1, t1, gamma);
    field_subtract(c, r.z, t1, delta);
    /* X3 = alpha^2 - 8 beta */
    field_add(c, t2, beta, beta);
    field_add(c, t2, t2, t2); /* 4 beta */
    field_multiply(c, t1, alpha, alpha);
    field_subtract(c, t1, t1, t2);
    field_subtract(c, r.x, t1, t2);
    /* Y3 = alpha (4 beta - X3) - 8 gamma^2 */
    field_subtract(c, t2, t2, r.x);
    field_multiply(c, t2, alpha, t2);
    field_multiply(c, t1, gamma, gamma);
    field_add(c, t1, t1, t1);
    field_add(c, t1, t1, t1);
    field_add(c, t1, t1, t1);
    field_subtract(c, r.y, t2, t1);
    *out = r;
}

/* add-2007-bl, with the cases of infinity and of equal points. */
static void point_add(const context_t *c, point_t *out, const point_t *p, const point_t *q)
{
    uint32_t limbs = c->curve->limbs;
    if (bignum_is_zero(p->z, limbs))
    {
        *out = *q;
        return;
    }
    if (bignum_is_zero(q->z, limbs))
    {
        *out = *p;
        return;
    }
    uint32_t z1z1[CURVE_LIMBS], z2z2[CURVE_LIMBS], u1[CURVE_LIMBS], u2[CURVE_LIMBS];
    uint32_t s1[CURVE_LIMBS], s2[CURVE_LIMBS], h[CURVE_LIMBS], i[CURVE_LIMBS], j[CURVE_LIMBS];
    uint32_t r[CURVE_LIMBS], v[CURVE_LIMBS], t[CURVE_LIMBS];
    field_multiply(c, z1z1, p->z, p->z);
    field_multiply(c, z2z2, q->z, q->z);
    field_multiply(c, u1, p->x, z2z2);
    field_multiply(c, u2, q->x, z1z1);
    field_multiply(c, s1, p->y, q->z);
    field_multiply(c, s1, s1, z2z2);
    field_multiply(c, s2, q->y, p->z);
    field_multiply(c, s2, s2, z1z1);
    field_subtract(c, h, u2, u1);
    field_subtract(c, r, s2, s1);
    if (bignum_is_zero(h, limbs))
    {
        if (bignum_is_zero(r, limbs))
            point_double(c, out, p);
        else
            for (uint32_t k = 0; k < limbs; ++k)
                out->x[k] = out->y[k] = out->z[k] = 0;
        return;
    }
    field_add(c, r, r, r);
    field_add(c, i, h, h);
    field_multiply(c, i, i, i);
    field_multiply(c, j, h, i);
    field_multiply(c, v, u1, i);
    point_t result;
    /* X3 = r^2 - J - 2 V */
    field_multiply(c, t, r, r);
    field_subtract(c, t, t, j);
    field_subtract(c, t, t, v);
    field_subtract(c, result.x, t, v);
    /* Y3 = r (V - X3) - 2 S1 J */
    field_subtract(c, t, v, result.x);
    field_multiply(c, t, r, t);
    field_multiply(c, s1, s1, j);
    field_add(c, s1, s1, s1);
    field_subtract(c, result.y, t, s1);
    /* Z3 = ((Z1 + Z2)^2 - Z1Z1 - Z2Z2) H */
    field_add(c, t, p->z, q->z);
    field_multiply(c, t, t, t);
    field_subtract(c, t, t, z1z1);
    field_subtract(c, t, t, z2z2);
    field_multiply(c, result.z, t, h);
    *out = result;
}

/* Reads a point 04 || X || Y that lies on the curve. */
static bool read_point(const context_t *c, point_t *point, const uint8_t *bytes, uint32_t size)
{
    uint32_t limbs = c->curve->limbs, length = c->curve->bytes;
    uint32_t x[CURVE_LIMBS], y[CURVE_LIMBS], left[CURVE_LIMBS], right[CURVE_LIMBS], t[CURVE_LIMBS];
    if (size != 1 + 2 * length || bytes[0] != 4 || !bignum_read(x, limbs, bytes + 1, length) ||
        !bignum_read(y, limbs, bytes + 1 + length, length) ||
        bignum_compare(x, c->field.modulus, limbs) >= 0 ||
        bignum_compare(y, c->field.modulus, limbs) >= 0)
        return false;
    montgomery_into(&c->field, point->x, x);
    montgomery_into(&c->field, point->y, y);
    copy(point->z, c->field.one, limbs);
    /* y^2 = x^3 - 3 x + b */
    field_multiply(c, left, point->y, point->y);
    field_multiply(c, right, point->x, point->x);
    field_multiply(c, right, right, point->x);
    field_add(c, t, point->x, point->x);
    field_add(c, t, t, point->x);
    field_subtract(c, right, right, t);
    field_add(c, right, right, c->b);
    return bignum_compare(left, right, limbs) == 0;
}

/* DER: SEQUENCE { INTEGER r, INTEGER s }, positive and below n. */
static bool read_integer(const uint8_t **at, const uint8_t *end, uint32_t *number, uint32_t limbs,
                         const uint32_t *n)
{
    const uint8_t *c = *at;
    if (end - c < 2 || c[0] != 0x02 || c[1] & 0x80 || c[1] == 0 || end - c - 2 < c[1])
        return false;
    uint32_t length = c[1];
    const uint8_t *bytes = c + 2;
    if (bytes[0] & 0x80 || (length > 1 && bytes[0] == 0 && !(bytes[1] & 0x80)))
        return false;
    if (!bignum_read(number, limbs, bytes, length) || bignum_is_zero(number, limbs) ||
        bignum_compare(number, n, limbs) >= 0)
        return false;
    *at = bytes + length;
    return true;
}

static bool read_signature(const uint8_t *bytes, uint32_t size, uint32_t *r, uint32_t *s,
                           uint32_t limbs, const uint32_t *n)
{
    if (size < 8 || bytes[0] != 0x30)
        return false;
    const uint8_t *at = bytes + 2, *end = bytes + size;
    uint32_t length = bytes[1];
    if (length == 0x81)
    {
        length = bytes[2];
        ++at;
        if (length < 0x80)
            return false;
    }
    else if (length & 0x80)
        return false;
    if ((uint32_t)(end - at) != length)
        return false;
    return read_integer(&at, end, r, limbs, n) && read_integer(&at, end, s, limbs, n) && at == end;
}

bool ecdsa_verify(uint32_t curve_id, const uint8_t *point_bytes, uint32_t point_size,
                  const uint8_t *digest, uint32_t digest_size, const uint8_t *signature,
                  uint32_t signature_size)
{
    if (curve_id != CURVE_P256 && curve_id != CURVE_P384)
        return false;
    static context_t c;
    static montgomery_t order;
    c.curve = &curves[curve_id - 1];
    uint32_t limbs = c.curve->limbs, length = c.curve->bytes;
    uint32_t p[CURVE_LIMBS], n[CURVE_LIMBS], value[CURVE_LIMBS];
    read_hex(p, limbs, c.curve->p);
    read_hex(n, limbs, c.curve->n);
    montgomery_start(&c.field, p, limbs);
    montgomery_start(&order, n, limbs);
    read_hex(value, limbs, c.curve->b);
    montgomery_into(&c.field, c.b, value);
    static point_t g, q, sum, result;
    if (!read_point(&c, &q, point_bytes, point_size))
        return false;
    uint8_t generator[1 + 2 * 48] = {4};
    read_hex(value, limbs, c.curve->gx);
    bignum_write(value, limbs, generator + 1, length);
    read_hex(value, limbs, c.curve->gy);
    bignum_write(value, limbs, generator + 1 + length, length);
    if (!read_point(&c, &g, generator, 1 + 2 * length))
        return false;
    uint32_t r[CURVE_LIMBS], s[CURVE_LIMBS], e[CURVE_LIMBS], w[CURVE_LIMBS], u1[CURVE_LIMBS],
        u2[CURVE_LIMBS];
    if (!read_signature(signature, signature_size, r, s, limbs, n))
        return false;
    /* e: the leftmost bits of the digest, as many as n has. */
    if (!bignum_read(e, limbs, digest, digest_size < length ? digest_size : length))
        return false;
    if (bignum_compare(e, n, limbs) >= 0)
        (void)bignum_subtract(e, e, n, limbs);
    /* w = 1 / s = s^(n - 2) modulo n; u1 = e w, u2 = r w */
    uint32_t exponent[CURVE_LIMBS], two[CURVE_LIMBS] = {2};
    (void)bignum_subtract(exponent, n, two, limbs);
    montgomery_into(&order, s, s);
    montgomery_power(&order, w, s, exponent, limbs);
    montgomery_into(&order, e, e);
    montgomery_into(&order, value, r);
    montgomery_multiply(&order, u1, e, w);
    montgomery_multiply(&order, u2, value, w);
    montgomery_out_of(&order, u1, u1);
    montgomery_out_of(&order, u2, u2);
    /* u1 G + u2 Q, one doubling for both (Shamir's trick). */
    point_add(&c, &sum, &g, &q);
    for (uint32_t k = 0; k < limbs; ++k)
        result.x[k] = result.y[k] = result.z[k] = 0;
    for (uint32_t bit = 32 * limbs; bit-- > 0;)
    {
        point_double(&c, &result, &result);
        uint32_t a = u1[bit / 32] >> (bit % 32) & 1, b = u2[bit / 32] >> (bit % 32) & 1;
        if (a && b)
            point_add(&c, &result, &result, &sum);
        else if (a)
            point_add(&c, &result, &result, &g);
        else if (b)
            point_add(&c, &result, &result, &q);
    }
    if (bignum_is_zero(result.z, limbs))
        return false;
    /* x = X / Z^2 modulo p, and x modulo n must be r: so X = r Z^2, or (r + n) Z^2 when that
       is still below p. */
    uint32_t z2[CURVE_LIMBS], candidate[CURVE_LIMBS], t[CURVE_LIMBS];
    field_multiply(&c, z2, result.z, result.z);
    copy(candidate, r, limbs);
    for (unsigned round = 0; round < 2; ++round)
    {
        montgomery_into(&c.field, t, candidate);
        field_multiply(&c, t, t, z2);
        if (bignum_compare(t, result.x, limbs) == 0)
            return true;
        if (bignum_add(candidate, candidate, n, limbs) || bignum_compare(candidate, p, limbs) >= 0)
            break;
    }
    return false;
}
