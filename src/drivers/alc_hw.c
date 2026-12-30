#include "alc.h"

/* The AR8152 itself (alc.h): reset, PHY, rings, frames. No kernel calls: the card's registers,
   delays and memory come in alc_chip_t, so tools/tests/test_alc.c runs the same code against a model. */

#define RESET_TRIES 100u  /* 10 us apart: 1 ms */
#define IDLE_TRIES 1000u  /* 10 us apart: 10 ms */
#define MDIO_TRIES 10000u /* 5 us apart: 50 ms */

/* GPHY_CFG */
#define GPHY_EXT_RESET 0x00000001u
#define GPHY_LED_MODE 0x00000004u
#define GPHY_GATE_25M 0x00000020u
#define GPHY_IDDQ 0x00000080u
#define GPHY_HIB_EN 0x00000400u
#define GPHY_HIB_PULSE 0x00000800u
#define GPHY_SEL_ANA_RST 0x00001000u
#define GPHY_PLL_ON 0x00002000u
#define GPHY_PWDOWN_HW 0x00004000u
#define GPHY_100AB_EN 0x00020000u
#define GPHY_CLS (GPHY_LED_MODE | GPHY_100AB_EN | GPHY_PLL_ON)
#define GPHY_RESET_US 800u

/* MDIO */
#define MDIO_DATA 0x0000FFFFu
#define MDIO_REG_SHIFT 16
#define MDIO_READ 0x00200000u
#define MDIO_SUP_PREAMBLE 0x00400000u
#define MDIO_EXECUTE 0x00800000u
#define MDIO_BUSY 0x08000000u

/* PHY registers and the debug ones behind an address/data pair (values of Linux atl1c) */
#define MII_DBG_ADDR 0x1Du
#define MII_DBG_DATA 0x1Eu
#define DBG_ANACTRL 0x00u
#define DBG_ANACTRL_DEF 0x02EFu
#define DBG_SRDSYSMOD 0x05u
#define DBG_SRDSYSMOD_DEF 0x2C46u
#define DBG_CFGLPSPD 0x0Au
#define DBG_CFGLPSPD_RSTCNT_CLK125SW 0x2000u
#define DBG_HIBNEG 0x0Bu
#define DBG_HIBNEG_PSHIB_EN 0x8000u
#define DBG_TST10BTCFG 0x12u
#define DBG_TST10BTCFG_DEF 0x4C04u
#define DBG_LEGCYPS 0x29u
#define DBG_LEGCYPS_EN 0x8000u
#define DBG_TST100BTCFG 0x36u
#define DBG_TST100BTCFG_DEF 0xE12Cu
#define DBG_TST100BTCFG_LITCH_EN 0x0080u
#define DBG_VOLT_CTRL 0x3Bu
#define DBG_VOLT_CTRL_SWLOWEST 0x0008u
#define DBG_CABLE1TH_DET 0x3Eu
#define DBG_CABLE1TH_DET_EN 0x8000u
#define BMCR_AUTONEG 0x1000u
#define BMCR_RESTART 0x0200u
#define ANAR_802_3 0x0001u
#define ANAR_PAUSE 0x0400u

/* Queues and DMA */
#define TXQ_ENABLE 0x00000020u
#define TXQ_IP_OPTION 0x00000010u
#define TXQ_ENHANCED 0x00000040u
#define TXQ_8023 0x00000080u
#define TXQ_TD_BURST 5u
#define TXQ_FIFO_BURST_SHIFT 16
#define RXQ_QUEUE0 0x80000000u
#define RXQ_ALL 0x80000070u
#define RXQ_RD_BURST (8u << 20)
#define DMA_OUT_ORDER 0x00000004u
#define DMA_RCB_128 0x00000008u
#define DMA_RD_REQ_PRI 0x00000400u
#define DMA_SMB_DISABLE 0x01000000u
#define DMA_RD_BURST_SHIFT 4
#define DMA_WR_BURST_SHIFT 7
#define DMA_RD_DELAY (15u << 11)
#define DMA_WR_DELAY (4u << 16)
#define RD_FREE_THRESH ((16u << 0) | (8u << 6))
#define IPG_IFG (0x60u | 0x50u << 8 | 0x40u << 16 | 0x60u << 24)
#define HDPX (0x37u | 0x0Fu << 12 | 0x00010000u | 0x0Au << 20 | 0x07u << 24)
/* Interrupt moderation in units of 2 us: receive 100 us, transmit 1 ms (as FreeBSD) */
#define IM_TIMER ((1000u / 2u) << 16 | (100u / 2u))

/* Descriptors */
#define TPD_LENGTH 0x00003FFFu
#define TPD_EOP 0x80000000u
#define RRD_COUNT_SHIFT 16
#define RRD_COUNT_MASK 0xFu
#define RRD_INDEX_SHIFT 20
#define RRD_LENGTH 0x00003FFFu
#define RRD_ERRORS 0x41F00000u /* checksum summary, CRC, alignment, truncated, runt, length */
#define RRD_VALID 0x80000000u
#define MINIMUM_FRAME 60u

static void fence(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __asm__ volatile("mfence" ::: "memory");
#else
    __sync_synchronize();
#endif
}

void alc_read_mac(alc_chip_t *chip)
{
    uint32_t low = chip->read(ALC_PAR0), high = chip->read(ALC_PAR1);
    chip->mac[0] = (uint8_t)(high >> 8);
    chip->mac[1] = (uint8_t)high;
    chip->mac[2] = (uint8_t)(low >> 24);
    chip->mac[3] = (uint8_t)(low >> 16);
    chip->mac[4] = (uint8_t)(low >> 8);
    chip->mac[5] = (uint8_t)low;
}

bool alc_mac_valid(const uint8_t mac[6])
{
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 6; ++i)
    {
        zeros += mac[i] == 0x00u;
        ones += mac[i] == 0xFFu;
    }
    return zeros < 6 && ones < 6 && !(mac[0] & 1u);
}

static bool wait_idle(alc_chip_t *chip, uint32_t bits, unsigned tries)
{
    for (unsigned i = 0; i < tries; ++i)
    {
        if (!(chip->read(ALC_IDLE_STATUS) & bits))
            return true;
        chip->delay_us(10);
    }
    return false;
}

bool alc_stop(alc_chip_t *chip)
{
    uint32_t rxq = chip->read(ALC_RXQ_CFG), txq = chip->read(ALC_TXQ_CFG);
    if (rxq & RXQ_ALL)
        chip->write(ALC_RXQ_CFG, rxq & ~RXQ_ALL);
    if (txq & TXQ_ENABLE)
        chip->write(ALC_TXQ_CFG, txq & ~TXQ_ENABLE);
    chip->delay_us(40);
    bool queues = wait_idle(chip, ALC_IDLE_RXQ | ALC_IDLE_TXQ, IDLE_TRIES);
    uint32_t mac = chip->read(ALC_MAC_CFG);
    if (mac & (ALC_MAC_TX | ALC_MAC_RX))
        chip->write(ALC_MAC_CFG, mac & ~(ALC_MAC_TX | ALC_MAC_RX));
    return wait_idle(chip, ALC_IDLE_RXMAC | ALC_IDLE_TXMAC, IDLE_TRIES) && queues;
}

bool alc_reset(alc_chip_t *chip)
{
    chip->write(ALC_MASTER_CFG, chip->read(ALC_MASTER_CFG) | ALC_MASTER_OOB_DIS_OFF | ALC_MASTER_RESET);
    unsigned i = 0;
    for (; i < RESET_TRIES; ++i)
    {
        chip->delay_us(10);
        if (!(chip->read(ALC_MASTER_CFG) & ALC_MASTER_RESET))
            break;
    }
    return i < RESET_TRIES &&
           wait_idle(chip, ALC_IDLE_RXMAC | ALC_IDLE_TXMAC | ALC_IDLE_RXQ | ALC_IDLE_TXQ, RESET_TRIES);
}

static bool mdio(alc_chip_t *chip, uint32_t command, uint32_t *value)
{
    chip->write(ALC_MDIO, command | MDIO_EXECUTE | MDIO_SUP_PREAMBLE);
    for (unsigned i = 0; i < MDIO_TRIES; ++i)
    {
        chip->delay_us(5);
        uint32_t now = chip->read(ALC_MDIO);
        if (!(now & (MDIO_EXECUTE | MDIO_BUSY)))
        {
            *value = now & MDIO_DATA;
            return true;
        }
    }
    return false;
}

bool alc_phy_read(alc_chip_t *chip, unsigned reg, uint16_t *value)
{
    uint32_t got = 0;
    if (reg > 31u || !mdio(chip, MDIO_READ | reg << MDIO_REG_SHIFT, &got))
        return false;
    *value = (uint16_t)got;
    return true;
}

bool alc_phy_write(alc_chip_t *chip, unsigned reg, uint16_t value)
{
    uint32_t got = 0;
    return reg <= 31u && mdio(chip, reg << MDIO_REG_SHIFT | value, &got);
}

static bool debug_write(alc_chip_t *chip, unsigned reg, uint16_t value)
{
    return alc_phy_write(chip, MII_DBG_ADDR, (uint16_t)reg) && alc_phy_write(chip, MII_DBG_DATA, value);
}

static bool debug_change(alc_chip_t *chip, unsigned reg, uint16_t clear, uint16_t set)
{
    uint16_t value = 0;
    return alc_phy_write(chip, MII_DBG_ADDR, (uint16_t)reg) && alc_phy_read(chip, MII_DBG_DATA, &value) &&
           alc_phy_write(chip, MII_DBG_DATA, (uint16_t)((value & ~clear) | set));
}

bool alc_phy_start(alc_chip_t *chip)
{
    /* out of power saving, analogue reset selected, no hibernation; then the external reset */
    uint32_t control = chip->read(ALC_GPHY_CFG);
    control &= ~(GPHY_EXT_RESET | GPHY_IDDQ | GPHY_GATE_25M | GPHY_PWDOWN_HW | GPHY_CLS | GPHY_HIB_EN |
                 GPHY_HIB_PULSE);
    control |= GPHY_SEL_ANA_RST;
    chip->write(ALC_GPHY_CFG, control);
    (void)chip->read(ALC_GPHY_CFG);
    chip->delay_us(10);
    chip->write(ALC_GPHY_CFG, control | GPHY_EXT_RESET);
    (void)chip->read(ALC_GPHY_CFG);
    chip->delay_us(GPHY_RESET_US);
    /* the AR8152 v1.1 fixups of atl1c ("vendor magic"), then the DSP defaults */
    return debug_change(chip, DBG_CFGLPSPD, DBG_CFGLPSPD_RSTCNT_CLK125SW, 0) &&
           debug_change(chip, DBG_CABLE1TH_DET, 0, DBG_CABLE1TH_DET_EN) &&
           debug_change(chip, DBG_VOLT_CTRL, DBG_VOLT_CTRL_SWLOWEST, 0) &&
           debug_change(chip, DBG_LEGCYPS, DBG_LEGCYPS_EN, 0) &&
           debug_change(chip, DBG_HIBNEG, DBG_HIBNEG_PSHIB_EN, 0) &&
           debug_write(chip, DBG_ANACTRL, DBG_ANACTRL_DEF) && debug_write(chip, DBG_SRDSYSMOD, DBG_SRDSYSMOD_DEF) &&
           debug_write(chip, DBG_TST10BTCFG, DBG_TST10BTCFG_DEF) &&
           debug_write(chip, DBG_TST100BTCFG, DBG_TST100BTCFG_DEF | DBG_TST100BTCFG_LITCH_EN) &&
           /* 10 and 100 Mbit/s, both duplexes, pause; then negotiate */
           alc_phy_write(chip, ALC_MII_ANAR,
                         ANAR_802_3 | ALC_ANAR_10_HALF | ALC_ANAR_10_FULL | ALC_ANAR_100_HALF |
                             ALC_ANAR_100_FULL | ANAR_PAUSE) &&
           alc_phy_write(chip, ALC_MII_BMCR, BMCR_AUTONEG | BMCR_RESTART);
}

void alc_setup(alc_chip_t *chip)
{
    for (unsigned i = 0; i < ALC_RX_COUNT; ++i)
    {
        chip->rfd[i * 2u] = chip->rx_phys[i];
        chip->rfd[i * 2u + 1u] = 0;
    }
    for (unsigned i = 0; i < ALC_RX_COUNT * 4u; ++i)
        chip->rrd[i] = 0;
    for (unsigned i = 0; i < ALC_TX_COUNT * 4u; ++i)
        chip->tpd[i] = 0;
    fence();
    chip->rr_next = 0;
    chip->rx_prod = ALC_RX_COUNT - 1u; /* every buffer is the card's */
    chip->tx_next = 0;

    chip->write(ALC_CLK_GATING_CFG, 0);
    chip->write(ALC_PAR0, (uint32_t)chip->mac[2] << 24 | (uint32_t)chip->mac[3] << 16 |
                              (uint32_t)chip->mac[4] << 8 | chip->mac[5]);
    chip->write(ALC_PAR1, (uint32_t)chip->mac[0] << 8 | chip->mac[1]);
    chip->write(ALC_WOL_CFG, 0);

    chip->write(ALC_TX_BASE_ADDR_HI, 0);
    chip->write(ALC_TDL_HEAD_ADDR_LO, chip->tpd_phys);
    chip->write(ALC_TDH_HEAD_ADDR_LO, 0);
    chip->write(ALC_TD_RING_CNT, ALC_TX_COUNT);
    chip->write(ALC_RX_BASE_ADDR_HI, 0);
    chip->write(ALC_RD0_HEAD_ADDR_LO, chip->rfd_phys);
    for (unsigned i = 1; i < 4u; ++i)
        chip->write(ALC_RD0_HEAD_ADDR_LO + 4u * i, 0);
    chip->write(ALC_RD_RING_CNT, ALC_RX_COUNT);
    chip->write(ALC_RX_BUF_SIZE, ALC_RX_BUFFER);
    chip->write(ALC_RRD0_HEAD_ADDR_LO, chip->rrd_phys);
    for (unsigned i = 1; i < 4u; ++i)
        chip->write(ALC_RRD0_HEAD_ADDR_LO + 4u * i, 0);
    chip->write(ALC_RRD_RING_CNT, ALC_RX_COUNT);
    chip->write(ALC_CMB_BASE_ADDR_LO, chip->cmb_phys);
    chip->write(ALC_SMB_BASE_ADDR_HI, 0);
    chip->write(ALC_SMB_BASE_ADDR_LO, chip->smb_phys);

    if (chip->device == ALC_DEVICE_AR8152_B)
    {
        /* the SRAM layout the AR8152 v1.1 needs (vendor values of FreeBSD and Linux) */
        chip->write(ALC_SRAM_RX_FIFO_LEN, 0x000002A0u);
        chip->write(ALC_SRAM_TX_FIFO_LEN, 0x00000100u);
        chip->write(ALC_SRAM_RX_FIFO_ADDR, 0x029F0000u);
        chip->write(ALC_SRAM_RD0_ADDR, 0x02BF02A0u);
        chip->write(ALC_SRAM_TX_FIFO_ADDR, 0x03BF02C0u);
        chip->write(ALC_SRAM_TD_ADDR, 0x03DF03C0u);
        chip->write(ALC_TXF_WATER_MARK, 0);
        chip->write(ALC_RD_DMA_CFG, 0);
    }
    chip->write(ALC_DMA_BLOCK, 1u);

    /* interrupts after a short wait (moderation), the timers of the status blocks off */
    chip->write(ALC_IM_TIMER, IM_TIMER);
    chip->write(ALC_MASTER_CFG, (chip->read(ALC_MASTER_CFG) | ALC_MASTER_SA_TIMER | ALC_MASTER_IM_RX_TIMER |
                                 ALC_MASTER_IM_TX_TIMER) &
                                    ~ALC_MASTER_RESET);
    chip->write(ALC_INTR_RETRIG_TIMER, 0);
    chip->write(ALC_CMB_TX_TIMER, 0);
    chip->write(ALC_SMB_STAT_TIMER, 0);
    chip->write(ALC_FRAME_SIZE, ALC_RX_BUFFER);
    chip->write(ALC_HDS_CFG, 0);
    chip->write(ALC_IPG_IFG_CFG, IPG_IFG);
    chip->write(ALC_HDPX_CFG, HDPX);
    chip->write(ALC_TSO_OFFLOAD_THRESH, 0);

    /* no transfer above 1 KiB (code 3); the AR8152 takes half the FIFO burst of the others */
    unsigned read_burst = chip->read_burst > 3u ? 3u : chip->read_burst;
    unsigned write_burst = chip->write_burst > 3u ? 3u : chip->write_burst;
    uint32_t txq = (uint32_t)read_burst << TXQ_FIFO_BURST_SHIFT;
    if (chip->device == ALC_DEVICE_AR8152_B || chip->device == ALC_DEVICE_AR8152_B2)
        txq >>= 1;
    chip->write(ALC_TXQ_CFG, txq | TXQ_TD_BURST | TXQ_IP_OPTION | TXQ_8023 | TXQ_ENHANCED);
    chip->write(ALC_RX_RD_FREE_THRESH, RD_FREE_THRESH);
    chip->write(ALC_RSS_IDT_TABLE0, 0);
    chip->write(ALC_RSS_CPU, 0);
    chip->write(ALC_RXQ_CFG, RXQ_RD_BURST);
    /* CMB and SMB have errata on the whole family: the mailboxes are read instead */
    chip->write(ALC_DMA_CFG, DMA_OUT_ORDER | DMA_RD_REQ_PRI | (chip->rcb_128 ? DMA_RCB_128 : 0u) |
                                 DMA_SMB_DISABLE | read_burst << DMA_RD_BURST_SHIFT |
                                 write_burst << DMA_WR_BURST_SHIFT | DMA_RD_DELAY | DMA_WR_DELAY);
    chip->write(ALC_INTR_MASK, 0);
    chip->write(ALC_INTR_STATUS, 0xFFFFFFFFu);
    chip->write(ALC_INTR_STATUS, 0);
    chip->write(ALC_MBOX_RD0_PROD_IDX, chip->rx_prod);
}

void alc_start(alc_chip_t *chip)
{
    chip->write(ALC_TXQ_CFG, chip->read(ALC_TXQ_CFG) | TXQ_ENABLE);
    chip->write(ALC_RXQ_CFG, chip->read(ALC_RXQ_CFG) | RXQ_QUEUE0);
    chip->write(ALC_MAC_CFG, ALC_MAC_DEFAULT | ALC_MAC_FULL_DUPLEX | ALC_MAC_TX | ALC_MAC_RX);
}

int alc_send(alc_chip_t *chip, const uint8_t *frame, uint32_t length)
{
    if (length > ALC_RX_BUFFER - ALC_FCS)
        return -1;
    unsigned next = (chip->tx_next + 1u) % ALC_TX_COUNT;
    if (next == (chip->read(ALC_MBOX_TD_CONS_IDX) >> 16) % ALC_TX_COUNT)
        return -1;
    uint8_t *buffer = chip->tx_buffer[chip->tx_next];
    for (uint32_t i = 0; i < length; ++i)
        buffer[i] = frame[i];
    /* padded here: the card's own padding would send what was left in the buffer */
    uint32_t padded = length < MINIMUM_FRAME ? MINIMUM_FRAME : length;
    for (uint32_t i = length; i < padded; ++i)
        buffer[i] = 0;
    volatile uint32_t *slot = chip->tpd + chip->tx_next * 4u;
    slot[0] = padded & TPD_LENGTH;
    slot[1] = TPD_EOP;
    slot[2] = chip->tx_phys[chip->tx_next];
    slot[3] = 0;
    fence();
    chip->tx_next = next;
    chip->write(ALC_MBOX_TD_PROD_IDX, (uint32_t)next << 16);
    return 0;
}

uint32_t alc_receive(alc_chip_t *chip, uint8_t *target, uint32_t capacity, uint32_t *dropped)
{
    for (unsigned seen = 0; seen < ALC_RX_COUNT; ++seen)
    {
        volatile uint32_t *slot = chip->rrd + chip->rr_next * 4u;
        uint32_t status = slot[3];
        if (!(status & RRD_VALID))
            return 0;
        fence();
        uint32_t info = slot[0];
        unsigned count = info >> RRD_COUNT_SHIFT & RRD_COUNT_MASK;
        unsigned index = info >> RRD_INDEX_SHIFT;
        uint32_t length = status & RRD_LENGTH;
        bool whole = count == 1u && index < ALC_RX_COUNT && !(status & RRD_ERRORS) &&
                     length >= MINIMUM_FRAME + ALC_FCS && length - ALC_FCS <= capacity &&
                     length <= ALC_RX_BUFFER;
        uint32_t copied = 0;
        if (whole)
        {
            const uint8_t *source = chip->rx_buffer[index];
            copied = length - ALC_FCS;
            for (uint32_t i = 0; i < copied; ++i)
                target[i] = source[i];
        }
        else
            ++*dropped;
        /* the frame is copied: its descriptors and buffers go back to the card */
        slot[3] = 0;
        fence();
        chip->rr_next = (chip->rr_next + 1u) % ALC_RX_COUNT;
        chip->rx_prod = (chip->rx_prod + (count ? count : 1u)) % ALC_RX_COUNT;
        chip->write(ALC_MBOX_RD0_PROD_IDX, chip->rx_prod);
        if (copied)
            return copied;
    }
    return 0;
}

bool alc_read_allowed(uint32_t reg)
{
    if (reg >= ALC_PHY_WINDOW && reg < ALC_PHY_WINDOW + 32u)
        return true;
    switch (reg)
    {
    case ALC_PAR0:
    case ALC_PAR1:
    case ALC_MAR0:
    case ALC_MAR1:
    case ALC_MAC_CFG:
    case ALC_INTR_STATUS:
    case ALC_INTR_MASK:
    case ALC_MASTER_CFG:
    case ALC_IDLE_STATUS:
        return true;
    default:
        return false;
    }
}

/* The multicast filter, the MAC within ALC_MAC_DRIVER_BITS, the interrupt mask within
   ALC_INTERRUPTS and acknowledging interrupts. Rings, DMA, the reset, the station address and
   the PHY are the kernel's. */
bool alc_write_allowed(uint32_t reg, uint32_t value)
{
    switch (reg)
    {
    case ALC_MAR0:
    case ALC_MAR1:
        return true;
    case ALC_MAC_CFG:
        return !(value & ~ALC_MAC_DRIVER_BITS);
    case ALC_INTR_MASK:
        return !(value & ~ALC_INTERRUPTS);
    case ALC_INTR_STATUS:
        return true;
    default:
        return false;
    }
}
