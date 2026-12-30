#include <stddef.h>

/* GCC may call these for structure copies, even in freestanding code. They use string
   instructions, so the compiler cannot turn them back into calls to themselves. */

void *memcpy(void *target, const void *source, size_t count)
{
    void *result = target;
    __asm__ volatile("rep movsb" : "+D"(target), "+S"(source), "+c"(count) : : "memory");
    return result;
}

void *memmove(void *target, const void *source, size_t count)
{
    unsigned char *to = target;
    const unsigned char *from = source;
    if (to <= from || to >= from + count)
        return memcpy(target, source, count);
    to += count - 1;
    from += count - 1;
    __asm__ volatile("std\n\trep movsb\n\tcld" : "+D"(to), "+S"(from), "+c"(count) : : "memory");
    return target;
}

void *memset(void *target, int value, size_t count)
{
    void *result = target;
    __asm__ volatile("rep stosb" : "+D"(target), "+c"(count) : "a"(value) : "memory");
    return result;
}
