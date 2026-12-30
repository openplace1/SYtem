/* What the file system drivers and the helpers of src/fs/vfs.c take from the rest of the
   kernel, on the host: one disk (number 0) in memory, pages from the C library, no other
   processes and a fixed clock. */
#include "ata.h"
#include "fs_host.h"
#include "mbr.h"
#include "pmm.h"
#include "process.h"
#include "rtc.h"
#include "scheduler.h"
#include "timer.h"
#include <stdlib.h>
#include <string.h>

process_t *process_current;

uint8_t *fs_host_image;
uint32_t fs_host_sectors;
uint32_t fs_host_reads;
static ata_device_t device = {.present = true, .model = "FUZZ"};
static uint8_t *dirty; /* a bit for each sector written since fs_host_load */
static size_t loaded;  /* bytes of the last input */

static void mark(uint32_t lba, uint32_t count)
{
    for (uint32_t i = 0; i < count; ++i)
        dirty[(lba + i) / 8] |= (uint8_t)(1u << ((lba + i) % 8));
}

bool fs_host_load(const uint8_t *data, size_t size, uint32_t sectors)
{
    if (!fs_host_image)
    {
        fs_host_image = calloc(sectors, ATA_SECTOR_SIZE);
        dirty = calloc(sectors / 8 + 1, 1);
        fs_host_sectors = sectors;
        if (!fs_host_image || !dirty)
            return false;
    }
    if (sectors != fs_host_sectors || size > (size_t)sectors * ATA_SECTOR_SIZE)
        return false;
    /* only what the last input and the writes since touched is made zero again */
    memset(fs_host_image, 0, loaded);
    for (uint32_t i = 0; i < sectors; i += 8)
        if (dirty[i / 8])
        {
            for (uint32_t bit = 0; bit < 8 && i + bit < sectors; ++bit)
                if (dirty[i / 8] & (1u << bit))
                    memset(fs_host_image + (size_t)(i + bit) * ATA_SECTOR_SIZE, 0, ATA_SECTOR_SIZE);
            dirty[i / 8] = 0;
        }
    if (size)
        memcpy(fs_host_image, data, size);
    loaded = size;
    fs_host_reads = 0;
    return true;
}

bool fs_host_put(uint32_t sector, uint32_t count, const uint8_t *data)
{
    if (!fs_host_image || sector > fs_host_sectors || count > fs_host_sectors - sector)
        return false;
    memcpy(fs_host_image + (size_t)sector * ATA_SECTOR_SIZE, data, (size_t)count * ATA_SECTOR_SIZE);
    mark(sector, count);
    return true;
}

/* Only a limited number of sector reads per input, so that loops over a damaged volume end */
#define READ_LIMIT 200000u

bool ata_read_sectors(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer)
{
    if (index != 0 || lba > fs_host_sectors || count > fs_host_sectors - lba || ++fs_host_reads > READ_LIMIT)
        return false;
    memcpy(buffer, fs_host_image + (size_t)lba * ATA_SECTOR_SIZE, (size_t)count * ATA_SECTOR_SIZE);
    return true;
}

bool ata_write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer)
{
    if (index != 0 || lba > fs_host_sectors || count > fs_host_sectors - lba)
        return false;
    memcpy(fs_host_image + (size_t)lba * ATA_SECTOR_SIZE, buffer, (size_t)count * ATA_SECTOR_SIZE);
    mark(lba, count);
    return true;
}

bool ata_fill_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t block[ATA_SECTOR_SIZE])
{
    if (index != 0 || lba > fs_host_sectors || count > fs_host_sectors - lba)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        memcpy(fs_host_image + (size_t)(lba + i) * ATA_SECTOR_SIZE, block, ATA_SECTOR_SIZE);
    mark(lba, count);
    return true;
}

bool ata_flush(unsigned index)
{
    return index == 0;
}

const ata_device_t *ata_get_device(unsigned index)
{
    device.sectors = fs_host_sectors;
    return index == 0 ? &device : 0;
}

int ata_ram_disk(void)
{
    return -1;
}

bool mbr_get_partition(unsigned disk, unsigned number, mbr_partition_t *partition)
{
    (void)disk;
    (void)number;
    (void)partition;
    return false;
}

unsigned mbr_partition_limit(unsigned disk)
{
    (void)disk;
    return 0;
}

/* Pages: the number of a page is its place in this table plus one */
#define HOST_PAGES 256u
static void *pages[HOST_PAGES];

uint32_t pmm_alloc(void)
{
    for (uint32_t i = 0; i < HOST_PAGES; ++i)
        if (!pages[i])
        {
            pages[i] = malloc(PAGE_SIZE);
            return pages[i] ? i + 1 : 0;
        }
    return 0;
}

void pmm_free(uint32_t physical)
{
    if (physical && physical <= HOST_PAGES)
    {
        free(pages[physical - 1]);
        pages[physical - 1] = 0;
    }
}

void *phys_to_virt(uint32_t physical)
{
    return physical && physical <= HOST_PAGES ? pages[physical - 1] : 0;
}

bool rtc_read(rtc_time_t *time)
{
    *time = (rtc_time_t){.year = 2026, .month = 11, .day = 25, .hour = 12};
    return true;
}

void scheduler_yield(void)
{
}

void scheduler_pause(void)
{
}

void scheduler_block(const void *channel, uint32_t timeout_ticks)
{
    (void)channel;
    (void)timeout_ticks;
}

void scheduler_wake(const void *channel)
{
    (void)channel;
}

uint32_t timer_milliseconds(void)
{
    return 0;
}

void console_print(const char *text)
{
    (void)text;
}

void console_print_u32(uint32_t value)
{
    (void)value;
}
