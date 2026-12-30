#ifndef SYTEM_POWER_H
#define SYTEM_POWER_H
#include "power_api.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel side of power_api.h (src/drivers/power.c): ACPI batteries, the AC adapter, the power
   button and S3 sleep (src/drivers/sleep.c). */

/* What the power button does: POWERBUTTON= in BOOT.CFG */
enum
{
    POWER_BUTTON_OFF,     /* shut down (the default) */
    POWER_BUTTON_SUSPEND, /* sleep, when S3=1; else shut down */
    POWER_BUTTON_IGNORE
};

/* After the PCI scan: loads the AML (aml false: AML=0), watches the button. */
void power_init(bool aml, uint8_t button, bool s3);
void power_status(power_status_t *status);
/* Every timer tick of the first processor: looks at the power button every 100 ms. */
void power_tick(void);
/* From a system call or a waiting system shell: a press without a desktop shuts down here. */
void power_deferred(void);
/* _PTS(5) before power off */
void power_before_off(void);
bool power_suspend_allowed(void);
/* S3 and back: 0, or -1 when the computer did not sleep */
int32_t power_suspend(void);
/* sleep.c: saves the processor, enters S3 with the \_S3_ values, restores it after the wake-up.
   False when the computer did not go to sleep. */
bool power_sleep_s3(uint8_t a, uint8_t b);
/* The 16 KiB of conventional memory the start code of smp.c uses; the wake-up code goes there */
void power_sleep_low(uint32_t low);

#endif
