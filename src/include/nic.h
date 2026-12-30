#ifndef SYTEM_NIC_H
#define SYTEM_NIC_H
#include "pci.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: network cards whose DMA the kernel keeps for their Ring 3 driver (ROLE=NETWORK).
   The kernel owns the descriptor rings and the buffers the card reads and writes, so the
   driver never gives the card an address; frames are copied between its memory and them. */

bool nic_supported(uint16_t vendor, uint16_t device);
/* Resets the card and sets up its rings before the driver starts; false if it does not answer. */
bool nic_attach(const pci_device_t *device);
/* Stops the card's DMA after the driver ended. */
void nic_detach(void);
/* driver_device requests of the network driver; PROCESS_DENIED for registers the kernel keeps. */
int32_t nic_read(uint32_t reg, uint32_t *value);
int32_t nic_write(uint32_t reg, uint32_t value);
int32_t nic_send(const void *frame, uint32_t length);
int32_t nic_receive(void *buffer, uint32_t capacity, uint32_t result[4]);

#endif
