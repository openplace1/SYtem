#ifndef SYTEM_GPU_SIM_H
#define SYTEM_GPU_SIM_H
#include <stdbool.h>
#include <stdint.h>
#include "gpu_draw.h"

/* A GPU for programs drawn by the processor (BOOT.CFG GPUSIM=ON or ALL, README: Grafika na
   GPU): where there is no Intel HD Graphics of Ironlake (QEMU), gpu(GPU_DRAW) draws each
   rectangle as the 3D pipeline would, so the desktop's GPU paths can be tested and their
   pictures compared with the processor's. Pure logic: at gives a pixel of a surface by its
   byte offset in the shared memory. */

typedef struct
{
    uint32_t *(*at)(void *context, uint32_t offset);
    void *context;
    gpu_surface_t surface;
} gpu_sim_surface_t;

#define GPU_SIM_BAD (-1)

/* One rectangle (gpu_draw.h) into target; source is not used for a solid colour. 0, or
   GPU_SIM_BAD for an unknown mode or a source rectangle outside its surface. */
int32_t gpu_sim_op(const gpu_sim_surface_t *target, const gpu_sim_surface_t *source, const gpu_op_t *op);
/* One lens (gpu_draw.h, GPU_LENS) into target as the lens program draws it: the map's texel
   moves each pixel's bilinear sample of source, then render_lens_expect. 0 or GPU_SIM_BAD. */
int32_t gpu_sim_lens(const gpu_sim_surface_t *target, const gpu_sim_surface_t *source, const gpu_sim_surface_t *map,
                     const gpu_lens_t *lens);

#endif
