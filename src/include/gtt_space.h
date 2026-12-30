#ifndef SYTEM_GTT_SPACE_H
#define SYTEM_GTT_SPACE_H
#include <stdbool.h>
#include <stdint.h>

/* The part of the GPU's address space (the GTT of Intel Ironlake) where the kernel maps pages
   of RAM for the GPU: window surfaces, the 3D pipeline's state and shaders (README: Grafika na
   GPU). The firmware's graphics memory (stolen) stays where it is, at the aperture's start;
   this space is what lies after it. Pure logic: tools/tests/test_gpu.c tests it on the host.

   A page table entry of Ironlake (as i915's i965_write_entry): the page's address, bits 35:32
   of it in bits 7:4, the memory type in bits 2:1 and bit 0 valid. */

#define GTT_PAGE 4096u
#define GTT_TYPE_UNCACHED 0u /* main memory, not snooped: the processor's caches must be flushed */
#define GTT_TYPE_SNOOPED 3u  /* main memory the GPU reads through the processor's caches */
#define GTT_PIECES 256u      /* mappings at a time */

static inline uint32_t gtt_entry(uint64_t physical, uint32_t type)
{
    return (uint32_t)(physical & 0xFFFFF000u) | (uint32_t)((physical >> 28) & 0xF0u) | (type & 3u) << 1 | 1u;
}

typedef struct
{
    uint32_t first, pages; /* in pages of the GTT */
} gtt_piece_t;

typedef struct
{
    uint32_t start, end; /* pages of the GTT the space covers: [start, end) */
    uint32_t count;      /* pieces in use, sorted by first */
    gtt_piece_t used[GTT_PIECES];
    uint32_t next;       /* where the next search begins: freed pages are reused last, so the
                            GPU's cached translations of them have long gone */
} gtt_space_t;

void gtt_space_init(gtt_space_t *space, uint32_t start, uint32_t end);
/* The first page of a free run of pages (searching from next, then from the start), or 0
   when there is none; page 0 is never in the space (the firmware's framebuffer is there) */
uint32_t gtt_space_take(gtt_space_t *space, uint32_t pages);
/* Gives back the piece starting at first: false when there is none */
bool gtt_space_give(gtt_space_t *space, uint32_t first);
/* The pages of the piece starting at first, 0 when there is none */
uint32_t gtt_space_pages(const gtt_space_t *space, uint32_t first);

#endif
