#ifndef SYTEM_EHCI_H
#define SYTEM_EHCI_H
#include "driver_api.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: EHCI (USB 2.0) controllers for the Ring 3 USB driver, behind the same requests as
   UHCI and xHCI (buses EHCI_BUS_FIRST and on). As with them, the kernel owns all a controller
   reaches by DMA: the frame list, the queue heads, the transfer descriptors and the buffers.
   High-speed devices work on the root ports; a full- or low-speed device there goes to the
   companion UHCI controller (port owner), and behind a USB 2.0 hub (such as the hub built
   into newer Intel chipsets) it is reached through the hub's Transaction Translator with split
   transactions. Polled, like the others. */

#define EHCI_CONTROLLER_LIMIT 4u
#define EHCI_BUS_FIRST 8u
#define EHCI_PIPE_FIRST 0x20000u /* pipe numbers of EHCI controllers start here */

uint32_t ehci_attach(void);
void ehci_detach(void);
uint32_t ehci_ports(void);
bool ehci_controller(const void *pci_device);
/* number: 0 for the first port of the first EHCI controller; result[0] status, [1] bus,
   [2] number on the bus */
int32_t ehci_port(uint32_t number, uint32_t action, uint32_t result[4]);
/* The kernel keeps each device's speed and the Transaction Translator that reaches it */
int32_t ehci_device_attach(const driver_usb_attach_t *request);
int32_t ehci_device_detach(uint32_t bus, uint32_t address);
int32_t ehci_control(const driver_usb_control_t *request, uint8_t *buffer, uint32_t result[4]);
/* Up to DRIVER_USB_BULK_LIMIT bytes; it sleeps while it waits, one transfer at a time on each
   controller. The kernel keeps the data toggles, as on UHCI. */
int32_t ehci_bulk(const driver_usb_bulk_t *request, uint8_t *buffer, uint32_t result[4]);
int32_t ehci_pipe_open(const driver_usb_pipe_t *request, uint32_t *pipe);
int32_t ehci_pipe_read(uint32_t pipe, uint8_t *buffer, uint32_t result[4]);
int32_t ehci_pipe_close(uint32_t pipe);

#endif
