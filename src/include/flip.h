#ifndef SYTEM_FLIP_H
#define SYTEM_FLIP_H
#include <stdbool.h>
#include <stdint.h>

/* Page flipping with three buffers in graphics memory (igd.c): one is on the screen, one may be
   waiting for the next vblank, and the kernel draws the next frame into the third, so a frame
   never shows half drawn and nobody waits for the vblank. A buffer misses the changes of the
   frames drawn into the others since it was last drawn: each keeps those rectangles ("stale")
   and takes them from the compositor's image when it is drawn next. Pure logic, apart from
   igd.c so tools/tests/test_gpu.c checks it on the host. */

#define FLIP_BUFFERS 3u
#define FLIP_STALE 24u /* rectangles a buffer keeps; more merge into one around them all */
#define FLIP_ALIGN (256u * 1024u)

typedef struct
{
    int32_t left, top, right, bottom; /* right and bottom exclusive */
} flip_rect_t;

typedef struct
{
    uint32_t width, height;
    uint32_t offset[FLIP_BUFFERS]; /* each buffer's place in the aperture (the plane's surface) */
    uint32_t pending;              /* the buffer written to the surface register last */
    flip_rect_t stale[FLIP_BUFFERS][FLIP_STALE];
    uint32_t stale_count[FLIP_BUFFERS];
} flip_state_t;

/* Three buffers from the first (the firmware's framebuffer, shown now); the others need the
   whole screen before they are shown. bytes: one buffer (pitch * height). */
void flip_setup(flip_state_t *state, uint32_t width, uint32_t height, uint32_t first_offset, uint32_t bytes);
/* The space of one buffer, aligned for the plane */
uint32_t flip_buffer_bytes(uint32_t bytes);
/* A changed rectangle of the screen (clipped to it); every buffer misses it until drawn */
void flip_damage(flip_state_t *state, int32_t x, int32_t y, int32_t width, int32_t height);
/* The buffer to draw next: neither on the screen (live, the plane's live surface) nor waiting
   to be; -1 when live is none of the buffers (something else changed the plane). */
int flip_pick(const flip_state_t *state, uint32_t live);
/* Gives the rectangles buffer index must take (clipped), and forgets them */
uint32_t flip_take(flip_state_t *state, uint32_t index, flip_rect_t out[FLIP_STALE]);

/* The physical address an Ironlake GTT entry points to, or ~0 for an invalid entry: bit 0
   valid, bits 31:12 the address, bits 7:4 its bits 35:32. */
uint64_t flip_gtt_address(uint32_t entry);
/* True when entries [0, count) map pages that follow each other from the first one's, as
   firmware maps its graphics memory; *first gets the first page's address. */
bool flip_gtt_linear(const uint32_t *entries, uint32_t count, uint64_t *first);

#endif
