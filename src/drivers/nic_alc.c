#include "alc.h"
#include "driver_api.h"
#include "klog.h"
#include "nic_model.h"
#include "pmm.h"
#include "process_api.h"
#include "timer.h"
#include "vmm.h"

/* Qualcomm Atheros AR8152 (alc.h, alc_hw.c): the kernel resets the chip and its PHY, keeps the
   rings and buffers and lets ALC.DRV reach the registers alc_write_allowed names. Written for
   the Toshiba Satellite L655 after the DOS packet driver AR8152-DOS that runs on it; QEMU has no
   model of this card (tools/tests/test_alc.c runs alc_hw.c against one). */

#define REGISTERS_OFFSET DEVICE_REGISTERS
#define BUFFERS_PER_PAGE (PAGE_SIZE / ALC_BUFFER_SIZE)
#define PCI_STATUS_CAPABILITIES 0x00100000u
#define PCI_CAP_POWER 0x01u
#define PCI_CAP_EXPRESS 0x10u
#define PCI_COMMAND_INTX_DISABLE 0x400u

static volatile uint8_t *registers;
static const pci_device_t *card;
static uint32_t mapped;
static alc_chip_t chip;
static uint32_t ring_page, rx_pages[ALC_RX_COUNT / BUFFERS_PER_PAGE], tx_pages[ALC_TX_COUNT / BUFFERS_PER_PAGE];

static bool alc_supported(uint16_t vendor, uint16_t device)
{
    return vendor == ALC_VENDOR && (device == ALC_DEVICE_AR8152_B || device == ALC_DEVICE_AR8152_B2);
}

static uint32_t reg_read(uint32_t reg)
{
    return *(volatile uint32_t *)(registers + reg);
}

static void reg_write(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)(registers + reg) = value;
}

static void delay_us(uint32_t us)
{
    uint64_t per_ms = timer_cycles_per_ms();
    if (per_ms && timer_cycles())
    {
        uint64_t end = timer_cycles() + per_ms * us / 1000u + 1u;
        while (timer_cycles() < end)
            __asm__ volatile("pause");
        return;
    }
    /* no time stamp counter: a read of the card takes about a microsecond */
    for (uint32_t i = 0; i < us; ++i)
        (void)reg_read(ALC_IDLE_STATUS);
}

/* A capability of the card's configuration space, 0 when it has none */
static uint32_t capability(uint8_t id)
{
    if (!(pci_read(card, 0x04u) & PCI_STATUS_CAPABILITIES))
        return 0;
    uint32_t at = pci_read(card, 0x34u) & 0xFCu;
    for (unsigned guard = 0; at >= 0x40u && guard < 48u; ++guard)
    {
        uint32_t head = pci_read(card, at);
        if ((head & 0xFFu) == id)
            return at;
        at = head >> 8 & 0xFCu;
    }
    return 0;
}

static bool take_memory(void)
{
    if (!ring_page)
        ring_page = nic_keep_pages(1);
    bool complete = ring_page != 0;
    for (unsigned i = 0; i < ALC_RX_COUNT / BUFFERS_PER_PAGE; ++i)
        complete = complete && (rx_pages[i] || (rx_pages[i] = nic_keep_pages(1)));
    for (unsigned i = 0; i < ALC_TX_COUNT / BUFFERS_PER_PAGE; ++i)
        complete = complete && (tx_pages[i] || (tx_pages[i] = nic_keep_pages(1)));
    if (!complete)
        return false;
    /* one page: 512 bytes of transmit descriptors, 256 of receive, 512 of return ones, the
       status blocks (unused by the chip: SMB off, CMB not enabled) */
    uint8_t *page = phys_to_virt(ring_page);
    chip.tpd = (volatile uint32_t *)page, chip.tpd_phys = ring_page;
    chip.rfd = (volatile uint32_t *)(page + 0x200u), chip.rfd_phys = ring_page + 0x200u;
    chip.rrd = (volatile uint32_t *)(page + 0x400u), chip.rrd_phys = ring_page + 0x400u;
    chip.cmb_phys = ring_page + 0x600u, chip.smb_phys = ring_page + 0x700u;
    for (unsigned i = 0; i < ALC_RX_COUNT; ++i)
    {
        chip.rx_phys[i] = rx_pages[i / BUFFERS_PER_PAGE] + i % BUFFERS_PER_PAGE * ALC_BUFFER_SIZE;
        chip.rx_buffer[i] = phys_to_virt(chip.rx_phys[i]);
    }
    for (unsigned i = 0; i < ALC_TX_COUNT; ++i)
    {
        chip.tx_phys[i] = tx_pages[i / BUFFERS_PER_PAGE] + i % BUFFERS_PER_PAGE * ALC_BUFFER_SIZE;
        chip.tx_buffer[i] = phys_to_virt(chip.tx_phys[i]);
    }
    return true;
}

/* D3hot -> D0: the card needs 10 ms before it answers */
static void power_on(void)
{
    uint32_t power = capability(PCI_CAP_POWER);
    if (!power)
        return;
    uint32_t control = pci_read(card, power + 4u);
    if (control & 3u)
    {
        pci_write(card, power + 4u, control & ~3u);
        delay_us(10000);
    }
}

/* PCI Express: the largest read request and payload, and the read completion boundary */
static void express_settings(void)
{
    uint32_t express = capability(PCI_CAP_EXPRESS);
    chip.read_burst = chip.write_burst = 0;
    chip.rcb_128 = false;
    if (!express)
        return;
    uint32_t device_control = pci_read(card, express + 8u) & 0xFFFFu;
    chip.read_burst = (uint8_t)(device_control >> 12 & 7u);
    chip.write_burst = (uint8_t)(device_control >> 5 & 7u);
    chip.rcb_128 = (pci_read(card, express + 0x10u) & 0x8u) != 0;
}

static bool alc_attach(const pci_device_t *device)
{
    if (registers || !(device->bars[0] & ~0xFu) || (device->bars[0] & 1u) || !take_memory())
        return false;
    /* a 64-bit BAR 0 must lie below 4 GiB */
    if ((device->bars[0] & 6u) == 4u && device->bars[1])
        return false;
    uint32_t size = device->sizes[0] < PAGE_SIZE ? PAGE_SIZE : device->sizes[0];
    mapped = size > 0x10000u ? 0x10000u : size;
    if (mapped < ALC_REGISTERS_SIZE || !vmm_map_device(REGISTERS_OFFSET, device->bars[0] & 0xFFFFFFF0u, mapped))
        return false;
    registers = (volatile uint8_t *)(DEVICE_BASE + REGISTERS_OFFSET);
    card = device;
    power_on();
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND,
              (command & ~(PCI_COMMAND_IO | PCI_COMMAND_INTX_DISABLE)) | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    chip.read = reg_read, chip.write = reg_write, chip.delay_us = delay_us;
    chip.device = device->device;
    if (reg_read(ALC_MASTER_CFG) == 0xFFFFFFFFu)
    {
        klog_add("Network", "AR8152: the registers do not answer");
        registers = 0;
        vmm_unmap_device(REGISTERS_OFFSET, mapped);
        return false;
    }
    /* the address the firmware loaded: it may not survive the reset */
    alc_read_mac(&chip);
    uint8_t mac[6];
    for (unsigned i = 0; i < 6; ++i)
        mac[i] = chip.mac[i];
    bool stopped = alc_stop(&chip), reset = alc_reset(&chip);
    alc_read_mac(&chip);
    if (!alc_mac_valid(chip.mac) && alc_mac_valid(mac))
        for (unsigned i = 0; i < 6; ++i)
            chip.mac[i] = mac[i];
    bool phy = alc_phy_start(&chip);
    express_settings();
    alc_setup(&chip);
    alc_start(&chip);
    char line[96] = "AR8152: ";
    static const char *const words[] = {"started", "a block did not stop", "no reset", "the PHY does not answer"};
    const char *word = !reset ? words[2] : !phy ? words[3] : !stopped ? words[1] : words[0];
    unsigned n = 8;
    for (unsigned i = 0; word[i] && n < sizeof(line) - 1u; ++i)
        line[n++] = word[i];
    line[n] = '\0';
    klog_add("Network", line);
    return reset;
}

static void alc_detach(void)
{
    if (!registers)
        return;
    reg_write(ALC_INTR_MASK, 0);
    (void)alc_stop(&chip);
    (void)alc_reset(&chip);
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    vmm_unmap_device(REGISTERS_OFFSET, mapped);
    registers = 0;
    card = 0;
}

static int32_t alc_read(uint32_t reg, uint32_t *value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    if (!alc_read_allowed(reg))
        return PROCESS_DENIED;
    if (reg >= ALC_PHY_WINDOW)
    {
        uint16_t got = 0;
        if (!alc_phy_read(&chip, reg - ALC_PHY_WINDOW, &got))
            return PROCESS_BUSY;
        *value = got;
        return 0;
    }
    *value = reg_read(reg);
    return 0;
}

static int32_t alc_write(uint32_t reg, uint32_t value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    if (!alc_write_allowed(reg, value))
        return PROCESS_DENIED;
    reg_write(reg, value);
    return 0;
}

static int32_t alc_send_frame(const void *frame, uint32_t length)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    return alc_send(&chip, frame, length) == 0 ? 0 : PROCESS_BUSY;
}

static int32_t alc_receive_frame(void *target, uint32_t capacity, uint32_t result[4])
{
    if (!registers)
        return PROCESS_NO_SUCH;
    result[0] = alc_receive(&chip, target, capacity, &result[1]);
    return 0;
}

const nic_model_t nic_alc = {"Atheros AR8152", alc_supported, alc_attach,     alc_detach,
                             alc_read,         alc_write,     alc_send_frame, alc_receive_frame};
