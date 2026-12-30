#include "ata.h"
#include "bootscreen.h"
#include "console.h"
#include "diskcache.h"
#include "io.h"
#include "pci.h"
#include "process.h"
#include "timer.h"

#define ATA_SR_BSY 0x80
#define ATA_SR_DRQ 0x08
#define ATA_SR_ERR 0x01
#define ATA_SR_DF 0x20
#define ATA_TIMEOUT 1000000u
/* Drives get this long for a command and twice as long for a transfer or a flush, measured by
   the time stamp counter once it is calibrated. Counted polls alone ended too early when the
   disk of an emulator was slow to write (a flush waits for the host's own disk). */
#define ATA_WAIT_MS 15000u

/* The end of a wait of ms milliseconds, or 0 before the time stamp counter is calibrated */
static uint64_t wait_until(uint32_t ms)
{
    uint32_t per_ms = timer_cycles_per_ms();
    return per_ms ? timer_cycles() + (uint64_t)per_ms * ms : 0;
}

/* Whether a wait ends at poll i: by time when it has an end, else after polls of them */
static bool wait_over(uint64_t until, uint32_t i, uint32_t polls)
{
    if (!until)
        return i >= polls;
    return (i & 255u) == 255u && timer_cycles() > until;
}

static ata_device_t devices[ATA_MAX_DEVICES];
/* IDE disks: 48-bit addresses (disks above 128 GiB) and DMA through the controller's bus
   master; ata_device_t stays as programs know it, so these live here. */
static bool lba48[ATA_IDE_DEVICES];
static bool dma_usable[ATA_IDE_DEVICES];
static ata_device_t packet_devices[ATA_MAX_DEVICES];
/* The RAM disk: a disk image the boot loader loaded */
static uint8_t *ram_bytes;
static uint32_t sectors_read;
static uint32_t sectors_written;

/* Transfers count for the whole system and for the process they were made for. */
static void count_transfer(uint32_t count, bool write)
{
    *(write ? &sectors_written : &sectors_read) += count;
    if (process_current)
        *(write ? &process_current->disk_written_sectors : &process_current->disk_read_sectors) += count;
}

void ata_counters(uint32_t *read, uint32_t *written)
{
    *read = sectors_read;
    *written = sectors_written;
}

static void io_delay(uint16_t control)
{
    for (unsigned i = 0; i < 4; ++i)
        (void)inb(control);
}

static bool wait_for_drq(uint16_t base)
{
    uint64_t until = wait_until(ATA_WAIT_MS);
    for (uint32_t i = 0; !wait_over(until, i, ATA_TIMEOUT); ++i)
    {
        uint8_t status = inb(base + 7);
        if (status == 0 || status == 0xFF || (status & (ATA_SR_ERR | ATA_SR_DF)))
            return false;
        if (!(status & ATA_SR_BSY) && (status & ATA_SR_DRQ))
            return true;
    }
    return false;
}

static bool wait_not_busy(uint16_t base)
{
    uint64_t until = wait_until(2u * ATA_WAIT_MS);
    for (uint32_t i = 0; !wait_over(until, i, ATA_TIMEOUT); ++i)
    {
        uint8_t status = inb(base + 7);
        if (status == 0 || status == 0xFF || (status & (ATA_SR_ERR | ATA_SR_DF)))
            return false;
        if (!(status & ATA_SR_BSY))
            return true;
    }
    return false;
}

static void read_model(const uint16_t words[256], char model[41])
{
    for (unsigned i = 0; i < 20; ++i)
    {
        model[2 * i] = (char)(words[27 + i] >> 8);
        model[2 * i + 1] = (char)words[27 + i];
    }
    model[40] = '\0';
    for (int i = 39; i >= 0 && model[i] == ' '; --i)
        model[i] = '\0';
}

/* IDENTIFY PACKET DEVICE, for its model */
static void identify_packet(unsigned index)
{
    ata_device_t *device = &packet_devices[index];
    *device = devices[index];
    uint16_t base = device->io_base;
    outb(base + 6, (uint8_t)(0xA0 | (device->drive << 4)));
    io_delay(device->control_base);
    outb(base + 7, 0xA1);
    io_delay(device->control_base);
    if (!wait_for_drq(base))
        return;
    uint16_t words[256];
    for (unsigned i = 0; i < 256; ++i)
        words[i] = inw(base);
    read_model(words, device->model);
    device->present = true;
}

static void identify(unsigned index)
{
    ata_device_t *device = &devices[index];
    device->io_base = index < 2 ? 0x1F0 : 0x170;
    device->control_base = index < 2 ? 0x3F6 : 0x376;
    device->drive = (uint8_t)(index & 1);
    uint16_t base = device->io_base;
    outb(device->control_base, 2); /* Disable device IRQs: no IDT yet. */
    outb(base + 6, (uint8_t)(0xA0 | (device->drive << 4)));
    io_delay(device->control_base);
    outb(base + 2, 0);
    outb(base + 3, 0);
    outb(base + 4, 0);
    outb(base + 5, 0);
    outb(base + 7, 0xEC); /* IDENTIFY DEVICE */
    if (inb(base + 7) == 0)
        return;
    for (uint32_t i = 0; i < ATA_TIMEOUT; ++i)
    {
        uint8_t status = inb(base + 7);
        if (status == 0xFF || status == 0)
            return;
        if (!(status & ATA_SR_BSY))
            break;
        if (i == ATA_TIMEOUT - 1)
            return;
    }
    /* ATAPI devices return a nonzero signature in LBA mid/high. */
    if (inb(base + 4) == 0x14 && inb(base + 5) == 0xEB)
    {
        identify_packet(index);
        return;
    }
    if (inb(base + 4) || inb(base + 5) || !wait_for_drq(base))
        return;

    uint16_t words[256];
    for (unsigned i = 0; i < 256; ++i)
        words[i] = inw(base);
    if (!(words[49] & (1u << 9)))
        return; /* LBA required. */
    uint32_t sectors = (uint32_t)words[60] | ((uint32_t)words[61] << 16);
    /* word 83 bit 10: the 48-bit command set; words 100-103 then count the sectors. Sector
       numbers are 32 bits here, so a disk shows at most 2 TiB. */
    lba48[index] = (words[83] & (1u << 10)) != 0;
    if (lba48[index])
    {
        uint64_t large = (uint64_t)words[100] | (uint64_t)words[101] << 16 | (uint64_t)words[102] << 32 |
                         (uint64_t)words[103] << 48;
        if (large > sectors)
            sectors = large > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)large;
    }
    else if (sectors > 0x10000000u)
        sectors = 0x10000000u;
    if (!sectors)
        return;
    device->sectors = sectors;
    dma_usable[index] = (words[49] & (1u << 8)) != 0; /* DMA supported */
    read_model(words, device->model);
    device->present = true;
}

static void bus_master_init(void);

void ata_init(void)
{
    for (unsigned i = 0; i < ATA_IDE_DEVICES; ++i)
        identify(i);
    bus_master_init();
    ahci_init();
    nvme_init();
}

const ata_device_t *ata_get_device(unsigned index)
{
    return index < ATA_MAX_DEVICES ? &devices[index] : 0;
}

const ata_device_t *ata_packet_device(unsigned index)
{
    return index < ATA_MAX_DEVICES ? &packet_devices[index] : 0;
}

/* Status once the drive is no longer busy, or 0 when it does not get there */
static uint8_t settled(uint16_t base)
{
    uint64_t until = wait_until(2u * ATA_WAIT_MS);
    for (uint32_t i = 0; !wait_over(until, i, 20u * ATA_TIMEOUT); ++i)
    {
        uint8_t status = inb(base + 7);
        if (status == 0xFF)
            return 0;
        if (!(status & ATA_SR_BSY))
            return status;
    }
    return 0;
}

bool ata_packet(unsigned index, const uint8_t packet[12], uint8_t *buffer, uint32_t capacity,
                uint32_t *count, uint8_t *error)
{
    *count = 0;
    *error = 0;
    ata_device_t *device = index < ATA_MAX_DEVICES ? &packet_devices[index] : 0;
    if (!device || !device->present)
        return false;
    if (index >= ATA_SATA_FIRST && index < ATA_SATA_FIRST + ATA_SATA_DEVICES)
    {
        if (!ahci_packet(index - ATA_SATA_FIRST, packet, buffer, capacity, count, error))
        {
            if (packet[0] == 0x00 && *error >> 4 == 2)
                device->sectors = 0;
            return false;
        }
        count_transfer(*count / ATA_SECTOR_SIZE, false);
        if (packet[0] == 0x25 && *count >= 8)
        {
            uint32_t last = (uint32_t)buffer[0] << 24 | (uint32_t)buffer[1] << 16 | (uint32_t)buffer[2] << 8 | buffer[3];
            uint32_t block = (uint32_t)buffer[4] << 24 | (uint32_t)buffer[5] << 16 | (uint32_t)buffer[6] << 8 | buffer[7];
            device->sectors = block >= 512 && last < 0x00FFFFFFu ? (last + 1) * (block / 512) : 0;
        }
        return true;
    }
    uint16_t base = device->io_base;
    outb(device->control_base, 2);
    outb(base + 6, (uint8_t)(0xA0 | (device->drive << 4)));
    io_delay(device->control_base);
    if (!settled(base))
        return false;
    /* PIO, and the most the drive may hand over at once */
    uint32_t limit = capacity < 0xF800u ? capacity : 0xF800u;
    outb(base + 1, 0);
    outb(base + 4, (uint8_t)limit);
    outb(base + 5, (uint8_t)(limit >> 8));
    outb(base + 7, 0xA0); /* PACKET */
    io_delay(device->control_base);
    uint8_t status = settled(base);
    if (!status || (status & ATA_SR_ERR) || !(status & ATA_SR_DRQ))
    {
        *error = status & ATA_SR_ERR ? inb(base + 1) : 0;
        return false;
    }
    for (unsigned i = 0; i < 6; ++i)
        outw(base, (uint16_t)(packet[2 * i] | packet[2 * i + 1] << 8));
    for (;;)
    {
        io_delay(device->control_base);
        status = settled(base);
        if (!status)
            return false;
        if (status & ATA_SR_ERR)
        {
            *error = inb(base + 1);
            if (!*error)
                *error = 0x01;
            if (packet[0] == 0x00 && *error >> 4 == 2) /* TEST UNIT READY: NOT READY, no disc */
                device->sectors = 0;
            return false;
        }
        if (!(status & ATA_SR_DRQ))
            break;
        uint32_t bytes = (uint32_t)inb(base + 4) | (uint32_t)inb(base + 5) << 8;
        for (uint32_t i = 0; i < bytes; i += 2)
        {
            uint16_t word = inw(base);
            if (*count + 1 < capacity)
            {
                buffer[*count] = (uint8_t)word;
                buffer[*count + 1] = (uint8_t)(word >> 8);
                *count += 2;
            }
            else if (*count < capacity)
                buffer[(*count)++] = (uint8_t)word;
        }
    }
    count_transfer(*count / ATA_SECTOR_SIZE, false);
    /* READ CAPACITY tells the size of the disc in the drive */
    if (packet[0] == 0x25 && *count >= 8)
    {
        uint32_t last = (uint32_t)buffer[0] << 24 | (uint32_t)buffer[1] << 16 | (uint32_t)buffer[2] << 8 | buffer[3];
        uint32_t block = (uint32_t)buffer[4] << 24 | (uint32_t)buffer[5] << 16 | (uint32_t)buffer[6] << 8 | buffer[7];
        device->sectors = block >= 512 && last < 0x00FFFFFFu ? (last + 1) * (block / 512) : 0;
    }
    return true;
}

/* One READ SECTORS or WRITE SECTORS command moves at most 256 sectors (a count of 0). */
#define ATA_MAX_COUNT 256u

static const ata_device_t *usable(unsigned index, uint32_t lba, uint32_t count);
static bool ide_read_sectors(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer);
static bool ide_write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer);
static bool ide_fill_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t block[ATA_SECTOR_SIZE]);
static bool ide_flush(unsigned index);

/* ---- The disk layer: IDE disks 0-3, SATA disks of AHCI controllers 4-8, the RAM disk 9 ---- */

void ata_set_ram_disk(void *bytes, uint32_t size)
{
    ata_device_t *device = &devices[ATA_RAM_DISK];
    ram_bytes = bytes;
    device->sectors = size / ATA_SECTOR_SIZE;
    device->present = device->sectors != 0;
    const char *model = "RAM disk";
    for (unsigned i = 0; model[i]; ++i)
        device->model[i] = model[i];
}

int ata_ram_disk(void)
{
    return devices[ATA_RAM_DISK].present ? (int)ATA_RAM_DISK : -1;
}

ata_device_t *ata_device_slot(unsigned index)
{
    return index < ATA_MAX_DEVICES ? &devices[index] : 0;
}

ata_device_t *ata_packet_slot(unsigned index)
{
    return index < ATA_MAX_DEVICES ? &packet_devices[index] : 0;
}

static void ram_copy(uint8_t *to, const uint8_t *from, uint32_t count)
{
    uintptr_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
}

static bool read_device(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer);

/* Reads go through the disk cache (diskcache.h); writes go to the disk and update it. */
bool ata_read_sectors(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    if (!usable(index, lba, count) || !buffer)
        return false;
    if (diskcache_read(index, lba, count, buffer))
        return true;
    uint32_t generation = diskcache_generation();
    if (!read_device(index, lba, count, buffer))
        return false;
    diskcache_fill(generation, index, lba, count, buffer);
    return true;
}

static bool read_device(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    if (index == ATA_RAM_DISK)
    {
        count_transfer(count, false);
        ram_copy(buffer, ram_bytes + (uint64_t)lba * ATA_SECTOR_SIZE, count * ATA_SECTOR_SIZE);
        return true;
    }
    if (index >= ATA_USB_FIRST)
    {
        count_transfer(count, false);
        return usb_disk_transfer(index - ATA_USB_FIRST, lba, count, buffer, false, ATA_SECTOR_SIZE);
    }
    if (index >= ATA_NVME_FIRST)
    {
        count_transfer(count, false);
        return nvme_transfer(index - ATA_NVME_FIRST, lba, count, buffer, false, ATA_SECTOR_SIZE);
    }
    if (index >= ATA_IDE_DEVICES)
    {
        count_transfer(count, false);
        return ahci_transfer(index - ATA_IDE_DEVICES, lba, count, buffer, false, ATA_SECTOR_SIZE);
    }
    return ide_read_sectors(index, lba, count, buffer);
}

static bool write_device(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step);

static bool any_write(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step)
{
    if (!usable(index, lba, count) || !buffer)
        return false;
    bool ok = write_device(index, lba, count, buffer, step);
    diskcache_wrote(index, lba, count, buffer, step, ok);
    return ok;
}

static bool write_device(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step)
{
    if (index == ATA_RAM_DISK)
    {
        count_transfer(count, true);
        for (uint32_t i = 0; i < count; ++i)
            ram_copy(ram_bytes + (uint64_t)(lba + i) * ATA_SECTOR_SIZE, buffer + i * step, ATA_SECTOR_SIZE);
        return true;
    }
    if (index >= ATA_USB_FIRST)
    {
        count_transfer(count, true);
        return usb_disk_transfer(index - ATA_USB_FIRST, lba, count, (uint8_t *)buffer, true, step);
    }
    if (index >= ATA_NVME_FIRST)
    {
        count_transfer(count, true);
        return nvme_transfer(index - ATA_NVME_FIRST, lba, count, (uint8_t *)buffer, true, step);
    }
    if (index >= ATA_IDE_DEVICES)
    {
        count_transfer(count, true);
        return ahci_transfer(index - ATA_IDE_DEVICES, lba, count, (uint8_t *)buffer, true, step);
    }
    return step ? ide_write_sectors(index, lba, count, buffer) : ide_fill_sectors(index, lba, count, buffer);
}

bool ata_write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer)
{
    return any_write(index, lba, count, buffer, ATA_SECTOR_SIZE);
}

bool ata_fill_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t block[ATA_SECTOR_SIZE])
{
    return any_write(index, lba, count, block, 0);
}

bool ata_read_sector(unsigned index, uint32_t lba, uint8_t buffer[ATA_SECTOR_SIZE])
{
    return ata_read_sectors(index, lba, 1, buffer);
}

bool ata_write_sector(unsigned index, uint32_t lba, const uint8_t buffer[ATA_SECTOR_SIZE])
{
    return any_write(index, lba, 1, buffer, ATA_SECTOR_SIZE);
}

bool ata_flush(unsigned index)
{
    const ata_device_t *device = ata_get_device(index);
    if (!device || !device->present)
        return false;
    if (index == ATA_RAM_DISK)
        return true;
    if (index >= ATA_USB_FIRST)
        return usb_disk_flush(index - ATA_USB_FIRST);
    if (index >= ATA_NVME_FIRST)
        return nvme_flush(index - ATA_NVME_FIRST);
    if (index >= ATA_IDE_DEVICES)
        return ahci_flush(index - ATA_IDE_DEVICES);
    return ide_flush(index);
}

static const ata_device_t *usable(unsigned index, uint32_t lba, uint32_t count)
{
    const ata_device_t *device = ata_get_device(index);
    if (!device || !device->present || !count || lba >= device->sectors || count > device->sectors - lba)
        return 0;
    return device;
}

/* LBA28: sectors below 2^28 (128 GiB), up to 256 at once (a count of 0) */
static void command(const ata_device_t *device, uint32_t lba, uint32_t count, uint8_t code)
{
    uint16_t base = device->io_base;
    outb(device->control_base, 2);
    outb(base + 6, (uint8_t)(0xE0 | (device->drive << 4) | ((lba >> 24) & 0x0F)));
    io_delay(device->control_base);
    outb(base + 1, 0);
    outb(base + 2, (uint8_t)count); /* 256 is sent as 0 */
    outb(base + 3, (uint8_t)lba);
    outb(base + 4, (uint8_t)(lba >> 8));
    outb(base + 5, (uint8_t)(lba >> 16));
    outb(base + 7, code);
}

/* LBA48: each register takes its high byte first, then its low byte; up to 65536 sectors */
static void command48(const ata_device_t *device, uint32_t lba, uint32_t count, uint8_t code)
{
    uint16_t base = device->io_base;
    outb(device->control_base, 2);
    outb(base + 6, (uint8_t)(0x40 | (device->drive << 4)));
    io_delay(device->control_base);
    outb(base + 1, 0);
    outb(base + 2, (uint8_t)(count >> 8));
    outb(base + 3, (uint8_t)(lba >> 24));
    outb(base + 4, 0);
    outb(base + 5, 0);
    outb(base + 1, 0);
    outb(base + 2, (uint8_t)count);
    outb(base + 3, (uint8_t)lba);
    outb(base + 4, (uint8_t)(lba >> 8));
    outb(base + 5, (uint8_t)(lba >> 16));
    outb(base + 7, code);
}

/* A transfer of part sectors from lba: LBA48 when the end lies past LBA28's reach */
static bool needs48(uint32_t lba, uint32_t part)
{
    return lba + part > 0x0FFFFFFFu;
}

/* ---- DMA (bus master IDE, PCI class 01:01, the ports of BAR 4) ----
   The controller reads a table of physical regions (PRD) and moves the sectors itself, so the
   processor no longer copies each word through a port. Like AHCI it works on a bounce buffer
   of the kernel: 128 KiB in the kernel image, physically contiguous, below 4 GiB and 64 KiB
   aligned so no region crosses a 64 KiB boundary. The drive's interrupt stays off (nIEN); the
   kernel waits until the bus master is no longer active. A drive that fails a DMA transfer
   goes back to PIO for good. */
#define BM_COMMAND 0u
#define BM_STATUS 2u
#define BM_TABLE 4u
#define BM_START 0x01u
#define BM_TO_MEMORY 0x08u
#define BM_ACTIVE 0x01u
#define BM_ERROR 0x02u
#define BM_INTERRUPT 0x04u
#define DMA_BYTES (128u * 1024u)
#define DMA_SECTORS (DMA_BYTES / ATA_SECTOR_SIZE)

typedef struct __attribute__((packed))
{
    uint32_t address;
    uint16_t bytes; /* 0: 64 KiB */
    uint16_t flags; /* bit 15: the last region */
} prd_t;

static uint8_t dma_buffer[DMA_BYTES] __attribute__((aligned(65536)));
static prd_t dma_table[2] __attribute__((aligned(64)));
static uint16_t bus_master; /* ports of the primary channel; the secondary's are 8 later */
static uint32_t dma_transfers;

static void bus_master_init(void)
{
    if (boot_option("pio"))
    {
        for (unsigned i = 0; i < ATA_IDE_DEVICES; ++i)
            dma_usable[i] = false;
        return;
    }
    for (unsigned i = 0; pci_get(i); ++i)
    {
        const pci_device_t *pci = pci_get(i);
        /* class 01:01, interface bit 7: bus master; both channels at the usual ports */
        if ((pci->class_code >> 8) != 0x0101u || !(pci->class_code & 0x80u) || (pci->class_code & 0x05u))
            continue;
        uint32_t bar = pci->bars[4];
        if (!(bar & 1u) || !(bar & ~3u))
            continue;
        uint32_t command_register = pci_read(pci, PCI_COMMAND) & 0xFFFFu;
        pci_write(pci, PCI_COMMAND, command_register | PCI_COMMAND_IO | PCI_COMMAND_MASTER);
        bus_master = (uint16_t)(bar & ~3u);
        for (unsigned disk = 0; disk < ATA_IDE_DEVICES; ++disk)
            if (ata_dma_active(disk))
            {
                console_print("IDE disks: DMA (bus master)\n");
                break;
            }
        return;
    }
    for (unsigned i = 0; i < ATA_IDE_DEVICES; ++i)
        dma_usable[i] = false;
}

bool ata_dma_active(unsigned index)
{
    return index < ATA_IDE_DEVICES && bus_master && dma_usable[index] && devices[index].present;
}

uint32_t ata_dma_transfers(void)
{
    return dma_transfers;
}

/* Moves count sectors (at most DMA_SECTORS) between the drive and dma_buffer. */
static bool dma_transfer(unsigned index, uint32_t lba, uint32_t count, bool write)
{
    const ata_device_t *device = &devices[index];
    uint16_t base = device->io_base;
    uint16_t master = (uint16_t)(bus_master + (base == 0x170 ? 8u : 0u));
    uint32_t bytes = count * ATA_SECTOR_SIZE;
    uint32_t first = bytes < 65536u ? bytes : 65536u;
    dma_table[0] = (prd_t){(uint32_t)(uintptr_t)dma_buffer, (uint16_t)first, bytes > 65536u ? 0u : 0x8000u};
    if (bytes > 65536u)
        dma_table[1] = (prd_t){(uint32_t)(uintptr_t)dma_buffer + 65536u, (uint16_t)(bytes - 65536u), 0x8000u};
    uint8_t direction = write ? 0 : BM_TO_MEMORY;
    outb(master + BM_COMMAND, 0);
    outl(master + BM_TABLE, (uint32_t)(uintptr_t)dma_table);
    outb(master + BM_STATUS, (uint8_t)(inb(master + BM_STATUS) | BM_ERROR | BM_INTERRUPT)); /* clear */
    outb(master + BM_COMMAND, direction);
    if (lba48[index])
        command48(device, lba, count, write ? 0x35 : 0x25); /* WRITE/READ DMA EXT */
    else
        command(device, lba, count, write ? 0xCA : 0xC8); /* WRITE/READ DMA */
    __asm__ volatile("" ::: "memory");
    outb(master + BM_COMMAND, direction | BM_START);
    bool done = false;
    uint8_t status = 0, state = 0;
    uint64_t until = wait_until(2u * ATA_WAIT_MS);
    for (uint32_t i = 0; !wait_over(until, i, 20u * ATA_TIMEOUT); ++i)
    {
        state = inb(master + BM_STATUS);
        status = inb(base + 7);
        if ((state & BM_ERROR) || status == 0xFF || (status & (ATA_SR_ERR | ATA_SR_DF)))
            break;
        if (!(state & BM_ACTIVE) && !(status & (ATA_SR_BSY | ATA_SR_DRQ)))
        {
            done = true;
            break;
        }
    }
    outb(master + BM_COMMAND, direction); /* stop */
    outb(master + BM_STATUS, (uint8_t)(inb(master + BM_STATUS) | BM_ERROR | BM_INTERRUPT));
    __asm__ volatile("" ::: "memory");
    if (done)
        ++dma_transfers;
    return done;
}

static void dma_failed(unsigned index)
{
    dma_usable[index] = false;
    console_print("ATA: DMA failed on disk ");
    console_print_u32(index);
    console_print("; it goes on with PIO.\n");
    /* a drive left halfway through a command: a software reset of its channel */
    const ata_device_t *device = &devices[index];
    outb(device->control_base, 6);
    io_delay(device->control_base);
    outb(device->control_base, 2);
    (void)settled(device->io_base);
}

static void bytes_copy(uint8_t *to, const uint8_t *from, uint32_t count)
{
    uintptr_t n = count; /* rep counts with the whole of rcx */
    __asm__ volatile("rep movsb" : "+D"(to), "+S"(from), "+c"(n) : : "memory");
}

static bool pio_read(const ata_device_t *device, unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    uint16_t base = device->io_base;
    while (count)
    {
        uint32_t part = count < ATA_MAX_COUNT ? count : ATA_MAX_COUNT;
        if (lba48[index] && needs48(lba, part))
            command48(device, lba, part, 0x24); /* READ SECTORS EXT */
        else
            command(device, lba, part, 0x20); /* READ SECTORS, PIO, LBA28. */
        for (uint32_t i = 0; i < part; ++i)
        {
            if (!wait_for_drq(base))
                return false;
            insl(base, buffer, ATA_SECTOR_SIZE / 4);
            buffer += ATA_SECTOR_SIZE;
        }
        io_delay(device->control_base);
        lba += part;
        count -= part;
    }
    return true;
}

static bool ide_read_sectors(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    const ata_device_t *device = usable(index, lba, count);
    if (!device || !buffer)
        return false;
    count_transfer(count, false);
    while (count && ata_dma_active(index))
    {
        uint32_t part = count < DMA_SECTORS ? count : DMA_SECTORS;
        if (!lba48[index] && needs48(lba, part))
            break;
        if (!dma_transfer(index, lba, part, false))
        {
            dma_failed(index);
            break;
        }
        bytes_copy(buffer, dma_buffer, part * ATA_SECTOR_SIZE);
        buffer += part * ATA_SECTOR_SIZE;
        lba += part;
        count -= part;
    }
    return !count || pio_read(device, index, lba, count, buffer);
}

/* Sends count sectors; with step 0 the same sector is sent every time. */
static bool pio_write(const ata_device_t *device, unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer,
                      uint32_t step)
{
    uint16_t base = device->io_base;
    while (count)
    {
        uint32_t part = count < ATA_MAX_COUNT ? count : ATA_MAX_COUNT;
        if (lba48[index] && needs48(lba, part))
            command48(device, lba, part, 0x34); /* WRITE SECTORS EXT */
        else
            command(device, lba, part, 0x30); /* WRITE SECTORS, PIO, LBA28. */
        for (uint32_t i = 0; i < part; ++i)
        {
            if (!wait_for_drq(base))
                return false;
            outsl(base, buffer, ATA_SECTOR_SIZE / 4);
            buffer += step;
        }
        if (!wait_not_busy(base))
            return false;
        lba += part;
        count -= part;
    }
    return true;
}

static bool write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step)
{
    const ata_device_t *device = usable(index, lba, count);
    if (!device || !buffer)
        return false;
    count_transfer(count, true);
    while (count && ata_dma_active(index))
    {
        uint32_t part = count < DMA_SECTORS ? count : DMA_SECTORS;
        if (!lba48[index] && needs48(lba, part))
            break;
        for (uint32_t i = 0; i < part; ++i)
            bytes_copy(dma_buffer + i * ATA_SECTOR_SIZE, buffer + i * step, ATA_SECTOR_SIZE);
        if (!dma_transfer(index, lba, part, true))
        {
            dma_failed(index);
            break;
        }
        buffer += part * step;
        lba += part;
        count -= part;
    }
    return !count || pio_write(device, index, lba, count, buffer, step);
}

static bool ide_write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer)
{
    return write_sectors(index, lba, count, buffer, ATA_SECTOR_SIZE);
}

static bool ide_fill_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t block[ATA_SECTOR_SIZE])
{
    return write_sectors(index, lba, count, block, 0);
}

/* Asks the drive to put everything from its write cache on the disk. */
static bool ide_flush(unsigned index)
{
    const ata_device_t *device = ata_get_device(index);
    if (!device || !device->present)
        return false;
    uint16_t base = device->io_base;
    outb(device->control_base, 2);
    outb(base + 6, (uint8_t)(0xE0 | (device->drive << 4)));
    io_delay(device->control_base);
    outb(base + 7, index < ATA_IDE_DEVICES && lba48[index] ? 0xEA : 0xE7); /* FLUSH CACHE (EXT) */
    io_delay(device->control_base);
    return wait_not_busy(base);
}
