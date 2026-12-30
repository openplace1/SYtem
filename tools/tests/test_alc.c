/* Host test of the AR8152 chip logic (src/drivers/alc_hw.c) against a model of the chip: its
   registers, the reset bit, MDIO with the PHY and its debug registers, the transmit mailbox
   that takes descriptors and the receive side that writes a frame and a return descriptor the
   way the card does. Also the registers ALC.DRV may reach. QEMU has no AR8152. */
#include "alc.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;

static void check(int condition, const char *what)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* The chip */
static uint32_t regs[ALC_REGISTERS_SIZE / 4];
static uint16_t phy_regs[32], phy_debug[64];
static int reset_reads;          /* the reset bit stays set for this many reads */
static unsigned mdio_reads, delays;
static unsigned tx_cons;         /* descriptors the card has sent */
static uint8_t sent[ALC_TX_COUNT][ALC_BUFFER_SIZE];
static uint32_t sent_length[ALC_TX_COUNT];
static unsigned sent_count;
static unsigned rx_fill, rr_fill; /* the next buffer / return descriptor the card writes */
static int mdio_stuck;

/* Memory: physical addresses are offsets into one array */
static uint8_t memory[160 * 1024] __attribute__((aligned(16)));
#define PHYS(p) ((uint32_t)((uint8_t *)(p) - memory) + 0x100000u)
static uint8_t *virt(uint32_t phys)
{
    return memory + (phys - 0x100000u);
}

static alc_chip_t chip;

static uint32_t chip_read(uint32_t reg)
{
    if (reg == ALC_MASTER_CFG && reset_reads > 0 && --reset_reads == 0)
        regs[reg / 4] &= ~ALC_MASTER_RESET;
    if (reg == ALC_MDIO)
        ++mdio_reads;
    if (reg == ALC_MBOX_TD_CONS_IDX)
        return tx_cons << 16;
    return regs[reg / 4];
}

static void chip_write(uint32_t reg, uint32_t value)
{
    if (reg == ALC_MASTER_CFG && (value & ALC_MASTER_RESET))
    {
        reset_reads = 3;
        /* the reset loses the address (as on some cards) and stops everything */
        regs[ALC_PAR0 / 4] = regs[ALC_PAR1 / 4] = 0;
        regs[ALC_MAC_CFG / 4] = regs[ALC_TXQ_CFG / 4] = regs[ALC_RXQ_CFG / 4] = 0;
    }
    if (reg == ALC_MDIO && (value & 0x00800000u))
    {
        unsigned r = value >> 16 & 31u;
        uint32_t result = value & ~0x00800000u;
        if (mdio_stuck)
            result |= 0x08000000u;
        else if (value & 0x00200000u)
            result = (result & ~0xFFFFu) | (r == 0x1Eu ? phy_debug[phy_regs[0x1D] & 63u] : phy_regs[r]);
        else if (r == 0x1Eu)
            phy_debug[phy_regs[0x1D] & 63u] = (uint16_t)value;
        else
            phy_regs[r] = (uint16_t)value;
        regs[reg / 4] = result;
        return;
    }
    if (reg == ALC_MBOX_TD_PROD_IDX)
    {
        /* the card sends everything up to the producer */
        unsigned prod = value >> 16;
        while (tx_cons != prod)
        {
            const uint32_t *d = (const uint32_t *)(void *)(chip.tpd + tx_cons * 4u);
            if (d[1] & 0x80000000u)
            {
                sent_length[sent_count % ALC_TX_COUNT] = d[0] & 0x3FFFu;
                memcpy(sent[sent_count % ALC_TX_COUNT], virt(d[2]), d[0] & 0x3FFFu);
                ++sent_count;
            }
            tx_cons = (tx_cons + 1u) % ALC_TX_COUNT;
        }
    }
    regs[reg / 4] = value;
}

static void chip_delay(uint32_t us)
{
    delays += us;
}

/* The card receives a frame: into the next buffer, with a return descriptor */
static void arrive(const uint8_t *frame, uint32_t length, uint32_t errors, unsigned count)
{
    const uint32_t *rfd = (const uint32_t *)(void *)chip.rfd;
    uint8_t *buffer = virt(rfd[rx_fill * 2u]);
    memcpy(buffer, frame, length);
    memset(buffer + length, 0xEE, 4); /* the checksum */
    uint32_t *rrd = (uint32_t *)(void *)(chip.rrd + rr_fill * 4u);
    rrd[0] = (uint32_t)rx_fill << 20 | (uint32_t)count << 16;
    rrd[3] = 0x80000000u | errors | (length + 4u);
    rx_fill = (rx_fill + count) % ALC_RX_COUNT;
    rr_fill = (rr_fill + 1u) % ALC_RX_COUNT;
}

static void setup_memory(void)
{
    uint8_t *at = memory;
    chip.tpd = (volatile uint32_t *)(void *)at, chip.tpd_phys = PHYS(at), at += 0x200;
    chip.rfd = (volatile uint32_t *)(void *)at, chip.rfd_phys = PHYS(at), at += 0x200;
    chip.rrd = (volatile uint32_t *)(void *)at, chip.rrd_phys = PHYS(at), at += 0x200;
    chip.cmb_phys = PHYS(at), at += 0x100;
    chip.smb_phys = PHYS(at), at += 0x100;
    for (unsigned i = 0; i < ALC_RX_COUNT; ++i, at += ALC_BUFFER_SIZE)
        chip.rx_buffer[i] = at, chip.rx_phys[i] = PHYS(at);
    for (unsigned i = 0; i < ALC_TX_COUNT; ++i, at += ALC_BUFFER_SIZE)
        chip.tx_buffer[i] = at, chip.tx_phys[i] = PHYS(at);
}

static void test_start(void)
{
    chip.read = chip_read, chip.write = chip_write, chip.delay_us = chip_delay;
    chip.device = ALC_DEVICE_AR8152_B;
    chip.read_burst = 5, chip.write_burst = 2; /* 4096 and 512 bytes */
    setup_memory();
    regs[ALC_PAR0 / 4] = 0x33445566u;
    regs[ALC_PAR1 / 4] = 0x00000A22u;
    regs[ALC_MASTER_CFG / 4] = 0x01C10000u;
    regs[ALC_MAC_CFG / 4] = ALC_MAC_TX | ALC_MAC_RX;
    regs[ALC_TXQ_CFG / 4] = 0x20u;
    phy_debug[0x0A] = 0x2000u | 0x0001u;
    phy_debug[0x3B] = 0x0008u | 0x0100u;
    phy_debug[0x29] = 0x8000u | (0x36DDu & 0x7FFFu);
    phy_debug[0x0B] = 0x8000u;

    alc_read_mac(&chip);
    uint8_t before[6];
    memcpy(before, chip.mac, 6);
    check(memcmp(chip.mac, "\x0A\x22\x33\x44\x55\x66", 6) == 0, "MAC from PAR1 (bytes 0-1) and PAR0 (2-5)");
    check(alc_mac_valid(chip.mac), "the address is valid");
    check(!alc_mac_valid((const uint8_t *)"\0\0\0\0\0\0") && !alc_mac_valid((const uint8_t *)"\xFF\xFF\xFF\xFF\xFF\xFF") &&
              !alc_mac_valid((const uint8_t *)"\x01\x02\x03\x04\x05\x06"),
          "zeros, ones and a group address are not valid");
    check(alc_stop(&chip), "the chip stops");
    check(!(regs[ALC_MAC_CFG / 4] & (ALC_MAC_TX | ALC_MAC_RX)) && !(regs[ALC_TXQ_CFG / 4] & 0x20u),
          "stopping turns the MAC and the transmit queue off");
    check(alc_reset(&chip), "the reset finishes");
    alc_read_mac(&chip);
    check(!alc_mac_valid(chip.mac), "the model loses the address in the reset");
    memcpy(chip.mac, before, 6);

    unsigned reads = mdio_reads;
    check(alc_phy_start(&chip), "the PHY starts");
    check(mdio_reads > reads, "MDIO is waited for");
    check(!(phy_debug[0x0A] & 0x2000u) && (phy_debug[0x0A] & 1u), "CFGLPSPD: the 125 MHz switch is cleared, the rest kept");
    check(phy_debug[0x3E] & 0x8000u, "CABLE1TH_DET is set");
    check(phy_debug[0x3B] == 0x0100u, "VOLT_CTRL: SWLOWEST cleared");
    check(!(phy_debug[0x29] & 0x8000u) && !(phy_debug[0x0B] & 0x8000u), "no PHY power saving or hibernation");
    check(phy_debug[0x00] == 0x02EFu && phy_debug[0x05] == 0x2C46u && phy_debug[0x12] == 0x4C04u &&
              phy_debug[0x36] == (0xE12Cu | 0x80u),
          "the DSP defaults of atl1c");
    check(phy_regs[ALC_MII_ANAR] == 0x05E1u, "10/100 with both duplexes and pause are advertised");
    check(phy_regs[ALC_MII_BMCR] == 0x1200u, "autonegotiation restarts");
    check(regs[ALC_GPHY_CFG / 4] & 1u, "the PHY is out of its reset");

    alc_setup(&chip);
    check(regs[ALC_TDL_HEAD_ADDR_LO / 4] == chip.tpd_phys && regs[ALC_RD0_HEAD_ADDR_LO / 4] == chip.rfd_phys &&
              regs[ALC_RRD0_HEAD_ADDR_LO / 4] == chip.rrd_phys,
          "the rings are where the kernel put them");
    check(regs[ALC_TD_RING_CNT / 4] == ALC_TX_COUNT && regs[ALC_RD_RING_CNT / 4] == ALC_RX_COUNT &&
              regs[ALC_RRD_RING_CNT / 4] == ALC_RX_COUNT,
          "ring sizes");
    check(regs[ALC_PAR0 / 4] == 0x33445566u && regs[ALC_PAR1 / 4] == 0x0A22u, "the address is written back");
    check(regs[ALC_SRAM_RX_FIFO_LEN / 4] == 0x2A0u && regs[ALC_SRAM_TD_ADDR / 4] == 0x03DF03C0u,
          "the AR8152 v1.1 SRAM layout");
    const uint32_t *rfd = (const uint32_t *)(void *)chip.rfd;
    check(rfd[0] == chip.rx_phys[0] && rfd[2 * (ALC_RX_COUNT - 1)] == chip.rx_phys[ALC_RX_COUNT - 1] && rfd[1] == 0,
          "every receive descriptor holds its buffer");
    check(regs[ALC_MBOX_RD0_PROD_IDX / 4] == ALC_RX_COUNT - 1u, "all buffers are the card's");
    check((regs[ALC_DMA_CFG / 4] >> 4 & 7u) == 3u && (regs[ALC_DMA_CFG / 4] >> 7 & 7u) == 2u,
          "DMA bursts at most 1 KiB");
    check(regs[ALC_DMA_CFG / 4] & 0x01000000u, "the status block (SMB) is off");
    check((regs[ALC_TXQ_CFG / 4] >> 16) == 1u, "the AR8152 takes half the FIFO burst");
    check(regs[ALC_INTR_MASK / 4] == 0, "no interrupts until the driver asks");

    alc_start(&chip);
    check((regs[ALC_TXQ_CFG / 4] & 0x20u) && (regs[ALC_RXQ_CFG / 4] & 0x80000000u), "the queues run");
    check((regs[ALC_MAC_CFG / 4] & (ALC_MAC_TX | ALC_MAC_RX | ALC_MAC_BROADCAST)) ==
              (ALC_MAC_TX | ALC_MAC_RX | ALC_MAC_BROADCAST),
          "the MAC sends and receives broadcasts");

    mdio_stuck = 1;
    uint16_t value;
    check(!alc_phy_read(&chip, 1, &value), "a PHY that never answers times out");
    mdio_stuck = 0;
    check(!alc_phy_read(&chip, 32, &value), "no PHY register 32");
}

static void test_frames(void)
{
    uint8_t frame[1600];
    for (unsigned i = 0; i < sizeof(frame); ++i)
        frame[i] = (uint8_t)(i * 7u);
    check(alc_send(&chip, frame, 42) == 0, "a short frame is sent");
    check(sent_count == 1 && sent_length[0] == 60 && memcmp(sent[0], frame, 42) == 0 && sent[0][59] == 0,
          "it is padded to 60 bytes with zeros");
    check(alc_send(&chip, frame, 1514) == 0 && sent_length[1] == 1514 && memcmp(sent[1], frame, 1514) == 0,
          "a full frame is sent whole");
    check(alc_send(&chip, frame, 1533) == -1, "a frame too long for a buffer is refused");
    /* the card stops sending: the ring fills */
    unsigned stopped = tx_cons;
    int busy = 0;
    for (unsigned i = 0; i < ALC_TX_COUNT + 2u && !busy; ++i)
    {
        /* hold the card: the model sends on the mailbox write, so freeze its consumer */
        unsigned keep = tx_cons;
        busy = alc_send(&chip, frame, 100) != 0;
        tx_cons = keep;
        (void)stopped;
    }
    check(busy, "a full transmit ring says busy");
    tx_cons = chip.tx_next;

    uint8_t got[2048];
    uint32_t dropped = 0;
    check(alc_receive(&chip, got, sizeof(got), &dropped) == 0, "nothing waits at first");
    arrive(frame, 100, 0, 1);
    uint32_t length = alc_receive(&chip, got, sizeof(got), &dropped);
    check(length == 100 && memcmp(got, frame, 100) == 0 && dropped == 0, "a frame arrives without its checksum");
    check(((const uint32_t *)(void *)chip.rrd)[3] == 0, "its return descriptor goes back to the card");
    check(regs[ALC_MBOX_RD0_PROD_IDX / 4] == 0, "and its buffer (the producer moves on)");
    arrive(frame, 200, 0x00200000u, 1); /* CRC error */
    arrive(frame + 1, 300, 0, 1);
    length = alc_receive(&chip, got, sizeof(got), &dropped);
    check(dropped == 1 && length == 300 && memcmp(got, frame + 1, 300) == 0, "a bad frame is skipped, the next one taken");
    arrive(frame, 1514, 0, 2); /* split over two buffers: not supported, dropped */
    length = alc_receive(&chip, got, sizeof(got), &dropped);
    check(length == 0 && dropped == 2 && regs[ALC_MBOX_RD0_PROD_IDX / 4] == 4u, "a frame over two buffers is dropped, both freed");
    arrive(frame, 50, 0, 1); /* runt */
    length = alc_receive(&chip, got, sizeof(got), &dropped);
    check(length == 0 && dropped == 3, "a runt is dropped");
    arrive(frame, 1514, 0, 1);
    length = alc_receive(&chip, got, 1000, &dropped);
    check(length == 0 && dropped == 4, "a frame larger than the program's buffer is dropped");
    uint32_t *rrd = (uint32_t *)(void *)(chip.rrd + rr_fill * 4u);
    rrd[0] = 40u << 20 | 1u << 16; /* a buffer index the ring does not have */
    rrd[3] = 0x80000000u | 104u;
    rr_fill = (rr_fill + 1u) % ALC_RX_COUNT;
    rx_fill = (rx_fill + 1u) % ALC_RX_COUNT;
    length = alc_receive(&chip, got, sizeof(got), &dropped);
    check(length == 0 && dropped == 5, "a return descriptor naming no buffer is dropped");
    /* many frames: the rings wrap */
    unsigned fine = 0;
    for (unsigned i = 0; i < 3u * ALC_RX_COUNT; ++i)
    {
        arrive(frame + i, 64 + i, 0, 1);
        fine += alc_receive(&chip, got, sizeof(got), &dropped) == 64 + i && memcmp(got, frame + i, 64 + i) == 0;
    }
    check(fine == 3u * ALC_RX_COUNT, "the rings wrap around");
}

static void test_rules(void)
{
    check(alc_read_allowed(ALC_PAR0) && alc_read_allowed(ALC_INTR_STATUS) && alc_read_allowed(ALC_PHY_WINDOW + 1u),
          "the driver reads the address, interrupts and the PHY");
    check(!alc_read_allowed(ALC_TDL_HEAD_ADDR_LO) && !alc_read_allowed(ALC_PHY_WINDOW + 32u) && !alc_read_allowed(ALC_MDIO),
          "not the rings, MDIO itself or past the PHY's registers");
    check(alc_write_allowed(ALC_MAC_CFG, ALC_MAC_DEFAULT | ALC_MAC_TX | ALC_MAC_RX | ALC_MAC_FULL_DUPLEX),
          "the MAC's duplex");
    check(!alc_write_allowed(ALC_MAC_CFG, 0x00000010u) && !alc_write_allowed(ALC_MAC_CFG, 0xFFFFFFFFu),
          "no loopback or unknown MAC bits");
    check(alc_write_allowed(ALC_INTR_MASK, ALC_INTERRUPTS) && !alc_write_allowed(ALC_INTR_MASK, 0x80000000u),
          "the interrupt mask within the known causes");
    check(alc_write_allowed(ALC_INTR_STATUS, 0xFFFFFFFFu) && alc_write_allowed(ALC_MAR1, 1u), "acknowledging and multicast");
    static const uint32_t kernel_only[] = {ALC_TDL_HEAD_ADDR_LO, ALC_RD0_HEAD_ADDR_LO, ALC_RRD0_HEAD_ADDR_LO,
                                           ALC_CMB_BASE_ADDR_LO, ALC_SMB_BASE_ADDR_LO, ALC_TX_BASE_ADDR_HI,
                                           ALC_RX_BASE_ADDR_HI, ALC_MASTER_CFG, ALC_DMA_CFG, ALC_DMA_BLOCK,
                                           ALC_PAR0, ALC_PAR1, ALC_MDIO, ALC_GPHY_CFG, ALC_TXQ_CFG, ALC_RXQ_CFG,
                                           ALC_MBOX_RD0_PROD_IDX, ALC_MBOX_TD_PROD_IDX, ALC_PHY_WINDOW};
    unsigned refused = 0;
    for (unsigned i = 0; i < sizeof(kernel_only) / sizeof(kernel_only[0]); ++i)
        refused += !alc_write_allowed(kernel_only[i], 0) && !alc_write_allowed(kernel_only[i], 0x1000u);
    check(refused == sizeof(kernel_only) / sizeof(kernel_only[0]), "rings, DMA, reset, address and PHY stay the kernel's");
}

int main(void)
{
    test_start();
    test_frames();
    test_rules();
    printf("test_alc: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
