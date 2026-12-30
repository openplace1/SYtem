#include "runtime.h"
#include "netdrv.h"
#include "alc.h"

/* The driver of Qualcomm Atheros AR8152 cards (the wired card of the Toshiba Satellite L655),
   ROLE=NETWORK with PCI=1969:2060 in DRIVERS.CFG. The kernel resets the chip and its PHY and
   owns the rings (nic_alc.c); this driver reads the MAC address, follows the link (speed and
   duplex into MAC_CFG), sets the interrupt mask, acknowledges interrupts and runs the TCP/IP
   stack (netdrv.c). The link is also looked at every second, and frames are collected then too,
   so the card works even when its interrupt does not arrive. */

static uint32_t mac_config;

static void start(uint8_t mac[6])
{
    uint32_t low = netdrv_read(ALC_PAR0), high = netdrv_read(ALC_PAR1);
    mac[0] = (uint8_t)(high >> 8), mac[1] = (uint8_t)high;
    mac[2] = (uint8_t)(low >> 24), mac[3] = (uint8_t)(low >> 16), mac[4] = (uint8_t)(low >> 8), mac[5] = (uint8_t)low;
    /* every multicast group: IPv6 neighbour discovery uses them */
    netdrv_write(ALC_MAR0, 0xFFFFFFFFu);
    netdrv_write(ALC_MAR1, 0xFFFFFFFFu);
    mac_config = netdrv_read(ALC_MAC_CFG) & ALC_MAC_DRIVER_BITS;
    netdrv_write(ALC_INTR_STATUS, 0xFFFFFFFFu);
    netdrv_write(ALC_INTR_STATUS, 0);
    netdrv_write(ALC_INTR_MASK, ALC_INTERRUPTS);
}

static uint16_t phy(unsigned reg)
{
    return (uint16_t)netdrv_read(ALC_PHY_WINDOW + reg);
}

/* The link, and the duplex both sides agreed on into the MAC (as alc_mac_config) */
static bool link_up(void)
{
    (void)phy(ALC_MII_BMSR); /* the link bit latches a loss: the second read is now */
    uint16_t status = phy(ALC_MII_BMSR);
    if (!(status & ALC_BMSR_LINK))
        return false;
    uint16_t common = phy(ALC_MII_ANAR) & phy(ALC_MII_ANLPAR);
    bool full = (common & ALC_ANAR_100_FULL) || (!(common & ALC_ANAR_100_HALF) && (common & ALC_ANAR_10_FULL));
    uint32_t wanted = (ALC_MAC_DEFAULT | ALC_MAC_TX | ALC_MAC_RX) | (full ? ALC_MAC_FULL_DUPLEX : 0u);
    if (wanted != mac_config)
    {
        netdrv_write(ALC_MAC_CFG, wanted);
        mac_config = wanted;
    }
    return true;
}

static bool interrupt(void)
{
    uint32_t causes = netdrv_read(ALC_INTR_STATUS);
    /* acknowledged with the line held quiet, then let go: the frames are collected next */
    netdrv_write(ALC_INTR_STATUS, causes | ALC_INTR_DISABLE);
    netdrv_write(ALC_INTR_STATUS, 0);
    return false;
}

/* Rings, the reset, DMA, the station address, the PHY's own registers */
static bool selftest(void)
{
    return netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_TDL_HEAD_ADDR_LO, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_RD0_HEAD_ADDR_LO, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_RRD0_HEAD_ADDR_LO, 0x1000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_MASTER_CFG, ALC_MASTER_RESET) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_DMA_CFG, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_PAR0, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_MDIO, 0x00800000u) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_MAC_CFG, 0xFFFFFFFFu) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, ALC_PHY_WINDOW, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_READ, ALC_TDL_HEAD_ADDR_LO, 0);
}

static const netdrv_card_t card = {
    "NET: no Atheros AR8152 card; give the driver PCI=1969:2060 and ROLE=NETWORK in DRIVERS.CFG.\n",
    start, link_up, interrupt, selftest, 1000u};

int main(int argc, char **argv)
{
    return netdrv_main(&card, argc, argv);
}
