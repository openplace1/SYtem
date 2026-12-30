#ifndef JS_REGEXP_H
#define JS_REGEXP_H

#include "js/engine.h"

/* Flags */
#define RE_GLOBAL 1
#define RE_IGNORE_CASE 2
#define RE_MULTILINE 4
#define RE_DOT_ALL 8
#define RE_UNICODE 16
#define RE_STICKY 32
#define RE_INDICES 64
#define RE_SETS 128

#define RE_INFINITY 0xFFFFFFFFu
#define RE_HEADER 3 /* words before the code: flags, groups, registers */

/* Instructions; I_BACK marks the ones of lookbehind, which go backwards */
enum
{
    I_MATCH,
    I_CHAR,    /* c */
    I_ANY,     /* not a line terminator */
    I_ANY_ALL, /* with s */
    I_SET,     /* invert, count, ranges */
    I_SPLIT,   /* pc to try later */
    I_JUMP,    /* pc */
    I_SAVE,    /* slot */
    I_RESET,   /* first slot, end slot */
    I_BOL,
    I_BOL_M,
    I_EOL,
    I_EOL_M,
    I_WORD,
    I_NOT_WORD,
    I_BACKREF, /* group */
    I_LOOK,    /* kind, pc after the end */
    I_LOOK_END,
    I_LOOP_CHAR,    /* min, max, length of the atom, the atom */
    I_REPEAT_INIT,  /* register */
    I_REPEAT,       /* register, min, max, greedy, exit */
    I_REPEAT_ENTER, /* register */
    I_REPEAT_END    /* register, min, pc of the repeat */
};
#define I_BACK 0x80u

int regexp_parse_flags(js_t *js, value_t text);
bool regexp_compile(js_t *js, value_t source, int flags, value_t *program, value_t *names,
                    const char **message);
int regexp_match(js_t *js, value_t program, value_t subject, uint32_t index, int32_t *captures);
bool regexp_interrupted(js_t *js);

/* RegExp objects */
typedef struct
{
    object_t object;
    value_t source;  /* the pattern as given */
    value_t flags;   /* the text of the flags */
    value_t program; /* a blob */
    value_t names;   /* a box of the names of groups, or undefined */
    uint32_t bits;   /* RE_ */
    uint32_t groups;
} regexp_t;

#endif
