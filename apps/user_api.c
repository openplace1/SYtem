#include "accounts.h"
#include "app.h"
#include "syscall.h"
#include <stdint.h>

/* SYB programs start in app_entry; ELF programs have main instead (elf_start.c). */
extern int app_entry(const app_api_t *api) __attribute__((weak));
static char current_directory[APP_PATH_CAPACITY];
static app_context_t context;
static ata_device_t device_copy;
static char environment_value[128];

static uint32_t call5(uint32_t number, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e)
{
    uint32_t result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(number), "b"(a), "c"(b), "d"(c),
                     "S"(d), "D"(e) : "memory", "cc");
    return result;
}

#define P(value) ((uint32_t)(uintptr_t)(value))
#define CALL(n,a,b,c,d,e) call5(n, P(a), P(b), P(c), P(d), P(e))

static void print(const char *text) { (void)CALL(SYS_PRINT, text, 0, 0, 0, 0); }
static void putc(char c) { (void)CALL(SYS_PUTC, c, 0, 0, 0, 0); }
static void clear(void) { (void)CALL(SYS_CLEAR, 0, 0, 0, 0, 0); }
static void backspace(void) { (void)CALL(SYS_BACKSPACE, 0, 0, 0, 0, 0); }
static void read_line(const char *prompt, char *line, uint32_t capacity)
{
    (void)CALL(SYS_READ_LINE, prompt, capacity, line, 0, 0);
}
static bool run_program(const char *path, const char *args, bool report)
{
    bool result = CALL(SYS_RUN, path, args, report, 0, 0) == 1;
    (void)CALL(SYS_CWD_GET, current_directory, 0, 0, 0, 0);
    return result;
}
static bool mount_first(void) { return CALL(SYS_MOUNT_FIRST, 0, 0, 0, 0, 0) == 1; }
static bool mount(unsigned disk, unsigned partition)
{
    return CALL(SYS_MOUNT, disk, partition, 0, 0, 0) == 1;
}
static bool volume_info(fat32_volume_info_t *info)
{
    return CALL(SYS_VOLUME_INFO, info, 0, 0, 0, 0) == 1;
}
static fat32_result_t list(const char *path, void (*visit)(const fat32_entry_t *))
{
    fat32_entry_t entries[32];
    uint32_t offset = 0;
    for (;;)
    {
        uint32_t count = 0;
        fat32_result_t result = (fat32_result_t)CALL(SYS_LIST_BATCH, path, entries, offset, 32,
                                                     &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count; ++i)
            visit(&entries[i]);
        if (count < 32)
            return FAT32_OK;
        offset += count;
        if (offset > 4096)
            return FAT32_TOO_LARGE;
    }
}
static fat32_result_t cat(const char *path, void (*emit)(char))
{
    char bytes[512];
    uint32_t offset = 0;
    for (;;)
    {
        uint32_t count = 0;
        fat32_result_t result = (fat32_result_t)CALL(SYS_CAT_BATCH, path, bytes, offset, 512,
                                                     &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count; ++i)
            emit(bytes[i]);
        if (count < 512)
            return FAT32_OK;
        offset += count;
        if (offset > 0x1000000)
            return FAT32_TOO_LARGE;
    }
}
static fat32_result_t stat(const char *path, fat32_entry_t *entry)
{
    return (fat32_result_t)CALL(SYS_STAT, path, entry, 0, 0, 0);
}
static fat32_result_t read_file(const char *path, uint8_t *buffer, uint32_t capacity,
                                uint32_t *size)
{
    return (fat32_result_t)CALL(SYS_READ_FILE, path, capacity, buffer, size, 0);
}
static fat32_result_t create_file(const char *path)
{
    return (fat32_result_t)CALL(SYS_CREATE_FILE, path, 0, 0, 0, 0);
}
static fat32_result_t write_file(const char *path, const uint8_t *data, uint32_t size)
{
    return (fat32_result_t)CALL(SYS_WRITE_FILE, path, data, size, 0, 0);
}
static fat32_result_t make_directory(const char *path)
{
    return (fat32_result_t)CALL(SYS_MKDIR, path, 0, 0, 0, 0);
}
static fat32_result_t remove_file(const char *path, bool directory)
{
    return (fat32_result_t)CALL(SYS_REMOVE, path, directory, 0, 0, 0);
}
static fat32_result_t copy(const char *source, const char *destination)
{
    return (fat32_result_t)CALL(SYS_COPY, source, destination, 0, 0, 0);
}
static fat32_result_t move(const char *source, const char *destination)
{
    return (fat32_result_t)CALL(SYS_MOVE, source, destination, 0, 0, 0);
}
static const ata_device_t *get_device(unsigned index)
{
    return CALL(SYS_DEVICE, index, &device_copy, 0, 0, 0) == 1 ? &device_copy : 0;
}
static bool get_partition(unsigned disk, unsigned number, mbr_partition_t *partition)
{
    return CALL(SYS_PARTITION, disk, number, partition, 0, 0) == 1;
}
static bool env_set(const char *name, const char *value)
{
    return CALL(SYS_ENV_SET, name, value, 0, 0, 0) == 1;
}
static bool env_unset(const char *name)
{
    return CALL(SYS_ENV_UNSET, name, 0, 0, 0, 0) == 1;
}
static const char *env_get(const char *name)
{
    return CALL(SYS_ENV_GET, name, environment_value, 0, 0, 0) == 1 ? environment_value : 0;
}
static void env_list(void (*visit)(const char *name, const char *value))
{
    char name[24];
    char value[128];
    for (uint32_t i = 0; i < 32; ++i)
    {
        if (CALL(SYS_ENV_ITEM, i, name, value, 0, 0) != 1)
            break;
        visit(name, value);
    }
}
static bool level_get(const char *path) { return CALL(SYS_LEVEL_GET, path, 0, 0, 0, 0) == 1; }
static bool level_set(const char *path, bool kernel)
{
    return CALL(SYS_LEVEL_SET, path, kernel, 0, 0, 0) == 1;
}
static void reboot(void) { (void)CALL(SYS_REBOOT, 0, 0, 0, 0, 0); }
static void halt(void) { (void)CALL(SYS_HALT, 0, 0, 0, 0, 0); }
static bool open_video(uint32_t width, uint32_t height, video_info_t *info)
{
    return CALL(SYS_VIDEO_OPEN, width, height, info, 0, 0) == 1;
}
static void close_video(void) { (void)CALL(SYS_VIDEO_CLOSE, 0, 0, 0, 0, 0); }
static bool read_font(uint8_t glyphs[VIDEO_FONT_SIZE])
{
    return CALL(SYS_VIDEO_FONT, glyphs, 0, 0, 0, 0) == 1;
}
static bool poll_input(input_event_t *event)
{
    return CALL(SYS_INPUT_POLL, event, 0, 0, 0, 0) == 1;
}
static uint32_t milliseconds(void) { return CALL(SYS_MILLISECONDS, 0, 0, 0, 0, 0); }
static bool read_clock(rtc_time_t *time) { return CALL(SYS_RTC_READ, time, 0, 0, 0, 0) == 1; }
static int32_t spawn(const char *path, const char *args, uint32_t flags)
{
    return (int32_t)CALL(SYS_SPAWN, path, args, flags, 0, 0);
}
static int32_t wait_process(int32_t pid, int32_t *code)
{
    return (int32_t)CALL(SYS_WAIT, pid, code, 0, 0, 0);
}
static int32_t kill_process(int32_t pid) { return (int32_t)CALL(SYS_KILL, pid, 0, 0, 0, 0); }
static uint32_t get_pid(void) { return CALL(SYS_GETPID, 0, 0, 0, 0, 0); }
static bool process_next(uint32_t after_pid, process_info_t *info)
{
    return CALL(SYS_PROCESS_NEXT, after_pid, info, 0, 0, 0) == 1;
}
static void sleep_for(uint32_t milliseconds) { (void)CALL(SYS_SLEEP, milliseconds, 0, 0, 0, 0); }
static void yield(void) { (void)CALL(SYS_YIELD, 0, 0, 0, 0, 0); }
static void memory_info(memory_info_t *info) { (void)CALL(SYS_MEMORY_INFO, info, 0, 0, 0, 0); }
static void export_state(void) { (void)CALL(SYS_EXPORT, 0, 0, 0, 0, 0); }
static int32_t msg_send(uint32_t pid, const void *data, uint32_t size)
{
    return (int32_t)CALL(SYS_MSG_SEND, pid, data, size, 0, 0);
}
static int32_t msg_receive(void *buffer, uint32_t capacity, uint32_t *sender, uint32_t timeout)
{
    return (int32_t)CALL(SYS_MSG_RECEIVE, buffer, capacity, sender, timeout, 0);
}
static int32_t shm_create(uint32_t size, uint32_t peer, uintptr_t *address)
{
    return (int32_t)CALL(SYS_SHM_CREATE, size, peer, address, 0, 0);
}
static int32_t shm_map(uint32_t id, uintptr_t *address, uint32_t *size)
{
    return (int32_t)CALL(SYS_SHM_MAP, id, 0, address, size, 0);
}
static int32_t shm_unmap(uint32_t id) { return (int32_t)CALL(SYS_SHM_UNMAP, id, 0, 0, 0, 0); }
static int32_t pty_open(void) { return (int32_t)CALL(SYS_PTY_OPEN, 0, 0, 0, 0, 0); }
static int32_t pty_read(uint32_t id, char *buffer, uint32_t capacity, uint32_t *state)
{
    return (int32_t)CALL(SYS_PTY_READ, id, buffer, capacity, state, 0);
}
static int32_t pty_input(uint32_t id, const uint8_t *keys, uint32_t count)
{
    return (int32_t)CALL(SYS_PTY_INPUT, id, keys, count, 0, 0);
}
static int32_t display_open(uint32_t width, uint32_t height)
{
    return (int32_t)CALL(SYS_DISPLAY_OPEN, width, height, 0, 0, 0);
}
static int32_t display_present(uint32_t shm, const display_rect_t *rects, uint32_t count)
{
    return (int32_t)CALL(SYS_DISPLAY_PRESENT, shm, rects, count, 0, 0);
}
static int32_t gui_start(void) { return (int32_t)CALL(SYS_GUI_START, 0, 0, 0, 0, 0); }
static void gui_stop(void) { (void)CALL(SYS_GUI_STOP, 0, 0, 0, 0, 0); }
static bool gui_end(void) { return CALL(SYS_GUI_END, 0, 0, 0, 0, 0) == 1; }
static void gui_info(gui_info_t *info) { (void)CALL(SYS_GUI_INFO, info, 0, 0, 0, 0); }
static void gui_screens(gui_screens_t *screens) { (void)CALL(SYS_GUI_INFO, screens, 1, 0, 0, 0); }
static int32_t discard(uintptr_t address, uint32_t size) { return (int32_t)CALL(SYS_DISCARD, address, size, 0, 0, 0); }
static fat32_result_t read_at(const char *path, uint32_t offset, uint8_t *buffer,
                              uint32_t capacity, uint32_t *count)
{
    *count = 0;
    while (*count < capacity)
    {
        uint32_t chunk = capacity - *count > 65536 ? 65536 : capacity - *count;
        uint32_t arrived = 0;
        fat32_result_t result = (fat32_result_t)CALL(SYS_CAT_BATCH, path, buffer + *count,
                                                     offset + *count, chunk, &arrived);
        if (result != FAT32_OK)
            return result;
        *count += arrived;
        if (arrived < chunk)
            break;
    }
    return FAT32_OK;
}

static bool process_stats(uint32_t pid, process_stats_t *stats)
{
    return CALL(SYS_PROCESS_STATS, pid, stats, 0, 0, 0) == 1;
}

static uintptr_t brk(uintptr_t end)
{
    return CALL(SYS_BRK, end, 0, 0, 0, 0);
}

static uintptr_t memory_map(uintptr_t address, uint32_t size, uint32_t flags, const char *path, uint32_t offset)
{
    return CALL(SYS_MMAP, address, size, flags, path, offset);
}

static int32_t memory_unmap(uintptr_t address, uint32_t size)
{
    return (int32_t)CALL(SYS_MUNMAP, address, size, 0, 0, 0);
}

static int32_t cpu_call(uint32_t op, uint32_t a, uintptr_t b)
{
    return (int32_t)CALL(SYS_CPU, op, a, b, 0, 0);
}

static int32_t power_call(uint32_t op, uintptr_t a)
{
    return (int32_t)CALL(SYS_POWER, op, a, 0, 0, 0);
}

static int32_t log_call(uint32_t op, uintptr_t a, uint32_t b)
{
    return (int32_t)CALL(SYS_LOG, op, a, b, 0, 0);
}

static int32_t gpu_call(uint32_t op, uintptr_t a, uint32_t b)
{
    return (int32_t)CALL(SYS_GPU, op, a, b, 0, 0);
}

static int32_t fork_process(void)
{
    return (int32_t)CALL(SYS_FORK, 0, 0, 0, 0, 0);
}

static int32_t kill_one(int32_t pid)
{
    return (int32_t)CALL(SYS_KILL_ONE, pid, 0, 0, 0, 0);
}

static int32_t set_priority(int32_t pid, uint32_t priority)
{
    return (int32_t)CALL(SYS_PRIORITY, pid, priority, 0, 0, 0);
}

static bool system_stats(system_stats_t *stats)
{
    return CALL(SYS_SYSTEM_STATS, stats, 0, 0, 0, 0) == 1;
}

static bool driver_info(uint32_t index, driver_info_t *info)
{
    return CALL(SYS_DRIVER_INFO, index, info, sizeof(driver_info_t), 0, 0) == 1;
}

static int32_t driver_control(const char *name, uint32_t action, const char *args)
{
    return (int32_t)CALL(SYS_DRIVER_CONTROL, name, action, args, 0, 0);
}

static int32_t irq_enable(uint32_t irq)
{
    return (int32_t)CALL(SYS_IRQ_ENABLE, irq, 0, 0, 0, 0);
}

static int32_t driver_publish(uint32_t kind, const void *data, uint32_t size)
{
    return (int32_t)CALL(SYS_DRIVER_PUBLISH, kind, data, size, 0, 0);
}

static int32_t driver_device(uint32_t request, uint32_t a, uint32_t b, uint32_t result[4])
{
    return (int32_t)CALL(SYS_DRIVER_DEVICE, request, a, b, result, 0);
}

static bool random_bytes(void *buffer, uint32_t size)
{
    uint8_t *bytes = buffer;
    while (size)
    {
        uint32_t part = size < SYS_RANDOM_LIMIT ? size : SYS_RANDOM_LIMIT;
        if (CALL(SYS_RANDOM, bytes, part, 0, 0, 0) != 1)
            return false;
        bytes += part;
        size -= part;
    }
    return true;
}

static bool device_info(uint32_t index, device_info_t *info)
{
    return CALL(SYS_DEVICE_INFO, index, info, sizeof(device_info_t), 0, 0) == 1;
}

static fat32_result_t list_long(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                                uint32_t *count)
{
    return (fat32_result_t)CALL(SYS_LIST_LONG, path, entries, skip, limit, count);
}
static fat32_result_t stat_long(const char *path, fs_entry_t *entry)
{
    return (fat32_result_t)CALL(SYS_STAT_LONG, path, entry, 0, 0, 0);
}
static bool volume(uint32_t index, fs_volume_t *info)
{
    return CALL(SYS_VOLUME_LIST, index, info, 0, 0, 0) == 1;
}
static char mount_volume(uint32_t disk, uint32_t partition, char letter, bool read_only)
{
    return (char)CALL(SYS_MOUNT_VOLUME, disk, partition, (uint8_t)letter, read_only, 0);
}
static fat32_result_t unmount(char letter)
{
    return (fat32_result_t)CALL(SYS_UNMOUNT, (uint8_t)letter, 0, 0, 0, 0);
}
static bool disk_io(disk_io_t *io)
{
    return CALL(SYS_DISK_IO, io, 0, 0, 0, 0) == 1;
}
static fat32_result_t set_mode(const char *path, uint16_t mode)
{
    return (fat32_result_t)CALL(SYS_SET_MODE, path, mode, 0, 0, 0);
}
static void sync_all(void)
{
    (void)CALL(SYS_SYNC, 0, 0, 0, 0, 0);
}
static fat32_result_t fs_check(fs_check_t *check)
{
    return (fat32_result_t)CALL(SYS_FS_CHECK, check, 0, 0, 0, 0);
}
static bool disk_info(uint32_t index, disk_info_t *info)
{
    return CALL(SYS_DISK_INFO, index, info, 0, 0, 0) == 1;
}

static int32_t account(uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
    int32_t result = (int32_t)CALL(SYS_ACCOUNT, op, a, b, c, 0);
    if (op == ACCOUNT_LOGOUT) /* the new account starts in its home folder */
        (void)CALL(SYS_CWD_GET, current_directory, 0, 0, 0, 0);
    return result;
}

static app_api_t user_api = {
    .version = 21, .print = print, .putc = putc, .clear = clear, .backspace = backspace,
    .read_line = read_line, .run_program = run_program, .cwd = current_directory,
    .mount_first = mount_first, .mount = mount, .volume_info = volume_info, .list = list,
    .cat = cat, .stat = stat, .read_file = read_file, .create_file = create_file,
    .write_file = write_file, .make_directory = make_directory, .remove = remove_file,
    .copy = copy, .move = move, .get_device = get_device, .get_partition = get_partition,
    .env_set = env_set, .env_unset = env_unset, .env_get = env_get, .env_list = env_list,
    .level_get = level_get, .level_set = level_set, .reboot = reboot, .halt = halt,
    .video_open = open_video, .video_close = close_video, .video_font = read_font,
    .input_poll = poll_input, .milliseconds = milliseconds, .rtc_read = read_clock,
    .spawn = spawn, .wait = wait_process, .kill = kill_process, .get_pid = get_pid,
    .process_next = process_next, .sleep = sleep_for, .yield = yield,
    .memory_info = memory_info, .export_state = export_state,
    .msg_send = msg_send, .msg_receive = msg_receive, .shm_create = shm_create,
    .shm_map = shm_map, .shm_unmap = shm_unmap, .pty_open = pty_open, .pty_read = pty_read,
    .pty_input = pty_input, .display_open = display_open, .display_present = display_present,
    .gui_start = gui_start, .gui_stop = gui_stop, .gui_end = gui_end, .gui_info = gui_info,
    .read_at = read_at, .process_stats = process_stats, .brk = brk, .kill_one = kill_one,
    .set_priority = set_priority, .system_stats = system_stats, .driver_info = driver_info,
    .driver_control = driver_control, .irq_enable = irq_enable, .driver_publish = driver_publish,
    .driver_device = driver_device, .random = random_bytes, .device_info = device_info,
    .list_long = list_long, .stat_long = stat_long, .volume = volume, .mount_volume = mount_volume,
    .unmount = unmount, .disk_io = disk_io, .set_mode = set_mode, .sync = sync_all, .fs_check = fs_check,
    .disk_info = disk_info,
    .account = account,
    .mmap = memory_map, .munmap = memory_unmap, .process_fork = fork_process, .cpu = cpu_call,
    .power = power_call, .log = log_call, .gpu = gpu_call, .gui_screens = gui_screens, .discard = discard,
};

/* The table of system calls for a program, filled with its command line. */
const app_api_t *app_user_api(void)
{
    if (CALL(SYS_CONTEXT, &context, 0, 0, 0, 0) != 0)
        return 0;
    if (CALL(SYS_CWD_GET, current_directory, 0, 0, 0, 0) != 0)
        return 0;
    user_api.command_line = context.command_line;
    user_api.memory_above_1mb_kib = context.memory_above_1mb_kib;
    user_api.lower_memory_kib = context.lower_memory_kib;
    user_api.has_memory_info = context.has_memory_info;
    return &user_api;
}

/* Hands the current directory back and ends a Ring 3 program; kl programs return instead. */
void app_finish(int code)
{
    (void)CALL(SYS_CWD_SET, current_directory, 0, 0, 0, 0);
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    if ((cs & 3u) == 3)
        (void)CALL(SYS_EXIT, code, 0, 0, 0, 0);
}

int app_start(void)
{
    const app_api_t *api = app_user_api();
    if (!api)
        return -1;
    int code = app_entry(api);
    app_finish(code);
    return code;
}
