#ifndef SYTEM_XHCI_H
#define SYTEM_XHCI_H
#include "driver_api.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: xHCI (USB 3) controllers for the Ring 3 USB driver, behind the same requests as UHCI
   (buses XHCI_BUS_FIRST to EHCI_BUS_FIRST - 1). The kernel owns the controller and all it reaches by
   DMA: the device contexts, the command, event and transfer rings and the buffers, and it
   gives devices their addresses (Address Device). The driver still does the rest of USB:
   descriptors, configurations, hubs and the classes. Polled, like UHCI. */

#define XHCI_CONTROLLER_LIMIT 4u
#define XHCI_BUS_FIRST 4u
#define XHCI_PIPE_FIRST 0x10000u /* pipe numbers of xHCI controllers start here */

uint32_t xhci_attach(void);
void xhci_detach(void);
uint32_t xhci_ports(void);
bool xhci_controller(const void *pci_device);
/* number: 0 for the first port of the first xHCI controller; result[0] status, [1] bus,
   [2] number on the bus */
int32_t xhci_port(uint32_t number, uint32_t action, uint32_t result[4]);
int32_t xhci_device_attach(const driver_usb_attach_t *request);
int32_t xhci_device_detach(uint32_t bus, uint32_t address);
int32_t xhci_hub(uint32_t bus, uint32_t value);
int32_t xhci_control(const driver_usb_control_t *request, uint8_t *buffer, uint32_t result[4]);
int32_t xhci_bulk(const driver_usb_bulk_t *request, uint8_t *buffer, uint32_t result[4]);
int32_t xhci_pipe_open(const driver_usb_pipe_t *request, uint32_t *pipe);
int32_t xhci_pipe_read(uint32_t pipe, uint8_t *buffer, uint32_t result[4]);
int32_t xhci_pipe_close(uint32_t pipe);

#endif
