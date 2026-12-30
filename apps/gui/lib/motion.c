#include "motion.h"

/* Motion: the curves of the stretch animations (gel press, rubber pull, flowing highlight,
   squashed knobs). Times are milliseconds, amounts 0 to 256 unless said otherwise. */

unsigned motion_ease(uint32_t passed, uint32_t length)
{
    if (!length || passed >= length)
        return 256;
    uint32_t t = passed * 256u / length, u = 256u - t;
    return 256u - u * u / 256u * u / 256u;
}

/* What is left of a released spring: 256 at the start, a little below 0 halfway (it swings
   past its rest), 0 at the end: (1 - t)^2 (1 - 2.4 t) */
int motion_spring(uint32_t passed, uint32_t length)
{
    if (!length || passed >= length)
        return 0;
    int t = (int)(passed * 256u / length), u = 256 - t;
    return u * u / 256 * (256 - t * 12 / 5) / 256;
}

/* A rubber band: follows the first pixels almost fully, then ever less, never past limit */
int motion_rubber(int distance, int limit)
{
    int size = distance < 0 ? -distance : distance;
    int pulled = limit * size / (size + limit * 3);
    return distance < 0 ? -pulled : pulled;
}

/* A highlight flowing from one place to another like a drop: the edge in front runs ahead
   and the one behind follows later, so it stretches on the way and gathers at the end. */
void motion_flow(int from_start, int from_end, int to_start, int to_end, uint32_t passed, uint32_t length,
                 int *start, int *end)
{
    bool forward = to_start + to_end >= from_start + from_end;
    unsigned lead = motion_ease(passed, length * 3 / 5), trail = motion_ease(passed, length);
    unsigned front = forward ? lead : trail, back = forward ? trail : lead;
    *start = from_start + (to_start - from_start) * (int)back / 256;
    *end = from_end + (to_end - from_end) * (int)front / 256;
}

/* ---- The animation engine ----
   Springs and tweens step on one clock (app_api->milliseconds through gui_animate) in fixed
   4 ms steps, so they move the same at any frame rate. A spring keeps its value and its speed
   when it gets a new target, so an animation stopped halfway turns around without a jump.
   Values are in 1/256 of a unit (pixels, alpha, percent...). */

motion_theme_t motion_theme = {
    .speed = 100,
    .window_open_ms = 220,
    .window_close_ms = 170,
    .minimize_ms = 260,
    .panel_ms = 240,
    .page_ms = 220,
    .switch_ms = 160,
    .window = {.stiffness = 260, .damping = 26},
    .panel = {.stiffness = 300, .damping = 24},
    .scroll = {.stiffness = 170, .damping = 26},
    .press = {.stiffness = 420, .damping = 22},
    .friction = 92,
};

#define MOTION_STEP_MS 4u

/* An animation length scaled by the speed of the settings: 0 when animations are off */
uint32_t motion_ms(uint32_t base)
{
    if (!motion_theme.speed || motion_theme.reduced)
        return 0;
    return base * 100u / motion_theme.speed;
}

bool motion_enabled(void)
{
    return motion_theme.speed && !motion_theme.reduced;
}

/* Eases in and out: slow, fast, slow (smoothstep of 0 to 256) */
unsigned motion_ease_in_out(uint32_t passed, uint32_t length)
{
    if (!length || passed >= length)
        return 256;
    uint32_t t = passed * 256u / length;
    return t * t * (768u - 2u * t) / 65536u;
}

unsigned motion_ease_in(uint32_t passed, uint32_t length)
{
    if (!length || passed >= length)
        return 256;
    uint32_t t = passed * 256u / length;
    return t * t / 256u * t / 256u;
}

void spring_set(spring_t *spring, int value)
{
    spring->value = spring->target = value * 256;
    spring->velocity = 0;
    spring->rest = 0;
}

/* A new target; the value and speed it has stay */
void spring_to(spring_t *spring, int target)
{
    spring->target = target * 256;
    spring->rest = 0;
}

int spring_value(const spring_t *spring)
{
    int v = spring->value;
    return v >= 0 ? (v + 128) / 256 : -((-v + 128) / 256);
}

bool spring_moving(const spring_t *spring)
{
    return spring->value != spring->target || spring->velocity;
}

/* Moves a spring by ms milliseconds (in 4 ms steps, carrying the rest); false once it rests.
   a = stiffness * (target - value) - damping * velocity, in units per second squared. */
bool spring_step(spring_t *spring, const spring_style_t *style, uint32_t ms)
{
    if (!motion_enabled())
    {
        spring->value = spring->target;
        spring->velocity = 0;
        return false;
    }
    if (ms > 100)
        ms = 100; /* after a pause the spring goes on from where it was, not far ahead */
    uint32_t total = ms + spring->rest;
    uint32_t steps = total / MOTION_STEP_MS;
    spring->rest = total % MOTION_STEP_MS;
    /* the speed of the settings makes time pass faster or slower */
    int64_t stiffness = (int64_t)style->stiffness * motion_theme.speed * motion_theme.speed / 10000;
    int64_t damping = (int64_t)style->damping * motion_theme.speed / 100;
    for (uint32_t i = 0; i < steps; ++i)
    {
        int64_t offset = (int64_t)spring->target - spring->value;
        /* velocity in units/256 per second; dt = 4 ms */
        int64_t accel = stiffness * offset - damping * spring->velocity;
        spring->velocity += (int32_t)(accel * MOTION_STEP_MS / 1000);
        spring->value += (int32_t)((int64_t)spring->velocity * MOTION_STEP_MS / 1000);
        int64_t away = (int64_t)spring->target - spring->value;
        if ((away < 0 ? -away : away) < 64 && (spring->velocity < 0 ? -spring->velocity : spring->velocity) < 2048)
        {
            spring->value = spring->target;
            spring->velocity = 0;
            return false;
        }
    }
    return true;
}

void tween_start(tween_t *tween, int from, int to, uint32_t length, uint32_t now, uint8_t curve)
{
    tween->from = from;
    tween->to = to;
    tween->start = now;
    tween->length = motion_ms(length);
    tween->curve = curve;
}

/* Starts again from where it is now, so an interrupted tween does not jump */
void tween_retarget(tween_t *tween, int to, uint32_t length, uint32_t now)
{
    tween_start(tween, tween_value(tween, now), to, length, now, tween->curve);
}

unsigned tween_amount(const tween_t *tween, uint32_t now)
{
    uint32_t passed = now - tween->start;
    switch (tween->curve)
    {
    case TWEEN_EASE_IN:
        return motion_ease_in(passed, tween->length);
    case TWEEN_EASE_IN_OUT:
        return motion_ease_in_out(passed, tween->length);
    case TWEEN_LINEAR:
        return !tween->length || passed >= tween->length ? 256 : passed * 256u / tween->length;
    default:
        return motion_ease(passed, tween->length);
    }
}

int tween_value(const tween_t *tween, uint32_t now)
{
    return tween->from + (tween->to - tween->from) * (int)tween_amount(tween, now) / 256;
}

bool tween_done(const tween_t *tween, uint32_t now)
{
    return now - tween->start >= tween->length;
}

uint32_t motion_color(uint32_t from, uint32_t to, unsigned amount)
{
    uint32_t result = 0;
    for (int shift = 0; shift < 32; shift += 8)
    {
        int a = (int)(from >> shift & 255u), b = (int)(to >> shift & 255u);
        result |= (uint32_t)(a + (b - a) * (int)amount / 256) << shift;
    }
    return result;
}


/* ---- Gliding: scrolling with inertia and a rubber edge ----
   position is in pixels * 256 between 0 and limit * 256. A flick keeps going and slows down
   with friction; past an edge a spring pulls it back. */

void glide_set_limit(glide_t *glide, int limit)
{
    glide->limit = limit > 0 ? limit : 0;
    if (glide->position > glide->limit * 256 && !glide->held)
        glide->bouncing = true;
}

int glide_offset(const glide_t *glide)
{
    return glide->position / 256;
}

/* A wheel step or a key: moves the target by pixels, gently */
void glide_by(glide_t *glide, int pixels)
{
    int base = glide->bouncing || !glide->moving ? glide->position : glide->aim;
    int limit = glide->limit * 256;
    /* already at an end and pushed further: the list gives a little and springs back */
    if (motion_enabled() && pixels && !glide->held &&
        ((pixels < 0 && base <= 0) || (pixels > 0 && base >= limit)))
    {
        int give = motion_rubber(pixels < 0 ? -pixels : pixels, 28) * 256;
        glide->position = pixels < 0 ? -give : limit + give;
        glide->velocity = 0;
        glide->aim = pixels < 0 ? 0 : limit;
        glide->moving = glide->bouncing = true;
        glide->flicking = false;
        return;
    }
    glide_to(glide, base / 256 + pixels);
}

/* To a place in pixels, gently; at once without animations */
void glide_to(glide_t *glide, int pixels)
{
    int aim = pixels * 256;
    if (aim < 0)
        aim = 0;
    if (aim > glide->limit * 256)
        aim = glide->limit * 256;
    if (!motion_enabled())
    {
        glide->position = glide->aim = aim;
        glide->velocity = 0;
        glide->moving = glide->bouncing = glide->flicking = false;
        return;
    }
    if (aim == glide->position && !glide->moving)
        return;
    glide->aim = aim;
    glide->moving = true;
    glide->flicking = false;
    glide->bouncing = false;
}

void glide_jump(glide_t *glide, int pixels)
{
    if (pixels < 0)
        pixels = 0;
    if (pixels > glide->limit)
        pixels = glide->limit;
    glide->position = glide->aim = pixels * 256;
    glide->velocity = 0;
    glide->moving = glide->flicking = glide->bouncing = false;
}

/* Dragging with the pointer (or a finger): it follows, with rubber past the edges */
void glide_hold(glide_t *glide, int pointer, uint32_t now)
{
    glide->held = true;
    glide->grab = pointer;
    glide->grab_position = glide->position;
    glide->last_pointer = pointer;
    glide->last_at = now;
    glide->velocity = 0;
    glide->moving = glide->flicking = glide->bouncing = false;
}

void glide_drag(glide_t *glide, int pointer, uint32_t now)
{
    if (!glide->held)
        return;
    int wanted = glide->grab_position + (glide->grab - pointer) * 256;
    int limit = glide->limit * 256;
    if (wanted < 0)
        wanted = -motion_rubber(-wanted / 256, 80) * 256;
    else if (wanted > limit)
        wanted = limit + motion_rubber((wanted - limit) / 256, 80) * 256;
    uint32_t passed = now - glide->last_at;
    if (passed)
    {
        int speed = (glide->last_pointer - pointer) * 256 * 1000 / (int)passed;
        glide->velocity = (glide->velocity + speed) / 2;
    }
    glide->last_pointer = pointer;
    glide->last_at = now;
    glide->position = wanted;
}

void glide_release(glide_t *glide)
{
    if (!glide->held)
        return;
    glide->held = false;
    if (!motion_enabled())
    {
        glide_jump(glide, glide->position / 256);
        return;
    }
    glide->flicking = true;
    glide->moving = true;
}

bool glide_step(glide_t *glide, uint32_t ms)
{
    if (glide->held || !glide->moving)
        return glide->held;
    if (ms > 100)
        ms = 100;
    int limit = glide->limit * 256;
    for (uint32_t t = 0; t < ms; t += MOTION_STEP_MS)
    {
        if (glide->position < 0 || glide->position > limit)
        {
            /* past an edge: a spring pulls it back */
            int edge = glide->position < 0 ? 0 : limit;
            spring_t spring = {.value = glide->position, .velocity = glide->velocity, .target = edge};
            bool more = spring_step(&spring, &motion_theme.scroll, MOTION_STEP_MS);
            glide->position = spring.value;
            glide->velocity = spring.velocity;
            glide->bouncing = true;
            if (!more)
            {
                glide->position = edge;
                glide->velocity = 0;
                glide->moving = glide->bouncing = glide->flicking = false;
                return false;
            }
        }
        else if (glide->flicking)
        {
            glide->position += (int)((int64_t)glide->velocity * MOTION_STEP_MS / 1000);
            glide->velocity = (int)((int64_t)glide->velocity * (1000 - (100 - motion_theme.friction)) / 1000);
            if ((glide->velocity < 0 ? -glide->velocity : glide->velocity) < 30 * 256)
            {
                glide->velocity = 0;
                glide->flicking = glide->moving = false;
                return false;
            }
        }
        else
        {
            /* towards the aim of the wheel: fast, then slow */
            int left = glide->aim - glide->position;
            int part = left / 6;
            if (!part)
                part = left;
            glide->position += part;
            if (glide->position == glide->aim)
            {
                glide->moving = false;
                return false;
            }
        }
    }
    return true;
}
