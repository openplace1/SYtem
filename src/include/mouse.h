#ifndef SYTEM_MOUSE_H
#define SYTEM_MOUSE_H
#include "driver_api.h"
#include "input.h"
#include <stdbool.h>
#include <stdint.h>

/* A graphics mode starts and ends: the pointer lives in width x height pixels. */
void mouse_enable(uint32_t width, uint32_t height);
void mouse_disable(void);
void mouse_feed(uint8_t byte);
bool mouse_poll(input_event_t *event);
/* The input driver starts (true) or stops (false); while it runs, the kernel leaves the
   mouse hardware alone and places the pointer it reports. */
void mouse_handover(bool to_driver);
void mouse_driver_report(const driver_mouse_t *mouse);
/* One request to the VMware port: command, argument, then EAX to EDX in result. */
void mouse_vmware_call(uint32_t command, uint32_t argument, uint32_t result[4]);
#endif
