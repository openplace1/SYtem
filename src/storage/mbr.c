#include "mbr.h"
#include "ata.h"

/* Partitions 1-4 are the primary ones of an MBR and 5 on the logical ones of its extended
   partition; on a GPT disk (a protective MBR with type 0xEE) the numbers are those of the GPT
   entries. GPT types are given as MBR type bytes: 0xEF EFI system, 0x83 Linux, 0x07 basic data,
   0xEE BIOS boot, 0xDA others. Sectors past 2^32 are out of reach. */

#define LOGICAL_LIMIT 60u
#define GPT_LIMIT 128u

static uint32_t u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static bool read_mbr(unsigned disk, uint8_t sector[ATA_SECTOR_SIZE])
{
    return ata_read_sector(disk, 0, sector) && sector[510] == 0x55 && sector[511] == 0xAA;
}

static bool is_extended(uint8_t type)
{
    return type == 0x05 || type == 0x0F || type == 0x85;
}

static bool is_gpt(const uint8_t mbr[ATA_SECTOR_SIZE])
{
    for (unsigned i = 0; i < 4; ++i)
        if (mbr[446 + i * 16 + 4] == 0xEE)
            return true;
    return false;
}

static bool valid(const ata_device_t *device, const mbr_partition_t *p)
{
    return p->type && p->start_lba && p->sectors && p->start_lba < device->sectors &&
           p->sectors <= device->sectors - p->start_lba;
}

typedef struct
{
    uint32_t entries;
    uint32_t count;
    uint32_t size;
} gpt_t;

static bool read_gpt(unsigned disk, gpt_t *gpt)
{
    uint8_t header[ATA_SECTOR_SIZE];
    if (!ata_read_sector(disk, 1, header) || u32(header) != 0x20494645u || u32(header + 4) != 0x54524150u)
        return false;
    gpt->entries = u32(header + 72);
    gpt->count = u32(header + 80);
    gpt->size = u32(header + 84);
    if (u32(header + 76) || gpt->size < 128 || gpt->size > ATA_SECTOR_SIZE || ATA_SECTOR_SIZE % gpt->size)
        return false;
    if (gpt->count > GPT_LIMIT)
        gpt->count = GPT_LIMIT;
    return true;
}

static bool gpt_partition(unsigned disk, const ata_device_t *device, unsigned number, mbr_partition_t *out)
{
    gpt_t gpt;
    if (!read_gpt(disk, &gpt) || number > gpt.count)
        return false;
    uint32_t offset = (number - 1) * gpt.size;
    uint8_t sector[ATA_SECTOR_SIZE];
    if (!ata_read_sector(disk, gpt.entries + offset / ATA_SECTOR_SIZE, sector))
        return false;
    const uint8_t *entry = sector + offset % ATA_SECTOR_SIZE;
    uint32_t kind = u32(entry);
    bool empty = true;
    for (unsigned i = 0; i < 16; ++i)
        empty = empty && !entry[i];
    if (empty || u32(entry + 36) || u32(entry + 44))
        return false;
    uint32_t first = u32(entry + 32), last = u32(entry + 40);
    if (last < first)
        return false;
    mbr_partition_t candidate = {
        .type = kind == 0xC12A7328u ? 0xEF : kind == 0x0FC63DAFu ? 0x83 : kind == 0xEBD0A0A2u ? 0x07
               : kind == 0x21686148u ? 0xEE : 0xDA,
        .start_lba = first, .sectors = last - first + 1};
    if (!valid(device, &candidate))
        return false;
    *out = candidate;
    return true;
}

static bool logical_partition(unsigned disk, const ata_device_t *device, const uint8_t mbr[ATA_SECTOR_SIZE],
                              unsigned number, mbr_partition_t *out, unsigned *count)
{
    uint32_t extended = 0;
    for (unsigned i = 0; i < 4; ++i)
        if (is_extended(mbr[446 + i * 16 + 4]))
            extended = u32(mbr + 446 + i * 16 + 8);
    *count = 0;
    if (!extended)
        return false;
    uint32_t at = extended;
    for (unsigned index = 5; index < 5 + LOGICAL_LIMIT; ++index)
    {
        uint8_t ebr[ATA_SECTOR_SIZE];
        if (at >= device->sectors || !ata_read_sector(disk, at, ebr) || ebr[510] != 0x55 || ebr[511] != 0xAA)
            return false;
        mbr_partition_t candidate = {.type = ebr[446 + 4], .start_lba = at + u32(ebr + 446 + 8),
                                     .sectors = u32(ebr + 446 + 12)};
        ++*count;
        if (index == number)
        {
            if (!valid(device, &candidate))
                return false;
            *out = candidate;
            return true;
        }
        uint32_t next = u32(ebr + 462 + 8);
        if (!next || !is_extended(ebr[462 + 4]))
            return false;
        at = extended + next;
    }
    return false;
}

bool mbr_get_partition(unsigned disk, unsigned number, mbr_partition_t *partition)
{
    const ata_device_t *device = ata_get_device(disk);
    uint8_t sector[ATA_SECTOR_SIZE];
    if (!device || !device->present || !partition || number < 1 || !read_mbr(disk, sector))
        return false;
    if (is_gpt(sector))
        return gpt_partition(disk, device, number, partition);
    if (number > 4)
    {
        unsigned count;
        return logical_partition(disk, device, sector, number, partition, &count);
    }
    const uint8_t *raw = sector + 446 + (number - 1) * 16;
    mbr_partition_t candidate = {.type = raw[4], .start_lba = u32(raw + 8), .sectors = u32(raw + 12)};
    if (is_extended(candidate.type) || !valid(device, &candidate))
        return false;
    *partition = candidate;
    return true;
}

unsigned mbr_partition_limit(unsigned disk)
{
    const ata_device_t *device = ata_get_device(disk);
    uint8_t sector[ATA_SECTOR_SIZE];
    if (!device || !device->present || !read_mbr(disk, sector))
        return 0;
    if (is_gpt(sector))
    {
        gpt_t gpt;
        return read_gpt(disk, &gpt) ? gpt.count : 0;
    }
    mbr_partition_t unused;
    unsigned count;
    (void)logical_partition(disk, device, sector, 0, &unused, &count);
    return 4 + count;
}

bool mbr_is_gpt(unsigned disk)
{
    uint8_t sector[ATA_SECTOR_SIZE];
    return read_mbr(disk, sector) && is_gpt(sector);
}
