#ifndef SYTEM_FS_DRIVER_H
#define SYTEM_FS_DRIVER_H
#include "vfs.h"
#include <stdbool.h>
#include <stdint.h>

/* One kind of file system. Paths given to a driver are inside its volume: they start with '/',
   have no "." or ".." and no doubled slashes, and are at most FS_PATH_CAPACITY - 1 bytes. The
   VFS holds the volume lock while a driver runs. */

typedef bool (*fs_visit_t)(void *context, const fs_entry_t *entry); /* false: stop */
typedef fat32_result_t (*fs_reader_t)(void *context, uint32_t offset, uint8_t *buffer, uint32_t count);

typedef struct fs_driver
{
    uint8_t type_hint;
    /* Names are compared ignoring case (FAT, exFAT) or not (ext); case-insensitive drivers
       find aliases themselves, the VFS finds them for the others. */
    bool case_sensitive;
    /* Fills state (driver_state_size bytes) for a volume of count sectors from start of disk;
       false when the volume is not of this kind. *read_only may be set by the driver. */
    bool (*mount)(void *state, unsigned disk, uint32_t start, uint32_t count, bool *read_only,
                  uint8_t *reason);
    void (*unmount)(void *state);
    void (*info)(void *state, fs_volume_t *volume);
    fat32_result_t (*stat)(void *state, const char *path, fs_entry_t *entry);
    fat32_result_t (*list)(void *state, const char *path, fs_visit_t visit, void *context);
    fat32_result_t (*read)(void *state, const char *path, uint32_t offset, uint8_t *buffer,
                           uint32_t capacity, uint32_t *count);
    /* The calls that change the volume; the VFS never calls them for a read-only volume. */
    fat32_result_t (*create)(void *state, const char *path);
    fat32_result_t (*write)(void *state, const char *path, const uint8_t *data, uint32_t size);
    /* A new file of size bytes that read supplies in parts; the volume lock is let go while read
       runs, so read may use other volumes. */
    fat32_result_t (*write_stream)(void *state, const char *path, uint32_t size, fs_reader_t read,
                                   void *context);
    fat32_result_t (*make_directory)(void *state, const char *path);
    fat32_result_t (*remove)(void *state, const char *path, bool directory);
    fat32_result_t (*move)(void *state, const char *source, const char *destination);
    /* May be 0: the VFS copies with read and write_stream. */
    fat32_result_t (*copy)(void *state, const char *source, const char *destination);
    fat32_result_t (*set_mode)(void *state, const char *path, uint16_t mode);
    fat32_result_t (*sync)(void *state);
    fat32_result_t (*check)(unsigned disk, uint32_t start, uint32_t count, bool repair,
                            void (*report)(const char *line), uint32_t *problems);
} fs_driver_t;

#define FS_STATE_SIZE 4096u

extern const fs_driver_t fat_driver;
extern const fs_driver_t exfat_driver;
extern const fs_driver_t ext4_driver;

/* Helpers shared by the drivers (vfs.c) */
bool fs_same_name(const char *a, const char *b);      /* ASCII letters ignoring case */
bool fs_same_bytes(const char *a, const char *b);
unsigned fs_length(const char *text);
void fs_copy_text(char *target, const char *source, unsigned capacity);
void fs_copy(void *target, const void *source, uint32_t count);
void fs_zero(void *target, uint32_t count);
/* The last component of a path and the path of its folder ("/" for the root's children). */
fat32_result_t fs_split(const char *path, char parent[FS_PATH_CAPACITY], char name[FS_NAME_CAPACITY]);
/* The next component of *path into name; false at the end. */
bool fs_next_component(const char **path, char name[FS_NAME_CAPACITY]);
/* A valid name of a file or folder: no control characters or / \ : * ? " < > |, not . or ..,
   no trailing dot or space. */
bool fs_valid_name(const char *name);
/* The 8.3 alias of a long name that has none of its own (exFAT, ext): the name itself in upper
   case when it fits 8.3, else two letters, four hex digits of its hash, ~1 and the extension. */
void fs_make_alias(const char *name, char alias[13]);
/* Seconds since 1970 in local time from the date and time now. */
uint32_t fs_now(void);
void fs_time_parts(uint32_t seconds, uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *hour,
                   uint8_t *minute, uint8_t *second);
uint32_t fs_time_from_parts(uint16_t year, uint8_t month, uint8_t day, uint8_t hour, uint8_t minute,
                            uint8_t second);
/* UTF-16 units to UTF-8 (capacity includes the terminator); false when it does not fit. */
bool fs_utf16_to_utf8(const uint16_t *units, unsigned count, char *text, unsigned capacity);
/* UTF-8 to UTF-16; returns the number of units or -1 when invalid or longer than capacity. */
int fs_utf8_to_utf16(const char *text, uint16_t *units, unsigned capacity);
uint32_t fs_crc32c(uint32_t crc, const void *data, uint32_t size);

/* One 64 KiB buffer for the parts of files that write_stream receives; take waits (with the
   volume lock let go) while another stream has it. */
#define FS_STREAM_SIZE (64u * 1024u)
uint8_t *fs_stream_take(void);
void fs_stream_give(void);

/* A map of count bits, all clear, in pages taken while a check runs; false when there is not
   enough memory. fs_map_bit sets a bit and tells whether it was set before. */
bool fs_map_take(uint32_t count);
bool fs_map_bit(uint32_t index, bool set);
void fs_map_release(void);
/* A line of a check report from parts; 0 ends the parts */
void fs_say(void (*report)(const char *line), const char *a, const char *b, uint32_t number, bool with_number);

/* Sector access through the disk layer */
bool fs_read(unsigned disk, uint32_t lba, uint32_t count, void *buffer);
bool fs_write(unsigned disk, uint32_t lba, uint32_t count, const void *buffer);
bool fs_flush(unsigned disk);
#endif
