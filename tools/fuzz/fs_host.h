#ifndef SYTEM_FS_HOST_H
#define SYTEM_FS_HOST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* The disk of tools/fuzz/fs_host.c: fs_host_sectors sectors at fs_host_image */
extern uint8_t *fs_host_image;
extern uint32_t fs_host_sectors;
extern uint32_t fs_host_reads;
/* The disk as data followed by zero sectors; false without memory or when data is too big */
bool fs_host_load(const uint8_t *data, size_t size, uint32_t sectors);
/* count sectors of data at sector after fs_host_load; false past the end of the disk */
bool fs_host_put(uint32_t sector, uint32_t count, const uint8_t *data);
#endif
