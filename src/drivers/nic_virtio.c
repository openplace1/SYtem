#include "nic_model.h"
#include "driver_api.h"
#include "io.h"
#include "pmm.h"
#include "process_api.h"
#include "virtio_net.h"
#include "vmm.h"

/* virtio-net through its legacy interface (virtio 0.9.5, I/O ports in BAR 0), which QEMU's
   virtio-net-pci offers unless it sits behind a PCI Express port. The kernel does everything
   that touches memory: it negotiates the features, places both virtqueues and their buffers
   in kernel memory and gives the card their page numbers. The driver may read the feature
   bits, the interrupt status (reading it acknowledges the interrupt) and the device's
   configuration (MAC address and link state); it writes nothing. */

#define QUEUE_MAX 1024u
#define BUFFERS 32u /* per queue; the queue may have more entries, only these are used */
#define BUFFER_SIZE 2048u
#define BUFFERS_PER_PAGE (PAGE_SIZE / BUFFER_SIZE)
#define BUFFER_PAGES (BUFFERS / BUFFERS_PER_PAGE)
#define HEADER 10u /* struct virtio_net_hdr without VIRTIO_NET_F_MRG_RXBUF */

#define DESCRIPTOR_WRITE 2u

typedef struct __attribute__((packed))
{
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
} descriptor_t;

typedef struct
{
    uint16_t size;          /* entries, from the device */
    uint32_t pages;         /* first frame of the ring memory */
    uint32_t page_count;
    volatile descriptor_t *descriptors;
    volatile uint16_t *available; /* flags, index, ring[size] */
    volatile uint8_t *used;       /* flags, index, then { id, length } [size] */
    uint16_t used_seen;           /* used entries already taken */
    uint32_t buffers[BUFFER_PAGES];
} queue_t;

static uint16_t ports;
static const pci_device_t *card;
static queue_t queues[2]; /* receive, transmit */
static bool busy[BUFFERS];
static unsigned tx_next;
static uint32_t features;

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static bool virtio_supported(uint16_t vendor, uint16_t device)
{
    return vendor == VIRTIO_VENDOR && device == VIRTIO_NET_LEGACY_DEVICE;
}

static uint32_t ring_bytes(uint16_t size)
{
    uint32_t first = 16u * size + 6u + 2u * size; /* descriptors and the available ring */
    first = (first + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    return first + 6u + 8u * size;
}

static uint8_t *buffer(const queue_t *queue, unsigned index)
{
    return (uint8_t *)phys_to_virt(queue->buffers[index / BUFFERS_PER_PAGE]) + index % BUFFERS_PER_PAGE * BUFFER_SIZE;
}

static uint32_t buffer_address(const queue_t *queue, unsigned index)
{
    return queue->buffers[index / BUFFERS_PER_PAGE] + index % BUFFERS_PER_PAGE * BUFFER_SIZE;
}

static uint16_t used_index(const queue_t *queue)
{
    return *(volatile uint16_t *)(queue->used + 2);
}

static void used_entry(const queue_t *queue, uint16_t position, uint32_t *id, uint32_t *length)
{
    volatile const uint8_t *entry = queue->used + 4 + 8u * (position % queue->size);
    *id = *(volatile const uint32_t *)entry;
    *length = *(volatile const uint32_t *)(entry + 4);
}

static void offer(queue_t *queue, uint16_t descriptor)
{
    uint16_t index = queue->available[1];
    queue->available[2 + index % queue->size] = descriptor;
    barrier();
    queue->available[1] = (uint16_t)(index + 1u);
    barrier();
}

/* Memory for one queue, taken once: its size never changes on the same card. */
static bool make_queue(unsigned number)
{
    queue_t *queue = &queues[number];
    outw((uint16_t)(ports + VIRTIO_QUEUE_SELECT), (uint16_t)number);
    uint16_t size = inw((uint16_t)(ports + VIRTIO_QUEUE_SIZE));
    if (size < BUFFERS || size > QUEUE_MAX || (size & (size - 1u)))
        return false;
    /* taken once and kept (nic_keep_pages); a card of the same model has the same sizes */
    if (!queue->pages)
    {
        uint32_t pages = (ring_bytes(size) + PAGE_SIZE - 1u) / PAGE_SIZE;
        if (!(queue->pages = nic_keep_pages(pages)))
            return false;
        queue->page_count = pages;
        queue->size = size;
    }
    if (queue->size != size)
        return false;
    for (unsigned i = 0; i < BUFFER_PAGES; ++i)
        if (!queue->buffers[i] && !(queue->buffers[i] = nic_keep_pages(1)))
            return false;
    queue->size = size;
    uint8_t *memory = phys_to_virt(queue->pages);
    for (uint32_t i = 0; i < queue->page_count * PAGE_SIZE; ++i)
        memory[i] = 0;
    queue->descriptors = (volatile descriptor_t *)memory;
    queue->available = (volatile uint16_t *)(memory + 16u * size);
    uint32_t used_offset = (16u * size + 6u + 2u * size + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    queue->used = memory + used_offset;
    queue->used_seen = 0;
    for (unsigned i = 0; i < BUFFERS; ++i)
    {
        queue->descriptors[i].address = buffer_address(queue, i);
        queue->descriptors[i].length = BUFFER_SIZE;
        queue->descriptors[i].flags = number == 0 ? DESCRIPTOR_WRITE : 0;
        queue->descriptors[i].next = 0;
    }
    barrier();
    outl((uint16_t)(ports + VIRTIO_QUEUE_ADDRESS), queue->pages / PAGE_SIZE);
    return true;
}

static void reset(void)
{
    outb((uint16_t)(ports + VIRTIO_STATUS), 0);
    (void)inb((uint16_t)(ports + VIRTIO_ISR));
}

static bool virtio_attach(const pci_device_t *device)
{
    uint32_t bar = device->bars[0];
    if (ports || !(bar & 1u) || (bar & 0xFFFF0000u) || device->sizes[0] < VIRTIO_CONFIG + 8u)
        return false;
    ports = (uint16_t)(bar & 0xFFFCu);
    card = device;
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND, command | PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    reset();
    outb((uint16_t)(ports + VIRTIO_STATUS), VIRTIO_STATUS_ACKNOWLEDGE);
    outb((uint16_t)(ports + VIRTIO_STATUS), VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER);
    features = inl((uint16_t)(ports + VIRTIO_DEVICE_FEATURES)) & (VIRTIO_NET_F_MAC | VIRTIO_NET_F_STATUS);
    outl((uint16_t)(ports + VIRTIO_GUEST_FEATURES), features);
    bool ready = (features & VIRTIO_NET_F_MAC) && make_queue(0) && make_queue(1);
    if (!ready)
    {
        outb((uint16_t)(ports + VIRTIO_STATUS), VIRTIO_STATUS_FAILED);
        pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
        ports = 0;
        card = 0;
        return false;
    }
    for (unsigned i = 0; i < BUFFERS; ++i)
    {
        offer(&queues[0], (uint16_t)i);
        busy[i] = false;
    }
    tx_next = 0;
    outb((uint16_t)(ports + VIRTIO_STATUS),
         VIRTIO_STATUS_ACKNOWLEDGE | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);
    outw((uint16_t)(ports + VIRTIO_QUEUE_NOTIFY), 0);
    return true;
}

static void virtio_detach(void)
{
    if (!ports)
        return;
    reset(); /* also stops the device using the queues */
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    ports = 0;
    card = 0;
}

/* Registers are the offsets of the legacy interface: the feature bits, the interrupt status
   and the configuration (VIRTIO_CONFIG on: MAC, then the link state). */
static int32_t virtio_read(uint32_t reg, uint32_t *value)
{
    if (!ports)
        return PROCESS_NO_SUCH;
    if (reg == VIRTIO_DEVICE_FEATURES)
        *value = inl((uint16_t)(ports + reg));
    else if (reg == VIRTIO_GUEST_FEATURES)
        *value = features;
    else if (reg == VIRTIO_ISR)
        *value = inb((uint16_t)(ports + reg));
    else if (reg >= VIRTIO_CONFIG && reg < VIRTIO_CONFIG + 8u)
        *value = inb((uint16_t)(ports + reg));
    else
        return PROCESS_DENIED;
    return 0;
}

static int32_t virtio_write(uint32_t reg, uint32_t value)
{
    (void)reg;
    (void)value;
    return PROCESS_DENIED;
}

/* Frames the card has sent free their buffers. */
static void collect_sent(void)
{
    queue_t *queue = &queues[1];
    uint16_t now = used_index(queue);
    barrier();
    while (queue->used_seen != now)
    {
        uint32_t id, length;
        used_entry(queue, queue->used_seen, &id, &length);
        if (id < BUFFERS)
            busy[id] = false;
        ++queue->used_seen;
    }
}

static int32_t virtio_send(const void *frame, uint32_t length)
{
    if (!ports)
        return PROCESS_NO_SUCH;
    collect_sent();
    queue_t *queue = &queues[1];
    if (busy[tx_next])
        return PROCESS_BUSY;
    uint8_t *data = buffer(queue, tx_next);
    for (unsigned i = 0; i < HEADER; ++i)
        data[i] = 0;
    for (uint32_t i = 0; i < length; ++i)
        data[HEADER + i] = ((const uint8_t *)frame)[i];
    queue->descriptors[tx_next].length = HEADER + length;
    busy[tx_next] = true;
    offer(queue, (uint16_t)tx_next);
    tx_next = (tx_next + 1u) % BUFFERS;
    outw((uint16_t)(ports + VIRTIO_QUEUE_NOTIFY), 1);
    return 0;
}

static int32_t virtio_receive(void *target, uint32_t capacity, uint32_t result[4])
{
    (void)capacity;
    if (!ports)
        return PROCESS_NO_SUCH;
    queue_t *queue = &queues[0];
    for (unsigned seen = 0; seen < BUFFERS; ++seen)
    {
        uint16_t now = used_index(queue);
        barrier();
        if (queue->used_seen == now)
            break;
        uint32_t id, length;
        used_entry(queue, queue->used_seen, &id, &length);
        ++queue->used_seen;
        if (id >= BUFFERS)
        {
            ++result[1];
            continue;
        }
        bool whole = length >= HEADER + DRIVER_FRAME_MINIMUM && length <= HEADER + DRIVER_FRAME_LIMIT;
        if (whole)
        {
            const uint8_t *source = buffer(queue, id) + HEADER;
            for (uint32_t i = 0; i < length - HEADER; ++i)
                ((uint8_t *)target)[i] = source[i];
            result[0] = length - HEADER;
        }
        else
            ++result[1];
        queue->descriptors[id].length = BUFFER_SIZE;
        offer(queue, (uint16_t)id);
        outw((uint16_t)(ports + VIRTIO_QUEUE_NOTIFY), 0);
        if (whole)
            break;
    }
    return 0;
}

const nic_model_t nic_virtio = {"virtio-net", virtio_supported, virtio_attach, virtio_detach,
                                virtio_read,  virtio_write,     virtio_send,   virtio_receive};
