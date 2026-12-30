#include "ata.h"
#include "diskcache.h"
#include "driver_api.h"
#include "ehci.h"
#include "scheduler.h"
#include "uhci.h"
#include "vfs.h"
#include "xhci.h"

/* USB disks: mass storage devices of the bulk-only transport with SCSI commands. The USB
   driver finds and configures them and gives the kernel their bulk endpoints
   (DRIVER_DEVICE_USB_STORAGE); from then on the kernel talks to them itself, on the xHCI or
   UHCI controller it owns, so file systems read them like any other disk. On UHCI the device
   runs at full speed (12 Mbit/s). Only 512-byte blocks and the first logical
   unit. */

#define CHUNK_SECTORS (DRIVER_USB_BULK_LIMIT / ATA_SECTOR_SIZE)
#define FILL_SECTORS 8u
#define CBW_SIGNATURE 0x43425355u /* "USBC" */
#define CSW_SIGNATURE 0x53425355u /* "USBS" */

typedef struct
{
    bool used;
    bool gone; /* unplugged: every request fails at once */
    bool busy;
    driver_usb_storage_t usb;
    uint32_t tag;
} usb_disk_t;

static usb_disk_t disks[ATA_USB_DEVICES];
static uint8_t block[36 + 13];
static uint8_t fill[FILL_SECTORS * ATA_SECTOR_SIZE];

static void lock(usb_disk_t *d)
{
    while (d->busy)
        scheduler_block(&d->busy, 0);
    d->busy = true;
}

static void unlock(usb_disk_t *d)
{
    d->busy = false;
    scheduler_wake(&d->busy);
}

static void put32(uint8_t *at, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        at[i] = (uint8_t)(value >> (8 * i));
}

static uint32_t get32(const uint8_t *at)
{
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static uint32_t big32(const uint8_t *at)
{
    return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3];
}

/* One bulk transfer; returns 0 or DRIVER_USB_ERROR_*. */
static uint32_t bulk(usb_disk_t *d, bool in, uint8_t *data, uint32_t length, uint32_t *moved)
{
    driver_usb_bulk_t request = {.bus = d->usb.bus,
                                 .address = d->usb.address,
                                 .endpoint = in ? (uint8_t)(d->usb.endpoint_in | 0x80u) : d->usb.endpoint_out,
                                 .flags = d->usb.flags,
                                 .max_packet = in ? d->usb.max_in : d->usb.max_out,
                                 .length = length};
    uint32_t result[4] = {0, 0, 0, 0};
    int32_t status = d->gone                          ? -1
                     : d->usb.bus >= EHCI_BUS_FIRST ? ehci_bulk(&request, data, result)
                     : d->usb.bus >= XHCI_BUS_FIRST ? xhci_bulk(&request, data, result)
                                                    : uhci_bulk(&request, data, result);
    if (status != 0)
        return DRIVER_USB_ERROR_OTHER;
    if (moved)
        *moved = result[0];
    return result[1];
}

static bool request(usb_disk_t *d, uint8_t type, uint8_t number, uint16_t value, uint16_t index)
{
    driver_usb_control_t control = {.bus = d->usb.bus,
                                    .address = d->usb.address,
                                    .flags = d->usb.flags,
                                    .max_packet = 64,
                                    .setup = {type, number, (uint8_t)value, (uint8_t)(value >> 8),
                                              (uint8_t)index, (uint8_t)(index >> 8), 0, 0}};
    uint32_t result[4] = {0, 0, 0, 0};
    if (d->gone)
        return false;
    int32_t status = d->usb.bus >= EHCI_BUS_FIRST ? ehci_control(&control, 0, result)
                     : d->usb.bus >= XHCI_BUS_FIRST ? xhci_control(&control, 0, result)
                                                    : uhci_control(&control, 0, result);
    return status == 0 && !result[1];
}

static void clear_halt(usb_disk_t *d, bool in)
{
    uint8_t endpoint = in ? (uint8_t)(d->usb.endpoint_in | 0x80u) : d->usb.endpoint_out;
    (void)request(d, 0x02, 1, 0, endpoint); /* CLEAR_FEATURE ENDPOINT_HALT */
}

/* After a phase error: the device starts over (bulk-only mass storage reset). */
static void reset_recovery(usb_disk_t *d)
{
    (void)request(d, 0x21, 0xFF, 0, d->usb.interface);
    clear_halt(d, true);
    clear_halt(d, false);
}

/* A SCSI command with its data; true when the device says it went well. */
static bool scsi(usb_disk_t *d, const uint8_t *command, uint8_t size, uint8_t *data, uint32_t length, bool in)
{
    uint8_t *cbw = block;
    for (unsigned i = 0; i < 31; ++i)
        cbw[i] = 0;
    put32(cbw, CBW_SIGNATURE);
    put32(cbw + 4, ++d->tag);
    put32(cbw + 8, length);
    cbw[12] = in ? 0x80 : 0;
    cbw[14] = size;
    for (unsigned i = 0; i < size; ++i)
        cbw[15 + i] = command[i];
    uint32_t error = bulk(d, false, cbw, 31, 0);
    if (error)
    {
        if (error == DRIVER_USB_ERROR_STALL)
            reset_recovery(d);
        return false;
    }
    uint32_t moved = 0;
    if (length)
    {
        error = bulk(d, in, data, length, &moved);
        if (error == DRIVER_USB_ERROR_STALL)
            clear_halt(d, in);
        else if (error)
        {
            reset_recovery(d);
            return false;
        }
    }
    uint8_t *csw = block + 36;
    uint32_t got = 0;
    error = bulk(d, true, csw, 13, &got);
    if (error == DRIVER_USB_ERROR_STALL)
    {
        clear_halt(d, true);
        error = bulk(d, true, csw, 13, &got);
    }
    if (error || got != 13 || get32(csw) != CSW_SIGNATURE || get32(csw + 4) != d->tag || csw[12] == 2)
    {
        reset_recovery(d);
        return false;
    }
    return csw[12] == 0 && (!length || moved == length || error == 0) && get32(csw + 8) == 0;
}

static void request_sense(usb_disk_t *d)
{
    static uint8_t sense[18];
    const uint8_t command[6] = {0x03, 0, 0, 0, sizeof(sense), 0};
    (void)scsi(d, command, 6, sense, sizeof(sense), true);
}

static bool transfer(usb_disk_t *d, uint32_t lba, uint32_t count, uint8_t *data, bool write)
{
    uint8_t command[10] = {write ? 0x2A : 0x28, 0, (uint8_t)(lba >> 24), (uint8_t)(lba >> 16),
                           (uint8_t)(lba >> 8), (uint8_t)lba, 0, (uint8_t)(count >> 8), (uint8_t)count, 0};
    for (unsigned attempt = 0; attempt < 2; ++attempt)
    {
        if (scsi(d, command, 10, data, count * ATA_SECTOR_SIZE, !write))
            return true;
        if (d->gone)
            return false;
        request_sense(d);
    }
    return false;
}

bool usb_disk_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step)
{
    if (disk >= ATA_USB_DEVICES || !disks[disk].used)
        return false;
    usb_disk_t *d = &disks[disk];
    lock(d);
    bool done = !d->gone;
    if (write && !step) /* the same sector count times */
    {
        for (unsigned i = 0; i < FILL_SECTORS; ++i)
            for (unsigned k = 0; k < ATA_SECTOR_SIZE; ++k)
                fill[i * ATA_SECTOR_SIZE + k] = buffer[k];
        while (done && count)
        {
            uint32_t part = count < FILL_SECTORS ? count : FILL_SECTORS;
            done = transfer(d, lba, part, fill, true);
            lba += part;
            count -= part;
        }
    }
    while (done && count)
    {
        uint32_t part = count < CHUNK_SECTORS ? count : CHUNK_SECTORS;
        done = transfer(d, lba, part, buffer, write);
        lba += part;
        count -= part;
        buffer += part * ATA_SECTOR_SIZE;
    }
    unlock(d);
    return done;
}

bool usb_disk_flush(unsigned disk)
{
    if (disk >= ATA_USB_DEVICES || !disks[disk].used)
        return false;
    usb_disk_t *d = &disks[disk];
    lock(d);
    const uint8_t command[10] = {0x35}; /* SYNCHRONIZE CACHE; devices without a cache may refuse it */
    bool done = !d->gone;
    if (done && !scsi(d, command, 10, 0, 0, false))
        request_sense(d);
    unlock(d);
    return done;
}

static void model_text(char *model, const uint8_t *inquiry)
{
    unsigned used = 0;
    for (unsigned i = 8; i < 32 && used < 40; ++i)
    {
        char c = inquiry[i] >= 32 && inquiry[i] < 127 ? (char)inquiry[i] : ' ';
        if (c == ' ' && (!used || model[used - 1] == ' '))
            continue;
        model[used++] = c;
        if (i == 15 && used && model[used - 1] != ' ')
            model[used++] = ' ';
    }
    while (used && model[used - 1] == ' ')
        --used;
    model[used] = '\0';
    if (!used)
    {
        const char *name = "USB disk";
        while (*name)
            model[used++] = *name++;
        model[used] = '\0';
    }
}

int32_t usb_disk_add(const struct driver_usb_storage *usb, uint32_t *sectors)
{
    unsigned index = 0;
    while (index < ATA_USB_DEVICES && disks[index].used)
        ++index;
    if (index == ATA_USB_DEVICES)
        return -1;
    usb_disk_t *d = &disks[index];
    *d = (usb_disk_t){.used = true, .busy = true, .usb = *usb};
    static uint8_t answer[36];
    const uint8_t inquiry[6] = {0x12, 0, 0, 0, 36, 0};
    const uint8_t ready[6] = {0x00};
    const uint8_t capacity[10] = {0x25};
    bool found = scsi(d, inquiry, 6, answer, 36, true) && (answer[0] & 0x1Fu) == 0;
    ata_device_t *device = ata_device_slot(ATA_USB_FIRST + index);
    if (found)
        model_text(device->model, answer);
    /* A card reader without a card, or a device that still wakes up, says it is not ready. */
    bool is_ready = false;
    for (unsigned attempt = 0; found && attempt < 10 && !is_ready; ++attempt)
    {
        is_ready = scsi(d, ready, 6, 0, 0, false);
        if (!is_ready)
        {
            request_sense(d);
            scheduler_sleep(100);
        }
    }
    uint32_t last = 0, size = 0;
    for (unsigned attempt = 0; is_ready && attempt < 3 && !size; ++attempt)
        if (scsi(d, capacity, 10, answer, 8, true))
        {
            last = big32(answer);
            size = big32(answer + 4);
        }
        else
            request_sense(d);
    d->busy = false;
    if (!size || size != ATA_SECTOR_SIZE || last == 0xFFFFFFFFu)
    {
        d->used = false;
        return !found ? -2 : !size ? -3 : -4;
    }
    device->sectors = last + 1u;
    diskcache_forget(ATA_USB_FIRST + index); /* another stick in the same place */
    device->present = true;
    *sectors = device->sectors;
    return (int32_t)(ATA_USB_FIRST + index);
}

void usb_disk_gone(uint32_t bus, uint32_t address)
{
    for (unsigned i = 0; i < ATA_USB_DEVICES; ++i)
    {
        usb_disk_t *d = &disks[i];
        if (!d->used || (bus != 0xFFu && (d->usb.bus != bus || d->usb.address != address)))
            continue;
        d->gone = true;
        lock(d); /* a transfer on its way ends first */
        ata_device_slot(ATA_USB_FIRST + i)->present = false;
        diskcache_forget(ATA_USB_FIRST + i);
        unlock(d);
        vfs_disk_removed(ATA_USB_FIRST + i);
        d->used = false;
    }
}
