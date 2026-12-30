#ifndef SYTEM_ATA_H
#define SYTEM_ATA_H
#include <stdbool.h>
#include <stdint.h>
/* Disks 0-3 are IDE, 4-8 SATA disks of AHCI controllers, 9 the RAM disk the boot loader gave,
   10-11 NVMe namespaces, 12-13 USB disks */
#define ATA_MAX_DEVICES 14
#define ATA_IDE_DEVICES 4
#define ATA_SATA_FIRST 4
#define ATA_SATA_DEVICES 5
#define ATA_RAM_DISK 9
#define ATA_NVME_FIRST 10
#define ATA_NVME_DEVICES 2
#define ATA_USB_FIRST 12
#define ATA_USB_DEVICES 2
#define ATA_SECTOR_SIZE 512
typedef struct
{
    bool present;
    char model[41];
    uint32_t sectors;
    uint16_t io_base;
    uint16_t control_base;
    uint8_t drive;
} ata_device_t;
void ata_init(void);
const ata_device_t *ata_get_device(unsigned index);
bool ata_read_sector(unsigned index, uint32_t lba, uint8_t buffer[ATA_SECTOR_SIZE]);
bool ata_write_sector(unsigned index, uint32_t lba, const uint8_t buffer[ATA_SECTOR_SIZE]);
/* Sectors one after another, as few commands as the drive allows. Writes may wait in the
   drive's cache until ata_flush. */
bool ata_read_sectors(unsigned index, uint32_t lba, uint32_t count, uint8_t *buffer);
bool ata_write_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t *buffer);
/* Writes the same sector count times, e.g. to clear a cluster. */
bool ata_fill_sectors(unsigned index, uint32_t lba, uint32_t count, const uint8_t block[ATA_SECTOR_SIZE]);
bool ata_flush(unsigned index);
/* ATAPI drives (CD and DVD) found at boot, by the same index as the disks; present is false
   for the others. sectors is in 512-byte units, from the last READ CAPACITY, 0 before. */
const ata_device_t *ata_packet_device(unsigned index);
/* Sends a 12-byte SCSI packet to an ATAPI drive and reads what it answers into buffer, which
   may be a program's memory; transfers without data leave count 0. Returns false when the
   drive reports an error (*error: its error register, sense key in the top 4 bits) or does not
   answer (*error 0). The drive's interrupt stays off; the kernel waits for it. */
bool ata_packet(unsigned index, const uint8_t packet[12], uint8_t *buffer, uint32_t capacity,
                uint32_t *count, uint8_t *error);
/* Kernel only: the RAM disk from a module of the boot loader; -1 when there is none. */
void ata_set_ram_disk(void *bytes, uint32_t size);
int ata_ram_disk(void);
/* Kernel only: the description of a disk the AHCI driver fills. */
ata_device_t *ata_device_slot(unsigned index);
ata_device_t *ata_packet_slot(unsigned index);
/* AHCI (ahci.c): SATA disk number port_index (0-4) */
void ahci_init(void);
bool ahci_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step);
bool ahci_flush(unsigned disk);
/* An ATAPI packet to a SATA drive (CD, DVD); like ata_packet */
bool ahci_packet(unsigned disk, const uint8_t packet[12], uint8_t *buffer, uint32_t capacity, uint32_t *count,
                 uint8_t *error);
/* NVMe (nvme.c): disk number ATA_NVME_FIRST + disk */
void nvme_init(void);
bool nvme_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step);
bool nvme_flush(unsigned disk);
/* I/O queues made, interrupts received and commands a caller slept through, all controllers */
void nvme_statistics(uint32_t *queues, uint32_t *interrupts, uint32_t *slept);
/* USB disks (usbdisk.c): disk number ATA_USB_FIRST + disk, bulk-only mass storage on xHCI */
bool usb_disk_transfer(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer, bool write, uint32_t step);
bool usb_disk_flush(unsigned disk);
/* Kernel only: a device the USB driver reports; returns the disk number, or -1 (no free disk),
   -2 (no SCSI disk), -3 (no medium), -4 (blocks other than 512 bytes). */
struct driver_usb_storage;
int32_t usb_disk_add(const struct driver_usb_storage *usb, uint32_t *sectors);
/* The device at bus and address is gone (bus 0xFF: all of them); its volumes are forgotten. */
void usb_disk_gone(uint32_t bus, uint32_t address);
/* IDE disk index moves its sectors by DMA (bus master IDE); false for PIO */
bool ata_dma_active(unsigned index);
/* DMA transfers since boot, for the disks command and the tests */
uint32_t ata_dma_transfers(void);
/* Kernel only: sectors read and written since boot. */
void ata_counters(uint32_t *read, uint32_t *written);
#endif
