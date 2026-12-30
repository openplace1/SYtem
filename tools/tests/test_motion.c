/* Host test of the animation engine (apps/gui/lib/motion.c): springs reach their target at
   any frame rate, turn around without a jump, stop at once when animations are off; tweens
   and curves end where they should; gliding lists coast, stop and bounce back from edges. */
#include <stdio.h>
#include <stdlib.h>

#include "motion.h"

static unsigned checks, failures;

static void check(int passed, const char *what)
{
    ++checks;
    if (!passed)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static int run_spring(uint32_t frame_ms, uint32_t total_ms, int *peak)
{
    spring_t spring;
    spring_set(&spring, 0);
    spring_to(&spring, 100);
    *peak = 0;
    for (uint32_t t = 0; t < total_ms; t += frame_ms)
    {
        (void)spring_step(&spring, &motion_theme.window, frame_ms);
        if (spring_value(&spring) > *peak)
            *peak = spring_value(&spring);
    }
    return spring_value(&spring);
}

int main(void)
{
    int peak60, peak144, peak30;
    int end60 = run_spring(16, 2000, &peak60), end144 = run_spring(7, 2000, &peak144),
        end30 = run_spring(33, 2000, &peak30);
    check(end60 == 100 && end144 == 100 && end30 == 100, "a spring reaches its target");
    check(abs(peak60 - peak144) <= 2 && abs(peak60 - peak30) <= 2, "the same motion at 30, 60 and 144 frames per second");
    check(peak60 >= 100 && peak60 < 115, "a spring swings past its target only a little");

    /* turning around halfway: the value goes on from where it was */
    spring_t spring;
    spring_set(&spring, 0);
    spring_to(&spring, 200);
    for (int i = 0; i < 6; ++i)
        (void)spring_step(&spring, &motion_theme.window, 16);
    int before = spring_value(&spring), speed = spring.velocity;
    spring_to(&spring, 0);
    (void)spring_step(&spring, &motion_theme.window, 16);
    int after = spring_value(&spring);
    check(before > 20 && before < 200, "a spring is halfway after 100 ms");
    check(abs(after - before) < 30 && speed > 0, "a new target keeps the value and speed: no jump");
    for (int i = 0; i < 200 && spring_step(&spring, &motion_theme.window, 16); ++i)
        ;
    check(spring_value(&spring) == 0 && !spring_moving(&spring), "the turned spring comes to rest at its new target");

    /* off */
    motion_theme.speed = 0;
    spring_set(&spring, 0);
    spring_to(&spring, 50);
    check(!spring_step(&spring, &motion_theme.window, 16) && spring_value(&spring) == 50, "with animations off a spring jumps");
    check(motion_ms(200) == 0 && !motion_enabled(), "with animations off lengths are 0");
    motion_theme.speed = 200;
    check(motion_ms(200) == 100, "twice the speed halves the length");
    motion_theme.speed = 100;
    motion_theme.reduced = true;
    check(!motion_enabled(), "reduced motion turns animations off");
    motion_theme.reduced = false;

    /* tweens and curves */
    tween_t tween;
    tween_start(&tween, 10, 110, 200, 1000, TWEEN_EASE_IN_OUT);
    check(tween_value(&tween, 1000) == 10 && tween_value(&tween, 1200) == 110 && tween_done(&tween, 1200), "a tween goes from start to end");
    int last = -1, monotonic = 1;
    for (uint32_t t = 0; t <= 200; t += 5)
    {
        int v = tween_value(&tween, 1000 + t);
        monotonic &= v >= last;
        last = v;
    }
    check(monotonic, "ease in and out never goes back");
    tween_retarget(&tween, 0, 200, 1100);
    check(abs(tween_value(&tween, 1100) - 60) <= 2, "a retargeted tween starts from where it was");
    check(motion_ease_in(0, 100) == 0 && motion_ease_in(100, 100) == 256 && motion_ease_in_out(50, 100) == 128,
          "the curves start at 0, end at 256 and ease in and out meets halfway");

    /* gliding */
    glide_t glide = {0};
    glide_set_limit(&glide, 1000);
    glide_by(&glide, 120);
    for (int i = 0; i < 200 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) == 120, "a wheel step glides to its place");
    glide_hold(&glide, 500, 0);
    for (uint32_t t = 1; t <= 5; ++t)
        glide_drag(&glide, 500 - (int)t * 30, t * 16);
    glide_release(&glide);
    int released = glide_offset(&glide);
    for (int i = 0; i < 400 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) > released + 40 && glide_offset(&glide) <= 1000, "a flick coasts on and stops");
    glide_jump(&glide, 0);
    glide_hold(&glide, 100, 0);
    glide_drag(&glide, 400, 16);
    check(glide_offset(&glide) < 0 && glide_offset(&glide) > -80, "pulled past the top the list follows like rubber");
    glide_release(&glide);
    for (int i = 0; i < 400 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) == 0 && !glide.moving, "past an edge the list springs back");
    glide_by(&glide, -60);
    check(glide_offset(&glide) < 0, "a wheel step at the top gives a little");
    for (int i = 0; i < 400 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) == 0 && !glide.moving, "and springs back to the top");
    glide_to(&glide, 400);
    for (int i = 0; i < 400 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) == 400, "glide_to reaches its place");
    glide_to(&glide, 5000);
    for (int i = 0; i < 400 && glide_step(&glide, 16); ++i)
        ;
    check(glide_offset(&glide) == 1000, "glide_to stops at the end");
    glide_set_limit(&glide, 0);
    glide_jump(&glide, 0);
    glide_to(&glide, 50);
    check(glide.aim == 0 && glide_offset(&glide) == 0, "a list that fits does not scroll");

    printf("test_motion: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
