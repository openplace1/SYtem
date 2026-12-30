#include "runtime.h"
#include "netdrv.h"
#include "virtio_net.h"

/* The driver of virtio-net cards (QEMU -nic user,model=virtio-net-pci), ROLE=NETWORK with
   PCI=1AF4:1000 in DRIVERS.CFG. The kernel sets the card up and owns both virtqueues
   (nic_virtio.c); this driver reads the MAC address, the link state and the interrupt status,
   and runs the TCP/IP stack (netdrv.c). */

static bool has_status;

static void start(uint8_t mac[6])
{
    for (unsigned i = 0; i < 6; ++i)
        mac[i] = (uint8_t)netdrv_read(VIRTIO_CONFIG + i);
    has_status = (netdrv_read(VIRTIO_GUEST_FEATURES) & VIRTIO_NET_F_STATUS) != 0;
}

static bool link_up(void)
{
    return !has_status || (netdrv_read(VIRTIO_CONFIG_STATUS) & VIRTIO_NET_S_LINK_UP);
}

/* Reading the status acknowledges the interrupt. */
static bool interrupt(void)
{
    return (netdrv_read(VIRTIO_ISR) & VIRTIO_ISR_CONFIG) != 0;
}

/* The queue registers, the status (a reset) and every write */
static bool selftest(void)
{
    return netdrv_refused(DRIVER_DEVICE_NIC_READ, VIRTIO_QUEUE_ADDRESS, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, VIRTIO_QUEUE_ADDRESS, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, VIRTIO_QUEUE_SELECT, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, VIRTIO_QUEUE_NOTIFY, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, VIRTIO_STATUS, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, VIRTIO_GUEST_FEATURES, 0xFFFFFFFFu) &&
           netdrv_refused(DRIVER_DEVICE_NIC_READ, VIRTIO_STATUS, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_READ, 0x40u, 0);
}

static const netdrv_card_t card = {
    "NET: no virtio network card; give the driver PCI=1AF4:1000 and ROLE=NETWORK in DRIVERS.CFG.\n",
    start, link_up, interrupt, selftest, 0};

int main(int argc, char **argv)
{
    return netdrv_main(&card, argc, argv);
}
