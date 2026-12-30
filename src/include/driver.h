#ifndef SYTEM_DRIVER_H
#define SYTEM_DRIVER_H
#include "driver_api.h"
#include <stdbool.h>
#include <stdint.h>

struct process;

/* Reads /Drivers/DRIVERS.CFG and starts the drivers it does not mark MANUAL; the shell is
   already PID 1. */
void drivers_boot(void);
/* Scheduler: starts drivers whose restart is due, while no program holds the volume. */
void drivers_poll(void);
/* After S3: restarts the running drivers */
void drivers_resume(void);
/* Scheduler: opens the I/O ports of the driver about to run and closes the others. */
void drivers_switch(const struct process *next);
/* An interrupt of a driver's device came; its line stays masked until irq_enable. */
void drivers_interrupt(unsigned irq);
/* The process of a driver ends; called by process_end. */
void driver_process_exit(struct process *process);
/* True while a driver with this role runs, so the kernel leaves its device alone. */
bool driver_role_running(uint32_t role);
/* The process of the running driver with this role, or 0 */
struct process *driver_role_process(uint32_t role);
/* True for files in /Drivers, which start only as drivers. */
bool driver_file(const char *path);
/* True for /Drivers/NETWORK.CFG, which net may save when typed at the system shell prompt. */
bool driver_network_settings(const char *path);

bool driver_info(uint32_t index, driver_info_t *info);
bool device_info(uint32_t index, device_info_t *info);
int32_t driver_control(const char *name, uint32_t action, const char *args);
int32_t driver_irq_enable(uint32_t irq);
int32_t driver_publish(uint32_t kind, const void *data, uint32_t size);
int32_t driver_device(uint32_t request, uint32_t a, uint32_t b, uint32_t result[4]);

#endif
