#ifndef SYTEM_CD_H
#define SYTEM_CD_H
#include "fat32.h"
#include "vfs.h"
#include <stdbool.h>
#include <stdint.h>

/* The /CD folder: the disc in the CD drive, read by the Ring 3 driver with ROLE=CD. The kernel
   passes it one request at a time and waits for the answer, without holding the FAT32 volume,
   so the driver may load its own pages meanwhile. Everything under /CD is read-only. */

/* True when the path names /CD or something in it; inside gets the path on the disc ("/" for
   /CD itself). A path without the leading slash counts from the root, as on the volume. */
bool cd_path(const char *path, char inside[FS_PATH_CAPACITY]);
/* True while a CD driver runs, so the root of the volume shows a CD folder. */
bool cd_available(void);
fat32_result_t cd_stat(const char *inside, fat32_entry_t *entry);
/* The same with long (Joliet) names, as vfs_stat and vfs_list give them */
fat32_result_t cd_stat_long(const char *inside, fs_entry_t *entry);
fat32_result_t cd_list_long(const char *inside, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                            uint32_t *count);
/* Up to limit entries after the first skip ones; *count tells how many came. */
fat32_result_t cd_list(const char *inside, uint32_t skip, fat32_entry_t *entries, uint32_t limit,
                       uint32_t *count);
fat32_result_t cd_read(const char *inside, uint32_t offset, uint8_t *buffer, uint32_t capacity,
                       uint32_t *count);
/* The whole file, as fat32_read_file */
fat32_result_t cd_read_file(const char *inside, uint8_t *buffer, uint32_t capacity, uint32_t *size);
/* Copies a file of the disc to the volume; the destination must not exist. */
fat32_result_t cd_copy(const char *inside, const char *destination);

/* The driver's answer (DRIVER_PUBLISH_CD); false when no request waits for one. */
bool cd_answer(const void *data, uint32_t size);
/* The CD driver ended: a waiting request fails. */
void cd_driver_gone(void);

#endif
