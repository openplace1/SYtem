#ifndef SYTEM_GPU_3D_H
#define SYTEM_GPU_3D_H
#include "gpu_draw.h"
#include "gpu_ring.h"

/* Drawing with the 3D pipeline of Intel HD Graphics of Ironlake (Gen5) (README: Grafika na GPU,
   stage G2). Every rectangle the desktop draws becomes a RECTLIST primitive whose pixels the
   pixel shader (tools/eu_programs.py, assembled by tools/eu_asm.py into gpu_programs.h) takes
   from a texture through the sampler; the colour calculator then writes or blends them into the
   target. A solid colour is a texture of one pixel, so one program draws everything of G2:

       RENDER_COPY    the texture's pixels replace the target's (also scaled)
       RENDER_OVER    pixels with their own alpha: src * a + dst * (1 - a)
       RENDER_PREMUL  premultiplied pixels: src + dst * (1 - a)
       RENDER_FADE    the texture's pixels at one alpha for all: src * k + dst * (1 - k)
       RENDER_TINT    the texture's pixels times a colour (each channel): src * color
       RENDER_INVERT  the target times the inverse of the texture: dst * (1 - src)
       RENDER_CLEAR   pixels whose alpha says how clear they are (the desktop's windows):
                      src * (1 - a) + dst * a
       RENDER_BLUR_ROWS, RENDER_BLUR_COLUMNS
                      a blur of radius alpha (1..RENDER_BLUR_MAX) along the rows or down the
                      columns of an unscaled texture, as two box blurs of that radius one
                      after the other: each pixel the sum of the 4 * radius + 1 around it
                      weighted (2 * radius + 1 - distance) / (2 * radius + 1)^2, the texture's
                      edge repeated (README: Grafika na GPU, G4b). The program samples between
                      two texels to get both at once (bilinear), so radius r takes 2r + 1
                      samples; the kernel builds it for the radius from gpu_programs.h's taps.
       RENDER_LENS    the lens of liquid glass (README: Grafika na GPU, G4c): the map (a
                      texture of the rectangle's size, RENDER_LENS_PIXEL) moves each pixel's
                      sample of the source, bilinear, with dispersion; then saturation and the
                      tint, and the map's cover blends it over the target. One lens per batch:
                      its constants are written into the program.
       RENDER_KEEP    RENDER_OVER whose target keeps its alpha byte (the windows' clearness:
                      a translucent fill or picture drawn into a window, README: Grafika na GPU,
                      G5): OVER's colour calculator, the target's alpha not written.

   The kernel makes all commands and states itself, in the state region of the acceleration
   area (gpu_ring.h), for surfaces it checked: targets in [low, high), textures also where
   ops->readable allows. A batch of up to RENDER_OPS rectangles runs as one batch buffer.

   The state region, from ACCEL_STATE_OFFSET (the base of general, surface and instruction state):
       0x0000   the SF program, then the pixel shader at 0x0400
       0x0800   fixed unit states: VS, SF, samplers, WM (nearest, linear, the two blurs), CC
                viewport, the CC state of each mode, a zero border colour
       0x1000   per rectangle, RENDER_SLOT bytes: its binding table (+0), the surface states
                of the target (+32) and of the texture (+64), the pixel of a solid colour (+96)
       0x9000   per rectangle: three vertices
       0xC000   the blur programs of the radius last used: rows, then columns at 0xD400
       0xE800   the lens program of the batch
       0xF000   the batch buffer, up to the region's end

   Pure logic apart from the memory and registers of accel_ops_t: tools/tests/test_gpu.c runs the
   batches on a simulated pipeline. */

#define RENDER_OPS 256u
#define RENDER_SLOT 128u
#define RENDER_SF_PROGRAM 0x0000u
#define RENDER_PS_PROGRAM 0x0400u
#define RENDER_VS_STATE 0x0800u
#define RENDER_SF_STATE 0x0840u
#define RENDER_SAMPLER_NEAREST 0x0880u
#define RENDER_SAMPLER_LINEAR 0x08A0u
#define RENDER_SAMPLER_NEAREST_2 0x08B0u /* the lens's second sampler: the nearest texel */
#define RENDER_BORDER 0x08C0u
#define RENDER_WM_NEAREST 0x0900u
#define RENDER_WM_LINEAR 0x0940u
#define RENDER_CC_VIEWPORT 0x0980u
#define RENDER_CC_STATE 0x0A00u /* + mode * 64 */
#define RENDER_WM_BLUR 0x0C80u   /* + 64 for columns */
#define RENDER_WM_LENS 0x0D00u
#define RENDER_SLOTS 0x1000u
#define RENDER_VERTICES 0x9000u
#define RENDER_BLUR_PROGRAMS 0xC000u
#define RENDER_BLUR_PROGRAM_BYTES 0x1400u
#define RENDER_LENS_PROGRAM 0xE800u
#define RENDER_LENS_PROGRAM_BYTES 0x0800u
#define RENDER_BATCH 0xF000u
#define RENDER_BLUR_MAX 12u
#define RENDER_BATCH_BYTES (ACCEL_STATE_BYTES - RENDER_BATCH)
#define RENDER_VERTEX_BYTES 12u /* x, y as two int16, u, v as two floats */
#define RENDER_SIZE_LIMIT 8192u /* width and height of a surface */
#define RENDER_PITCH_LIMIT (128u * 1024u)

enum
{
    RENDER_COPY = 0,
    RENDER_OVER = 1,
    RENDER_PREMUL = 2,
    RENDER_FADE = 3,
    RENDER_TINT = 4,
    RENDER_INVERT = 5,
    RENDER_CLEAR = 6,
    RENDER_BLUR_ROWS = 7,
    RENDER_BLUR_COLUMNS = 8,
    RENDER_LENS = 9,
    RENDER_KEEP = 10,
    RENDER_MODES
};

/* A linear surface of 32-bit pixels (B8G8R8A8 in memory) */
typedef struct
{
    uint32_t gtt; /* graphics address */
    uint32_t pitch, width, height;
} render_surface_t;

typedef struct
{
    uint8_t mode;     /* RENDER_* */
    bool linear;      /* bilinear filtering for scaled textures (else the nearest pixel) */
    bool solid;       /* the texture is the one pixel color */
    uint8_t alpha;    /* RENDER_FADE: 0 to 255; the blurs: the radius */
    uint32_t color;   /* solid, RENDER_TINT: 0xAARRGGBB */
    int32_t x, y, w, h;      /* in the target */
    render_surface_t source; /* not solid */
    int32_t sx, sy, sw, sh;  /* the part of the source stretched over w x h */
    bool clipped;            /* draw only inside cx, cy, cw, ch (always only inside the target) */
    int32_t cx, cy, cw, ch;
    /* RENDER_LENS: the map (w x h) and how the glass looks; sx, sy, sw, sh are in 1/16 texels
       (RENDER_LENS_UNIT), so a source smaller than the screen lies under the lens exactly */
    render_surface_t map;
    uint32_t tint;           /* 0xRRGGBB */
    uint16_t tint_amount;    /* 0 to 256 */
    uint16_t saturation;     /* 256 keeps the colours, at most RENDER_LENS_SATURATION_MAX */
    uint16_t dispersion;     /* 0 to 256 */
} render_op_t;

#define RENDER_LENS_SATURATION_MAX 1024u
#define RENDER_LENS_UNIT 16
/* A texel of a lens's map: dx, dy in 1/4 target pixels (-128..127), cover 0..255 */
#define RENDER_LENS_PIXEL(dx, dy, cover) ((uint32_t)(cover) << 24 | (uint32_t)((dx) + 128) << 16 | (uint32_t)((dy) + 128) << 8)

enum
{
    RENDER_OK = 0,
    RENDER_NOT_READY = 20,
    RENDER_BAD_TARGET = 21, /* the target is not where the kernel lets the GPU write */
    RENDER_BAD_SOURCE = 22, /* a texture is not where the GPU may read */
    RENDER_BAD_OP = 23,     /* an empty or misplaced rectangle, an unknown mode */
    RENDER_SUBMIT = 24,     /* the ring took no batch */
    RENDER_HANG = 25,       /* the batch did not finish: the ring is stopped */
    RENDER_WRONG = 26       /* the self-test read back other pixels */
};

typedef struct
{
    accel_t *accel;
    bool ready;
    uint32_t error;
    /* the self-test: which check failed, where, and what came back */
    uint32_t failed_check, failed_x, failed_y, failed_got, failed_want;
    uint32_t fill_mbps; /* filling a scratch square with the 3D pipeline */
    /* modes whose own check (9) failed, 1 << mode: they are refused, the others work; kept
       when the pipeline starts again */
    uint32_t modes_off;
    uint32_t extra_x, extra_y, extra_got, extra_want; /* where that check failed */
    uint8_t blur_loaded[2]; /* the radius of the blur program in the state region: rows, columns */
} render_t;

/* Writes the programs and the fixed states into the state region */
int render_start(render_t *render, accel_t *accel);
/* Draws count rectangles into target and waits for them (ms at most); RENDER_OK or an error.
   Rectangles are clipped to the target; none may lie outside its surface. */
int render_draw(render_t *render, const render_surface_t *target, const render_op_t *ops, uint32_t count,
                uint32_t ms);
/* Makes the batch without running it: its dwords (0 on an error, in *error) */
uint32_t render_build(render_t *render, const render_surface_t *target, const render_op_t *ops, uint32_t count,
                      int *error);
/* Draws each mode into the scratch squares and compares them with what the processor computes */
int render_self_test(render_t *render);

/* What the processor computes for one pixel of a rectangle (the self-test and the simulator):
   source and target pixels as 0xAARRGGBB, color for RENDER_TINT */
uint32_t render_expect(uint8_t mode, uint8_t alpha, uint32_t color, uint32_t source, uint32_t target);
/* What a blur gives for one pixel (the self-test, the simulator): texel(context, d) is the
   pixel d away along the blur's direction, the edge already repeated */
uint32_t render_blur_expect(uint32_t radius, uint32_t (*texel)(const void *context, int32_t d), const void *context);
/* Builds the blur program of radius along the rows or columns into out (dwords, at most
   RENDER_BLUR_PROGRAM_BYTES / 4): its length in dwords */
uint32_t render_blur_program(uint32_t radius, bool columns, uint32_t *out);
/* What the lens gives for one pixel (the self-test, the simulator): red, green and blue the
   samples of the source for each channel (the same one without dispersion), cover the map's,
   target what is below; integers as the processor's glass (glass_draw) computes them */
uint32_t render_lens_expect(const render_op_t *op, uint32_t red, uint32_t green, uint32_t blue, uint32_t cover,
                            uint32_t target);
/* Builds the lens program for op into out (dwords, at most RENDER_LENS_PROGRAM_BYTES / 4) */
uint32_t render_lens_program(const render_op_t *op, uint32_t *out);
/* The IEEE single precision bits of numerator / denominator (the kernel has no floats) */
uint32_t render_float_ratio(int64_t numerator, int64_t denominator);

/* Programs' requests (gpu_draw.h): whether a surface lies inside shared memory of pages pages
   and the pipeline takes it, and a program's rectangle as one of the pipeline (always
   clipped, the source left for the caller to map); false for an unknown mode */
bool render_surface_fits(const gpu_surface_t *s, uint32_t pages);
bool render_op_from(const gpu_op_t *in, render_op_t *out);
/* A program's lens (GPU_LENS) as a rectangle of the pipeline, its three surfaces left for the
   caller to map; false when its numbers are out of range */
bool render_lens_from(const gpu_lens_t *in, render_op_t *out);

#endif
