#ifndef SYTEM_UHCI_H
#define SYTEM_UHCI_H
#include "driver_api.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: UHCI USB controllers for their Ring 3 driver (ROLE=USB). As with the network card,
   the kernel owns everything a controller reads or writes by itself: the frame list, the
   queue heads, the transfer descriptors and the buffers. The driver asks for transfers and
   gets the data copied; it never names an address. The kernel waits for the controllers
   instead of taking their interrupt, which they may share with other cards. */

#define UHCI_CONTROLLER_LIMIT 4u

/* Finds the UHCI controllers on PCI, takes them from the firmware and starts them; returns
   how many there are. */
uint32_t uhci_attach(void);
/* Stops them after the driver ended. */
void uhci_detach(void);
uint32_t uhci_ports(void);
/* True for a controller the kernel drives, so the list of devices names the USB driver. */
bool uhci_controller(const void *pci_device);
/* driver_device requests of the USB driver; buffers are in its memory, already checked. */
int32_t uhci_port(uint32_t port, uint32_t action, uint32_t *status);
int32_t uhci_control(const driver_usb_control_t *request, uint8_t *buffer, uint32_t result[4]);
int32_t uhci_pipe_open(const driver_usb_pipe_t *request, uint32_t *pipe);
int32_t uhci_pipe_read(uint32_t pipe, uint8_t *buffer, uint32_t result[4]);
int32_t uhci_pipe_close(uint32_t pipe);
/* A bulk transfer of a full-speed device, up to DRIVER_USB_BULK_LIMIT bytes, in runs of
   UHCI_BULK_PACKETS packets; the kernel keeps the data toggle of each endpoint and starts it
   over after CLEAR_FEATURE ENDPOINT_HALT, SET_CONFIGURATION, SET_INTERFACE and SET_ADDRESS.
   result[0]: bytes moved, result[1]: 0 or DRIVER_USB_ERROR_*. It sleeps while it waits, so
   one transfer at a time on each controller. */
#define UHCI_BULK_PACKETS 256u
int32_t uhci_bulk(const driver_usb_bulk_t *request, uint8_t *buffer, uint32_t result[4]);

#endif
