#ifndef SYTEM_LIB_HEAP_H
#define SYTEM_LIB_HEAP_H
#include <stdint.h>

/* Memory for ELF programs, taken from the end of their heap with brk. Blocks are aligned to
   16 bytes; every call returns 0 when the memory runs out. */
void *heap_alloc(uint32_t size);
/* Keeps the contents up to the smaller size; heap_resize(0, size) allocates. */
void *heap_resize(void *block, uint32_t size);
void heap_free(void *block);
/* Gives the end of a block back from size bytes on; the block stays where it is */
void heap_shrink(void *block, uint32_t size);
/* Gives the memory of big free blocks back to the system (a free end with brk, whole pages in
   the middle with discard). For a moment of change, such as a browser leaving a page: memory
   that is used again comes back page by page, zeroed. */
void heap_give_back(void);

#endif
