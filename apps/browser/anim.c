#include "browser/engine.h"
#include "lib/heap.h"

/* CSS animations and transitions. Each element with either keeps a record: its values as the
   cascade gave them, the animations running with their frames turned into values, and the
   transitions of the channels that changed. At each step the record's values for the time are
   written over the element's style in place, so boxes keep pointing at it; when a channel that
   moves boxes changes, the page is laid out again. Times are in ms, progress in 1/65536. */

#define RECORD_LIMIT 1024u
#define TRANSITION_SLOTS 4u
#define EVENT_LIMIT 64u
#define ONE 65536

typedef struct
{
    int32_t opacity;
    uint32_t color, background, outline_color, border_color[4];
    length_t position[2], origin[2], inset[4], width, height, max_height, margin[4], padding[4];
    bool hidden;
    uint8_t transform_count;
    uint8_t reserved[2];
    transform_t transform[TRANSFORM_LIMIT];
} values_t;

typedef struct
{
    char name[64];
    uint32_t start;   /* when it began, its delay not counted */
    uint32_t elapsed; /* paused: the time it had run */
    bool paused;
    uint8_t phase; /* told by events: 0 not yet, 1 running, 2 ended */
    int32_t iteration;
    uint32_t frame_count;
    keyframe_t *frames; /* their declarations stay in the page until the next layout */
    values_t *values;   /* of each frame */
    uint32_t channels;
} run_t;

typedef struct
{
    uint8_t channel;
    bool used;
    uint32_t start;
    int32_t duration;
    int32_t delay;
    easing_t easing;
    values_t from, to;
} transition_t;

typedef struct
{
    node_t *node;
    uint8_t pseudo; /* 0 the element, 1 ::before, 2 ::after */
    bool seen;
    values_t base;   /* as the cascade gave it */
    values_t *shown; /* what animations and transitions give, while they run */
    uint32_t shown_channels;
    run_t runs[ANIMATION_LIMIT];
    unsigned run_count;
    transition_t *transitions; /* TRANSITION_SLOTS, while one runs */
    bool running;              /* its values will still change */
} record_t;

typedef struct
{
    node_t *node;
    const char *type;
    char name[64];
    uint32_t elapsed;
} event_t;

uint32_t (*anim_clock)(void);

static record_t *records[RECORD_LIMIT];
static unsigned record_count;
static event_t events[EVENT_LIMIT];
static unsigned event_head, event_count;

static const char *const channel_names[CHANNEL_COUNT] = {
    "opacity",      "transform",     "transform-origin",    "color",      "background-color",
    "border-color", "outline-color", "background-position", "visibility", "top",
    "width",        "height",        "max-height",          "margin",     "padding"};

static uint32_t now_ms(void)
{
    return anim_clock ? anim_clock() : 0;
}

static void copy_name(char *target, const char *name, uint32_t capacity)
{
    uint32_t i = 0;
    while (name && name[i] && i + 1 < capacity)
        target[i] = name[i], ++i;
    target[i] = 0;
}

static bool same_name(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static void queue_event(node_t *node, const char *type, const char *name, uint32_t elapsed)
{
    if (event_count == EVENT_LIMIT)
        return;
    event_t *e = &events[(event_head + event_count++) % EVENT_LIMIT];
    e->node = node;
    e->type = type;
    copy_name(e->name, name, sizeof(e->name));
    e->elapsed = elapsed;
}

bool anim_event(node_t **target, const char **type, char *name, uint32_t capacity,
                uint32_t *elapsed_ms)
{
    if (!event_count)
        return false;
    const event_t *e = &events[event_head];
    event_head = (event_head + 1) % EVENT_LIMIT;
    --event_count;
    *target = e->node;
    *type = e->type;
    copy_name(name, e->name, capacity);
    *elapsed_ms = e->elapsed;
    return true;
}

/* Values of styles */

static void values_get(const style_t *s, values_t *v)
{
    *v = (values_t){0};
    v->opacity = s->opacity;
    v->color = s->color;
    v->background = s->background;
    v->outline_color = s->outline_color;
    for (unsigned i = 0; i < 4; ++i)
    {
        v->border_color[i] = s->border_color[i];
        v->inset[i] = s->inset[i];
        v->margin[i] = s->margin[i];
        v->padding[i] = s->padding[i];
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        v->position[i] = s->background_position[i];
        v->origin[i] = s->transform_origin[i];
    }
    v->width = s->width;
    v->height = s->height;
    v->max_height = s->max_height;
    v->hidden = s->hidden;
    v->transform_count =
        (uint8_t)(s->transform_count < TRANSFORM_LIMIT ? s->transform_count : TRANSFORM_LIMIT);
    for (unsigned i = 0; i < v->transform_count; ++i)
        v->transform[i] = s->transform[i];
}

static bool same_length(const length_t *a, const length_t *b)
{
    return a->px == b->px && a->percent == b->percent && a->kind == b->kind;
}

static bool same_lengths(const length_t *a, const length_t *b, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (!same_length(&a[i], &b[i]))
            return false;
    return true;
}

static bool same_transform(const values_t *a, const values_t *b)
{
    if (a->transform_count != b->transform_count)
        return false;
    const uint8_t *p = (const uint8_t *)a->transform, *q = (const uint8_t *)b->transform;
    for (uint32_t i = 0; i < a->transform_count * sizeof(transform_t); ++i)
        if (p[i] != q[i])
            return false;
    return true;
}

/* The channels in which two values differ */
static uint32_t differences(const values_t *a, const values_t *b)
{
    uint32_t bits = 0;
    if (a->opacity != b->opacity)
        bits |= 1u << CHANNEL_OPACITY;
    if (!same_transform(a, b))
        bits |= 1u << CHANNEL_TRANSFORM;
    if (!same_lengths(a->origin, b->origin, 2))
        bits |= 1u << CHANNEL_ORIGIN;
    if (a->color != b->color)
        bits |= 1u << CHANNEL_COLOR;
    if (a->background != b->background)
        bits |= 1u << CHANNEL_BACKGROUND;
    for (unsigned i = 0; i < 4; ++i)
        if (a->border_color[i] != b->border_color[i])
            bits |= 1u << CHANNEL_BORDER_COLOR;
    if (a->outline_color != b->outline_color)
        bits |= 1u << CHANNEL_OUTLINE_COLOR;
    if (!same_lengths(a->position, b->position, 2))
        bits |= 1u << CHANNEL_POSITION;
    if (a->hidden != b->hidden)
        bits |= 1u << CHANNEL_VISIBILITY;
    if (!same_lengths(a->inset, b->inset, 4))
        bits |= 1u << CHANNEL_INSET;
    if (!same_length(&a->width, &b->width))
        bits |= 1u << CHANNEL_WIDTH;
    if (!same_length(&a->height, &b->height))
        bits |= 1u << CHANNEL_HEIGHT;
    if (!same_length(&a->max_height, &b->max_height))
        bits |= 1u << CHANNEL_MAX_HEIGHT;
    if (!same_lengths(a->margin, b->margin, 4))
        bits |= 1u << CHANNEL_MARGIN;
    if (!same_lengths(a->padding, b->padding, 4))
        bits |= 1u << CHANNEL_PADDING;
    return bits;
}

/* Copies the channels of from into v */
static void take(values_t *v, const values_t *from, uint32_t channels)
{
    if (channels & 1u << CHANNEL_OPACITY)
        v->opacity = from->opacity;
    if (channels & 1u << CHANNEL_TRANSFORM)
    {
        v->transform_count = from->transform_count;
        for (unsigned i = 0; i < from->transform_count; ++i)
            v->transform[i] = from->transform[i];
    }
    if (channels & 1u << CHANNEL_ORIGIN)
        v->origin[0] = from->origin[0], v->origin[1] = from->origin[1];
    if (channels & 1u << CHANNEL_COLOR)
        v->color = from->color;
    if (channels & 1u << CHANNEL_BACKGROUND)
        v->background = from->background;
    if (channels & 1u << CHANNEL_BORDER_COLOR)
        for (unsigned i = 0; i < 4; ++i)
            v->border_color[i] = from->border_color[i];
    if (channels & 1u << CHANNEL_OUTLINE_COLOR)
        v->outline_color = from->outline_color;
    if (channels & 1u << CHANNEL_POSITION)
        v->position[0] = from->position[0], v->position[1] = from->position[1];
    if (channels & 1u << CHANNEL_VISIBILITY)
        v->hidden = from->hidden;
    for (unsigned i = 0; i < 4; ++i)
    {
        if (channels & 1u << CHANNEL_INSET)
            v->inset[i] = from->inset[i];
        if (channels & 1u << CHANNEL_MARGIN)
            v->margin[i] = from->margin[i];
        if (channels & 1u << CHANNEL_PADDING)
            v->padding[i] = from->padding[i];
    }
    if (channels & 1u << CHANNEL_WIDTH)
        v->width = from->width;
    if (channels & 1u << CHANNEL_HEIGHT)
        v->height = from->height;
    if (channels & 1u << CHANNEL_MAX_HEIGHT)
        v->max_height = from->max_height;
}

/* Writes values into a style; the transform list stays in v */
static void put(style_t *s, const values_t *v)
{
    s->opacity = v->opacity;
    s->color = v->color;
    s->background = v->background;
    s->outline_color = v->outline_color;
    for (unsigned i = 0; i < 4; ++i)
    {
        s->border_color[i] = v->border_color[i];
        s->inset[i] = v->inset[i];
        s->margin[i] = v->margin[i];
        s->padding[i] = v->padding[i];
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        s->background_position[i] = v->position[i];
        s->transform_origin[i] = v->origin[i];
    }
    s->width = v->width;
    s->height = v->height;
    s->max_height = v->max_height;
    s->hidden = v->hidden;
    s->transform_count = v->transform_count;
    s->transform = v->transform_count ? v->transform : 0;
}

/* Between values: f of the way from a to b, in 1/65536, which easing may take past the ends */

static int32_t between(int32_t a, int32_t b, int32_t f)
{
    return a + (int32_t)(((int64_t)(b - a) * f) >> 16);
}

static uint32_t between_colors(uint32_t a, uint32_t b, int32_t f)
{
    uint32_t result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8)
    {
        int32_t value = between((int32_t)(a >> shift & 255), (int32_t)(b >> shift & 255), f);
        result |= (uint32_t)(value < 0 ? 0 : value > 255 ? 255 : value) << shift;
    }
    return result;
}

static length_t between_lengths(const length_t *a, const length_t *b, int32_t f)
{
    if (a->kind != LENGTH_FIXED || b->kind != LENGTH_FIXED)
        return f < ONE / 2 ? *a : *b;
    return (length_t){between(a->px, b->px, f), between(a->percent, b->percent, f), LENGTH_FIXED};
}

static transform_t identity_of(int32_t kind)
{
    transform_t t = {.kind = kind};
    if (kind == XF_SCALE)
        t.v[0] = t.v[1] = 10000;
    if (kind == XF_MATRIX)
        t.v[0] = t.v[3] = 65536;
    return t;
}

static void between_transforms(values_t *out, const values_t *a, const values_t *b, int32_t f)
{
    /* none stands for the same functions doing nothing */
    unsigned count =
        a->transform_count > b->transform_count ? a->transform_count : b->transform_count;
    bool alike =
        !a->transform_count || !b->transform_count || a->transform_count == b->transform_count;
    for (unsigned i = 0; i < count && alike; ++i)
        if (i < a->transform_count && i < b->transform_count)
            alike = a->transform[i].kind == b->transform[i].kind;
    if (!alike)
    {
        const values_t *near = f < ONE / 2 ? a : b;
        out->transform_count = near->transform_count;
        for (unsigned i = 0; i < near->transform_count; ++i)
            out->transform[i] = near->transform[i];
        return;
    }
    out->transform_count = (uint8_t)count;
    for (unsigned i = 0; i < count; ++i)
    {
        const transform_t *other = i < a->transform_count ? &a->transform[i] : &b->transform[i];
        transform_t x = i < a->transform_count ? a->transform[i] : identity_of(other->kind);
        transform_t y = i < b->transform_count ? b->transform[i] : identity_of(other->kind);
        transform_t *t = &out->transform[i];
        t->kind = x.kind;
        for (unsigned k = 0; k < 6; ++k)
            t->v[k] = between(x.v[k], y.v[k], f);
        for (unsigned k = 0; k < 2; ++k)
            t->percent[k] = between(x.percent[k], y.percent[k], f);
    }
}

/* The channels given of a and b, f of the way, into out */
static void between_values(values_t *out, const values_t *a, const values_t *b, int32_t f,
                           uint32_t channels)
{
    if (channels & 1u << CHANNEL_OPACITY)
    {
        int32_t o = between(a->opacity, b->opacity, f);
        out->opacity = o < 0 ? 0 : o > 1000 ? 1000 : o;
    }
    if (channels & 1u << CHANNEL_TRANSFORM)
        between_transforms(out, a, b, f);
    if (channels & 1u << CHANNEL_COLOR)
        out->color = between_colors(a->color, b->color, f);
    if (channels & 1u << CHANNEL_BACKGROUND)
        out->background = between_colors(a->background, b->background, f);
    if (channels & 1u << CHANNEL_OUTLINE_COLOR)
        out->outline_color = between_colors(a->outline_color, b->outline_color, f);
    if (channels & 1u << CHANNEL_VISIBILITY)
        out->hidden = f <= 0 ? a->hidden : f >= ONE ? b->hidden : a->hidden && b->hidden;
    for (unsigned i = 0; i < 4; ++i)
    {
        if (channels & 1u << CHANNEL_BORDER_COLOR)
            out->border_color[i] = between_colors(a->border_color[i], b->border_color[i], f);
        if (channels & 1u << CHANNEL_INSET)
            out->inset[i] = between_lengths(&a->inset[i], &b->inset[i], f);
        if (channels & 1u << CHANNEL_MARGIN)
            out->margin[i] = between_lengths(&a->margin[i], &b->margin[i], f);
        if (channels & 1u << CHANNEL_PADDING)
            out->padding[i] = between_lengths(&a->padding[i], &b->padding[i], f);
    }
    for (unsigned i = 0; i < 2; ++i)
    {
        if (channels & 1u << CHANNEL_ORIGIN)
            out->origin[i] = between_lengths(&a->origin[i], &b->origin[i], f);
        if (channels & 1u << CHANNEL_POSITION)
            out->position[i] = between_lengths(&a->position[i], &b->position[i], f);
    }
    if (channels & 1u << CHANNEL_WIDTH)
        out->width = between_lengths(&a->width, &b->width, f);
    if (channels & 1u << CHANNEL_HEIGHT)
        out->height = between_lengths(&a->height, &b->height, f);
    if (channels & 1u << CHANNEL_MAX_HEIGHT)
        out->max_height = between_lengths(&a->max_height, &b->max_height, f);
}

/* Timing functions */

/* A cubic Bezier curve from 0 to 1 with control points p1 and p2, at t; all in 1/65536 */
static int32_t curve(int32_t p1, int32_t p2, int32_t t)
{
    int64_t u = ONE - t;
    int64_t a = (3 * u * u >> 16) * t >> 16;
    int64_t b = (3 * u * t >> 16) * t >> 16;
    int64_t c = ((int64_t)t * t >> 16) * t >> 16;
    return (int32_t)((a * p1 >> 16) + (b * p2 >> 16) + c);
}

static int32_t ease(const easing_t *e, int32_t x)
{
    if (e->kind == EASE_STEPS)
    {
        int32_t n = e->steps ? e->steps : 1;
        if (x >= ONE)
            return ONE;
        if (x < 0)
            return 0;
        int32_t step = (int32_t)(((int64_t)x * n) >> 16);
        int32_t jumps = n;
        if (e->jump == 1 || e->jump == 3)
            ++step;
        if (e->jump == 2)
            jumps = n - 1;
        if (e->jump == 3)
            jumps = n + 1;
        if (jumps < 1)
            jumps = 1;
        if (step > jumps)
            step = jumps;
        return step * (ONE / jumps) + (step == jumps ? ONE % jumps : 0);
    }
    int32_t x1 = e->x1 * ONE / 1000, y1 = e->y1 * ONE / 1000;
    int32_t x2 = e->x2 * ONE / 1000, y2 = e->y2 * ONE / 1000;
    if (x <= 0 || x >= ONE)
        return x <= 0 ? 0 : ONE;
    if (x1 == y1 && x2 == y2)
        return x;
    int32_t low = 0, high = ONE;
    for (int i = 0; i < 17; ++i)
    {
        int32_t middle = (low + high) / 2;
        if (curve(x1, x2, middle) < x)
            low = middle;
        else
            high = middle;
    }
    return curve(y1, y2, (low + high) / 2);
}

/* Records */

static record_t *find(const node_t *node, uint8_t pseudo)
{
    for (unsigned i = 0; i < record_count; ++i)
        if (records[i]->node == node && records[i]->pseudo == pseudo)
            return records[i];
    return 0;
}

static void drop_runs(record_t *r)
{
    for (unsigned i = 0; i < r->run_count; ++i)
    {
        heap_free(r->runs[i].frames);
        heap_free(r->runs[i].values);
    }
    r->run_count = 0;
}

static void drop(unsigned index)
{
    record_t *r = records[index];
    drop_runs(r);
    heap_free(r->transitions);
    heap_free(r->shown);
    heap_free(r);
    records[index] = records[--record_count];
}

void anim_reset(void)
{
    while (record_count)
        drop(record_count - 1);
    event_count = 0;
}

static style_t *style_slot(node_t *node, uint8_t pseudo)
{
    return pseudo == 0 ? node->style : pseudo == 1 ? node->before : node->after;
}

static const style_t *parent_style(node_t *node, uint8_t pseudo)
{
    if (pseudo)
        return node->style;
    return node->parent && node->parent->type == NODE_ELEMENT ? node->parent->style : 0;
}

static unsigned animation_count(const style_t *s)
{
    const animations_t *a = s->animations;
    if (!a)
        return 0;
    unsigned count = a->counts[A_NAME];
    for (unsigned i = 0; i < count; ++i)
        if (a->items[i].name)
            return count;
    return 0;
}

/* Animation i of a style, its longhands repeating where they gave fewer values */
static animation_t animation_at(const animations_t *list, unsigned i)
{
    animation_t a = list->items[i];
    const animation_t *items = list->items;
    const uint8_t *n = list->counts;
    if (n[A_DURATION])
        a.duration = items[i % n[A_DURATION]].duration;
    if (n[A_EASING])
        a.easing = items[i % n[A_EASING]].easing;
    if (n[A_DELAY])
        a.delay = items[i % n[A_DELAY]].delay;
    if (n[A_ITERATIONS])
        a.iterations = items[i % n[A_ITERATIONS]].iterations;
    if (n[A_DIRECTION])
        a.direction = items[i % n[A_DIRECTION]].direction;
    if (n[A_FILL])
        a.fill = items[i % n[A_FILL]].fill;
    if (n[A_STATE])
        a.paused = items[i % n[A_STATE]].paused;
    return a;
}

static bool wants_record(const style_t *s)
{
    if (animation_count(s))
        return true;
    const transitions_t *t = s->transitions;
    if (!t)
        return false;
    for (unsigned i = 0; i < ANIMATION_LIMIT; ++i)
        if ((t->duration[i] > 0 || t->delay[i] > 0) &&
            (!t->counts[T_PROPERTY] || t->channels[i % t->counts[T_PROPERTY]]))
            return true;
    return false;
}

/* The frames of an animation as values for an element, from its style as the cascade gave it */
static void make_frames(run_t *run, node_t *node, uint8_t pseudo, const style_t *base)
{
    heap_free(run->frames);
    heap_free(run->values);
    run->frames = 0;
    run->values = 0;
    run->frame_count = 0;
    run->channels = 0;
    const keyframes_t *k = css_keyframes(run->name);
    if (!k || !k->count)
        return;
    run->frames = heap_alloc(k->count * (uint32_t)sizeof(keyframe_t));
    run->values = heap_alloc(k->count * (uint32_t)sizeof(values_t));
    if (!run->frames || !run->values)
        return;
    static style_t s;
    for (uint32_t i = 0; i < k->count; ++i)
    {
        run->frames[i] = k->frames[i];
        s = *base;
        css_keyframe_style(&k->frames[i], node, parent_style(node, pseudo), &s);
        values_get(&s, &run->values[i]);
        run->channels |= k->frames[i].channels;
    }
    run->frame_count = k->count;
}

/* rest of whole in 1/65536, rest below whole, without 64-bit division */
static int32_t part_of(int32_t rest, int32_t whole)
{
    while (whole >= 32768)
        rest >>= 1, whole >>= 1;
    return whole > 0 ? (rest << 16) / whole : 0;
}

/* Where an animation is at a time: false when it gives nothing then. iteration and progress
   come back, progress already turned by the direction. */
static bool animation_progress(const animation_t *a, int32_t local, int32_t *iteration,
                               int32_t *progress, uint8_t *phase)
{
    int32_t duration = a->duration > 0 ? a->duration : 0;
    int32_t count = a->iterations; /* thousandths, -1 infinite */
    int32_t whole = 0, part = 0;   /* the iteration and the progress in it before the direction */
    if (local < 0)
    {
        *phase = 0;
        if (!(a->fill & FILL_BACKWARDS))
            return false;
    }
    else
    {
        bool done = !duration;
        if (duration)
        {
            int32_t turns = local / duration;
            whole = turns;
            part = part_of(local % duration, duration);
            done = count >= 0 && (turns >= 2000000 || turns * 1000 + part * 1000 / ONE >= count);
        }
        *phase = done ? 2 : 1;
        if (done)
        {
            if (!(a->fill & FILL_FORWARDS))
                return false;
            if (count < 0)
                count = 1000;
            whole = count / 1000;
            part = (count % 1000) * ONE / 1000;
            if (!part && whole)
                --whole, part = ONE;
        }
    }
    bool reverse = (a->direction & DIRECTION_REVERSE) != 0;
    if ((a->direction & DIRECTION_ALTERNATE) && (whole & 1))
        reverse = !reverse;
    *iteration = whole;
    *progress = reverse ? ONE - part : part;
    return true;
}

/* An animation's value of a channel at progress p, from the frames that set it; the base
   stands in at 0 and 1 where none does */
static void frames_at(const record_t *r, const run_t *run, const animation_t *a, int32_t p,
                      uint32_t bit, values_t *out)
{
    int prev = -1, next = -1;
    for (uint32_t j = 0; j < run->frame_count; ++j)
    {
        if (!(run->frames[j].channels & bit))
            continue;
        int32_t at = run->frames[j].offset * ONE / 1000;
        if (at <= p)
            prev = (int)j;
        else if (next < 0)
            next = (int)j;
    }
    const values_t *from = prev >= 0 ? &run->values[prev] : &r->base;
    const values_t *to = next >= 0 ? &run->values[next] : &r->base;
    int32_t start = prev >= 0 ? run->frames[prev].offset * ONE / 1000 : 0;
    int32_t end = next >= 0 ? run->frames[next].offset * ONE / 1000 : ONE;
    if (prev >= 0 && (start == p || (next < 0 && end <= start)))
    {
        take(out, from, bit);
        return;
    }
    const easing_t *easing =
        prev >= 0 && run->frames[prev].eased ? &run->frames[prev].easing : &a->easing;
    int32_t f = end > start ? ease(easing, part_of(p - start, end - start)) : ONE;
    between_values(out, from, to, f, bit);
}

/* The values of a record at a time: its base, then its transitions, then its animations.
   running tells whether they will still change; tell queues their events. Returns the channels
   they give. */
static uint32_t compute(record_t *r, const style_t *style, uint32_t now, values_t *out, bool tell,
                        bool *running)
{
    *out = r->base;
    *running = false;
    uint32_t given = 0;
    if (r->transitions)
    {
        bool any = false;
        for (unsigned i = 0; i < TRANSITION_SLOTS; ++i)
        {
            transition_t *t = &r->transitions[i];
            if (!t->used)
                continue;
            int32_t local = (int32_t)(now - t->start) - t->delay;
            uint32_t bit = 1u << t->channel;
            if (local >= t->duration)
            {
                t->used = false;
                if (tell)
                    queue_event(r->node, "transitionend", channel_names[t->channel],
                                (uint32_t)t->duration);
                continue;
            }
            any = true;
            int32_t f = local <= 0 ? 0 : ease(&t->easing, part_of(local, t->duration));
            between_values(out, &t->from, &t->to, f, bit);
            given |= bit;
        }
        if (any)
            *running = true;
        else
        {
            heap_free(r->transitions);
            r->transitions = 0;
        }
    }
    const animations_t *list = style ? style->animations : 0;
    for (unsigned i = 0; i < r->run_count && list; ++i)
    {
        run_t *run = &r->runs[i];
        if (!run->name[0])
            continue;
        animation_t a = animation_at(list, i);
        uint32_t clock = run->paused ? run->start + run->elapsed : now;
        int32_t local = (int32_t)(clock - run->start) - a.delay;
        int32_t iteration = 0, progress = 0;
        uint8_t phase = 0;
        bool gives = animation_progress(&a, local, &iteration, &progress, &phase);
        if (tell && phase && run->phase < phase)
        {
            if (!run->phase)
                queue_event(r->node, "animationstart", run->name,
                            a.delay < 0 ? (uint32_t)-a.delay : 0);
            if (phase == 2)
            {
                int32_t count = a.iterations < 0 ? 1000 : a.iterations;
                queue_event(
                    r->node, "animationend", run->name,
                    (uint32_t)(a.duration / 1000 * count + a.duration % 1000 * count / 1000));
            }
            run->phase = phase;
            run->iteration = iteration;
        }
        else if (tell && phase == 1 && iteration > run->iteration)
        {
            queue_event(r->node, "animationiteration", run->name,
                        (uint32_t)(iteration * a.duration));
            run->iteration = iteration;
        }
        if (phase < 2 && !a.paused)
            *running = true;
        if (!gives || !run->frame_count)
            continue;
        for (unsigned ch = 0; ch < CHANNEL_COUNT; ++ch)
            if (run->channels & 1u << ch)
                frames_at(r, run, &a, progress, 1u << ch, out);
        given |= run->channels;
    }
    return given;
}

/* Inherited channels of an element reach what inside took them from it */
static void inherit_down(node_t *node, const values_t *before, const values_t *after,
                         uint32_t changed)
{
    bool color = (changed & 1u << CHANNEL_COLOR) != 0;
    bool hidden = (changed & 1u << CHANNEL_VISIBILITY) != 0;
    if (!color && !hidden)
        return;
    for (node_t *n = node->first; n && n != node;)
    {
        style_t *s = n->type == NODE_ELEMENT ? n->style : 0;
        bool inside = s && s->display != DISPLAY_NONE;
        if (s && color && s->color == before->color)
            s->color = after->color;
        if (s && hidden && s->hidden == before->hidden)
            s->hidden = after->hidden;
        if (inside && n->first)
        {
            n = n->first;
            continue;
        }
        while (n != node && !n->next)
            n = n->parent;
        if (n != node)
            n = n->next;
    }
    /* Anonymous boxes have styles of their own */
    const box_t *b = node->box;
    unsigned seen = 0;
    for (const box_t *c = b ? b->first : 0; c && seen < 4096; ++seen)
    {
        if (c->flags & BOX_ANONYMOUS)
        {
            style_t *s = (style_t *)c->style;
            if (color && s->color == before->color)
                s->color = after->color;
            if (hidden && s->hidden == before->hidden)
                s->hidden = after->hidden;
        }
        if (c->first && (c->flags & BOX_ANONYMOUS))
            c = c->first;
        else
        {
            while (c && c != b && !c->next)
                c = c->parent;
            c = c && c != b ? c->next : 0;
        }
    }
}

/* Writes the values of a time over the style; returns the channels that changed */
static uint32_t apply(record_t *r, style_t *s, uint32_t now, bool tell, bool *running)
{
    values_t v;
    uint32_t given = compute(r, s, now, &v, tell, running);
    const values_t *before = r->shown ? r->shown : &r->base;
    uint32_t changed = differences(before, &v);
    values_t old = *before;
    if (given)
    {
        if (!r->shown)
            r->shown = heap_alloc(sizeof(values_t));
        if (!r->shown)
            return 0;
        *r->shown = v;
        put(s, r->shown);
    }
    else
    {
        heap_free(r->shown);
        r->shown = 0;
        put(s, &r->base);
    }
    if (!r->pseudo)
        inherit_down(r->node, &old, &v, changed);
    return changed;
}

static void start_transitions(record_t *r, const style_t *s, const values_t *fresh,
                              uint32_t changed)
{
    const values_t *shown = r->shown ? r->shown : &r->base;
    const transitions_t *list = s->transitions;
    uint32_t now = now_ms();
    for (unsigned ch = 0; ch < CHANNEL_COUNT; ++ch)
    {
        uint32_t bit = 1u << ch;
        if (!(changed & bit))
            continue;
        int found = -1;
        unsigned count = list ? (list->counts[T_PROPERTY] ? list->counts[T_PROPERTY] : 1) : 0;
        for (unsigned i = 0; i < count; ++i)
            if (!list->counts[T_PROPERTY] || (list->channels[i] & bit))
                found = (int)i;
        int32_t duration = 0, delay = 0;
        easing_t easing = {0};
        if (found >= 0)
        {
            const uint8_t *n = list->counts;
            unsigned i = (unsigned)found;
            duration = n[T_DURATION] ? list->duration[i % n[T_DURATION]] : 0;
            delay = n[T_DELAY] ? list->delay[i % n[T_DELAY]] : 0;
            easing = list->easing[n[T_EASING] ? i % n[T_EASING] : 0];
        }
        /* a running transition of the channel gives way */
        transition_t *slot = 0;
        for (unsigned i = 0; r->transitions && i < TRANSITION_SLOTS; ++i)
            if (r->transitions[i].used && r->transitions[i].channel == ch)
            {
                slot = &r->transitions[i];
                slot->used = false;
            }
        if (duration <= 0 || !(differences(shown, fresh) & bit))
            continue;
        if (!r->transitions)
        {
            r->transitions = heap_alloc(TRANSITION_SLOTS * (uint32_t)sizeof(transition_t));
            if (!r->transitions)
                return;
            for (unsigned i = 0; i < TRANSITION_SLOTS; ++i)
                r->transitions[i].used = false;
        }
        for (unsigned i = 0; !slot && i < TRANSITION_SLOTS; ++i)
            if (!r->transitions[i].used)
                slot = &r->transitions[i];
        if (!slot)
            continue;
        slot->used = true;
        slot->channel = (uint8_t)ch;
        slot->start = now;
        slot->duration = duration;
        slot->delay = delay;
        slot->easing = easing;
        slot->from = *shown;
        slot->to = *fresh;
    }
}

/* The animations of the style, keeping those that ran by name */
static void sync_runs(record_t *r, const style_t *s, node_t *node, uint8_t pseudo, uint32_t now)
{
    run_t old[ANIMATION_LIMIT];
    unsigned old_count = r->run_count;
    bool taken[ANIMATION_LIMIT] = {0};
    for (unsigned i = 0; i < old_count; ++i)
        old[i] = r->runs[i];
    unsigned count = animation_count(s);
    r->run_count = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        animation_t a = animation_at(s->animations, i);
        run_t *run = &r->runs[r->run_count++];
        *run = (run_t){0};
        int match = -1;
        for (unsigned k = 0; k < old_count && match < 0 && a.name; ++k)
            if (!taken[k] && same_name(old[k].name, a.name))
                match = (int)k;
        if (match >= 0)
        {
            *run = old[match];
            taken[match] = true;
        }
        else
        {
            copy_name(run->name, a.name, sizeof(run->name));
            run->start = now;
        }
        if (a.paused && !run->paused)
            run->elapsed = now - run->start, run->paused = true;
        else if (!a.paused && run->paused)
            run->start = now - run->elapsed, run->paused = false;
        if (run->name[0])
            make_frames(run, node, pseudo, s);
    }
    for (unsigned k = 0; k < old_count; ++k)
        if (!taken[k])
        {
            heap_free(old[k].frames);
            heap_free(old[k].values);
        }
}

static void update(node_t *node, uint8_t pseudo)
{
    style_t *s = style_slot(node, pseudo);
    record_t *r = find(node, pseudo);
    if (!s || s->display == DISPLAY_NONE)
    {
        for (unsigned i = 0; r && i < record_count; ++i)
            if (records[i] == r)
                drop(i);
        return;
    }
    if (!r && !wants_record(s))
        return;
    values_t fresh;
    values_get(s, &fresh);
    if (!r)
    {
        if (record_count == RECORD_LIMIT || !(r = heap_alloc(sizeof(record_t))))
            return;
        *r = (record_t){.node = node, .pseudo = pseudo};
        r->base = fresh;
        records[record_count++] = r;
    }
    else
    {
        uint32_t changed = differences(&r->base, &fresh);
        if (changed)
            start_transitions(r, s, &fresh, changed);
        r->base = fresh;
    }
    r->seen = true;
    uint32_t now = now_ms();
    sync_runs(r, s, node, pseudo, now);
    bool running;
    (void)apply(r, s, now, false, &running);
    r->running = running;
}

static void restyled(node_t *element)
{
    for (uint8_t pseudo = 0; pseudo < 3; ++pseudo)
        update(element, pseudo);
}

void anim_styled(node_t *document)
{
    css_restyled = restyled;
    for (unsigned i = 0; i < record_count; ++i)
        records[i]->seen = false;
    for (node_t *n = document; n;)
    {
        bool shown = true;
        if (n->type == NODE_ELEMENT)
        {
            shown = n->style && n->style->display != DISPLAY_NONE;
            if (n->style)
                restyled(n);
        }
        if (n->first && shown)
            n = n->first;
        else
        {
            while (n && !n->next)
                n = n->parent;
            if (n)
                n = n->next;
        }
    }
    for (unsigned i = record_count; i-- > 0;)
        if (!records[i]->seen)
            drop(i);
}

/* The rows of the page a record's element covers, through its transform */
static void rows_of(const record_t *r, int32_t *top, int32_t *bottom)
{
    const box_t *b = r->node->box;
    if (!b || b->type == BOX_INLINE || b->type == BOX_TEXT)
    {
        *top = INT32_MIN;
        *bottom = INT32_MAX;
        return;
    }
    int32_t y0 = b->y, y1 = b->y + b->h, x0 = b->x, x1 = b->x + b->w;
    unsigned seen = 0;
    for (const box_t *c = b->first; c && seen < 4096; ++seen)
    {
        if (c->type != BOX_TEXT && c->type != BOX_INLINE)
        {
            y0 = c->y < y0 ? c->y : y0;
            y1 = c->y + c->h > y1 ? c->y + c->h : y1;
            x0 = c->x < x0 ? c->x : x0;
            x1 = c->x + c->w > x1 ? c->x + c->w : x1;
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
    /* shadows and outlines */
    y0 -= 24, y1 += 24, x0 -= 24, x1 += 24;
    affine_t m;
    if (transform_of(b, &m))
    {
        int32_t area[4];
        transform_area(&m, x0, y0, x1, y1, area);
        y0 = area[1], y1 = area[3];
    }
    *top = y0 < *top ? y0 : *top;
    *bottom = y1 > *bottom ? y1 : *bottom;
}

int anim_step(int32_t *top, int32_t *bottom)
{
    uint32_t now = now_ms();
    int result = RESTYLE_NONE;
    *top = INT32_MAX;
    *bottom = INT32_MIN;
    for (unsigned i = 0; i < record_count; ++i)
    {
        record_t *r = records[i];
        style_t *s = style_slot(r->node, r->pseudo);
        if (!r->running || !s)
            continue;
        int32_t before_top = INT32_MAX, before_bottom = INT32_MIN;
        rows_of(r, &before_top, &before_bottom);
        bool running;
        uint32_t changed = apply(r, s, now, true, &running);
        r->running = running;
        if (!changed)
            continue;
        if (changed & CHANNELS_LAYOUT)
            result = RESTYLE_LAYOUT;
        else if (result == RESTYLE_NONE)
            result = RESTYLE_PAINT;
        *top = before_top < *top ? before_top : *top;
        *bottom = before_bottom > *bottom ? before_bottom : *bottom;
        rows_of(r, top, bottom);
    }
    return result;
}

bool anim_active(void)
{
    for (unsigned i = 0; i < record_count; ++i)
        if (records[i]->running)
            return true;
    return false;
}
