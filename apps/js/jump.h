#ifndef SYTEM_JS_JUMP_H
#define SYTEM_JS_JUMP_H
#include <stdint.h>

/* setjmp and longjmp for the parsers: an error deep in the recursion returns to the start.
   GCC's __builtin_setjmp lost values that live across it on x86-64 (it treated the saved
   context as zero after the jump), so these are real functions that return twice. */
typedef struct
{
    uint64_t registers[8]; /* rbx, rbp, r12-r15, rsp and the return address */
} js_jump_t;

int js_setjmp(js_jump_t *jump) __attribute__((returns_twice));
void js_longjmp(js_jump_t *jump, int value) __attribute__((noreturn));

#endif
