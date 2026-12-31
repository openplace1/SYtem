/* lib/heap.h on the host: the C library's allocator, so that AddressSanitizer sees every block */
#include "lib/heap.h"
#include <stdlib.h>

void *heap_alloc(uint32_t size)
{
    return malloc(size ? size : 1);
}

void *heap_resize(void *block, uint32_t size)
{
    return realloc(block, size ? size : 1);
}

void heap_free(void *block)
{
    free(block);
}

void heap_shrink(void *block, uint32_t size)
{
    (void)block;
    (void)size;
}

void heap_give_back(void)
{
}
