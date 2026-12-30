#ifndef SYTEM_E1000_H
#define SYTEM_E1000_H
#include <stdbool.h>
#include <stdint.h>

/* The Intel 82540EM network card (e1000) that QEMU emulates, shared by the kernel, which
   keeps its DMA safe, and the driver /Drivers/E1000.DRV, which reaches its registers through
   driver_device. The descriptor rings and buffers are the kernel's: their registers and the
   reset, which clears them, are refused to the driver, and so are EEPROM writes. */

#define E1000_VENDOR 0x8086u
#define E1000_DEVICE 0x100Eu
#define E1000_REGISTERS_SIZE 0x20000u

/* Registers */
#define E1000_CTRL 0x0000u
#define E1000_STATUS 0x0008u
#define E1000_EECD 0x0010u
#define E1000_EERD 0x0014u
#define E1000_CTRL_EXT 0x0018u
#define E1000_FCAL 0x0028u
#define E1000_FCAH 0x002Cu
#define E1000_FCT 0x0030u
#define E1000_ICR 0x00C0u /* cleared when read */
#define E1000_ITR 0x00C4u
#define E1000_ICS 0x00C8u
#define E1000_IMS 0x00D0u
#define E1000_IMC 0x00D8u
#define E1000_RCTL 0x0100u
#define E1000_FCTTV 0x0170u
#define E1000_TCTL 0x0400u
#define E1000_TIPG 0x0410u
#define E1000_RDBAL 0x2800u
#define E1000_RDBAH 0x2804u
#define E1000_RDLEN 0x2808u
#define E1000_RDH 0x2810u
#define E1000_RDT 0x2818u
#define E1000_RDTR 0x2820u
#define E1000_RADV 0x282Cu
#define E1000_TDBAL 0x3800u
#define E1000_TDBAH 0x3804u
#define E1000_TDLEN 0x3808u
#define E1000_TDH 0x3810u
#define E1000_TDT 0x3818u
#define E1000_TIDV 0x3820u
#define E1000_TADV 0x382Cu
#define E1000_STATISTICS 0x4000u /* to 0x40FC, cleared when read */
#define E1000_RXCSUM 0x5000u
#define E1000_MTA 0x5200u /* 128 words of the multicast table */
#define E1000_RAL 0x5400u /* receive address: the low 4 bytes of the MAC */
#define E1000_RAH 0x5404u /* the high 2 bytes and E1000_RAH_VALID */
#define E1000_VFTA 0x5600u

#define E1000_CTRL_LRST (1u << 3)
#define E1000_CTRL_ASDE (1u << 5)
#define E1000_CTRL_SLU (1u << 6)
#define E1000_CTRL_ILOS (1u << 7)
#define E1000_CTRL_RST (1u << 26)
#define E1000_CTRL_VME (1u << 30)
#define E1000_CTRL_PHY_RST (1u << 31)

#define E1000_STATUS_LU (1u << 1)
#define E1000_STATUS_SPEED_SHIFT 6

#define E1000_EERD_START 1u
#define E1000_EERD_DONE (1u << 4)
#define E1000_EERD_ADDRESS_SHIFT 8
#define E1000_EERD_DATA_SHIFT 16

/* Interrupt causes in ICR, IMS and IMC */
#define E1000_INT_TXDW (1u << 0)
#define E1000_INT_LSC (1u << 2)
#define E1000_INT_RXDMT0 (1u << 4)
#define E1000_INT_RXO (1u << 6)
#define E1000_INT_RXT0 (1u << 7)

#define E1000_RCTL_EN (1u << 1)
#define E1000_RCTL_UPE (1u << 3)
#define E1000_RCTL_MPE (1u << 4)
#define E1000_RCTL_BAM (1u << 15)
#define E1000_RCTL_SECRC (1u << 26)
/* Descriptor type, buffer size and its extension, flexible buffers: they set how much the card
   writes into each buffer, so the kernel keeps them 0 (2048 bytes, the size it gives). */
#define E1000_RCTL_LAYOUT (3u << 10 | 3u << 16 | 1u << 25 | 0xFu << 27)

#define E1000_TCTL_EN (1u << 1)
#define E1000_TCTL_PSP (1u << 3)
#define E1000_TCTL_CT_SHIFT 4
#define E1000_TCTL_COLD_SHIFT 12

#define E1000_RAH_VALID (1u << 31)

#endif
