#ifndef SYTEM_AC97_H
#define SYTEM_AC97_H
#include <stdbool.h>
#include <stdint.h>

/* Intel AC'97 audio controllers (ICH and its relatives; QEMU -device AC97 is 8086:2415),
   shared by the kernel, which keeps their DMA safe, and /Drivers/AC97.DRV, which reaches
   their registers through driver_device. The controller has two port windows: the codec's
   mixer (NAM, BAR 0) and the bus master (NABM, BAR 1). The kernel owns the buffer descriptor
   list of the PCM output and its PCM buffers; the recording channels, which would write into
   memory, stay off. */

#define AC97_VENDOR 0x8086u
#define AC97_MIXER_SIZE 0x80u
#define AC97_BUS_SIZE 0x40u

/* Mixer registers of the codec, 16 bits each */
#define AC97_RESET 0x00u
#define AC97_MASTER 0x02u   /* attenuation in 1.5 dB steps, bit 15 mutes */
#define AC97_HEADPHONE 0x04u
#define AC97_PCM_OUT 0x18u  /* gain: 8 is 0 dB */
#define AC97_EXTENDED_ID 0x28u
#define AC97_EXTENDED_STATUS 0x2Au
#define AC97_FRONT_RATE 0x2Cu
#define AC97_VENDOR_ID1 0x7Cu
#define AC97_VENDOR_ID2 0x7Eu
#define AC97_MUTE 0x8000u

/* Bus master: three boxes of the same layout, PCM in, PCM out and the microphone */
#define AC97_PCM_IN 0x00u
#define AC97_PO 0x10u
#define AC97_MIC_IN 0x20u
#define AC97_BOX_BDBAR 0x00u /* 32 bits: the descriptor list; the kernel's */
#define AC97_BOX_CIV 0x04u   /* 8 bits: the descriptor being played */
#define AC97_BOX_LVI 0x05u   /* 8 bits: the last valid descriptor */
#define AC97_BOX_SR 0x06u    /* 16 bits: status; bits 2 to 4 are cleared by writing 1 */
#define AC97_BOX_PICB 0x08u  /* 16 bits: samples left in the current buffer */
#define AC97_BOX_PIV 0x0Au   /* 8 bits: the next descriptor */
#define AC97_BOX_CR 0x0Bu    /* 8 bits: control */
#define AC97_GLOB_CNT 0x2Cu  /* 32 bits */
#define AC97_GLOB_STA 0x30u  /* 32 bits */
#define AC97_CAS 0x34u       /* 8 bits: codec access semaphore */

#define AC97_SR_DCH 0x01u   /* halted */
#define AC97_SR_CELV 0x02u  /* the current descriptor is the last valid one */
#define AC97_SR_LVBCI 0x04u /* the last valid buffer was played */
#define AC97_SR_BCIS 0x08u  /* a buffer with IOC was played */
#define AC97_SR_FIFOE 0x10u
#define AC97_SR_CLEAR (AC97_SR_LVBCI | AC97_SR_BCIS | AC97_SR_FIFOE)

#define AC97_CR_RPBM 0x01u  /* run */
#define AC97_CR_RR 0x02u    /* resets the box, the descriptor list address too: the kernel's */
#define AC97_CR_LVBIE 0x04u
#define AC97_CR_FEIE 0x08u
#define AC97_CR_IOCE 0x10u

#define AC97_GLOB_CNT_GIE 0x01u
#define AC97_GLOB_CNT_COLD 0x02u /* 0 holds the codec in reset */
#define AC97_GLOB_CNT_WARM 0x04u
#define AC97_GLOB_STA_READY 0x100u /* the primary codec is ready */

/* Descriptors: the kernel gives each the same PCM buffer size, one period of 20 ms of 48 kHz
   stereo, and asks for an interrupt after each. */
#define AC97_DESCRIPTORS 32u
#define AC97_PERIOD_FRAMES 960u
#define AC97_PERIOD_BYTES (AC97_PERIOD_FRAMES * 4u)
#define AC97_IOC 0x8000u
#define AC97_BUP 0x4000u /* past the last valid buffer the card plays silence */

static inline bool ac97_supported(uint16_t vendor, uint16_t device)
{
    /* 82801AA (QEMU), AB, BA, CA, DB, EB, FB, GB and 440MX */
    static const uint16_t devices[] = {0x2415u, 0x2425u, 0x2445u, 0x2485u, 0x24C5u,
                                       0x24D5u, 0x266Eu, 0x27DEu, 0x7195u};
    for (unsigned i = 0; vendor == AC97_VENDOR && i < sizeof(devices) / sizeof(devices[0]); ++i)
        if (devices[i] == device)
            return true;
    return false;
}

#endif
