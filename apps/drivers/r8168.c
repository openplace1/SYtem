#include "runtime.h"
#include "netdrv.h"
#include "rtl8168.h"

/* The driver of Realtek RTL8168 / RTL8111 cards, ROLE=NETWORK with PCI=10EC:8168 in
   DRIVERS.CFG. The kernel resets the card and owns its descriptor rings (nic_rtl8168.c); this
   driver reads the MAC address and the link, sets the interrupt mask, acknowledges interrupts
   and runs the TCP/IP stack (netdrv.c). QEMU has no such card, so this has not run on one. */

#define INTERRUPTS                                                                                 \
    (RTL_INT_RX_OK | RTL_INT_RX_ERROR | RTL_INT_TX_OK | RTL_INT_TX_ERROR | RTL_INT_RX_NO_BUFFER |   \
     RTL_INT_LINK | RTL_INT_RX_OVERFLOW)

static void start(uint8_t mac[6])
{
    for (unsigned i = 0; i < 6; ++i)
        mac[i] = (uint8_t)netdrv_read(RTL_MAC + i);
    /* every multicast group: IPv6 neighbour discovery uses them */
    for (unsigned i = 0; i < 8; ++i)
        netdrv_write(RTL_MULTICAST + i, 0xFFu);
    netdrv_write(RTL_INTERRUPT_STATUS, 0xFFFFu);
    netdrv_write(RTL_INTERRUPT_MASK, INTERRUPTS);
}

static bool link_up(void)
{
    return (netdrv_read(RTL_PHY_STATUS) & RTL_PHY_LINK) != 0;
}

static bool interrupt(void)
{
    uint32_t causes = netdrv_read(RTL_INTERRUPT_STATUS);
    netdrv_write(RTL_INTERRUPT_STATUS, causes);
    return (causes & RTL_INT_LINK) != 0;
}

/* Ring addresses, the reset, the configuration lock and C+ mode */
static bool selftest(void)
{
    return netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_RX_RING, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_TX_RING, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_READ, RTL_RX_RING, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_COMMAND, RTL_COMMAND_RESET) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_LOCK, 0xC0u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_CPLUS_COMMAND, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, RTL_RX_CONFIG, 0xFFFFFFFFu);
}

static const netdrv_card_t card = {
    "NET: no Realtek RTL8168 card; give the driver PCI=10EC:8168 and ROLE=NETWORK in DRIVERS.CFG.\n",
    start, link_up, interrupt, selftest, 0};

int main(int argc, char **argv)
{
    return netdrv_main(&card, argc, argv);
}
