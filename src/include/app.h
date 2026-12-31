#ifndef SYTEM_APP_H
#define SYTEM_APP_H
#include <stdbool.h>
#include <stdint.h>
#include "ata.h"
#include "driver_api.h"
#include "fat32.h"
#include "gui_api.h"
#include "input.h"
#include "mbr.h"
#include "power_api.h"
#include "process_api.h"
#include "rtc.h"
#include "video.h"
#include "vfs.h"

/* The command line of a program: its arguments, which may hold paths of 1023 bytes */
#define APP_COMMAND_CAPACITY 2048u
/* A path with its zero, such as the current folder (app_api.cwd holds this many bytes) */
#define APP_PATH_CAPACITY 1024u

/* The interface of programs (user_api.c builds it from system calls). */
typedef struct
{
    uint32_t version;
    void (*print)(const char *text);
    void (*putc)(char character);
    void (*clear)(void);
    void (*backspace)(void);
    void (*read_line)(const char *prompt, char *line, uint32_t capacity);
    bool (*run_program)(const char *path, const char *args, bool report_status);
    const char *command_line;
    char *cwd;
    uint32_t memory_above_1mb_kib;
    uint32_t lower_memory_kib;
    bool has_memory_info;
    bool (*mount_first)(void);
    bool (*mount)(unsigned disk, unsigned partition);
    bool (*volume_info)(fat32_volume_info_t *info);
    fat32_result_t (*list)(const char *path, void (*visit)(const fat32_entry_t *));
    fat32_result_t (*cat)(const char *path, void (*emit)(char));
    fat32_result_t (*stat)(const char *path, fat32_entry_t *entry);
    fat32_result_t (*read_file)(const char *path, uint8_t *buffer, uint32_t capacity,
                                uint32_t *size);
    fat32_result_t (*create_file)(const char *path);
    fat32_result_t (*write_file)(const char *path, const uint8_t *data, uint32_t size);
    fat32_result_t (*make_directory)(const char *path);
    fat32_result_t (*remove)(const char *path, bool directory);
    fat32_result_t (*copy)(const char *source, const char *destination);
    fat32_result_t (*move)(const char *source, const char *destination);
    const ata_device_t *(*get_device)(unsigned index);
    bool (*get_partition)(unsigned disk, unsigned number, mbr_partition_t *partition);
    bool (*env_set)(const char *name, const char *value);
    bool (*env_unset)(const char *name);
    const char *(*env_get)(const char *name);
    void (*env_list)(void (*visit)(const char *name, const char *value));
    bool (*level_get)(const char *path);
    bool (*level_set)(const char *path, bool kernel);
    void (*reboot)(void);
    void (*halt)(void);
    /* Version 5: graphics mode, input events and time. */
    bool (*video_open)(uint32_t width, uint32_t height, video_info_t *info);
    void (*video_close)(void);
    bool (*video_font)(uint8_t glyphs[VIDEO_FONT_SIZE]);
    bool (*input_poll)(input_event_t *event);
    uint32_t (*milliseconds)(void);
    bool (*rtc_read)(rtc_time_t *time);
    /* Version 6: processes. */
    int32_t (*spawn)(const char *path, const char *args, uint32_t flags);
    int32_t (*wait)(int32_t pid, int32_t *code);
    int32_t (*kill)(int32_t pid);
    uint32_t (*get_pid)(void);
    bool (*process_next)(uint32_t after_pid, process_info_t *info);
    void (*sleep)(uint32_t milliseconds);
    void (*yield)(void);
    void (*memory_info)(memory_info_t *info);
    /* A command run by a shell hands its directory and variables back to it on exit. */
    void (*export_state)(void);
    /* Version 8: messages, shared memory, pseudo-terminals, the display and the desktop
       session (gui_api.h). Window calls of version 7 are gone; the desktop library talks to
       the compositor with messages instead. */
    int32_t (*msg_send)(uint32_t pid, const void *data, uint32_t size);
    /* Bytes stored, 0 after the timeout (MSG_WAIT: none), or a negative PROCESS_* error. */
    int32_t (*msg_receive)(void *buffer, uint32_t capacity, uint32_t *sender, uint32_t timeout_ms);
    /* peer 0xFFFFFFFF (SHM_PUBLIC): every process may map the object, read only; only
       /GUI/Core and system programs may create such objects. */
    int32_t (*shm_create)(uint32_t size, uint32_t peer, uintptr_t *address);
    int32_t (*shm_map)(uint32_t id, uintptr_t *address, uint32_t *size);
    int32_t (*shm_unmap)(uint32_t id);
    int32_t (*pty_open)(void);
    int32_t (*pty_read)(uint32_t id, char *buffer, uint32_t capacity, uint32_t *state);
    /* Keys for the program on the pseudo-terminal: how many fit (64 wait at most), or an error */
    int32_t (*pty_input)(uint32_t id, const uint8_t *keys, uint32_t count);
    int32_t (*display_open)(uint32_t width, uint32_t height);
    int32_t (*display_present)(uint32_t shm_id, const display_rect_t *rects, uint32_t count);
    int32_t (*gui_start)(void);
    void (*gui_stop)(void);
    bool (*gui_end)(void);
    void (*gui_info)(gui_info_t *info);
    /* Reads up to capacity bytes from offset; *count tells how many arrived. */
    fat32_result_t (*read_at)(const char *path, uint32_t offset, uint8_t *buffer,
                              uint32_t capacity, uint32_t *count);
    /* Version 9: statistics of one process (process_api.h), and the end of an ELF program's
       heap: brk(0) tells where it is, other values move it and return the new end, or the
       old one when the move is refused (above the limit or without memory). SYB programs
       have no heap and get 0. */
    bool (*process_stats)(uint32_t pid, process_stats_t *stats);
    uintptr_t (*brk)(uintptr_t end);
    /* Also version 9: kill_one stops a process with the rules of kill while the programs it
       started keep running; set_priority makes a process PROCESS_PRIORITY_LOW or NORMAL with
       the same rules, and only system programs raise it again; system_stats tells totals
       for the whole system (process_api.h). */
    int32_t (*kill_one)(int32_t pid);
    int32_t (*set_priority)(int32_t pid, uint32_t priority);
    bool (*system_stats)(system_stats_t *stats);
    /* Version 10: drivers (driver_api.h). driver_info describes the driver with this index in
       /Drivers/DRIVERS.CFG; driver_control starts, stops or restarts one, only for the driver
       command typed at the system shell prompt, and returns the PID of a started driver.
       Only drivers may call the other two: irq_enable opens their interrupt again after a
       KERNEL_MSG_IRQ, and driver_publish hands the kernel what their device tells, such as
       the time. */
    bool (*driver_info)(uint32_t index, driver_info_t *info);
    int32_t (*driver_control)(const char *name, uint32_t action, const char *args);
    int32_t (*irq_enable)(uint32_t irq);
    int32_t (*driver_publish)(uint32_t kind, const void *data, uint32_t size);
    /* Also only for drivers: hardware the kernel keeps, used on their behalf with checks,
       such as the controller commands of the keyboard (driver_api.h). */
    int32_t (*driver_device)(uint32_t request, uint32_t a, uint32_t b, uint32_t result[4]);
    /* Version 11: random bytes for keys, such as those of TLS, from a generator the kernel
       feeds with the moments interrupts come; false only for a buffer the program cannot
       write. */
    bool (*random)(void *buffer, uint32_t size);
    /* Version 12: the devices of the computer by index (driver_api.h); false past the last. */
    bool (*device_info)(uint32_t index, device_info_t *info);
    /* Version 13: volumes of every kind (vfs.h). list_long gives up to limit (at most 16)
       entries with long names after the first skip ones; volume describes mounted volume
       number index (0: the root). mount_volume, unmount, disk_io and fs_check need the disks
       ticket (Disks, the installer, or format, fdisk, fsck, install and mount typed at the
       system shell prompt). */
    fat32_result_t (*list_long)(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                                uint32_t *count);
    fat32_result_t (*stat_long)(const char *path, fs_entry_t *entry);
    bool (*volume)(uint32_t index, fs_volume_t *volume);
    char (*mount_volume)(uint32_t disk, uint32_t partition, char letter, bool read_only);
    fat32_result_t (*unmount)(char letter);
    bool (*disk_io)(disk_io_t *io);
    fat32_result_t (*set_mode)(const char *path, uint16_t mode);
    void (*sync)(void);
    fat32_result_t (*fs_check)(fs_check_t *check);
    bool (*disk_info)(uint32_t index, disk_info_t *info);
    /* Version 14: user accounts (accounts.h): account(ACCOUNT_SELF, &info, 0, 0) and the other
       operations; results below zero are ACCOUNT_* errors. */
    int32_t (*account)(uint32_t op, uint32_t a, uint32_t b, uint32_t c);
    /* Version 15: memory maps and fork (docs/SDK.TXT). mmap(address, size, flags, path,
       offset) gives size bytes of zeroed memory, or of the file path from offset (a multiple of
       4096) on as a private copy, never executable; MMAP_WRITE lets the program write it,
       MMAP_FIXED puts it exactly at address. Returns the address or 0. munmap(address, size)
       removes whole pages of maps: 0 or PROCESS_INVALID. process_fork() copies the calling
       program (its pages shared copy-on-write): the parent gets the child's pid, the child 0,
       errors are PROCESS_NO_FORK or PROCESS_NO_MEMORY. Before version 15 these are absent:
       check app_api->version. */
    uintptr_t (*mmap)(uintptr_t address, uint32_t size, uint32_t flags, const char *path, uint32_t offset);
    int32_t (*munmap)(uintptr_t address, uint32_t size);
    int32_t (*process_fork)(void);
    /* Version 16: the processors (process_api.h CPU_*): cpu(CPU_INFO, index, &info) fills a
       cpu_info_t and returns how many processors run; cpu(CPU_SET_AFFINITY, pid, mask) limits
       a process to some of them (the rules of kill; 0 is the caller); CPU_GET_AFFINITY gives
       the mask, CPU_CURRENT the processor the caller runs on. */
    int32_t (*cpu)(uint32_t op, uint32_t a, uintptr_t b);
    /* Version 17: batteries, the AC adapter and sleep (power_api.h): power(POWER_STATUS,
       &status) fills a power_status_t and returns 0; power(POWER_SUSPEND, 0) sleeps (S3=1 in
       BOOT.CFG; who may halt) and returns 0 after the wake-up, PROCESS_NO_SLEEP or
       PROCESS_DENIED. */
    int32_t (*power)(uint32_t op, uintptr_t a);
    /* Version 18: the system log (log_api.h): log(LOG_ADD, text, 0) adds a line,
       log(LOG_READ, buffer, capacity) reads the newest lines and returns their bytes. */
    int32_t (*log)(uint32_t op, uintptr_t a, uint32_t b);
    /* Version 19: drawing with the GPU (gpu_draw.h): gpu(GPU_INFO, uint32_t[4], 0) tells
       whether it works; gpu(GPU_DRAW, gpu_draw_t *, 0) draws rectangles into shared memory
       and returns when they are drawn, or PROCESS_NO_GPU when the processor has to;
       gpu(GPU_LENS, gpu_lens_t *, 0) draws one lens of liquid glass the same way. */
    int32_t (*gpu)(uint32_t op, uintptr_t a, uint32_t b);
    /* Version 20: the screens of the desktop (gui_api.h gui_screens_t); gui_info gives the
       first screen's size. */
    void (*gui_screens)(gui_screens_t *screens);
    /* Version 21: discard(address, size) gives the whole pages of the heap inside the range
       back to the system; they read as zero when touched again (lib/heap.c, free blocks). */
    int32_t (*discard)(uintptr_t address, uint32_t size);
} app_api_t;

typedef struct
{
    uint32_t memory_above_1mb_kib;
    uint32_t lower_memory_kib;
    bool has_memory_info;
    char command_line[APP_COMMAND_CAPACITY];
} app_context_t;

/* User program shim; the kernel exports run_program through app_api_t. */
bool app_run(const char *path, uint32_t memory_above_1mb_kib);
#endif
