#include "nic.h"
#include "nic_model.h"
#include "driver_api.h"
#include "e1000.h"
#include "pmm.h"
#include "process_api.h"
#include "timer.h"
#include "vmm.h"

/* QEMU has no IOMMU: the card writes wherever its descriptors point. So the descriptors and
   the buffers are kernel memory, the registers that hold their addresses are never the
   driver's, and the driver's frames are copied. This file has the Intel 82540EM (e1000) and
   picks the model of the card (nic_model.h); nic_virtio.c, nic_rtl8168.c and nic_alc.c have the others. */

#define RING_SIZE 32u
#define BUFFER_SIZE 2048u
#define BUFFERS_PER_PAGE (PAGE_SIZE / BUFFER_SIZE)
#define BUFFER_PAGES (RING_SIZE / BUFFERS_PER_PAGE)
/* The registers appear in the device window above the largest framebuffer, 1920x1200x4. */
#define REGISTERS_OFFSET DEVICE_REGISTERS

#define RX_DONE 0x01u
#define RX_END 0x02u
#define TX_END 0x01u
#define TX_CRC 0x02u
#define TX_REPORT 0x08u
#define TX_DONE 0x01u

typedef struct __attribute__((packed))
{
    uint32_t address_low;
    uint32_t address_high;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
} rx_descriptor_t;

typedef struct __attribute__((packed))
{
    uint32_t address_low;
    uint32_t address_high;
    uint16_t length;
    uint8_t offset;
    uint8_t command;
    uint8_t status;
    uint8_t start;
    uint16_t special;
} tx_descriptor_t;

enum
{
    READ = 1,
    WRITE = 2
};

typedef struct
{
    uint16_t first;
    uint16_t last;
    uint8_t access;
} register_rule_t;

/* Everything else, the ring registers among it, is refused. */
static const register_rule_t register_rules[] = {
    {E1000_CTRL, E1000_CTRL, READ | WRITE}, /* not E1000_CTRL_RST */
    {E1000_STATUS, E1000_STATUS, READ},
    {E1000_EECD, E1000_EECD, READ},
    {E1000_EERD, E1000_EERD, READ | WRITE},
    {E1000_CTRL_EXT, E1000_CTRL_EXT, READ},
    {E1000_FCAL, E1000_FCT, READ | WRITE},
    {E1000_ICR, E1000_ITR, READ | WRITE},
    {E1000_ICS, E1000_ICS, WRITE},
    {E1000_IMS, E1000_IMS, READ | WRITE},
    {E1000_IMC, E1000_IMC, WRITE},
    {E1000_RCTL, E1000_RCTL, READ | WRITE}, /* not E1000_RCTL_LAYOUT */
    {E1000_FCTTV, E1000_FCTTV, READ | WRITE},
    {E1000_TCTL, E1000_TCTL, READ | WRITE},
    {E1000_TIPG, E1000_TIPG, READ | WRITE},
    {E1000_RDH, E1000_RDH, READ},
    {E1000_RDTR, E1000_RDTR, READ | WRITE},
    {E1000_RADV, E1000_RADV, READ | WRITE},
    {E1000_TDH, E1000_TDH, READ},
    {E1000_TIDV, E1000_TIDV, READ | WRITE},
    {E1000_TADV, E1000_TADV, READ | WRITE},
    {E1000_STATISTICS, E1000_STATISTICS + 0xFCu, READ},
    {E1000_RXCSUM, E1000_RXCSUM, READ | WRITE},
    {E1000_MTA, E1000_MTA + 0x1FCu, READ | WRITE},
    {E1000_RAL, E1000_RAL + 0x7Cu, READ | WRITE},
    {E1000_VFTA, E1000_VFTA + 0x1FCu, READ | WRITE},
};

static volatile uint32_t *registers;
static const pci_device_t *card;
static uint32_t rx_ring_frame;
static uint32_t tx_ring_frame;
static uint32_t rx_frames[BUFFER_PAGES];
static uint32_t tx_frames[BUFFER_PAGES];
static unsigned rx_next;
static unsigned tx_next;
static bool tx_busy[RING_SIZE];
static bool allocated;

static void barrier(void)
{
    __asm__ volatile("" ::: "memory");
}

static uint32_t buffer_address(const uint32_t frames[BUFFER_PAGES], unsigned index)
{
    return frames[index / BUFFERS_PER_PAGE] + index % BUFFERS_PER_PAGE * BUFFER_SIZE;
}

static volatile rx_descriptor_t *rx_ring(void)
{
    return phys_to_virt(rx_ring_frame);
}

static volatile tx_descriptor_t *tx_ring(void)
{
    return phys_to_virt(tx_ring_frame);
}

static void release(uint32_t *frame)
{
    if (*frame)
        pmm_free(*frame);
    *frame = 0;
}

/* The memory is taken once and kept: the card may still be finishing a frame when its
   driver ends, so the frames never go back to programs. */
static bool allocate(void)
{
    rx_ring_frame = pmm_alloc();
    tx_ring_frame = pmm_alloc();
    bool complete = rx_ring_frame && tx_ring_frame;
    for (unsigned i = 0; i < BUFFER_PAGES; ++i)
    {
        rx_frames[i] = pmm_alloc();
        tx_frames[i] = pmm_alloc();
        complete = complete && rx_frames[i] && tx_frames[i];
    }
    if (complete)
    {
        allocated = true;
        return true;
    }
    release(&rx_ring_frame);
    release(&tx_ring_frame);
    for (unsigned i = 0; i < BUFFER_PAGES; ++i)
    {
        release(&rx_frames[i]);
        release(&tx_frames[i]);
    }
    return false;
}

static void write_register(uint32_t reg, uint32_t value)
{
    registers[reg / 4u] = value;
}

static uint32_t read_register(uint32_t reg)
{
    return registers[reg / 4u];
}

/* The reset stops all DMA and clears the ring registers. */
static void reset(void)
{
    write_register(E1000_IMC, 0xFFFFFFFFu);
    write_register(E1000_RCTL, 0);
    write_register(E1000_TCTL, 0);
    write_register(E1000_CTRL, read_register(E1000_CTRL) | E1000_CTRL_RST);
    uint32_t start = timer_milliseconds();
    while ((read_register(E1000_CTRL) & E1000_CTRL_RST) && timer_milliseconds() - start < 20u)
        ;
    write_register(E1000_IMC, 0xFFFFFFFFu);
    (void)read_register(E1000_ICR);
}

static void set_rings(void)
{
    volatile rx_descriptor_t *rx = rx_ring();
    volatile tx_descriptor_t *tx = tx_ring();
    for (unsigned i = 0; i < RING_SIZE; ++i)
    {
        rx[i].address_low = buffer_address(rx_frames, i);
        rx[i].address_high = 0;
        rx[i].status = 0;
        tx[i].address_low = buffer_address(tx_frames, i);
        tx[i].address_high = 0;
        tx[i].command = 0;
        tx[i].status = 0;
        tx_busy[i] = false;
    }
    barrier();
    write_register(E1000_RDBAL, rx_ring_frame);
    write_register(E1000_RDBAH, 0);
    write_register(E1000_RDLEN, RING_SIZE * sizeof(rx_descriptor_t));
    write_register(E1000_RDH, 0);
    write_register(E1000_RDT, RING_SIZE - 1u);
    write_register(E1000_TDBAL, tx_ring_frame);
    write_register(E1000_TDBAH, 0);
    write_register(E1000_TDLEN, RING_SIZE * sizeof(tx_descriptor_t));
    write_register(E1000_TDH, 0);
    write_register(E1000_TDT, 0);
    rx_next = 0;
    tx_next = 0;
}

static bool e1000_supported(uint16_t vendor, uint16_t device)
{
    return vendor == E1000_VENDOR && device == E1000_DEVICE;
}

static bool e1000_attach(const pci_device_t *device)
{
    uint32_t base = device->bars[0] & 0xFFFFFFF0u;
    if (registers || (device->bars[0] & 1u) || !base || device->sizes[0] < E1000_REGISTERS_SIZE ||
        (!allocated && !allocate()) ||
        !vmm_map_device(REGISTERS_OFFSET, base, E1000_REGISTERS_SIZE))
        return false;
    registers = (volatile uint32_t *)(DEVICE_BASE + REGISTERS_OFFSET);
    card = device;
    /* Memory and DMA on; the card's I/O ports, which reach the same registers, off. */
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND, (command & ~PCI_COMMAND_IO) | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    reset();
    set_rings();
    return true;
}

static void e1000_detach(void)
{
    if (!registers)
        return;
    reset();
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    vmm_unmap_device(REGISTERS_OFFSET, E1000_REGISTERS_SIZE);
    registers = 0;
    card = 0;
}

static bool register_allowed(uint32_t reg, uint8_t access, uint32_t value)
{
    if (!registers || reg % 4u || reg >= E1000_REGISTERS_SIZE)
        return false;
    if (access == WRITE && ((reg == E1000_CTRL && (value & E1000_CTRL_RST)) ||
                            (reg == E1000_RCTL && (value & E1000_RCTL_LAYOUT))))
        return false;
    for (unsigned i = 0; i < sizeof(register_rules) / sizeof(register_rules[0]); ++i)
        if (reg >= register_rules[i].first && reg <= register_rules[i].last)
            return (register_rules[i].access & access) != 0;
    return false;
}

static int32_t e1000_read(uint32_t reg, uint32_t *value)
{
    if (!register_allowed(reg, READ, 0))
        return PROCESS_DENIED;
    *value = read_register(reg);
    return 0;
}

static int32_t e1000_write(uint32_t reg, uint32_t value)
{
    if (!register_allowed(reg, WRITE, value))
        return PROCESS_DENIED;
    write_register(reg, value);
    return 0;
}

static int32_t e1000_send(const void *frame, uint32_t length)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    if (length < DRIVER_FRAME_MINIMUM || length > DRIVER_FRAME_LIMIT)
        return PROCESS_INVALID;
    volatile tx_descriptor_t *slot = &tx_ring()[tx_next];
    if (tx_busy[tx_next] && !(slot->status & TX_DONE))
        return PROCESS_BUSY;
    uint8_t *buffer = phys_to_virt(buffer_address(tx_frames, tx_next));
    for (uint32_t i = 0; i < length; ++i)
        buffer[i] = ((const uint8_t *)frame)[i];
    slot->length = (uint16_t)length;
    slot->offset = 0;
    slot->command = TX_END | TX_CRC | TX_REPORT;
    slot->status = 0;
    slot->start = 0;
    slot->special = 0;
    tx_busy[tx_next] = true;
    tx_next = (tx_next + 1u) % RING_SIZE;
    barrier();
    write_register(E1000_TDT, tx_next);
    return 0;
}

/* result[0]: length of the frame copied, 0 when none waits; result[1]: frames dropped on the
   way because they had errors, came in pieces or did not fit. */
static int32_t e1000_receive(void *buffer, uint32_t capacity, uint32_t result[4])
{
    if (!registers)
        return PROCESS_NO_SUCH;
    if (capacity < DRIVER_FRAME_LIMIT)
        return PROCESS_INVALID;
    for (unsigned seen = 0; seen < RING_SIZE; ++seen)
    {
        volatile rx_descriptor_t *slot = &rx_ring()[rx_next];
        uint8_t status = slot->status;
        if (!(status & RX_DONE))
            break;
        barrier();
        unsigned index = rx_next;
        uint32_t length = slot->length;
        bool whole = (status & RX_END) && !slot->errors && length >= DRIVER_FRAME_MINIMUM &&
                     length <= DRIVER_FRAME_LIMIT;
        if (whole)
        {
            const uint8_t *source = phys_to_virt(buffer_address(rx_frames, index));
            for (uint32_t i = 0; i < length; ++i)
                ((uint8_t *)buffer)[i] = source[i];
            result[0] = length;
        }
        else
            ++result[1];
        slot->status = 0;
        rx_next = (rx_next + 1u) % RING_SIZE;
        barrier();
        write_register(E1000_RDT, index);
        if (whole)
            break;
    }
    return 0;
}

const nic_model_t nic_e1000 = {"Intel 82540EM", e1000_supported, e1000_attach, e1000_detach,
                               e1000_read,      e1000_write,     e1000_send,   e1000_receive};

/* ---- The card that is attached ---- */

static const nic_model_t *const models[] = {&nic_e1000, &nic_virtio, &nic_rtl8168, &nic_alc};
static const nic_model_t *attached;

uint32_t nic_keep_pages(unsigned count)
{
    return count == 1 ? pmm_alloc() : pmm_alloc_run(count);
}

static const nic_model_t *model_of(uint16_t vendor, uint16_t device)
{
    for (unsigned i = 0; i < sizeof(models) / sizeof(models[0]); ++i)
        if (models[i]->supported(vendor, device))
            return models[i];
    return 0;
}

bool nic_supported(uint16_t vendor, uint16_t device)
{
    return model_of(vendor, device) != 0;
}

bool nic_attach(const pci_device_t *device)
{
    const nic_model_t *model = model_of(device->vendor, device->device);
    if (attached || !model || !model->attach(device))
        return false;
    attached = model;
    return true;
}

void nic_detach(void)
{
    if (!attached)
        return;
    attached->detach();
    attached = 0;
}

int32_t nic_read(uint32_t reg, uint32_t *value)
{
    return attached ? attached->read(reg, value) : PROCESS_NO_SUCH;
}

int32_t nic_write(uint32_t reg, uint32_t value)
{
    return attached ? attached->write(reg, value) : PROCESS_NO_SUCH;
}

int32_t nic_send(const void *frame, uint32_t length)
{
    if (!attached)
        return PROCESS_NO_SUCH;
    if (length < DRIVER_FRAME_MINIMUM || length > DRIVER_FRAME_LIMIT)
        return PROCESS_INVALID;
    return attached->send(frame, length);
}

int32_t nic_receive(void *buffer, uint32_t capacity, uint32_t result[4])
{
    if (!attached)
        return PROCESS_NO_SUCH;
    if (capacity < DRIVER_FRAME_LIMIT)
        return PROCESS_INVALID;
    return attached->receive(buffer, capacity, result);
}
