#ifndef SYTEM_GUI_MOTION_H
#define SYTEM_GUI_MOTION_H
#include <stdbool.h>
#include <stdint.h>

/* Motion (motion.c): the curves of the stretch animations and the animation engine. This
   file needs nothing from the system, so tools/tests/test_motion.c tests it on the host. */

unsigned motion_ease(uint32_t passed, uint32_t length);  /* eases out: fast, then slow */
int motion_spring(uint32_t passed, uint32_t length);     /* a released spring: 256 to 0, past 0 a little */
int motion_rubber(int distance, int limit);              /* how far a rubber band follows */
/* A highlight flowing from one place to another: the front edge leads, the back one follows */
void motion_flow(int from_start, int from_end, int to_start, int to_end, uint32_t passed, uint32_t length,
                 int *start, int *end);
uint32_t motion_color(uint32_t from, uint32_t to, unsigned amount); /* 0 to 256, every byte */

/* The animation engine (motion.c). One clock (milliseconds), fixed 4 ms steps, values in
   1/256 of a unit. Springs keep value and speed when they get a new target, so animations
   turn around halfway without a jump. */
typedef struct
{
    uint16_t stiffness; /* pull towards the target, per second squared */
    uint16_t damping;   /* braking, per second */
} spring_style_t;

typedef struct
{
    int32_t value, velocity, target; /* units * 256; velocity per second */
    uint32_t rest;                   /* milliseconds left over from the last step */
} spring_t;

enum
{
    TWEEN_EASE_OUT,
    TWEEN_EASE_IN,
    TWEEN_EASE_IN_OUT,
    TWEEN_LINEAR
};

typedef struct
{
    int from, to;
    uint32_t start, length;
    uint8_t curve;
} tween_t;

/* The motion of the whole desktop: lengths in milliseconds at speed 100 and the springs. A
   theme file may change them (theme.c); speed comes from ANIMATIONS= in SETUP.CFG and
   reduced from "Reduce transparency and motion". */
typedef struct
{
    unsigned speed; /* percent; 0 turns animations off */
    bool reduced;
    uint32_t window_open_ms, window_close_ms, minimize_ms, panel_ms, page_ms, switch_ms;
    spring_style_t window, panel, scroll, press;
    unsigned friction; /* 0 to 100: how long a flicked list glides */
} motion_theme_t;
extern motion_theme_t motion_theme;

uint32_t motion_ms(uint32_t base); /* a length at the chosen speed; 0 when animations are off */
bool motion_enabled(void);
unsigned motion_ease_in(uint32_t passed, uint32_t length);
unsigned motion_ease_in_out(uint32_t passed, uint32_t length);
void spring_set(spring_t *spring, int value);
void spring_to(spring_t *spring, int target);
int spring_value(const spring_t *spring);
bool spring_moving(const spring_t *spring);
bool spring_step(spring_t *spring, const spring_style_t *style, uint32_t ms); /* false at rest */
void tween_start(tween_t *tween, int from, int to, uint32_t length, uint32_t now, uint8_t curve);
void tween_retarget(tween_t *tween, int to, uint32_t length, uint32_t now);
unsigned tween_amount(const tween_t *tween, uint32_t now); /* 0 to 256 */
int tween_value(const tween_t *tween, uint32_t now);
bool tween_done(const tween_t *tween, uint32_t now);

/* Gliding lists: a scroll position in pixels with inertia after a flick and a rubber edge */
typedef struct
{
    int position, aim, velocity; /* pixels * 256; velocity per second */
    int limit;                   /* the largest position in pixels */
    bool held, moving, flicking, bouncing;
    int grab, grab_position, last_pointer;
    uint32_t last_at;
} glide_t;
void glide_set_limit(glide_t *glide, int limit);
int glide_offset(const glide_t *glide); /* pixels; below 0 or past limit while it bounces */
void glide_by(glide_t *glide, int pixels); /* at an end it bounces */
void glide_to(glide_t *glide, int pixels);
void glide_jump(glide_t *glide, int pixels);
void glide_hold(glide_t *glide, int pointer, uint32_t now);
void glide_drag(glide_t *glide, int pointer, uint32_t now);
void glide_release(glide_t *glide);
bool glide_step(glide_t *glide, uint32_t ms); /* false once it rests */

#endif
