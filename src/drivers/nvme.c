#include "arch.h"
#include "ata.h"
#include "bootscreen.h"
#include "console.h"
#include "fat32.h"
#include "pci.h"
#include "pmm.h"
#include "process.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

#include <stddef.h>
#include <stdint.h>

/* NVMe disks (PCI class 01:08:02), as disk numbers ATA_NVME_FIRST and on (registers above 4 GiB
   through vmm_map_device_high). Like AHCI, the kernel
   owns the controller and every page it reaches by DMA: the queues and a bounce buffer with its
   PRP list per I/O queue, so the controller never sees memory of a program. Namespaces with
   512-byte blocks only.

   I/O queues: queue 1 is polled and serves callers that must not sleep (boot, raw disk calls,
   anything outside the volume lock). Queues 2 and up raise an interrupt (MSI-X, else MSI, at
   vector MSI_VECTOR + controller) when a command completes: a program's system call that holds
   the volume lock sleeps meanwhile and the processor runs others or rests in hlt. A sleeper
   also wakes every tick and looks for itself, so a lost interrupt costs a tick, not the disk.
   Without MSI the controller gets queue 1 only and everything is polled, as before. Legacy
   INTx is not used: its line is shared with the Ring 3 drivers' interrupts. */

/* The registers appear in the device window after AHCI's (DEVICE_REGISTERS + 256 KiB) */
#define REGISTERS_OFFSET (DEVICE_REGISTERS + 512u * 1024u)
#define REGISTERS_STEP (64u * 1024u) /* per controller */
#define CONTROLLER_LIMIT 2u
#define MSI_SLOT_FIRST 0u /* controller n sends vector MSI_VECTOR + n */

#define REG_CAP 0x00u
#define REG_CC 0x14u
#define REG_CSTS 0x1Cu
#define REG_AQA 0x24u
#define REG_ASQ 0x28u
#define REG_ACQ 0x30u
#define CC_ENABLE 0x1u
#define CSTS_READY 0x1u
#define CSTS_FATAL 0x2u

#define ADMIN_IDENTIFY 0x06u
#define ADMIN_SET_FEATURES 0x09u
#define FEATURE_QUEUES 0x07u
#define ADMIN_CREATE_SQ 0x01u
#define ADMIN_CREATE_CQ 0x05u
#define IO_FLUSH 0x00u
#define IO_WRITE 0x01u
#define IO_READ 0x02u

#define QUEUE_ENTRIES 64u
#define IO_QUEUES 4u /* the polled one and up to three with interrupts */
#define BOUNCE_PAGES 16u /* 64 KiB */
#define COMMAND_MS 10000u
#define SPIN_PARTS 20u /* poll 1/20 ms (50 us) before sleeping */

typedef struct
{
    uint32_t submissions; /* physical page of 64-byte commands */
    uint32_t completions; /* physical page of 16-byte completions */
    uint32_t entries;
    uint32_t tail, head;
    uint32_t phase;
    uint32_t id;
    bool busy;       /* a command is out on this queue */
    bool interrupts; /* completions raise the controller's message */
    uint32_t bounce; /* physical, BOUNCE_PAGES pages in a run */
    uint32_t list;   /* physical page: the PRP list of the bounce buffer */
} queue_t;

typedef struct
{
    bool usable;
    volatile uint8_t *registers;
    uint32_t stride; /* bytes between doorbells */
    uint32_t max_bytes; /* largest transfer of one command */
    uint16_t next_id;
    queue_t admin;
    queue_t io[IO_QUEUES];
    uint32_t io_queues;      /* made: 1 (polled only) .. IO_QUEUES */
    const char *interrupt;   /* "MSI-X", "MSI" or 0 */
    uint32_t interrupts;     /* messages received */
    uint32_t slept;          /* commands a caller slept through */
} controller_t;

typedef struct
{
    bool present;
    controller_t *controller;
    uint32_t namespace_id;
} nvme_disk_t;

static controller_t controllers[CONTROLLER_LIMIT];
static nvme_disk_t disks[ATA_NVME_DEVICES];

static uint32_t reg(const controller_t *c, uint32_t offset)
{
    return *(volatile uint32_t *)(c->registers + offset);
}

static void set_reg(const controller_t *c, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(c->registers + offset) = value;
}

static void set_reg64(const controller_t *c, uint32_t offset, uint32_t value)
{
    set_reg(c, offset, value);
    set_reg(c, offset + 4u, 0);
}

static void zero(void *target, uint32_t count)
{
    uint8_t *bytes = target;
    while (count--)
        *bytes++ = 0;
}

static void copy(void *target, const void *source, uint32_t count)
{
    uintptr_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep movsb" : "+D"(target), "+S"(source), "+c"(n) : : "memory");
}

static bool elapsed(uint64_t start, uint32_t milliseconds, uint32_t *spins)
{
    uint32_t per_ms = timer_cycles_per_ms();
    __asm__ volatile("pause");
    if (per_ms)
        return timer_cycles() - start > (uint64_t)per_ms * milliseconds;
    return ++*spins > milliseconds * 20000u;
}

static bool wait_ready(const controller_t *c, bool ready, uint32_t milliseconds)
{
    uint64_t start = timer_cycles();
    uint32_t spins = 0;
    while ((reg(c, REG_CSTS) & CSTS_READY) != (ready ? CSTS_READY : 0u))
    {
        if ((reg(c, REG_CSTS) & CSTS_FATAL) || elapsed(start, milliseconds, &spins))
            return false;
    }
    return true;
}

static void doorbell(const controller_t *c, uint32_t queue, bool completion, uint32_t value)
{
    set_reg(c, 0x1000u + (2u * queue + (completion ? 1u : 0u)) * c->stride, value);
}

static bool answered(const queue_t *q)
{
    volatile const uint32_t *answer = (volatile const uint32_t *)phys_to_virt(q->completions) + q->head * 4u;
    return (answer[3] >> 16 & 1u) == q->phase;
}

/* Sends one command and waits for its completion; false on an error status or no answer, which
   leaves the controller unusable (its queues may still move). On a queue with interrupts the
   caller sleeps until the message (or the next tick) comes. result gets dword 0 of the answer. */
static bool submit_result(controller_t *c, queue_t *q, uint32_t command[16], uint32_t *result)
{
    if (!c->usable)
        return false;
    uint16_t id = c->next_id++;
    command[0] = (command[0] & 0xFFu) | (uint32_t)id << 16;
    uint32_t *slot = (uint32_t *)phys_to_virt(q->submissions) + q->tail * 16u;
    for (unsigned i = 0; i < 16; ++i)
        slot[i] = command[i];
    q->tail = (q->tail + 1u) % q->entries;
    __asm__ volatile("" ::: "memory");
    doorbell(c, q->id, false, q->tail);
    uint64_t start = timer_cycles();
    uint32_t spins = 0, started = timer_milliseconds();
    bool slept = false;
    while (!answered(q))
    {
        /* a short command is done before a switch to another process would pay off */
        uint32_t per_ms = timer_cycles_per_ms();
        if (q->interrupts && per_ms && timer_cycles() - start < per_ms / SPIN_PARTS)
        {
            __asm__ volatile("pause");
            continue;
        }
        if (q->interrupts)
        {
            slept = true;
            scheduler_block(q, 1);
            if (timer_milliseconds() - started > COMMAND_MS)
            {
                c->usable = false;
                return false;
            }
        }
        else if (elapsed(start, COMMAND_MS, &spins))
        {
            c->usable = false;
            return false;
        }
    }
    c->slept += slept ? 1u : 0u;
    volatile uint32_t *answer = (volatile uint32_t *)phys_to_virt(q->completions) + q->head * 4u;
    uint32_t status = answer[3] >> 17 & 0x7FFFu;
    uint16_t answered_id = (uint16_t)answer[3];
    if (result)
        *result = answer[0];
    if (++q->head == q->entries)
    {
        q->head = 0;
        q->phase ^= 1u;
    }
    doorbell(c, q->id, true, q->head);
    return status == 0 && answered_id == id;
}

static bool submit(controller_t *c, queue_t *q, uint32_t command[16])
{
    return submit_result(c, q, command, 0);
}

/* The controller's message: wake whoever sleeps on one of its queues. */
static void controller_interrupt(unsigned slot)
{
    controller_t *c = &controllers[slot - MSI_SLOT_FIRST];
    ++c->interrupts;
    for (uint32_t i = 1; i < c->io_queues; ++i)
        if (c->io[i].busy && answered(&c->io[i]))
            scheduler_wake(&c->io[i]);
}

/* PRP entries for bytes of the queue's bounce buffer */
static void data_pointers(const queue_t *q, uint32_t command[16], uint32_t bytes)
{
    uint32_t pages = (bytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    command[6] = q->bounce;
    command[7] = 0;
    command[8] = command[9] = 0;
    if (pages == 2)
        command[8] = q->bounce + PAGE_SIZE;
    else if (pages > 2)
    {
        uint32_t *list = phys_to_virt(q->list);
        for (uint32_t i = 1; i < pages; ++i)
        {
            list[(i - 1u) * 2u] = q->bounce + i * PAGE_SIZE;
            list[(i - 1u) * 2u + 1u] = 0;
        }
        command[8] = q->list;
    }
}

static bool identify(controller_t *c, uint32_t namespace_id, uint32_t kind)
{
    uint32_t command[16] = {ADMIN_IDENTIFY, namespace_id};
    data_pointers(&c->io[0], command, PAGE_SIZE);
    command[10] = kind;
    return submit(c, &c->admin, command);
}

static bool make_queue(queue_t *q, uint32_t id, uint32_t entries, bool data)
{
    q->submissions = pmm_alloc();
    q->completions = pmm_alloc();
    if (!q->submissions || !q->completions)
        return false;
    if (data)
    {
        q->bounce = pmm_alloc_run(BOUNCE_PAGES);
        q->list = pmm_alloc();
        if (!q->bounce || !q->list)
            return false;
    }
    zero(phys_to_virt(q->submissions), PAGE_SIZE);
    zero(phys_to_virt(q->completions), PAGE_SIZE);
    q->entries = entries;
    q->tail = q->head = 0;
    q->phase = 1;
    q->id = id;
    return true;
}

static void add_namespaces(controller_t *c, const char *model, uint32_t count)
{
    for (uint32_t id = 1; id <= count && id <= 16u; ++id)
    {
        unsigned slot = 0;
        while (slot < ATA_NVME_DEVICES && disks[slot].present)
            ++slot;
        if (slot == ATA_NVME_DEVICES || !identify(c, id, 0))
            return;
        const uint8_t *data = phys_to_virt(c->io[0].bounce);
        uint64_t size = 0;
        for (unsigned i = 0; i < 8; ++i)
            size |= (uint64_t)data[i] << (i * 8);
        unsigned format = data[26] & 0xFu;
        unsigned block_shift = data[128 + format * 4 + 2];
        if (!size || block_shift != 9)
            continue; /* inactive, or blocks of 4096 bytes */
        ata_device_t *device = ata_device_slot(ATA_NVME_FIRST + slot);
        if (!device)
            return;
        copy(device->model, model, 40);
        device->model[40] = '\0';
        device->sectors = size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)size;
        device->io_base = 0;
        device->control_base = 0;
        device->drive = (uint8_t)id;
        device->present = true;
        disks[slot] = (nvme_disk_t){.present = true, .controller = c, .namespace_id = id};
    }
}

/* Finds PCI capability id; 0 when the device has none. */
static uint32_t capability(const pci_device_t *pci, uint8_t id)
{
    if (!(pci_read(pci, PCI_COMMAND) >> 16 & 0x10u)) /* status: a capability list */
        return 0;
    uint32_t at = pci_read(pci, 0x34) & 0xFCu;
    for (unsigned guard = 0; at && guard < 48; ++guard)
    {
        uint32_t head = pci_read(pci, at);
        if ((head & 0xFFu) == id)
            return at;
        at = head >> 8 & 0xFCu;
    }
    return 0;
}

/* Points the controller's first MSI-X entry, or its MSI, at vector MSI_VECTOR + slot on this
   processor's local APIC. The table of MSI-X must lie in the mapped part of BAR 0. */
static const char *enable_messages(const pci_device_t *pci, controller_t *c, uint32_t mapped, unsigned slot)
{
    uint32_t apic_id;
    if (!timer_local_apic(&apic_id) || !arch_msi_handler(MSI_SLOT_FIRST + slot, controller_interrupt))
        return 0;
    uint32_t address = 0xFEE00000u | (apic_id & 0xFFu) << 12;
    uint32_t data = MSI_VECTOR + MSI_SLOT_FIRST + slot; /* fixed, edge */
    uint32_t at = capability(pci, 0x11);
    if (at)
    {
        uint32_t table = pci_read(pci, at + 4u);
        uint32_t offset = table & ~7u;
        if ((table & 7u) == 0 && offset + 16u <= mapped)
        {
            volatile uint32_t *entry = (volatile uint32_t *)(c->registers + offset);
            entry[0] = address;
            entry[1] = 0;
            entry[2] = data;
            entry[3] = 0; /* not masked */
            uint32_t control = pci_read(pci, at);
            pci_write(pci, at, (control | 1u << 31) & ~(1u << 30)); /* enabled, function unmasked */
            return "MSI-X";
        }
    }
    at = capability(pci, 0x05);
    if (at)
    {
        uint32_t control = pci_read(pci, at) >> 16;
        bool wide = control & 0x80u;
        pci_write(pci, at + 4u, address);
        if (wide)
            pci_write(pci, at + 8u, 0);
        uint32_t data_at = at + (wide ? 12u : 8u);
        pci_write(pci, data_at, (pci_read(pci, data_at) & 0xFFFF0000u) | data);
        /* one message (bits 4-6 zero), enabled */
        pci_write(pci, at, (pci_read(pci, at) & ~(0x71u << 16)) | 1u << 16);
        return "MSI";
    }
    return 0;
}

/* A completion queue and its submission queue with id id; vector 0 when with interrupts */
static bool create_queue(controller_t *c, queue_t *q, uint32_t entries)
{
    uint32_t create_cq[16] = {ADMIN_CREATE_CQ};
    create_cq[6] = q->completions;
    create_cq[10] = (entries - 1u) << 16 | q->id;
    create_cq[11] = 1u | (q->interrupts ? 2u : 0u); /* contiguous; interrupts on, vector 0 */
    uint32_t create_sq[16] = {ADMIN_CREATE_SQ};
    create_sq[6] = q->submissions;
    create_sq[10] = (entries - 1u) << 16 | q->id;
    create_sq[11] = q->id << 16 | 1u;
    return submit(c, &c->admin, create_cq) && submit(c, &c->admin, create_sq);
}

static void start_controller(const pci_device_t *pci, controller_t *c, uint32_t offset, unsigned high_slot)
{
    uint32_t base = pci->bars[0];
    if ((base & 1u) || pci->sizes[0] < 0x2000u)
        return;
    uint64_t high = (base & 6u) == 4u ? pci_read(pci, 0x14) : 0;
    base &= ~0xFu;
    uint32_t size = pci->sizes[0] < REGISTERS_STEP ? pci->sizes[0] : REGISTERS_STEP;
    if (base & (PAGE_SIZE - 1u))
        return;
    if (high)
    {
        /* firmware (OVMF, some laptops) puts 64-bit BARs above 4 GiB: a 4 MiB page reaches them */
        uint64_t physical = high << 32 | base;
        uint32_t place = DEVICE_HIGH + high_slot * DEVICE_HIGH_SIZE;
        if (!vmm_map_device_high(place, physical & ~0x3FFFFFull))
            return;
        c->registers = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + place + (base & 0x3FFFFFu));
    }
    else
    {
        if (!vmm_map_device(offset, base, size))
            return;
        c->registers = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + offset);
    }
    uint32_t cap_low = reg(c, REG_CAP), cap_high = reg(c, REG_CAP + 4u);
    c->stride = 4u << (cap_high & 0xFu);
    uint32_t timeout = (cap_low >> 24 & 0xFFu) * 500u + 500u;
    uint32_t entries = (cap_low & 0xFFFFu) + 1u;
    if (entries > QUEUE_ENTRIES)
        entries = QUEUE_ENTRIES;
    if (!(cap_high >> 5 & 1u) || (cap_high >> 16 & 0xFu) != 0 || entries < 2 ||
        0x1000u + 4u * c->stride > size)
        return; /* no NVM command set, or pages larger than 4 KiB required */
    uint32_t command_register = pci_read(pci, PCI_COMMAND) & 0xFFFFu;
    pci_write(pci, PCI_COMMAND,
              (command_register | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | 0x400u) & ~PCI_COMMAND_IO);
    /* reset: off, then the admin queue, then on */
    set_reg(c, REG_CC, reg(c, REG_CC) & ~CC_ENABLE);
    if (!wait_ready(c, false, timeout))
        return;
    if (!make_queue(&c->admin, 0, entries, false) || !make_queue(&c->io[0], 1, entries, true))
        return;
    set_reg(c, REG_AQA, (entries - 1u) << 16 | (entries - 1u));
    set_reg64(c, REG_ASQ, c->admin.submissions);
    set_reg64(c, REG_ACQ, c->admin.completions);
    /* 64-byte commands, 16-byte completions, 4 KiB pages, NVM command set */
    set_reg(c, REG_CC, 4u << 20 | 6u << 16 | CC_ENABLE);
    if (!wait_ready(c, true, timeout))
        return;
    c->usable = true;
    if (!identify(c, 0, 1))
        return;
    const uint8_t *data = phys_to_virt(c->io[0].bounce);
    char model[40];
    copy(model, data + 24, 40);
    for (int i = 39; i >= 0 && (model[i] == ' ' || !model[i]); --i)
        model[i] = '\0';
    uint32_t largest = data[77] ? PAGE_SIZE << data[77] : 0;
    c->max_bytes = BOUNCE_PAGES * PAGE_SIZE;
    if (largest && largest < c->max_bytes)
        c->max_bytes = largest;
    uint32_t namespaces = (uint32_t)data[516] | (uint32_t)data[517] << 8 | (uint32_t)data[518] << 16 |
                          (uint32_t)data[519] << 24;
    /* How many I/O queues the controller grants (0-based in both halves of the answer) */
    uint32_t wanted = IO_QUEUES, granted = 0;
    uint32_t queues[16] = {ADMIN_SET_FEATURES};
    queues[10] = FEATURE_QUEUES;
    queues[11] = (wanted - 1u) << 16 | (wanted - 1u);
    if (submit_result(c, &c->admin, queues, &granted))
    {
        uint32_t sq = (granted & 0xFFFFu) + 1u, cq = (granted >> 16) + 1u;
        wanted = sq < cq ? sq : cq;
        if (wanted > IO_QUEUES)
            wanted = IO_QUEUES;
    }
    else
        wanted = 1;
    c->usable = true; /* a refused Set Features is no reason to give up */
    if (!create_queue(c, &c->io[0], entries))
        return;
    c->io_queues = 1;
    if (wanted > 1 && !boot_option("polled") && (c->interrupt = enable_messages(pci, c, size, (unsigned)(c - controllers))) != 0)
        for (uint32_t i = 1; i < wanted; ++i)
        {
            queue_t *q = &c->io[i];
            if (!make_queue(q, i + 1u, entries, true))
                break;
            q->interrupts = true;
            if (!create_queue(c, q, entries))
            {
                q->interrupts = false;
                c->usable = true;
                break;
            }
            c->io_queues = i + 1u;
        }
    console_print("NVMe: ");
    console_print_u32(c->io_queues);
    console_print(c->io_queues > 1 ? " I/O queues, interrupts by " : " I/O queue, polled\n");
    if (c->io_queues > 1)
    {
        console_print(c->interrupt);
        console_print("\n");
    }
    add_namespaces(c, model, namespaces);
}

void nvme_init(void)
{
    unsigned found = 0;
    for (unsigned i = 0; pci_get(i) && found < CONTROLLER_LIMIT; ++i)
        if (pci_get(i)->class_code == 0x010802u)
        {
            start_controller(pci_get(i), &controllers[found], REGISTERS_OFFSET + found * REGISTERS_STEP, found);
            ++found;
        }
}

/* A free queue: one with interrupts when the caller may sleep, else the polled one. A sleeper
   that finds all of them out waits for one. */
static queue_t *take_queue(controller_t *c)
{
    if (c->io_queues > 1 && fat32_may_sleep())
        for (;;)
        {
            for (uint32_t i = 1; i < c->io_queues; ++i)
                if (!c->io[i].busy)
                {
                    c->io[i].busy = true;
                    return &c->io[i];
                }
            scheduler_block(&c->io_queues, 1);
        }
    c->io[0].busy = true;
    return &c->io[0];
}

static void give_queue(controller_t *c, queue_t *q)
{
    q->busy = false;
    if (q->interrupts)
        scheduler_wake(&c->io_queues);
}

bool nvme_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step)
{
    if (disk >= ATA_NVME_DEVICES || !disks[disk].present)
        return false;
    controller_t *c = disks[disk].controller;
    queue_t *q = take_queue(c);
    uint8_t *data = phys_to_virt(q->bounce);
    uint32_t most = c->max_bytes / ATA_SECTOR_SIZE;
    bool ok = true;
    while (count && ok)
    {
        uint32_t part = count < most ? count : most;
        uint32_t bytes = part * ATA_SECTOR_SIZE;
        if (write)
            for (uint32_t i = 0; i < part; ++i)
                copy(data + i * ATA_SECTOR_SIZE, buffer + i * step, ATA_SECTOR_SIZE);
        uint32_t command[16] = {write ? IO_WRITE : IO_READ, disks[disk].namespace_id};
        data_pointers(q, command, bytes);
        command[10] = lba;
        command[11] = 0;
        command[12] = part - 1u;
        ok = submit(c, q, command);
        if (ok && !write)
            copy(buffer, data, bytes);
        buffer += write ? part * step : bytes;
        lba += part;
        count -= part;
    }
    give_queue(c, q);
    return ok;
}

bool nvme_flush(unsigned disk)
{
    if (disk >= ATA_NVME_DEVICES || !disks[disk].present)
        return false;
    controller_t *c = disks[disk].controller;
    queue_t *q = take_queue(c);
    uint32_t command[16] = {IO_FLUSH, disks[disk].namespace_id};
    bool ok = submit(c, q, command);
    give_queue(c, q);
    return ok;
}

void nvme_statistics(uint32_t *queues, uint32_t *interrupts, uint32_t *slept)
{
    *queues = *interrupts = *slept = 0;
    for (unsigned i = 0; i < CONTROLLER_LIMIT; ++i)
    {
        *queues += controllers[i].io_queues;
        *interrupts += controllers[i].interrupts;
        *slept += controllers[i].slept;
    }
}
