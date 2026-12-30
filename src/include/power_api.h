#ifndef SYTEM_POWER_API_H
#define SYTEM_POWER_API_H
#include <stdint.h>

/* SYS_POWER (app API version 17): batteries, the AC adapter, the power button and sleep, from
   the ACPI tables through the kernel's AML interpreter (src/drivers/aml.c).

   power(POWER_STATUS, &status) fills a power_status_t; every program may ask. The kernel
   reads the batteries again when a method notified it or 5 s after the last time.
   power(POWER_SUSPEND, 0) puts the computer to sleep (S3) and returns after the wake-up: only
   with S3=1 in BOOT.CFG and, as halt, for the system shell and the desktop's session leader.
   power(POWER_AWAKE, 0) counts as a key or the mouse: a program that shows a video asks it
   now and then while it plays, so the screens do not go dark and no screen saver starts.
   power(POWER_IDLE, 0) gives the milliseconds since the last input or POWER_AWAKE. Every
   program may ask both. Errors are PROCESS_* numbers. */

enum
{
    POWER_STATUS,
    POWER_SUSPEND,
    POWER_AWAKE,
    POWER_IDLE
};

/* flags */
#define POWER_ACPI 0x0001u          /* the AML of the firmware loaded */
#define POWER_BATTERY 0x0002u       /* at least one battery is in */
#define POWER_AC_KNOWN 0x0004u      /* there is an AC adapter device */
#define POWER_AC_ONLINE 0x0008u     /* and it gives power */
#define POWER_CHARGING 0x0010u
#define POWER_DISCHARGING 0x0020u
#define POWER_CRITICAL 0x0040u      /* the firmware says the battery is nearly empty */
#define POWER_MILLIAMPS 0x0080u     /* capacities in mAh and rates in mA, not mWh and mW */
#define POWER_FAILED 0x0100u        /* a battery or adapter method failed: message says why */
#define POWER_BUTTON 0x0200u        /* the power button is watched */
#define POWER_S3 0x0400u            /* the firmware has S3 (_S3_) */
#define POWER_S3_ENABLED 0x0800u    /* and S3=1 in BOOT.CFG lets suspend use it */
#define POWER_BATTERY_DEVICE 0x1000u /* a battery device exists, whether a battery is in or not */
#define POWER_LID 0x2000u            /* a lid device (PNP0C0D) answers _LID */
#define POWER_LID_CLOSED 0x4000u     /* and the lid is closed (read at most every 500 ms) */

#define POWER_UNKNOWN 0xFFFFFFFFu

typedef struct
{
    uint32_t flags;
    uint32_t batteries;  /* battery devices with a battery in */
    uint32_t percent;    /* 0-100 over all batteries, or POWER_UNKNOWN */
    uint32_t minutes;    /* to empty while discharging, to full while charging, or POWER_UNKNOWN */
    uint32_t remaining;  /* mWh (mAh with POWER_MILLIAMPS), summed, or POWER_UNKNOWN */
    uint32_t full;       /* last full charge */
    uint32_t design;     /* design capacity */
    uint32_t rate;       /* mW (mA), or POWER_UNKNOWN */
    uint32_t voltage;    /* mV of the first battery, or POWER_UNKNOWN */
    uint32_t button_presses; /* since the start */
    char model[32];      /* of the first battery */
    char technology[16]; /* "Li-ion" and the like */
    char message[128];   /* why something does not work, empty when it does */
} power_status_t;

#endif
