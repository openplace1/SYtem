#ifndef SYTEM_GPU_CLOCK_H
#define SYTEM_GPU_CLOCK_H
#include <stdbool.h>
#include <stdint.h>

/* The clock of the Ironlake GPU (mobile only, as in Linux's i915): software P-states of the
   memory controller hub ("DRPS"). MEMMODECTL holds the range the firmware allows: P-states are
   numbered with the fastest lowest, FMAX names the fastest and FMIN the slowest. In software
   mode a CHFREQ command in MEMSWCTL picks one; MEMSTAT_ILK shows the one in use and
   PXVFREQ(n) the frequency of each. Without this the GPU runs at whatever the firmware left,
   often the slowest. Pure logic over the register callbacks, so tools/tests/test_gpu.c tests it. */

#define GPU_CLOCK_MEMSWCTL 0x11170u /* 16 bits */
#define GPU_CLOCK_MEMMODECTL 0x11190u
#define GPU_CLOCK_VIDSTART 0x111CCu
#define GPU_CLOCK_MEMSTAT 0x111F8u
#define GPU_CLOCK_PXVFREQ(n) (0x11110u + (n) * 4u)

#define GPU_CLOCK_SWMODE_EN (1u << 14) /* MEMMODECTL */
#define GPU_CLOCK_CMD_STS (1u << 12)   /* MEMSWCTL: writing 1 starts the command; 1 while it runs */
#define GPU_CLOCK_CMD_CHFREQ (2u << 13)
#define GPU_CLOCK_FREQ_SHIFT 8u
#define GPU_CLOCK_SFCAVM (1u << 7)

/* After this long without work for the GPU, AUTO goes to the slowest P-state */
#define GPU_CLOCK_IDLE_MS 1000u

typedef struct
{
    uint32_t (*read32)(void *context, uint32_t reg);
    void (*write32)(void *context, uint32_t reg, uint32_t value);
    uint16_t (*read16)(void *context, uint32_t reg);
    void (*write16)(void *context, uint32_t reg, uint16_t value);
    void (*delay_us)(void *context, uint32_t us);
    void *context;
} gpu_clock_io_t;

enum
{
    GPU_CLOCK_AUTO = 0, /* fastest while there is work, slowest after GPU_CLOCK_IDLE_MS */
    GPU_CLOCK_FAST = 1, /* always the fastest the firmware allows */
    GPU_CLOCK_BIOS = 2  /* never touched */
};

enum
{
    GPU_CLOCK_OFF = 0,        /* not started (CLOCK=BIOS, or not an Ironlake mobile GPU) */
    GPU_CLOCK_READY = 1,
    GPU_CLOCK_NO_RANGE = 2,   /* MEMMODECTL gives no range: the firmware keeps the clock */
    GPU_CLOCK_STUCK = 3       /* a command never finished: left alone */
};

typedef struct
{
    uint32_t state;
    uint32_t mode;
    uint8_t fast, slow, start; /* P-states: fastest, slowest, the firmware's start */
    uint8_t before;            /* the one in use before (MEMSTAT), given back at the end */
    uint8_t current;           /* the last one asked for */
    uint32_t khz[16];          /* of each P-state from fast to slow, 0 when unknown */
    uint32_t busy_ms;          /* when the GPU last had work */
    uint32_t changes;
} gpu_clock_t;

/* Switches the hub to software P-states and asks for the fastest (the measurements of the
   self-tests then show the GPU at its speed); false and a state other than READY when not */
bool gpu_clock_begin(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t mode, uint32_t now_ms);
/* Asks for P-state p (fast..slow); false while the previous command still runs */
bool gpu_clock_set(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t p);
/* Work for the GPU: AUTO goes to the fastest at once */
void gpu_clock_busy(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t now_ms);
/* Now and then (GPU.DRV): AUTO goes to the slowest after GPU_CLOCK_IDLE_MS without work; a
   mode change takes effect */
void gpu_clock_tick(gpu_clock_t *clock, const gpu_clock_io_t *io, uint32_t mode, uint32_t now_ms);
/* Gives back the P-state the firmware had */
void gpu_clock_end(gpu_clock_t *clock, const gpu_clock_io_t *io);
/* The P-state in use now (MEMSTAT_ILK bits 7:3) */
uint32_t gpu_clock_now(const gpu_clock_io_t *io);
/* kHz of a PXVFREQ value (133.333 MHz times its divider over pre << post), 0 when unknown */
uint32_t gpu_clock_khz(uint32_t pxvfreq);

#endif
