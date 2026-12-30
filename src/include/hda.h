#ifndef SYTEM_HDA_H
#define SYTEM_HDA_H
#include <stdbool.h>
#include <stdint.h>

/* Intel High Definition Audio controllers (the Toshiba L655's 5 Series chipset, 8086:3B56;
   QEMU's intel-hda 8086:2668 and ich9-intel-hda 8086:293E). The kernel resets the controller,
   keeps the command rings (CORB/RIRB), the buffer descriptor list and the PCM buffers of one
   output stream, and HDA.DRV (Ring 3) sends codec verbs and runs the stream through the
   virtual registers below (the kernel's side is in sound.h). The PCM side matches AC'97 (ac97.h): 32 periods of 960 frames of
   48 kHz 16-bit stereo, filled with DRIVER_DEVICE_SOUND_FILL. */

#define HDA_REGISTERS_SIZE 0x4000u

/* DRIVER_DEVICE_SOUND_READ / WRITE registers of HDA.DRV (not the controller's offsets) */
#define HDA_STREAM_CONTROL 0x1000u /* the output stream's SDnCTL: RUN, IOCE, FEIE, DEIE */
#define HDA_STREAM_STATUS 0x1001u  /* SDnSTS: BCIS, FIFOE, DESE (write 1 to clear) */
#define HDA_STREAM_POSITION 0x1002u /* SDnLPIB: bytes of the ring played */
#define HDA_CODECS 0x1003u          /* STATESTS: a bit for each codec found at the reset */
#define HDA_INTERRUPTS 0x1004u      /* INTCTL: GIE, CIE and the stream's bit; read: INTSTS */

#define HDA_RUN 0x02u
#define HDA_IOCE 0x04u
#define HDA_FEIE 0x08u
#define HDA_DEIE 0x10u
#define HDA_BCIS 0x04u
#define HDA_FIFOE 0x08u
#define HDA_DESE 0x10u
#define HDA_GIE 0x80000000u
#define HDA_CIE 0x40000000u
#define HDA_STREAM_INTERRUPT 0x00000001u /* in HDA_INTERRUPTS: the output stream's bit */

/* A codec verb for DRIVER_DEVICE_SOUND_MIXER_READ: codec address << 28 | node << 20 | verb
   and payload; result[0] is the codec's response. */
#define HDA_VERB(codec, node, verb, payload)                                                       \
    ((uint32_t)(codec) << 28 | (uint32_t)(node) << 20 | (uint32_t)(verb) << 8 | (uint32_t)(payload))
#define HDA_VERB16(codec, node, verb4, payload16)                                                  \
    ((uint32_t)(codec) << 28 | (uint32_t)(node) << 20 | (uint32_t)(verb4) << 16 | (uint32_t)(payload16))

#endif
