#ifndef SYTEM_NIC_MODEL_H
#define SYTEM_NIC_MODEL_H
#include "pci.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: one kind of network card behind nic.c. Each model owns its descriptor rings and
   buffers (kernel memory the card reaches by DMA), copies frames between them and the driver,
   and lets the driver reach only the registers that cannot point the card at memory. One card
   is attached at a time. */

typedef struct
{
    const char *name;
    bool (*supported)(uint16_t vendor, uint16_t device);
    /* Resets the card and sets up its rings; false when it does not answer */
    bool (*attach)(const pci_device_t *device);
    /* Stops the card's DMA */
    void (*detach)(void);
    /* PROCESS_DENIED for a register the kernel keeps */
    int32_t (*read)(uint32_t reg, uint32_t *value);
    int32_t (*write)(uint32_t reg, uint32_t value);
    /* A whole Ethernet frame without its checksum; PROCESS_BUSY when the ring is full */
    int32_t (*send)(const void *frame, uint32_t length);
    /* result[0]: length copied (0: none waits); result[1]: frames dropped on the way */
    int32_t (*receive)(void *buffer, uint32_t capacity, uint32_t result[4]);
} nic_model_t;

extern const nic_model_t nic_e1000;
extern const nic_model_t nic_virtio;
extern const nic_model_t nic_rtl8168;
extern const nic_model_t nic_alc;

/* Pages for rings and buffers stay with the kernel once taken: a card may still be finishing a
   transfer when its driver ends, so they never go back to programs. */
uint32_t nic_keep_pages(unsigned count);

#endif
