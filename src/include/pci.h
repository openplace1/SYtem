#ifndef SYTEM_PCI_H
#define SYTEM_PCI_H
#include <stdbool.h>
#include <stdint.h>

/* PCI devices the kernel finds at boot. Only the kernel touches their configuration; a driver
   gets a device through DRIVERS.CFG (PCI=VVVV:DDDD), and only when the kernel can keep the
   device's DMA away from memory that is not the driver's. */

#define PCI_DEVICE_LIMIT 128u /* laptops have 40 functions and more */
#define PCI_BARS 6u
#define PCI_NO_IRQ 0xFFu

#define PCI_COMMAND 0x04u
#define PCI_COMMAND_IO 0x1u
#define PCI_COMMAND_MEMORY 0x2u
#define PCI_COMMAND_MASTER 0x4u

typedef struct
{
    uint8_t bus;
    uint8_t slot;
    uint8_t function;
    uint8_t irq; /* interrupt line set by the firmware, or PCI_NO_IRQ */
    uint16_t vendor;
    uint16_t device;
    uint32_t class_code;      /* class, subclass and interface; 0x020000 is an Ethernet card */
    uint32_t bars[PCI_BARS];  /* base addresses; bit 0 is set for I/O ports */
    uint32_t sizes[PCI_BARS]; /* bytes each one decodes, 0 when unused */
} pci_device_t;

void pci_scan(void);
const pci_device_t *pci_find(uint16_t vendor, uint16_t device);
/* The devices in the order the scan found them; 0 past the last. */
const pci_device_t *pci_get(unsigned index);
/* The device whose I/O ports overlap first..last, or 0. */
const pci_device_t *pci_port_owner(uint32_t first, uint32_t last);
uint32_t pci_read(const pci_device_t *device, uint32_t offset);
void pci_write(const pci_device_t *device, uint32_t offset, uint32_t value);

#endif
