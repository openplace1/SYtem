#include "nic_model.h"
#include "driver_api.h"
#include "pmm.h"
#include "process_api.h"
#include "rtl8168.h"
#include "timer.h"
#include "vmm.h"

/* Realtek RTL8168 / RTL8111 (rtl8168.h). The descriptor rings (16 bytes each: command and
   length, VLAN, 64-bit buffer address) and the buffers are kernel memory; their start
   registers, the reset, the configuration lock and the C+ command register are never the
   driver's. Not run on a real card (QEMU has no model of it): see README. */

#define RING_SIZE 32u
#define BUFFER_SIZE 2048u
#define BUFFERS_PER_PAGE (PAGE_SIZE / BUFFER_SIZE)
#define BUFFER_PAGES (RING_SIZE / BUFFERS_PER_PAGE)
#define REGISTERS_OFFSET DEVICE_REGISTERS

#define OWN 0x80000000u
#define END_OF_RING 0x40000000u
#define FIRST 0x20000000u
#define LAST 0x10000000u
#define RX_ERROR 0x00200000u /* RES: an error summary bit of received frames */
#define LENGTH_MASK 0x3FFFu
#define CRC 4u

typedef struct __attribute__((packed))
{
    uint32_t command;
    uint32_t vlan;
    uint64_t address;
} descriptor_t;

static volatile uint8_t *registers;
static const pci_device_t *card;
static uint32_t rx_ring_frame, tx_ring_frame;
static uint32_t rx_frames[BUFFER_PAGES], tx_frames[BUFFER_PAGES];
static unsigned rx_next, tx_next;
static uint32_t mapped; /* bytes of the register window */

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static bool rtl_supported(uint16_t vendor, uint16_t device)
{
    return vendor == RTL_VENDOR && (device == RTL_DEVICE_8168 || device == RTL_DEVICE_8161);
}

static void write8(uint32_t reg, uint8_t value)
{
    *(volatile uint8_t *)(registers + reg) = value;
}

static void write16(uint32_t reg, uint16_t value)
{
    *(volatile uint16_t *)(registers + reg) = value;
}

static void write32(uint32_t reg, uint32_t value)
{
    *(volatile uint32_t *)(registers + reg) = value;
}

static uint8_t read8(uint32_t reg)
{
    return *(volatile uint8_t *)(registers + reg);
}

static uint32_t read32(uint32_t reg)
{
    return *(volatile uint32_t *)(registers + reg);
}

static volatile descriptor_t *rx_ring(void)
{
    return phys_to_virt(rx_ring_frame);
}

static volatile descriptor_t *tx_ring(void)
{
    return phys_to_virt(tx_ring_frame);
}

static uint32_t buffer_address(const uint32_t frames[BUFFER_PAGES], unsigned index)
{
    return frames[index / BUFFERS_PER_PAGE] + index % BUFFERS_PER_PAGE * BUFFER_SIZE;
}

static bool take_memory(void)
{
    if (!rx_ring_frame)
        rx_ring_frame = nic_keep_pages(1);
    if (!tx_ring_frame)
        tx_ring_frame = nic_keep_pages(1);
    bool complete = rx_ring_frame && tx_ring_frame;
    for (unsigned i = 0; i < BUFFER_PAGES; ++i)
    {
        if (!rx_frames[i])
            rx_frames[i] = nic_keep_pages(1);
        if (!tx_frames[i])
            tx_frames[i] = nic_keep_pages(1);
        complete = complete && rx_frames[i] && tx_frames[i];
    }
    return complete;
}

/* The reset stops all DMA. */
static void reset(void)
{
    write16(RTL_INTERRUPT_MASK, 0);
    write8(RTL_COMMAND, RTL_COMMAND_RESET);
    uint32_t start = timer_milliseconds();
    while ((read8(RTL_COMMAND) & RTL_COMMAND_RESET) && timer_milliseconds() - start < 100u)
        ;
    write16(RTL_INTERRUPT_STATUS, 0xFFFFu);
}

static void set_rings(void)
{
    volatile descriptor_t *rx = rx_ring(), *tx = tx_ring();
    for (unsigned i = 0; i < RING_SIZE; ++i)
    {
        uint32_t end = i == RING_SIZE - 1u ? END_OF_RING : 0;
        rx[i].address = buffer_address(rx_frames, i);
        rx[i].vlan = 0;
        rx[i].command = OWN | end | BUFFER_SIZE;
        tx[i].address = buffer_address(tx_frames, i);
        tx[i].vlan = 0;
        tx[i].command = end;
    }
    barrier();
    rx_next = tx_next = 0;
    write8(RTL_LOCK, 0xC0u);
    write16(RTL_CPLUS_COMMAND, 0);
    write16(RTL_RX_MAX_SIZE, BUFFER_SIZE);
    write8(RTL_TX_MAX_SIZE, 0x3Bu);
    write32(RTL_TX_RING, tx_ring_frame);
    write32(RTL_TX_RING + 4u, 0);
    write32(RTL_RX_RING, rx_ring_frame);
    write32(RTL_RX_RING + 4u, 0);
    write8(RTL_LOCK, 0);
    write8(RTL_COMMAND, RTL_COMMAND_RX | RTL_COMMAND_TX);
    write32(RTL_TX_CONFIG, RTL_TX_DEFAULT);
    write32(RTL_RX_CONFIG, RTL_RX_DEFAULT);
}

static bool rtl_attach(const pci_device_t *device)
{
    if (registers || !take_memory())
        return false;
    /* the first memory BAR of a usable size below 4 GiB (BAR 2 on most of them) */
    unsigned bar = PCI_BARS;
    for (unsigned i = 0; i < PCI_BARS; ++i)
        if (device->bars[i] && !(device->bars[i] & 1u) && device->sizes[i] >= RTL_REGISTERS_SIZE)
        {
            bool wide = (device->bars[i] & 6u) == 4u;
            if (!wide || (i + 1u < PCI_BARS && device->bars[i + 1] == 0))
            {
                bar = i;
                break;
            }
        }
    if (bar == PCI_BARS)
        return false;
    uint32_t base = device->bars[bar] & 0xFFFFFFF0u;
    uint32_t size = device->sizes[bar] < PAGE_SIZE ? PAGE_SIZE : device->sizes[bar];
    mapped = size > 0x10000u ? 0x10000u : size;
    if (!vmm_map_device(REGISTERS_OFFSET, base, mapped))
        return false;
    registers = (volatile uint8_t *)(DEVICE_BASE + REGISTERS_OFFSET);
    card = device;
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND, (command & ~PCI_COMMAND_IO) | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    reset();
    set_rings();
    return true;
}

static void rtl_detach(void)
{
    if (!registers)
        return;
    reset();
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    vmm_unmap_device(REGISTERS_OFFSET, mapped);
    registers = 0;
    card = 0;
}

/* reg: offset; the size of the access follows the register: MAC and multicast bytes, the
   interrupt registers 16 bits, the rest 32. */
static unsigned width(uint32_t reg)
{
    if (reg < RTL_MULTICAST + 8u || reg == RTL_PHY_STATUS || reg == RTL_COMMAND)
        return 1;
    if (reg == RTL_INTERRUPT_MASK || reg == RTL_INTERRUPT_STATUS)
        return 2;
    return 4;
}

static int32_t rtl_read(uint32_t reg, uint32_t *value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    bool allowed = reg < RTL_MULTICAST + 8u || reg == RTL_COMMAND || reg == RTL_INTERRUPT_MASK ||
                   reg == RTL_INTERRUPT_STATUS || reg == RTL_TX_CONFIG || reg == RTL_RX_CONFIG ||
                   reg == RTL_PHY_STATUS;
    if (!allowed)
        return PROCESS_DENIED;
    unsigned size = width(reg);
    *value = size == 1   ? read8(reg)
             : size == 2 ? *(volatile uint16_t *)(registers + reg)
                         : read32(reg);
    return 0;
}

/* The driver sets the MAC filter, multicast, the interrupt mask and acknowledges interrupts;
   the receive configuration only within what it already allows (no "accept all with errors"). */
static int32_t rtl_write(uint32_t reg, uint32_t value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    if (reg >= RTL_MULTICAST && reg < RTL_MULTICAST + 8u)
        write8(reg, (uint8_t)value);
    else if (reg == RTL_INTERRUPT_MASK || reg == RTL_INTERRUPT_STATUS)
        write16(reg, (uint16_t)value);
    else if (reg == RTL_RX_CONFIG && !(value & ~(RTL_RX_DEFAULT | 1u)))
        write32(reg, value); /* bit 0: every frame (promiscuous) */
    else
        return PROCESS_DENIED;
    return 0;
}

static int32_t rtl_send(const void *frame, uint32_t length)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    volatile descriptor_t *slot = &tx_ring()[tx_next];
    if (slot->command & OWN)
        return PROCESS_BUSY;
    uint8_t *buffer = phys_to_virt(buffer_address(tx_frames, tx_next));
    for (uint32_t i = 0; i < length; ++i)
        buffer[i] = ((const uint8_t *)frame)[i];
    uint32_t padded = length < 60u ? 60u : length;
    for (uint32_t i = length; i < padded; ++i)
        buffer[i] = 0;
    uint32_t end = tx_next == RING_SIZE - 1u ? END_OF_RING : 0;
    barrier();
    slot->command = OWN | end | FIRST | LAST | padded;
    barrier();
    tx_next = (tx_next + 1u) % RING_SIZE;
    write8(RTL_TX_POLL, RTL_TX_POLL_NORMAL);
    return 0;
}

static int32_t rtl_receive(void *target, uint32_t capacity, uint32_t result[4])
{
    (void)capacity;
    if (!registers)
        return PROCESS_NO_SUCH;
    for (unsigned seen = 0; seen < RING_SIZE; ++seen)
    {
        volatile descriptor_t *slot = &rx_ring()[rx_next];
        uint32_t command = slot->command;
        if (command & OWN)
            break;
        barrier();
        uint32_t length = command & LENGTH_MASK;
        bool whole = (command & FIRST) && (command & LAST) && !(command & RX_ERROR) &&
                     length >= DRIVER_FRAME_MINIMUM + CRC && length <= DRIVER_FRAME_LIMIT + CRC;
        if (whole)
        {
            const uint8_t *source = phys_to_virt(buffer_address(rx_frames, rx_next));
            for (uint32_t i = 0; i < length - CRC; ++i)
                ((uint8_t *)target)[i] = source[i];
            result[0] = length - CRC;
        }
        else
            ++result[1];
        uint32_t end = rx_next == RING_SIZE - 1u ? END_OF_RING : 0;
        barrier();
        slot->command = OWN | end | BUFFER_SIZE;
        rx_next = (rx_next + 1u) % RING_SIZE;
        if (whole)
            break;
    }
    return 0;
}

const nic_model_t nic_rtl8168 = {"Realtek RTL8168", rtl_supported, rtl_attach, rtl_detach,
                                 rtl_read,          rtl_write,     rtl_send,   rtl_receive};
