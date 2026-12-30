#ifndef SYTEM_RTL8168_H
#define SYTEM_RTL8168_H

/* Realtek RTL8168 / RTL8111 gigabit Ethernet (PCI Express), registers in its memory BAR. Used
   by the kernel (nic_rtl8168.c) and by R8168.DRV through DRIVER_DEVICE_NIC_READ and WRITE.
   QEMU has no model of this card: the driver is written from Realtek's register layout (the
   same one Linux r8169 uses) and has not run on a real card. */

#define RTL_VENDOR 0x10ECu
#define RTL_DEVICE_8168 0x8168u
#define RTL_DEVICE_8161 0x8161u
#define RTL_REGISTERS_SIZE 0x100u

#define RTL_MAC 0x00u         /* IDR0-5 */
#define RTL_MULTICAST 0x08u   /* MAR0-7 */
#define RTL_TX_RING 0x20u     /* TNPDS, 64 bits: kernel only */
#define RTL_TX_HIGH_RING 0x28u /* THPDS, 64 bits: kernel only */
#define RTL_COMMAND 0x37u     /* 8 bits */
#define RTL_TX_POLL 0x38u     /* 8 bits */
#define RTL_INTERRUPT_MASK 0x3Cu   /* 16 bits */
#define RTL_INTERRUPT_STATUS 0x3Eu /* 16 bits; written ones acknowledge */
#define RTL_TX_CONFIG 0x40u
#define RTL_RX_CONFIG 0x44u
#define RTL_LOCK 0x50u        /* 9346CR: 0xC0 unlocks the configuration registers */
#define RTL_PHY_STATUS 0x6Cu  /* 8 bits */
#define RTL_RX_MAX_SIZE 0xDAu /* 16 bits */
#define RTL_CPLUS_COMMAND 0xE0u
#define RTL_RX_RING 0xE4u     /* RDSAR, 64 bits: kernel only */
#define RTL_TX_MAX_SIZE 0xECu /* 8 bits, units of 128 bytes */

#define RTL_COMMAND_RESET 0x10u
#define RTL_COMMAND_RX 0x08u
#define RTL_COMMAND_TX 0x04u
#define RTL_TX_POLL_NORMAL 0x40u
#define RTL_PHY_LINK 0x02u

#define RTL_INT_RX_OK 0x0001u
#define RTL_INT_RX_ERROR 0x0002u
#define RTL_INT_TX_OK 0x0004u
#define RTL_INT_TX_ERROR 0x0008u
#define RTL_INT_RX_NO_BUFFER 0x0010u
#define RTL_INT_LINK 0x0020u
#define RTL_INT_RX_OVERFLOW 0x0040u

/* Receive: own address, multicast, broadcast; no DMA limit, no FIFO threshold */
#define RTL_RX_ACCEPT_OWN 0x02u
#define RTL_RX_ACCEPT_MULTICAST 0x04u
#define RTL_RX_ACCEPT_BROADCAST 0x08u
#define RTL_RX_DEFAULT (RTL_RX_ACCEPT_OWN | RTL_RX_ACCEPT_MULTICAST | RTL_RX_ACCEPT_BROADCAST | 7u << 8 | 7u << 13)
/* Transmit: DMA bursts without limit, the standard gap between frames */
#define RTL_TX_DEFAULT (7u << 8 | 3u << 24)

#endif
