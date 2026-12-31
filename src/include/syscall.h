#ifndef SYTEM_SYSCALL_H
#define SYTEM_SYSCALL_H
/* Bytes one SYS_RANDOM call fills; the library asks again for more. */
#define SYS_RANDOM_LIMIT 256u
enum
{
    SYS_EXIT = 0,
    SYS_PRINT, SYS_PUTC, SYS_CLEAR, SYS_BACKSPACE, SYS_READ_LINE,
    SYS_RUN, SYS_CONTEXT, SYS_CWD_GET, SYS_CWD_SET,
    SYS_MOUNT_FIRST, SYS_MOUNT, SYS_VOLUME_INFO, SYS_LIST_BATCH,
    SYS_CAT_BATCH, SYS_STAT, SYS_READ_FILE, SYS_CREATE_FILE,
    SYS_WRITE_FILE, SYS_MKDIR, SYS_REMOVE, SYS_COPY, SYS_MOVE,
    SYS_DEVICE, SYS_PARTITION, SYS_ENV_SET, SYS_ENV_UNSET,
    SYS_ENV_GET, SYS_ENV_ITEM, SYS_LEVEL_GET, SYS_LEVEL_SET,
    SYS_REBOOT, SYS_HALT, SYS_VIDEO_OPEN, SYS_VIDEO_CLOSE,
    SYS_VIDEO_FONT, SYS_INPUT_POLL, SYS_MILLISECONDS, SYS_RTC_READ,
    SYS_SPAWN, SYS_WAIT, SYS_KILL, SYS_GETPID, SYS_PROCESS_NEXT,
    SYS_SLEEP, SYS_YIELD, SYS_MEMORY_INFO, SYS_EXPORT,
    SYS_MSG_SEND, SYS_MSG_RECEIVE, SYS_SHM_CREATE, SYS_SHM_MAP,
    SYS_SHM_UNMAP, SYS_PTY_OPEN, SYS_PTY_READ, SYS_GUI_START,
    SYS_GUI_STOP, SYS_GUI_END, SYS_GUI_INFO, SYS_PTY_INPUT,
    SYS_DISPLAY_OPEN, SYS_DISPLAY_PRESENT,
    SYS_PROCESS_STATS,
    SYS_BRK,
    SYS_KILL_ONE,
    SYS_PRIORITY,
    SYS_SYSTEM_STATS,
    SYS_DRIVER_INFO,
    SYS_DRIVER_CONTROL,
    SYS_IRQ_ENABLE,
    SYS_DRIVER_PUBLISH,
    SYS_DRIVER_DEVICE,
    SYS_RANDOM,
    SYS_DEVICE_INFO,
    /* Version 10: volumes of every kind (vfs.h) */
    SYS_LIST_LONG,    /* path, fs_entry_t[], skip, limit (at most 16), &count */
    SYS_STAT_LONG,    /* path, fs_entry_t * */
    SYS_VOLUME_LIST,  /* index, fs_volume_t * */
    SYS_MOUNT_VOLUME, /* disk, partition, letter (0: next free), read_only -> letter */
    SYS_UNMOUNT,      /* letter */
    SYS_DISK_IO,      /* disk_io_t *: raw sectors, for the disks ticket */
    SYS_SET_MODE,     /* path, mode */
    SYS_SYNC,
    SYS_FS_CHECK,     /* fs_check_t * */
    SYS_DISK_INFO,    /* index, disk_info_t * */
    /* Version 14 */
    SYS_ACCOUNT,      /* op, a, b, c (accounts.h) */
    /* Version 15 */
    SYS_MMAP,         /* address, size, flags, path or 0, offset -> address or 0 */
    SYS_MUNMAP,       /* address, size */
    SYS_FORK,         /* -> child pid in the parent, 0 in the child */
    /* Version 16 */
    SYS_CPU,          /* op, a, b (process_api.h CPU_*) */
    /* Version 17 */
    SYS_POWER,        /* op, buffer (power_api.h POWER_*) */
    /* Version 18 */
    SYS_LOG,          /* op, text or buffer, capacity (log_api.h LOG_*) */
    /* Version 19 */
    SYS_GPU,          /* op, buffer (gpu_draw.h GPU_*) */
    SYS_DISCARD       /* address, size: heap pages go back, zero again when touched */
};
#endif
