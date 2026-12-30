#ifndef SYTEM_GUI_API_H
#define SYTEM_GUI_API_H
#include "input.h"
#include <stdint.h>

/*
 * Kernel support for the desktop (API version 8). The desktop runs in Ring 3: the compositor
 * /GUI/Core/Compositor.bin keeps the windows and talks to programs with messages. The kernel only
 * passes messages, shares memory between processes, keeps pseudo-terminals for text programs
 * and copies the composed image to the display; no program maps the framebuffer.
 */

#define MSG_SIZE_LIMIT 2048u      /* bytes in one message (a path of 1023 bytes fits) */
#define MSG_WAIT 0xFFFFFFFFu       /* msg_receive timeout: wait until a message arrives */
#define PTY_INPUT_LIMIT 64u        /* keys in one pty_input call */
#define DISPLAY_RECT_LIMIT 32u     /* rectangles in one display_present call */

/* Messages from the kernel have sender 0 and start with one of these types. */
enum
{
    KERNEL_MSG_INPUT = 1, /* kernel_input_t: keyboard or mouse event, for the compositor */
    KERNEL_MSG_EXIT,      /* kernel_process_t: a desktop process ended, for the compositor */
    KERNEL_MSG_CHILD,     /* kernel_process_t: a child started with SPAWN_NOTIFY ended */
    KERNEL_MSG_PTY,       /* kernel_pty_t: output or a reader is waiting, for the owner */
    KERNEL_MSG_IRQ,       /* kernel_irq_t: an interrupt of a driver's device (driver_api.h) */
    KERNEL_MSG_CD,        /* kernel_cd_t: a request for the /CD folder, for the CD driver */
    KERNEL_MSG_MEMORY,    /* kernel_memory_t: memory is low, for the compositor (version 15) */
    KERNEL_MSG_POWER,     /* kernel_power_t: the power button, for the session leader (version 17) */
    KERNEL_MSG_DISPLAY    /* kernel_display_t: the display has another size, for the compositor */
};

typedef struct
{
    uint32_t type;
    uint32_t width;
    uint32_t height;
} kernel_display_t;

enum
{
    KERNEL_POWER_OFF,
    KERNEL_POWER_SUSPEND,
    KERNEL_POWER_AWAKE /* to the compositor after S3: the display lost its picture */
};

/* The power button was pressed (to the session leader; action is what POWERBUTTON= in
   BOOT.CFG asks for), or the computer woke up (to the compositor). */
typedef struct
{
    uint32_t type;
    uint32_t action;
} kernel_power_t;

/* Sent at most every 10 s when a program could not get memory although the disk cache gave
   back what it had. */
typedef struct
{
    uint32_t type;
    uint32_t free_kib;
    uint32_t total_kib;
} kernel_memory_t;

typedef struct
{
    uint32_t type;
    input_event_t event;
    uint32_t time; /* when the kernel took it (milliseconds): double clicks count from it */
} kernel_input_t;

typedef struct
{
    uint32_t type;
    uint32_t pid;
    int32_t code;
    uint32_t reason;  /* PROCESS_END_* (process_api.h) */
    uint32_t vector;  /* CPU exception */
    uint32_t address; /* faulting address or instruction */
} kernel_process_t;

typedef struct
{
    uint32_t type;
    uint32_t pty;
} kernel_pty_t;

/* The line stays masked until the driver calls irq_enable. */
typedef struct
{
    uint32_t type;
    uint32_t irq;
} kernel_irq_t;

/* pty_read state bits */
#define PTY_READING 0x01u /* a program waits for a line */

enum
{
    GUI_OFF,
    GUI_STARTING, /* /GUI/Desktop.bin started the session; the display is not open yet */
    GUI_RUNNING,
    GUI_ENDING
};

typedef struct
{
    uint32_t state;
    uint32_t leader;     /* pid of /GUI/Desktop.bin */
    uint32_t compositor; /* pid of the compositor once it opened the display */
    uint32_t width;      /* display size while it is open: of the first screen (gui_screens_t) */
    uint32_t height;
} gui_info_t;

/* The screens of the desktop (app_api version 20, gui_screens): the first holds the taskbar; a
   second one (an extended desktop on an external display, or BOOT.CFG SCREENSIM=WIDTHxHEIGHT[,LEFT])
   lies to its right or left, top edges level, so the first starts at 0,0 or right of the second.
   Programs place windows as if the first lay at 0,0; the compositor moves them by its start.
   width and height are of the whole desktop, the compositor's image; a part of it outside every
   screen is not shown. */
#define GUI_SCREENS_LIMIT 2

typedef struct
{
    int32_t x, y, width, height;
} gui_screen_t;

typedef struct
{
    uint32_t width, height;
    uint32_t count;
    gui_screen_t screens[GUI_SCREENS_LIMIT];
} gui_screens_t;

typedef struct
{
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} display_rect_t;

#endif
