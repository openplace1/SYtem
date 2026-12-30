#include <stddef.h>

/* GCC may turn copy and fill loops into calls to these even in a freestanding kernel. They use
   string instructions, so the compiler cannot turn them back into calls to themselves. */

void *memcpy(void *target, const void *source, size_t count)
{
    void *result = target;
    __asm__ volatile("rep movsb" : "+D"(target), "+S"(source), "+c"(count) : : "memory");
    return result;
}

void *memset(void *target, int value, size_t count)
{
    void *result = target;
    __asm__ volatile("rep stosb" : "+D"(target), "+c"(count) : "a"(value) : "memory");
    return result;
}
