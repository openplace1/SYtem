#ifndef SYTEM_GPU_RING_H
#define SYTEM_GPU_RING_H
#include <stdbool.h>
#include <stdint.h>

/* 2D acceleration of Intel HD Graphics of the Ironlake generation (Gen5) through the render
   engine's command ring, which on Gen5 also runs the blitter (README: Akceleracja grafiki).

   The kernel owns everything that lets the chip touch memory: the ring, the hardware status
   page (HWS) and a scratch area lie in the graphics memory the firmware took (stolen memory),
   right after the three page flipping buffers, and every command is made here by the kernel
   for addresses inside the range the kernel checked (the flipping buffers and this area).
   GPU.DRV only allows acceleration (ACCEL=ON, the default) and reads its state.

   The area, in graphics addresses from its start:
       0        the ring, ACCEL_RING_BYTES
       16 KiB   the hardware status page; the engine writes the number of the last finished
                submission (seqno) at dword ACCEL_SEQNO_INDEX
       64 KiB   scratch for the self-tests, two squares of 512 x 512 pixels
       then     the state region of the 3D pipeline, ACCEL_STATE_BYTES (gpu_3d.h)

   Pure logic apart from the registers and the memory, which come through accel_ops_t, so
   tools/tests/test_gpu.c runs it all against a simulated engine. */

#define ACCEL_RING_BYTES (16u * 1024u)
#define ACCEL_HWS_OFFSET (16u * 1024u)
/* RC6's pages (accel_rc6_start): the render context the engine switches to, and the power
   context where it saves its state while it sleeps */
#define ACCEL_RC6_RENDER_OFFSET (24u * 1024u)
#define ACCEL_RC6_POWER_OFFSET (40u * 1024u)
#define ACCEL_RC6_BYTES (16u * 1024u)
#define ACCEL_SCRATCH_OFFSET (64u * 1024u)
#define ACCEL_SQUARE 512u /* pixels of a side of one scratch square */
#define ACCEL_SQUARE_PITCH (ACCEL_SQUARE * 4u)
#define ACCEL_SQUARE_BYTES (ACCEL_SQUARE_PITCH * ACCEL_SQUARE)
#define ACCEL_STATE_OFFSET (ACCEL_SCRATCH_OFFSET + 2u * ACCEL_SQUARE_BYTES)
#define ACCEL_STATE_BYTES (128u * 1024u)
#define ACCEL_AREA_BYTES (ACCEL_STATE_OFFSET + ACCEL_STATE_BYTES)
#define ACCEL_SEQNO_INDEX 0x20u /* as i915: dwords below are the engine's own */

/* Registers of the render engine (Gen5) */
#define RCS_TAIL 0x2030u
#define RCS_HEAD 0x2034u
#define RCS_START 0x2038u
#define RCS_CTL 0x203Cu
#define RCS_IPEIR 0x2064u
#define RCS_IPEHR 0x2068u
#define RCS_INSTDONE 0x206Cu
#define RCS_ACTHD 0x2074u
#define RCS_HWS_PGA 0x2080u
#define RCS_MI_MODE 0x209Cu
#define RCS_EIR 0x20B0u
#define RCS_ESR 0x20B8u
#define RING_VALID 1u
#define RING_HEAD_MASK 0x001FFFFCu
#define RING_TAIL_MASK 0x001FFFF8u
#define MI_MODE_STOP_RING (1u << 8)
#define MI_MODE_IDLE (1u << 9)
/* RC6, render standby (Ironlake: Intel's Gen5 volume 1 power management; Linux's
   ironlake_enable_rc6 before it was removed) */
/* Ironlake's graphics reset (as i915's ironlake_do_reset): the MCHBAR's GDSR, mirrored in the
   registers at 0x10000; a domain resets while RESET_ENABLE stays set */
#define ILK_GDSR (0x10000u + 0x2CA4u)
#define ILK_GRDOM_RENDER (1u << 1)
#define ILK_GRDOM_MEDIA (3u << 1)
#define ILK_GRDOM_RESET_ENABLE 1u
#define ACCEL_RESET_MS 5u

#define RCS_PWRCTXA 0x2088u
#define PWRCTX_EN 1u
#define RSTDBYCTL 0x111B8u
#define RCX_SW_EXIT (1u << 23)  /* set: the engine leaves standby and stays out */
#define RSX_STATUS_MASK (7u << 20)
#define RSX_STATUS_ON (0u << 20)
#define RSX_STATUS_RC6 (4u << 20) /* RS2, Ironlake's RC6 */

/* Commands */
#define MI_NOOP 0u
#define MI_USER_INTERRUPT (0x02u << 23)
#define MI_FLUSH (0x04u << 23) /* with the write flush: the render cache reaches memory */
#define MI_STORE_DWORD_INDEX ((0x21u << 23) | 1u)
#define MI_SUSPEND_FLUSH (0x0Bu << 23)
#define MI_SUSPEND_FLUSH_EN 1u
#define MI_BATCH_BUFFER_START (0x31u << 23 | 2u << 6 | 1u << 8) /* in the GTT, not secure */
#define MI_SET_CONTEXT (0x18u << 23) /* and the context's address with these bits */
#define MI_MM_SPACE_GTT (1u << 8)
#define MI_SAVE_EXT_STATE_EN (1u << 3)
#define MI_RESTORE_EXT_STATE_EN (1u << 2)
#define MI_RESTORE_INHIBIT 1u
#define XY_COLOR_BLT ((2u << 29) | (0x50u << 22) | (3u << 20) | 4u)    /* writes alpha and RGB */
#define XY_SRC_COPY_BLT ((2u << 29) | (0x53u << 22) | (3u << 20) | 6u) /* writes alpha and RGB */
#define BLT_DEPTH_32 (3u << 24)
#define BLT_ROP_COPY (0xCCu << 16)
#define BLT_ROP_FILL (0xF0u << 16)
#define ACCEL_FILL_DWORDS 6u
#define ACCEL_COPY_DWORDS 8u
#define ACCEL_COORD_LIMIT 0x8000u /* coordinates and pitches of the blitter are 16 bits */

/* What the kernel (or the test) gives: the registers and the area in both views */
typedef struct
{
    uint32_t (*read)(void *context, uint32_t reg);
    void (*write)(void *context, uint32_t reg, uint32_t value);
    uint64_t (*cycles)(void *context); /* a clock for timeouts and speeds */
    uint32_t cycles_per_ms;
    volatile uint8_t *area; /* the processor's view of the area (write-combining) */
    uint32_t area_gtt;      /* its graphics address (an offset in the aperture) */
    uint32_t low, high;     /* graphics addresses blits may write (and read): [low, high) */
    /* Optional: true when the GPU may read [first, end) as well (RAM the kernel mapped into
       the GTT for it, gtt_space.h) */
    bool (*readable)(void *context, uint32_t first, uint32_t end);
    /* Optional: true when the 3D pipeline may also draw into [first, end) (shared memory of
       programs the kernel mapped as surfaces, gpu_draw.h); blits never write there */
    bool (*writable)(void *context, uint32_t first, uint32_t end);
    void *context;
} accel_ops_t;

enum
{
    ACCEL_OK = 0,
    ACCEL_NO_RING = 1,    /* the ring registers did not take the ring */
    ACCEL_TIMEOUT = 2,    /* the engine did not finish in time: it hangs */
    ACCEL_WRONG = 3,      /* the self-test read back other pixels */
    ACCEL_FULL = 4,       /* no room in the ring */
    ACCEL_BAD_RANGE = 5,  /* a command would touch memory outside [low, high) */
    ACCEL_NOT_IDLE = 6,   /* the engine did not stop before the ring was set up */
    ACCEL_NO_RESET = 7    /* the graphics reset did not finish */
};

typedef struct
{
    const accel_ops_t *ops;
    uint32_t tail;  /* bytes into the ring */
    uint32_t seqno; /* the last one submitted */
    bool ready;
    /* what the self-test found */
    uint32_t copy_mbps;
    uint32_t error;
    uint32_t hang[8]; /* HEAD, TAIL, CTL, ACTHD, IPEHR, INSTDONE, EIR, ESR when it hung */
    bool rc6;         /* accel_rc6_start turned RC6 on */
} accel_t;

/* Command makers: the dwords written into out, 0 when a rectangle leaves the range or the
   blitter's limits. Addresses are graphics addresses of a linear 32-bit surface. A copy's
   source may also lie where ops->readable allows. */
uint32_t accel_fill(const accel_ops_t *ops, uint32_t *out, uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y,
                    uint32_t width, uint32_t height, uint32_t color);
uint32_t accel_copy(const accel_ops_t *ops, uint32_t *out, uint32_t target, uint32_t target_pitch, uint32_t x,
                    uint32_t y, uint32_t width, uint32_t height, uint32_t source, uint32_t source_pitch, uint32_t sx,
                    uint32_t sy);
/* True when the bytes of a width x height rectangle at (x, y) lie in [low, high) */
bool accel_rect_inside(const accel_ops_t *ops, uint32_t surface, uint32_t pitch, uint32_t x, uint32_t y,
                       uint32_t width, uint32_t height);

/* Puts count dwords at the ring's tail (MI_NOOP pads it to whole qwords, and the end of the
   ring when they would cross it); false when the ring has no room before the engine's head */
bool accel_ring_put(accel_t *accel, uint32_t head, const uint32_t *dwords, uint32_t count);

/* Stops the engine, sets up the ring and the status page and checks that a seqno comes back */
int accel_start(accel_t *accel, const accel_ops_t *ops);
/* Commands, then a flush and a new seqno: the seqno, or 0 when it could not be submitted */
uint32_t accel_submit(accel_t *accel, const uint32_t *dwords, uint32_t count);
/* Waits until seqno is done: ACCEL_OK, or ACCEL_TIMEOUT (then the registers go to hang[] and
   the ring is stopped: acceleration stays off) */
int accel_wait(accel_t *accel, uint32_t seqno, uint32_t ms);
/* The last seqno the engine wrote */
uint32_t accel_done(const accel_t *accel);
/* Fills and copies in the scratch squares, reads them back and measures copies: ACCEL_OK or
   the error (also in accel->error) */
int accel_self_test(accel_t *accel);
/* Stops the ring; RC6 goes off first (accel_rc6_stop) */
void accel_stop(accel_t *accel);
/* RC6: the engine switches to a render context in the area (MI_SET_CONTEXT, nothing restored
   from it), then gets a power context to save its state in and may sleep whenever it is idle.
   ACCEL_OK, or the error of the switch (the ring is stopped then, as after a hang). */
int accel_rc6_start(accel_t *accel);
/* Wakes the engine, keeps it out of standby, takes the power context away */
void accel_rc6_stop(accel_t *accel);
/* Whether the engine sleeps in RC6 now */
bool accel_rc6_asleep(const accel_t *accel);

/* After a hang (README: Grafika na GPU, G8): resets the render and media domains (GDSR), which
   stops whatever the engine was doing, then sets the ring up again (accel_start). ACCEL_OK,
   ACCEL_NO_RESET when a domain stayed in reset, or accel_start's error. RC6 stays off. */
int accel_recover(accel_t *accel, const accel_ops_t *ops);

#endif
