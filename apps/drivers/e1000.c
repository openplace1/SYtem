#include "runtime.h"
#include "e1000.h"
#include "netdrv.h"

/* The driver of QEMU's Intel 82540EM network card, ROLE=NETWORK with PCI=8086:100E in
   DRIVERS.CFG, and the TCP/IP stack that programs reach through it (net_api.h, netdrv.c). The
   kernel owns the card's descriptor rings and buffers: the driver sets the card up through
   its registers, the kernel copies the frames. With the argument selftest it first checks that
   the kernel refuses what could point the card at memory that is not the driver's. */

#define EEPROM_WAIT 10000u

static uint32_t read_register(uint32_t reg)
{
    return netdrv_read(reg);
}

static void write_register(uint32_t reg, uint32_t value)
{
    netdrv_write(reg, value);
}

static uint16_t eeprom_word(uint32_t address)
{
    write_register(E1000_EERD, address << E1000_EERD_ADDRESS_SHIFT | E1000_EERD_START);
    for (unsigned i = 0; i < EEPROM_WAIT; ++i)
    {
        uint32_t value = read_register(E1000_EERD);
        if (value & E1000_EERD_DONE)
            return (uint16_t)(value >> E1000_EERD_DATA_SHIFT);
    }
    return 0;
}

/* The card loads its address from the EEPROM into the first receive address after a reset. */
static void read_mac(uint8_t mac[6])
{
    uint32_t low = read_register(E1000_RAL);
    uint32_t high = read_register(E1000_RAH);
    if (!(high & E1000_RAH_VALID) || !(low | (high & 0xFFFFu)))
    {
        for (uint32_t word = 0; word < 3; ++word)
        {
            uint16_t value = eeprom_word(word);
            mac[word * 2] = (uint8_t)value;
            mac[word * 2 + 1] = (uint8_t)(value >> 8);
        }
        return;
    }
    for (unsigned i = 0; i < 4; ++i)
        mac[i] = (uint8_t)(low >> (8 * i));
    mac[4] = (uint8_t)high;
    mac[5] = (uint8_t)(high >> 8);
}

static void start_card(uint8_t mac[6])
{
    read_mac(mac);
    uint32_t control = read_register(E1000_CTRL);
    control &= ~(E1000_CTRL_LRST | E1000_CTRL_PHY_RST | E1000_CTRL_ILOS | E1000_CTRL_VME);
    write_register(E1000_CTRL, control | E1000_CTRL_SLU | E1000_CTRL_ASDE);
    for (uint32_t i = 0; i < 128; ++i)
        write_register(E1000_MTA + i * 4, 0);
    write_register(E1000_RAL, (uint32_t)mac[0] | (uint32_t)mac[1] << 8 | (uint32_t)mac[2] << 16 | (uint32_t)mac[3] << 24);
    write_register(E1000_RAH, (uint32_t)mac[4] | (uint32_t)mac[5] << 8 | E1000_RAH_VALID);
    write_register(E1000_RDTR, 0);
    /* every multicast frame: IPv6 needs all-nodes and the solicited-node groups, and the
       stack drops the groups it has not joined */
    write_register(E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_MPE | E1000_RCTL_SECRC);
    write_register(E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP | 15u << E1000_TCTL_CT_SHIFT | 64u << E1000_TCTL_COLD_SHIFT);
    write_register(E1000_TIPG, 10u | 8u << 10 | 6u << 20);
    write_register(E1000_IMS, E1000_INT_RXT0 | E1000_INT_RXO | E1000_INT_RXDMT0 | E1000_INT_LSC);
    (void)read_register(E1000_ICR);
}

static bool link_up(void)
{
    return (read_register(E1000_STATUS) & E1000_STATUS_LU) != 0;
}

/* The ring registers and the reset, which clears them; buffer sizes the kernel did not give;
   EEPROM writes. */
static bool selftest(void)
{
    static const uint32_t rings[] = {E1000_RDBAL, E1000_RDBAH, E1000_RDLEN, E1000_RDH, E1000_RDT,
                                     E1000_TDBAL, E1000_TDBAH, E1000_TDLEN, E1000_TDH, E1000_TDT};
    bool passed = true;
    for (unsigned i = 0; i < sizeof(rings) / sizeof(rings[0]); ++i)
        passed = netdrv_refused(DRIVER_DEVICE_NIC_WRITE, rings[i], 0x1000u) && passed;
    return netdrv_refused(DRIVER_DEVICE_NIC_READ, E1000_RDBAL, 0) && netdrv_refused(DRIVER_DEVICE_NIC_READ, E1000_TDBAL, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, E1000_CTRL, E1000_CTRL_RST) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, E1000_RCTL, E1000_RCTL_EN | 1u << 25 | 3u << 16) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, E1000_EECD, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_WRITE, E1000_REGISTERS_SIZE, 0) &&
           netdrv_refused(DRIVER_DEVICE_NIC_READ, E1000_STATUS + 2, 0) && passed;
}

static bool interrupt(void)
{
    return (read_register(E1000_ICR) & E1000_INT_LSC) != 0;
}

static const netdrv_card_t card = {
    "NET: no network card; give the driver PCI=8086:100E and ROLE=NETWORK in DRIVERS.CFG.\n",
    start_card, link_up, interrupt, selftest, 0};

int main(int argc, char **argv)
{
    return netdrv_main(&card, argc, argv);
}
