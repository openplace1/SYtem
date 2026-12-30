#ifndef SYTEM_VIRTIO_NET_H
#define SYTEM_VIRTIO_NET_H

/* virtio-net, legacy (virtio 0.9.5) PCI interface: offsets in the I/O ports of BAR 0, used by
   the kernel (nic_virtio.c) and by VIRTIO.DRV through DRIVER_DEVICE_NIC_READ. */

#define VIRTIO_VENDOR 0x1AF4u
#define VIRTIO_NET_LEGACY_DEVICE 0x1000u

#define VIRTIO_DEVICE_FEATURES 0x00u /* 32 bits */
#define VIRTIO_GUEST_FEATURES 0x04u  /* 32 bits */
#define VIRTIO_QUEUE_ADDRESS 0x08u   /* 32 bits: page number of the queue */
#define VIRTIO_QUEUE_SIZE 0x0Cu      /* 16 bits */
#define VIRTIO_QUEUE_SELECT 0x0Eu    /* 16 bits */
#define VIRTIO_QUEUE_NOTIFY 0x10u    /* 16 bits */
#define VIRTIO_STATUS 0x12u          /* 8 bits */
#define VIRTIO_ISR 0x13u             /* 8 bits; reading it acknowledges the interrupt */
#define VIRTIO_CONFIG 0x14u          /* without MSI-X: MAC (6 bytes), then status (16 bits) */
#define VIRTIO_CONFIG_STATUS (VIRTIO_CONFIG + 6u)

#define VIRTIO_STATUS_ACKNOWLEDGE 1u
#define VIRTIO_STATUS_DRIVER 2u
#define VIRTIO_STATUS_DRIVER_OK 4u
#define VIRTIO_STATUS_FAILED 0x80u

#define VIRTIO_ISR_QUEUE 1u
#define VIRTIO_ISR_CONFIG 2u /* the configuration changed: the link went up or down */

#define VIRTIO_NET_F_MAC (1u << 5)
#define VIRTIO_NET_F_STATUS (1u << 16)
#define VIRTIO_NET_S_LINK_UP 1u

#endif
