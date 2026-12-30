/* Sums of Start's search (apps/gui/lib/calc.c) on the build machine */
#include <stdio.h>
#include <string.h>

#include "calc.h"

static int checks, failed;

static void sum(const char *text, const char *wanted)
{
    int64_t value;
    char out[40] = "";
    bool ok = calc_eval(text, &value);
    if (ok)
        calc_format(value, out, sizeof(out));
    ++checks;
    if (wanted ? !ok || strcmp(out, wanted) : ok)
    {
        ++failed;
        printf("FAIL %s: %s, wanted %s\n", text, ok ? out : "not a sum", wanted ? wanted : "not a sum");
    }
}

int main(void)
{
    sum("12*7+1", "85");
    sum("2+2*2", "6");
    sum("(2+2)*2", "8");
    sum("10/4", "2.5");
    sum("1/3", "0.333333");
    sum("2,5 x 4", "10");
    sum("7 % 3", "1");
    sum("-3-4", "-7");
    sum("3*-2", "-6");
    sum("100:8", "12.5");
    sum("0.1+0.2", "0.3");
    sum("4000000000*2", 0);
    sum("1/0", 0);
    sum("5", 0);
    sum("-5", 0);
    sum("notepad", 0);
    sum("2+", 0);
    sum("(1+2", 0);
    sum("1+2)", 0);
    sum("((((((((((((((((((((1))))))))))))))))))))+1", 0);
    sum("", 0);
    sum("x", 0);
    sum("99999999999999999999+1", 0);
    char small[3];
    calc_format(123456 * CALC_ONE, small, sizeof(small));
    ++checks;
    if (strcmp(small, "12"))
    {
        ++failed;
        printf("FAIL a short buffer: %s\n", small);
    }
    printf("test_calc: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
