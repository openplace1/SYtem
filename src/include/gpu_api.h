#ifndef SYTEM_GPU_API_H
#define SYTEM_GPU_API_H
#include <stdint.h>

/* Messages to the display driver (GPU.DRV, the driver of role DRIVER_ROLE_DISPLAY): the
   backlight of a laptop's panel. GET and SET are answered with GPU_MSG_BACKLIGHT: the level
   kept (5 to 100 percent) and whether the panel's backlight can be set at all. */
enum
{
    GPU_MSG_BACKLIGHT_GET = 0x47505501u,
    GPU_MSG_BACKLIGHT_SET,
    GPU_MSG_BACKLIGHT,
    GPU_MSG_SCREENS_GET, /* the second screen: answered with GPU_MSG_SCREENS */
    GPU_MSG_SCREENS_SET, /* mode: how the screens show the desktop; answered with GPU_MSG_SCREENS */
    GPU_MSG_SCREENS,
    GPU_MSG_POWER_GET, /* power saving: answered with GPU_MSG_POWER */
    GPU_MSG_POWER_SET, /* a gpu_power_msg_t with the new settings; answered with GPU_MSG_POWER */
    GPU_MSG_POWER,
    GPU_MSG_RECOVERY_GET, /* recovery after a hang (G8): answered with GPU_MSG_RECOVERY */
    GPU_MSG_HANG_TEST,    /* hangs the render engine on purpose (only with RECOVER=ON); answered
                             with GPU_MSG_RECOVERY, result the kernel's answer */
    GPU_MSG_RECOVERY
};

/* GPU_MSG_RECOVERY: state as page 11 of igd_info (bit 0 recovery on, bit 1 an attempt waits,
   bit 2 it gave up), the hangs, attempts and attempts that worked, the acceleration's state
   (page 2: 1 on, 2 off, 4 waiting for an attempt) and result (0, or a PROCESS_* error) */
typedef struct
{
    uint32_t type;
    uint32_t state, hangs, attempts, back;
    uint32_t accel_state;
    int32_t result;
} gpu_recovery_msg_t;

typedef struct
{
    uint32_t type;
    uint32_t percent;
    uint32_t available;
} gpu_backlight_msg_t;

/* How the panel and an external display (VGA or HDMI) show the desktop, GPU.CFG DISPLAY= */
enum
{
    GPU_SCREENS_MIRROR = 0, /* both: the external one scales the desktop to its own mode */
    GPU_SCREENS_EXTERNAL,   /* only the external one, at its own size (igd_extend, EXTEND_MONITOR;
                               the desktop scaled to it where that fails); the panel is off */
    GPU_SCREENS_LAPTOP,     /* only the panel */
    GPU_SCREENS_EXTEND,     /* one desktop over both: the monitor right of the panel, each in its own
                               mode (igd_extend); a mirror where that fails */
    GPU_SCREENS_EXTEND_LEFT, /* the same with the monitor left of the panel */
    GPU_SCREENS_MODES
};

/* What the external display does (state) */
enum
{
    GPU_SCREEN_NONE = 0, /* no display answers on VGA or HDMI */
    GPU_SCREEN_SHOWN,    /* it shows the desktop */
    GPU_SCREEN_IDLE,     /* connected, not used (GPU_SCREENS_LAPTOP) */
    GPU_SCREEN_FAILED    /* it did not start; error: gpu.h GPU_OUTPUT_*, the system log says more */
};

typedef struct
{
    uint32_t type;
    uint32_t mode;  /* GPU_SCREENS_* */
    uint32_t state; /* GPU_SCREEN_* */
    uint32_t error;
    uint32_t port; /* 1 VGA, 2 to 4 HDMI B to D, 5 the laptop's panel (the monitor was there at start-up) */
    uint32_t width, height, millihertz; /* the display's own mode */
    uint32_t panel_off; /* the laptop's panel is off now */
    uint32_t own_size;  /* the desktop is in the monitor's own size there (extended, or only the
                           monitor), not scaled */
    char name[16];      /* the monitor's name, or its maker */
} gpu_screens_msg_t;

/* Power saving (GPU.CFG SCREENOFF=, DIM=, LID=, RC6=): the screens go dark after minutes
   without a key or mouse event (0 never) and come back with the next one; on battery the
   backlight is dimmed to GPU_DIM_PERCENT of the level; a closed lid darkens the laptop's panel
   (a monitor keeps the desktop); RC6 lets the GPU's render engine sleep while idle. */
#define GPU_DIM_PERCENT 70u
enum
{
    GPU_LID_SCREEN_OFF = 0, /* a closed lid turns the panel off */
    GPU_LID_NOTHING,
    GPU_LID_ACTIONS
};
/* state (answers only) */
#define GPU_POWER_DARK 0x01u        /* the screens are off for rest */
#define GPU_POWER_BATTERY 0x02u     /* the computer runs on its battery */
#define GPU_POWER_DIMMED 0x04u      /* and the backlight is dimmed for it */
#define GPU_POWER_LID 0x08u         /* the lid's state is known */
#define GPU_POWER_LID_CLOSED 0x10u
#define GPU_POWER_RC6_ON 0x20u      /* the render engine may sleep now */
#define GPU_POWER_RC6_FAILED 0x40u  /* RC6 was asked for and failed: the log says why */
#define GPU_POWER_RECOVERING 0x80u  /* recovery after a hang is on now (RECOVER=ON at start-up) */
#define GPU_POWER_GAVE_UP 0x100u    /* it tried three times; the processor draws until the next start */

typedef struct
{
    uint32_t type;
    uint32_t screen_off; /* minutes: 0 (never), 1, 2, 5, 10, 15 or 30 */
    uint32_t dim;        /* 1: dim the backlight on battery */
    uint32_t lid;        /* GPU_LID_* */
    uint32_t rc6;        /* 1: RC6 on */
    uint32_t state;      /* GPU_POWER_* */
    uint32_t recover;    /* 1: RECOVER=ON, the GPU starts again after a hang (from the next start) */
    uint32_t hangs, recovered; /* hangs since the start, and how often recovery brought the GPU back */
} gpu_power_msg_t;

#endif
