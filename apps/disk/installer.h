#ifndef SYTEM_INSTALLER_H
#define SYTEM_INSTALLER_H
#include "disk/disk.h"

/* Putting the running system on a disk, for install (the command) and the installer of the
   desktop (/GUI/Apps/Install.bin). The disk starts with GRUB on BIOS and on UEFI computers:
     BIOS boot partition (1 MiB): GRUB's core.img, which boot.img in the first sector loads;
       core.img looks on its disk for the partition with /boot/sytem.id and reads grub.cfg there
     EFI system partition (FAT): EFI/BOOT/BOOTX64.EFI, BOOTIA32.EFI, boot/kernel.elf, grub.cfg
     the system volume: a copy of every file of the system volume, and /System/FIRSTRUN.TXT,
       so that the first start asks for the account, the language and the wallpaper.
   GRUB's pieces come from /BOOT of the running system (the live USB stick has them). */

#define INSTALL_ESP_SECTORS (64u * 2048u)
#define INSTALL_BIOS_SECTORS 2048u
#define INSTALL_MIN_SECTORS (320u * 2048u) /* of the system volume */

enum
{
    INSTALL_WHOLE_DISK, /* a new GPT: every partition of the disk is lost */
    INSTALL_FREE_SPACE, /* new partitions in the largest free space of a GPT disk */
    INSTALL_PARTITIONS  /* partitions chosen by the user, already in the table */
};

typedef struct
{
    int mode;
    unsigned disk;
    int kind;         /* MKFS_FAT32, MKFS_EXFAT or MKFS_EXT4 for the system volume */
    unsigned system;  /* INSTALL_PARTITIONS: the partition numbers; 0 when there is none */
    unsigned esp;     /* formatted unless it is a FAT volume already (shared with others) */
    unsigned bios;    /* 0: no BIOS boot partition (the disk starts only on UEFI) */
} install_plan_t;

/* Called with what is done now and how far it is, 0 to 100 */
typedef void (*install_report_t)(const char *step, unsigned percent);

/* 0, or why it failed (a text that lives on) */
const char *install_check_source(void);
/* Whether the disk may take the system: not the one it runs from, big enough; its volumes
   are unmounted. 0, or why not. */
const char *install_prepare(unsigned disk);
/* The largest free space of a GPT disk in sectors (0 without a GPT) */
uint32_t install_free_space(const disk_table_t *table);
const char *install_run(const install_plan_t *plan, install_report_t report);
/* After install_run: files and folders copied, and those that failed */
void install_counts(uint32_t *files, uint32_t *folders, uint32_t *failed);
#endif
