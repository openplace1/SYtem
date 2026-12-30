#ifndef SYTEM_SOUND_H
#define SYTEM_SOUND_H
#include "pci.h"
#include <stdbool.h>
#include <stdint.h>

/* Kernel: AC'97 sound cards whose DMA the kernel keeps for their Ring 3 driver (ROLE=SOUND).
   The kernel owns the buffer descriptor list and the PCM buffers the card reads, so the driver
   never gives the card an address; it fills the buffers through sound_fill and runs the
   output with the registers sound_write allows. */

/* Resets the card's DMA and sets up its descriptors before the driver starts. */
bool sound_attach(const pci_device_t *device);
/* Stops the card's DMA after the driver ended. */
void sound_detach(void);
/* driver_device requests of the sound driver; PROCESS_DENIED for what the kernel keeps. */
int32_t sound_mixer_read(uint32_t reg, uint32_t *value);
int32_t sound_mixer_write(uint32_t reg, uint32_t value);
int32_t sound_read(uint32_t reg, uint32_t *value);
int32_t sound_write(uint32_t reg, uint32_t value);
int32_t sound_reset(void);
int32_t sound_fill(uint32_t period, const void *samples);

/* The same for Intel HD Audio (hda.h, hda.c): the mixer requests carry codec verbs */
bool hda_supported(uint16_t vendor, uint16_t device);
bool hda_attach(const pci_device_t *device);
void hda_detach(void);
int32_t hda_verb(uint32_t verb, uint32_t *response);
int32_t hda_read(uint32_t reg, uint32_t *value);
int32_t hda_write(uint32_t reg, uint32_t value);
int32_t hda_reset(void);
int32_t hda_fill(uint32_t period, const void *samples);

#endif
