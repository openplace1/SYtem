#ifndef SYTEM_CALC_H
#define SYTEM_CALC_H

#include <stdbool.h>
#include <stdint.h>

/* Sums typed into Start's search (README: Start): numbers with a dot or a comma, + - * x / :
   % and brackets. Values are millionths; anything else, a division by zero or a value past
   about four billion is not a sum. Self-contained, so tools/tests/test_calc.c runs it on the build
   machine. */
#define CALC_ONE 1000000LL
#define CALC_LIMIT 4000000000LL

/* true and the value when the whole text is a sum with at least one operation */
bool calc_eval(const char *text, int64_t *value);
/* "91", "-2.5": at most six digits after the point, without trailing zeros */
void calc_format(int64_t value, char *out, unsigned capacity);

#endif
