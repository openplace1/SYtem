#ifndef SYTEM_HEAP_H
#define SYTEM_HEAP_H
#include <stdint.h>

#define HEAP_MAX_OBJECT 16384u

/* Zero-filled kernel objects up to HEAP_MAX_OBJECT bytes; returns 0 when memory runs out.
   Objects up to 2048 bytes share one-page slabs; larger ones (processes, whose paths hold 1023
   bytes) get a run of pages of their own. */
void *kmalloc(uint32_t size);
void kfree(void *object);

#endif
