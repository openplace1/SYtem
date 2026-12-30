#include "ata.h"
#include "pci.h"
#include "pmm.h"
#include "timer.h"
#include "vmm.h"

#include <stddef.h>
#include <stdint.h>

/* SATA disks on an AHCI controller (PCI class 01:06:01). The kernel owns the controller and all
   memory it reaches by DMA: one page of command structures per port and one bounce buffer, so
   the controller never sees memory of a program. Commands are polled; the disks appear as disk
   numbers ATA_SATA_FIRST and on, after the four IDE places. ATAPI drives on AHCI are left out. */

/* The registers appear in the device window after the network card's (nic.c: 15 MiB + 128 KiB) */
#define REGISTERS_OFFSET (DEVICE_REGISTERS + 256u * 1024u)
#define REGISTERS_MAX (8u * 1024u)

#define HBA_CAP 0x00u
#define HBA_GHC 0x04u
#define HBA_PI 0x0Cu
#define GHC_RESET 0x1u
#define GHC_AHCI_ENABLE 0x80000000u

#define PORT_CLB 0x00u
#define PORT_CLBU 0x04u
#define PORT_FB 0x08u
#define PORT_FBU 0x0Cu
#define PORT_IS 0x10u
#define PORT_IE 0x14u
#define PORT_CMD 0x18u
#define PORT_TFD 0x20u
#define PORT_SIG 0x24u
#define PORT_SSTS 0x28u
#define PORT_SERR 0x30u
#define PORT_CI 0x38u

#define CMD_ST 0x0001u
#define CMD_FRE 0x0010u
#define CMD_FR 0x4000u
#define CMD_CR 0x8000u
#define IS_TFES 0x40000000u
#define TFD_ERR 0x01u
#define TFD_DRQ 0x08u
#define TFD_BSY 0x80u
#define SIG_ATA 0x00000101u
#define SIG_ATAPI 0xEB140101u

#define BOUNCE_PAGES 16u /* 64 KiB, 128 sectors per command */
#define BOUNCE_SECTORS (BOUNCE_PAGES * PAGE_SIZE / ATA_SECTOR_SIZE)

typedef struct
{
    bool present;
    uint32_t port;
    uint32_t page; /* physical: command list 0x000, received FIS 0x400, command table 0x500 */
    bool lba48;
    bool atapi;
} sata_t;

static volatile uint8_t *hba;
static sata_t sata[ATA_SATA_DEVICES];
static uint32_t bounce; /* physical */

static uint32_t reg(uint32_t offset)
{
    return *(volatile uint32_t *)(hba + offset);
}

static void set_reg(uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(hba + offset) = value;
}

static uint32_t port_reg(uint32_t port, uint32_t offset)
{
    return reg(0x100u + port * 0x80u + offset);
}

static void set_port_reg(uint32_t port, uint32_t offset, uint32_t value)
{
    set_reg(0x100u + port * 0x80u + offset, value);
}

/* Waits until (read() & mask) == want, up to milliseconds; false on timeout. */
static bool wait_for(uint32_t port, uint32_t offset, uint32_t mask, uint32_t want, uint32_t milliseconds)
{
    uint32_t per_ms = timer_cycles_per_ms();
    uint64_t start = timer_cycles();
    for (uint32_t spins = 0;; ++spins)
    {
        uint32_t value = port == 0xFFFFFFFFu ? reg(offset) : port_reg(port, offset);
        if ((value & mask) == want)
            return true;
        if (per_ms)
        {
            if (timer_cycles() - start > (uint64_t)per_ms * milliseconds)
                return false;
        }
        else if (spins > milliseconds * 20000u)
            return false;
        __asm__ volatile("pause");
    }
}

static void copy(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    while (count--)
        *to++ = *from++;
}

static void zero(void *target, uint32_t count)
{
    uint8_t *to = target;
    while (count--)
        *to++ = 0;
}

static bool stop_port(uint32_t port)
{
    set_port_reg(port, PORT_CMD, port_reg(port, PORT_CMD) & ~CMD_ST);
    if (!wait_for(port, PORT_CMD, CMD_CR, 0, 500))
        return false;
    set_port_reg(port, PORT_CMD, port_reg(port, PORT_CMD) & ~CMD_FRE);
    return wait_for(port, PORT_CMD, CMD_FR, 0, 500);
}

static bool start_port(const sata_t *s)
{
    uint8_t *page = phys_to_virt(s->page);
    zero(page, PAGE_SIZE);
    set_port_reg(s->port, PORT_CLB, s->page);
    set_port_reg(s->port, PORT_CLBU, 0);
    set_port_reg(s->port, PORT_FB, s->page + 0x400u);
    set_port_reg(s->port, PORT_FBU, 0);
    set_port_reg(s->port, PORT_IE, 0);
    set_port_reg(s->port, PORT_SERR, 0xFFFFFFFFu);
    set_port_reg(s->port, PORT_IS, 0xFFFFFFFFu);
    set_port_reg(s->port, PORT_CMD, port_reg(s->port, PORT_CMD) | CMD_FRE);
    if (!wait_for(s->port, PORT_CMD, CMD_CR, 0, 500))
        return false;
    set_port_reg(s->port, PORT_CMD, port_reg(s->port, PORT_CMD) | CMD_ST);
    return true;
}

static const uint8_t *atapi_packet; /* the packet of the next PACKET command */
static uint32_t last_tfd;           /* task file of the last command: error in bits 8-15 */

/* One command: sectors of the bounce buffer (bytes 0 when there is no data). */
static bool command(const sata_t *s, uint8_t code, uint64_t lba, uint32_t sectors, uint32_t bytes, bool write)
{
    uint8_t *page = phys_to_virt(s->page);
    if (!wait_for(s->port, PORT_TFD, TFD_BSY | TFD_DRQ, 0, 2000))
        return false;
    set_port_reg(s->port, PORT_IS, 0xFFFFFFFFu);
    /* header 0 */
    uint32_t *header = (uint32_t *)page;
    header[0] = 5u | (write ? 0x40u : 0) | (bytes ? 1u << 16 : 0) | (code == 0xA0 ? 0x20u : 0);
    header[1] = 0;
    header[2] = s->page + 0x500u;
    header[3] = 0;
    /* the table: the command FIS, then one PRD */
    uint8_t *table = page + 0x500;
    zero(table, 0x80 + 16);
    uint8_t *fis = table;
    fis[0] = 0x27;
    fis[1] = 0x80;
    fis[2] = code;
    fis[4] = (uint8_t)lba;
    fis[5] = (uint8_t)(lba >> 8);
    fis[6] = (uint8_t)(lba >> 16);
    fis[7] = (uint8_t)(0x40u | (s->lba48 ? 0 : (lba >> 24) & 0xFu));
    fis[8] = (uint8_t)(lba >> 24);
    fis[9] = (uint8_t)(lba >> 32);
    fis[10] = (uint8_t)(lba >> 40);
    fis[12] = (uint8_t)sectors;
    fis[13] = (uint8_t)(sectors >> 8);
    if (code == 0xA0)
    {
        fis[3] = bytes ? 1 : 0; /* DMA */
        fis[5] = (uint8_t)bytes;
        fis[6] = (uint8_t)(bytes >> 8);
        fis[7] = 0;
        copy(table + 0x40, atapi_packet, 12);
    }
    if (bytes)
    {
        uint32_t *prd = (uint32_t *)(table + 0x80);
        prd[0] = bounce;
        prd[1] = 0;
        prd[2] = 0;
        prd[3] = bytes - 1;
    }
    __asm__ volatile("" ::: "memory");
    set_port_reg(s->port, PORT_CI, 1);
    bool done = wait_for(s->port, PORT_CI, 1, 0, 10000);
    uint32_t status = port_reg(s->port, PORT_IS);
    last_tfd = port_reg(s->port, PORT_TFD);
    if (!done || (status & IS_TFES) || (last_tfd & TFD_ERR))
    {
        /* recover the port for the next command */
        (void)stop_port(s->port);
        set_port_reg(s->port, PORT_SERR, 0xFFFFFFFFu);
        set_port_reg(s->port, PORT_IS, 0xFFFFFFFFu);
        set_port_reg(s->port, PORT_CMD, port_reg(s->port, PORT_CMD) | CMD_FRE);
        (void)wait_for(s->port, PORT_CMD, CMD_CR, 0, 500);
        set_port_reg(s->port, PORT_CMD, port_reg(s->port, PORT_CMD) | CMD_ST);
        return false;
    }
    return true;
}

static void identify_packet(unsigned slot, sata_t *s)
{
    if (!command(s, 0xA1, 0, 0, ATA_SECTOR_SIZE, false))
        return;
    const uint16_t *words = phys_to_virt(bounce);
    ata_device_t *device = ata_packet_slot(ATA_SATA_FIRST + slot);
    if (!device)
        return;
    for (unsigned i = 0; i < 20; ++i)
    {
        device->model[i * 2] = (char)(words[27 + i] >> 8);
        device->model[i * 2 + 1] = (char)words[27 + i];
    }
    device->model[40] = '\0';
    for (int i = 39; i >= 0 && device->model[i] == ' '; --i)
        device->model[i] = '\0';
    device->drive = (uint8_t)s->port;
    device->present = true;
    s->atapi = true;
    s->present = true;
}

static void identify(unsigned slot, sata_t *s)
{
    if (!command(s, 0xEC, 0, 0, ATA_SECTOR_SIZE, false))
        return;
    const uint16_t *words = phys_to_virt(bounce);
    ata_device_t *device = ata_device_slot(ATA_SATA_FIRST + slot);
    if (!device)
        return;
    for (unsigned i = 0; i < 20; ++i)
    {
        device->model[i * 2] = (char)(words[27 + i] >> 8);
        device->model[i * 2 + 1] = (char)words[27 + i];
    }
    device->model[40] = '\0';
    for (int i = 39; i >= 0 && device->model[i] == ' '; --i)
        device->model[i] = '\0';
    s->lba48 = (words[83] & (1u << 10)) != 0;
    uint32_t sectors = (uint32_t)words[60] | (uint32_t)words[61] << 16;
    if (s->lba48)
    {
        uint64_t large = (uint64_t)words[100] | (uint64_t)words[101] << 16 | (uint64_t)words[102] << 32 |
                         (uint64_t)words[103] << 48;
        sectors = large > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)large;
    }
    if (!sectors)
        return;
    device->sectors = sectors;
    device->io_base = 0;
    device->control_base = 0;
    device->drive = (uint8_t)s->port;
    device->present = true;
    s->present = true;
}

void ahci_init(void)
{
    const pci_device_t *controller = 0;
    for (unsigned i = 0; pci_get(i); ++i)
        if (pci_get(i)->class_code == 0x010601u)
        {
            controller = pci_get(i);
            break;
        }
    if (!controller)
        return;
    uint32_t base = controller->bars[5];
    if (!base || (base & 1u) || controller->sizes[5] < 0x180u)
        return;
    base &= ~0xFu;
    uint32_t page_base = base & ~(PAGE_SIZE - 1u);
    uint32_t size = controller->sizes[5] > REGISTERS_MAX ? REGISTERS_MAX : controller->sizes[5];
    uint32_t mapped = (base - page_base + size + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
    if (!vmm_map_device(REGISTERS_OFFSET, page_base, mapped))
        return;
    hba = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + REGISTERS_OFFSET + (base - page_base));
    bounce = pmm_alloc_run(BOUNCE_PAGES);
    if (!bounce)
    {
        hba = 0;
        return;
    }
    /* memory and DMA on, interrupts off (polled) */
    uint32_t command_register = pci_read(controller, PCI_COMMAND) & 0xFFFFu;
    pci_write(controller, PCI_COMMAND, (command_register | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER | 0x400u) &
                                           ~PCI_COMMAND_IO);
    set_reg(HBA_GHC, reg(HBA_GHC) | GHC_AHCI_ENABLE);
    set_reg(HBA_GHC, reg(HBA_GHC) | GHC_RESET);
    if (!wait_for(0xFFFFFFFFu, HBA_GHC, GHC_RESET, 0, 1000))
        return;
    set_reg(HBA_GHC, (reg(HBA_GHC) | GHC_AHCI_ENABLE) & ~0x2u);
    uint32_t implemented = reg(HBA_PI);
    unsigned found = 0;
    for (uint32_t port = 0; port < 32 && found < ATA_SATA_DEVICES; ++port)
    {
        if (!(implemented & (1u << port)))
            continue;
        if ((port_reg(port, PORT_SSTS) & 0xFu) != 3)
        {
            /* the link may still be coming up after the reset */
            if (!wait_for(port, PORT_SSTS, 0xFu, 3, 50))
                continue;
        }
        if (!stop_port(port))
            continue;
        sata_t *s = &sata[found];
        s->port = port;
        s->page = pmm_alloc();
        if (!s->page || !start_port(s))
            continue;
        uint32_t signature = port_reg(port, PORT_SIG);
        if (!wait_for(port, PORT_TFD, TFD_BSY | TFD_DRQ, 0, 3000) ||
            (signature != SIG_ATA && signature != SIG_ATAPI))
        {
            (void)stop_port(port);
            pmm_free(s->page);
            s->page = 0;
            continue;
        }
        if (signature == SIG_ATAPI)
            identify_packet(found, s);
        else
            identify(found, s);
        if (s->present)
            ++found;
        else
        {
            (void)stop_port(port);
            pmm_free(s->page);
            s->page = 0;
        }
    }
}

bool ahci_packet(unsigned disk, const uint8_t packet[12], uint8_t *buffer, uint32_t capacity, uint32_t *count,
                 uint8_t *error)
{
    *count = 0;
    *error = 0;
    if (disk >= ATA_SATA_DEVICES || !sata[disk].present || !sata[disk].atapi)
        return false;
    sata_t *s = &sata[disk];
    uint32_t bytes = capacity < BOUNCE_PAGES * PAGE_SIZE ? capacity : BOUNCE_PAGES * PAGE_SIZE;
    bytes &= ~1u;
    atapi_packet = packet;
    uint32_t *header = phys_to_virt(s->page);
    if (!command(s, 0xA0, 0, 0, bytes, false))
    {
        *error = (uint8_t)(last_tfd >> 8);
        if (!*error)
            *error = 1;
        return false;
    }
    uint32_t moved = header[1] < bytes ? header[1] : bytes;
    copy(buffer, phys_to_virt(bounce), moved);
    *count = moved;
    return true;
}

bool ahci_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step)
{
    if (disk >= ATA_SATA_DEVICES || !sata[disk].present || sata[disk].atapi)
        return false;
    sata_t *s = &sata[disk];
    uint8_t *data = phys_to_virt(bounce);
    while (count)
    {
        uint32_t part = count < BOUNCE_SECTORS ? count : BOUNCE_SECTORS;
        if (!s->lba48 && (lba + part > 0x0FFFFFFFu || part > 256))
            return false;
        uint32_t bytes = part * ATA_SECTOR_SIZE;
        if (write)
        {
            for (uint32_t i = 0; i < part; ++i)
                copy(data + i * ATA_SECTOR_SIZE, buffer + i * step, ATA_SECTOR_SIZE);
        }
        uint8_t code = write ? (s->lba48 ? 0x35 : 0xCA) : (s->lba48 ? 0x25 : 0xC8);
        if (!command(s, code, lba, part == 65536 ? 0 : part, bytes, write))
            return false;
        if (!write)
            copy(buffer, data, bytes);
        buffer += write ? part * step : bytes;
        lba += part;
        count -= part;
    }
    return true;
}

bool ahci_flush(unsigned disk)
{
    if (disk >= ATA_SATA_DEVICES || !sata[disk].present || sata[disk].atapi)
        return false;
    return command(&sata[disk], sata[disk].lba48 ? 0xEA : 0xE7, 0, 0, 0, false);
}
