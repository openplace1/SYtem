#ifndef SYTEM_ALC_H
#define SYTEM_ALC_H
#include <stdbool.h>
#include <stdint.h>

/* Qualcomm Atheros AR8152 Fast Ethernet (the "813x" family of Linux atl1c and FreeBSD alc),
   the wired card of the Toshiba Satellite L655. Registers in the 256 KiB memory BAR 0. The
   offsets and the start sequence follow the DOS packet driver AR8152-DOS (MIT licence; tested
   on an L655), which took them from FreeBSD sys/dev/alc (BSD licence) and the PHY defaults from
   Linux atl1c. alc_hw.c is the chip logic: the kernel (nic_alc.c) runs it with the card's
   registers and kernel memory, tools/tests/test_alc.c with a model of the chip. ALC.DRV (Ring 3)
   reaches only the registers alc_read_allowed / alc_write_allowed let through. */

#define ALC_VENDOR 0x1969u
#define ALC_DEVICE_AR8152_B 0x2060u  /* L2C_B v1.1, the L655's */
#define ALC_DEVICE_AR8152_B2 0x2062u /* L2C_B2 v2.0 */
#define ALC_REGISTERS_SIZE 0x2000u

#define ALC_TWSI_DEBUG 0x1108u
#define ALC_PM_CFG 0x12F8u
#define ALC_MASTER_CFG 0x1400u
#define ALC_MASTER_RESET 0x00000001u
#define ALC_MASTER_OOB_DIS_OFF 0x00000040u
#define ALC_MASTER_SA_TIMER 0x00000080u
#define ALC_MASTER_IM_TX_TIMER 0x00000400u
#define ALC_MASTER_IM_RX_TIMER 0x00000800u
#define ALC_IM_TIMER 0x1408u
#define ALC_GPHY_CFG 0x140Cu
#define ALC_IDLE_STATUS 0x1410u
#define ALC_IDLE_RXMAC 0x01u
#define ALC_IDLE_TXMAC 0x02u
#define ALC_IDLE_RXQ 0x04u
#define ALC_IDLE_TXQ 0x08u
#define ALC_MDIO 0x1414u
#define ALC_MAC_CFG 0x1480u
#define ALC_IPG_IFG_CFG 0x1484u
#define ALC_PAR0 0x1488u /* station address bytes 2..5 */
#define ALC_PAR1 0x148Cu /* bytes 0..1 */
#define ALC_MAR0 0x1490u /* multicast hash */
#define ALC_MAR1 0x1494u
#define ALC_HDPX_CFG 0x1498u
#define ALC_FRAME_SIZE 0x149Cu
#define ALC_WOL_CFG 0x14A0u
#define ALC_RSS_IDT_TABLE0 0x14E0u
#define ALC_SRAM_RD0_ADDR 0x1500u
#define ALC_SRAM_TD_ADDR 0x1518u
#define ALC_SRAM_RX_FIFO_ADDR 0x1520u
#define ALC_SRAM_RX_FIFO_LEN 0x1524u
#define ALC_SRAM_TX_FIFO_ADDR 0x1528u
#define ALC_SRAM_TX_FIFO_LEN 0x152Cu
#define ALC_DMA_BLOCK 0x1534u
#define ALC_RX_BASE_ADDR_HI 0x1540u
#define ALC_TX_BASE_ADDR_HI 0x1544u
#define ALC_SMB_BASE_ADDR_HI 0x1548u
#define ALC_SMB_BASE_ADDR_LO 0x154Cu
#define ALC_RD0_HEAD_ADDR_LO 0x1550u /* RD1..RD3 follow, 4 bytes apart */
#define ALC_RD_RING_CNT 0x1560u
#define ALC_RX_BUF_SIZE 0x1564u
#define ALC_RRD0_HEAD_ADDR_LO 0x1568u /* RRD1..RRD3 follow */
#define ALC_RRD_RING_CNT 0x1578u
#define ALC_TDH_HEAD_ADDR_LO 0x157Cu
#define ALC_TDL_HEAD_ADDR_LO 0x1580u
#define ALC_TD_RING_CNT 0x1584u
#define ALC_CMB_BASE_ADDR_LO 0x1588u
#define ALC_TXQ_CFG 0x1590u
#define ALC_TSO_OFFLOAD_THRESH 0x1594u
#define ALC_TXF_WATER_MARK 0x1598u
#define ALC_RXQ_CFG 0x15A0u
#define ALC_RX_RD_FREE_THRESH 0x15A4u
#define ALC_RD_DMA_CFG 0x15ACu
#define ALC_RSS_CPU 0x15B8u
#define ALC_DMA_CFG 0x15C0u
#define ALC_SMB_STAT_TIMER 0x15C4u
#define ALC_CMB_TX_TIMER 0x15CCu
#define ALC_MBOX_RD0_PROD_IDX 0x15E0u
#define ALC_MBOX_TD_PROD_IDX 0x15F0u /* the normal queue in bits 16..31 */
#define ALC_MBOX_TD_CONS_IDX 0x15F4u /* the same */
#define ALC_INTR_STATUS 0x1600u
#define ALC_INTR_MASK 0x1604u
#define ALC_INTR_RETRIG_TIMER 0x1608u
#define ALC_HDS_CFG 0x160Cu
#define ALC_CLK_GATING_CFG 0x1814u

/* MAC_CFG */
#define ALC_MAC_TX 0x00000001u
#define ALC_MAC_RX 0x00000002u
#define ALC_MAC_TX_FC 0x00000004u
#define ALC_MAC_RX_FC 0x00000008u
#define ALC_MAC_FULL_DUPLEX 0x00000020u
#define ALC_MAC_TX_CRC 0x00000040u
#define ALC_MAC_TX_AUTO_PAD 0x00000080u
#define ALC_MAC_PREAMBLE_7 (7u << 10)
#define ALC_MAC_PROMISC 0x00008000u
#define ALC_MAC_SPEED_10_100 0x00100000u
#define ALC_MAC_ALLMULTI 0x02000000u
#define ALC_MAC_BROADCAST 0x04000000u
/* What ALC.DRV may set in MAC_CFG: none of it points the card at memory */
#define ALC_MAC_DRIVER_BITS                                                                        \
    (ALC_MAC_TX | ALC_MAC_RX | ALC_MAC_TX_FC | ALC_MAC_RX_FC | ALC_MAC_FULL_DUPLEX | ALC_MAC_TX_CRC | \
     ALC_MAC_TX_AUTO_PAD | ALC_MAC_PREAMBLE_7 | ALC_MAC_PROMISC | ALC_MAC_SPEED_10_100 |              \
     ALC_MAC_ALLMULTI | ALC_MAC_BROADCAST)
#define ALC_MAC_DEFAULT (ALC_MAC_TX_CRC | ALC_MAC_TX_AUTO_PAD | ALC_MAC_PREAMBLE_7 | ALC_MAC_SPEED_10_100 | \
                         ALC_MAC_BROADCAST | ALC_MAC_ALLMULTI)

/* INTR_STATUS / INTR_MASK */
#define ALC_INTR_RX_FIFO_OFLOW 0x00000008u
#define ALC_INTR_DMA_RD_TO_RST 0x00000200u
#define ALC_INTR_DMA_WR_TO_RST 0x00000400u
#define ALC_INTR_TXQ_TO_RST 0x00004000u
#define ALC_INTR_TX_PKT 0x00008000u
#define ALC_INTR_RX_PKT 0x00010000u
#define ALC_INTR_DISABLE 0x80000000u /* written with the status: the line goes quiet until 0 is written */
#define ALC_INTERRUPTS                                                                             \
    (ALC_INTR_RX_PKT | ALC_INTR_TX_PKT | ALC_INTR_RX_FIFO_OFLOW | ALC_INTR_DMA_RD_TO_RST |           \
     ALC_INTR_DMA_WR_TO_RST | ALC_INTR_TXQ_TO_RST)

/* The PHY: ALC.DRV reads its registers (0..31) at ALC_PHY_WINDOW + number; the kernel does the
   MDIO transfer. */
#define ALC_PHY_WINDOW 0x10000u
#define ALC_MII_BMCR 0x00u
#define ALC_MII_BMSR 0x01u
#define ALC_MII_ANAR 0x04u
#define ALC_MII_ANLPAR 0x05u
#define ALC_BMSR_LINK 0x0004u
#define ALC_BMSR_ANEG_DONE 0x0020u
#define ALC_ANAR_10_HALF 0x0020u
#define ALC_ANAR_10_FULL 0x0040u
#define ALC_ANAR_100_HALF 0x0080u
#define ALC_ANAR_100_FULL 0x0100u

/* Rings: 32 transmit, 32 receive descriptors, a 2 KiB buffer each */
#define ALC_TX_COUNT 32u
#define ALC_RX_COUNT 32u
#define ALC_BUFFER_SIZE 2048u
#define ALC_RX_BUFFER 1536u /* what the chip is told; frames up to 1518 bytes */
#define ALC_FCS 4u

typedef struct
{
    /* the card */
    uint32_t (*read)(uint32_t reg);
    void (*write)(uint32_t reg, uint32_t value);
    void (*delay_us)(uint32_t us);
    uint16_t device;
    uint8_t read_burst, write_burst; /* PCI Express max read request / payload codes (0 = 128) */
    bool rcb_128;                    /* Read Completion Boundary of 128 bytes */
    uint8_t mac[6];
    /* kernel memory: what the CPU writes (virtual) and what the card reads (physical) */
    volatile uint32_t *tpd, *rfd, *rrd;
    uint32_t tpd_phys, rfd_phys, rrd_phys, cmb_phys, smb_phys;
    uint8_t *rx_buffer[ALC_RX_COUNT], *tx_buffer[ALC_TX_COUNT];
    uint32_t rx_phys[ALC_RX_COUNT], tx_phys[ALC_TX_COUNT];
    /* where the rings are */
    unsigned rr_next; /* the next return descriptor to look at */
    unsigned rx_prod; /* the last receive buffer the card may fill */
    unsigned tx_next; /* the next transmit descriptor */
} alc_chip_t;

/* The MAC address the firmware left in PAR0/PAR1 (read before the reset: it may not survive) */
void alc_read_mac(alc_chip_t *chip);
bool alc_mac_valid(const uint8_t mac[6]);
/* Stops the queues and the MAC, then resets the chip; false when a block does not go idle */
bool alc_stop(alc_chip_t *chip);
bool alc_reset(alc_chip_t *chip);
/* MDIO; false on a timeout */
bool alc_phy_read(alc_chip_t *chip, unsigned reg, uint16_t *value);
bool alc_phy_write(alc_chip_t *chip, unsigned reg, uint16_t value);
/* The PHY reset with the AR8152 fixups of atl1c, then autonegotiation of 10/100 */
bool alc_phy_start(alc_chip_t *chip);
/* Rings, the station address, DMA and queue settings, the AR8152_B SRAM layout */
void alc_setup(alc_chip_t *chip);
/* Queues, then the MAC (ALC_MAC_DEFAULT, full duplex until the driver learns the link) */
void alc_start(alc_chip_t *chip);
/* A frame without its checksum: 0, or -1 when the ring is full */
int alc_send(alc_chip_t *chip, const uint8_t *frame, uint32_t length);
/* One frame into target: its length (0 when none waits); *dropped counts frames skipped */
uint32_t alc_receive(alc_chip_t *chip, uint8_t *target, uint32_t capacity, uint32_t *dropped);

/* What ALC.DRV may reach */
bool alc_read_allowed(uint32_t reg);
bool alc_write_allowed(uint32_t reg, uint32_t value);

#endif
