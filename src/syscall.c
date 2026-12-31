#include "klog.h"
#include "acpi.h"
#include "accounts.h"
#include "arch.h"
#include "app.h"
#include "ata.h"
#include "cd.h"
#include "console.h"
#include "driver.h"
#include "environment.h"
#include "fat32.h"
#include "gpu_draw.h"
#include "igd.h"
#include "kernel_app.h"
#include "input.h"
#include "io.h"
#include "ipc.h"
#include "levels.h"
#include "vfs.h"
#include "mbr.h"
#include "mbr.h"
#include "process.h"
#include "smp.h"
#include "power.h"
#include "pty.h"
#include "random.h"
#include "rtc.h"
#include "scheduler.h"
#include "session.h"
#include "shm.h"
#include "syscall.h"
#include "timer.h"
#include "video.h"
#include <stdint.h>

#define TEXT_CAPACITY APP_COMMAND_CAPACITY /* paths and command lines */

/* Buffers passed by a program must lie in its own window; their pages are mapped here so the
   kernel never faults on them later, even while the program waits inside a call. */
/* Pictures of desktop programs are written in one call. */
#define WRITE_LIMIT (8u * 1024u * 1024u)

/* Buffers the kernel only reads, such as text to print or data to save. */
static bool user_range(uint32_t address, uint32_t size)
{
    return process_user_range(address, size, false);
}

/* Buffers the kernel fills; the program must be able to write them itself. */
static bool user_buffer(uint32_t address, uint32_t size)
{
    return process_user_range(address, size, true);
}

static bool user_text(uint32_t address, char *out, unsigned capacity)
{
    if (!address || !capacity)
        return false;
    for (unsigned i = 0; i < capacity; ++i)
    {
        if ((i == 0 || ((address + i) & 0xFFFu) == 0) && !user_range(address + i, 1))
            return false;
        out[i] = *(const char *)(uintptr_t)(address + i);
        if (!out[i])
            return true;
    }
    return false;
}

static fat32_entry_t *list_output;
static uint32_t list_skip;
static uint32_t list_limit;
static uint32_t list_seen;
static char *env_name;
static char *env_value;
static uint32_t env_target;
static uint32_t env_seen;

static fs_check_t *check_output;
static uint32_t check_used;

/* While a volume of a disk is mounted, its partition table and the gaps between partitions
   stay as they are: raw writes go only inside partitions that are not mounted. */
static bool raw_write_allowed(unsigned disk, uint32_t lba, uint32_t count)
{
    if (!vfs_disk_mounted(disk))
        return true;
    unsigned limit = mbr_partition_limit(disk);
    for (unsigned number = 1; number <= limit; ++number)
    {
        mbr_partition_t partition;
        if (mbr_get_partition(disk, number, &partition) && lba >= partition.start_lba &&
            lba - partition.start_lba < partition.sectors && count <= partition.sectors - (lba - partition.start_lba))
            return true;
    }
    return false;
}

static void check_line(const char *line)
{
    if (!check_output)
        return;
    while (*line && check_used + 2 < sizeof(check_output->report))
        check_output->report[check_used++] = *line++;
    if (check_used + 1 < sizeof(check_output->report))
        check_output->report[check_used++] = '\n';
    check_output->report[check_used] = '\0';
}

static void old_to_long(const fat32_entry_t *old, fs_entry_t *entry)
{
    for (unsigned i = 0; i < sizeof(*entry); ++i)
        ((uint8_t *)entry)[i] = 0;
    for (unsigned i = 0; i < sizeof(old->name) && old->name[i]; ++i)
        entry->name[i] = entry->alias[i] = old->name[i];
    entry->flags = (old->directory ? FS_ENTRY_DIRECTORY : 0) | FS_ENTRY_READ_ONLY;
    entry->mode = old->directory ? 0555 : 0444;
    entry->size = old->size;
    entry->id = old->cluster;
}

static bool ring0(const trap_frame_t *frame)
{
    return (frame->cs & 3u) == 0;
}

/* net typed at the system shell prompt and Setup may save the network settings. */
static bool may_change_file(const trap_frame_t *frame, const char *path)
{
    char inside[FS_PATH_CAPACITY];
    if (cd_path(path, inside))
        return false; /* the disc is read-only, also in Ring 0 */
    if (!ring0(frame) && !account_may_write(process_current, path))
        return false;
    return ring0(frame) || !level_path_protected(path) ||
           (process_current &&
            (process_current->authorization == TICKET_NET || process_current->authorization == TICKET_SETUP) &&
            driver_network_settings(path));
}

/* SYStore's ticket, for users without administrator rights: a program of /Store may be copied
   to /GUI/Apps when it is not there yet, and a program the repository has may be removed. */
static bool store_ticket(void)
{
    return process_current && process_current->authorization == TICKET_STORE;
}

/* A new program, or an update of one the store's record names (never a program of the system) */
static bool store_may_install(const char *source, const char *target)
{
    fs_entry_t entry;
    return store_ticket() && level_store_install(source, target) && !level_path_protected(target) &&
           (vfs_stat(target, &entry) == FAT32_NOT_FOUND || level_store_recorded(target));
}

/* The store's record of what it installed, /GUI/Apps/STORE.CFG */
static bool store_may_record(const char *path)
{
    return store_ticket() && level_store_record_file(path) && !level_path_protected(path);
}

/* The apps SYStore downloads from the repositories, in /Store/Net */
static bool store_may_download(const char *path)
{
    return store_ticket() && level_store_download(path) && !level_path_protected(path);
}

static bool store_may_remove(const char *target)
{
    return store_ticket() && !level_path_protected(target) && level_store_remove(target);
}

static bool approve_ring0(const char *path)
{
    char response[8];
    console_print("WARNING: kl runs in Ring 0 with full access to kernel memory and I/O.\n");
    console_print("Program: ");
    console_print(path);
    console_putc('\n');
    kernel_read_line("Type YES to confirm Ring 0: ", response, sizeof(response));
    if (response[0] == 'Y' && response[1] == 'E' && response[2] == 'S' && !response[3])
        return true;
    console_print("Level change cancelled.\n");
    return false;
}

bool system_level_set(const char *path, bool kernel)
{
    if (kernel && !approve_ring0(path))
        return false;
    return level_set(path, kernel);
}

static void list_visit(const fat32_entry_t *entry)
{
    if (list_seen >= list_skip && list_seen - list_skip < list_limit)
        list_output[list_seen - list_skip] = *entry;
    ++list_seen;
}

/* The root of the volume, which shows the CD folder while a CD driver runs */
static bool root_path(const char *path)
{
    char absolute[130] = "/";
    char canonical[LEVEL_PATH_CAPACITY];
    unsigned i = 0;
    while (path[i] && i < 127)
    {
        absolute[i + (*path != '/')] = path[i];
        ++i;
    }
    absolute[i + (*path != '/')] = '\0';
    return level_canonical_path(absolute, canonical) && canonical[0] == '/' && !canonical[1];
}

static void env_visit(const char *name, const char *value)
{
    if (env_seen++ != env_target)
        return;
    unsigned i = 0;
    do
    {
        env_name[i] = name[i];
    } while (name[i++] && i < ENVIRONMENT_NAME_CAPACITY);
    i = 0;
    do
    {
        env_value[i] = value[i];
    } while (value[i++] && i < ENVIRONMENT_VALUE_CAPACITY);
}

void system_reboot(void)
{
    vfs_sync();
    console_print("Restarting...\n");
    for (unsigned i = 0; i < 100000; ++i)
        if (!(inb(0x64) & 2))
            break;
    outb(0x64, 0xFE);
    outb(0xCF9, 0x06);
    for (;;)
        __asm__ volatile("cli; hlt");
}

void system_halt(void)
{
    vfs_sync();
    power_before_off();
    console_print("System halted.\n");
    /* The text reaches COM1 before the power goes */
    for (uint32_t i = 0; i < 100000u && !(inb(0x3FD) & 0x40u); ++i)
        ;
    (void)acpi_power_off();
    console_print("The computer could not be turned off; it is safe to switch it off now.\n");
    for (;;)
        __asm__ volatile("cli; hlt");
}

/* SYS_ACCOUNT: texts and buffers are checked and copied here (accounts.h) */
static int32_t account_request(const trap_frame_t *f, uint32_t op, uint32_t a, uint32_t b, uint32_t c)
{
    process_t *self = process_current;
    bool kernel = ring0(f);
    char name[32];
    /* on the stack: checking a password lets other processes run, which may call this too */
    char old[ACCOUNT_PASSWORD_CAPACITY];
    char password[ACCOUNT_PASSWORD_CAPACITY];
    int32_t result = -1;
    switch (op)
    {
    case ACCOUNT_SELF:
        if (user_buffer(a, sizeof(account_info_t)))
            result = account_self(self, (account_info_t *)(uintptr_t)a);
        break;
    case ACCOUNT_LIST:
        if (user_buffer(b, sizeof(account_info_t)))
            result = account_list(a, (account_info_t *)(uintptr_t)b);
        break;
    case ACCOUNT_ADD:
        if (user_text(a, name, sizeof(name)) && user_text(b, password, sizeof(password)))
            result = account_add(self, kernel, name, password, c != 0);
        break;
    case ACCOUNT_REMOVE:
        if (user_text(a, name, sizeof(name)))
            result = account_remove(self, kernel, name);
        break;
    case ACCOUNT_PASSWORD:
        if ((!a || user_text(a, name, sizeof(name))) && (!b || user_text(b, old, sizeof(old))) &&
            user_text(c, password, sizeof(password)))
            result = account_password(self, kernel, a ? name : 0, b ? old : 0, password);
        break;
    case ACCOUNT_LOGOUT:
        result = account_logout(self);
        break;
    case ACCOUNT_READ_SECRET:
        if (user_text(a, name, sizeof(name)) && c && c <= 256 && user_buffer(b, c))
        {
            kernel_read_secret(name, (char *)(uintptr_t)b, c);
            result = 0;
        }
        break;
    case ACCOUNT_SET_ADMIN:
        if (user_text(a, name, sizeof(name)))
            result = account_set_admin(self, kernel, name, b != 0);
        break;
    case ACCOUNT_LOGIN:
        if (user_text(a, name, sizeof(name)) && user_text(b, password, sizeof(password)))
            result = account_login_as(self, name, password);
        break;
    case ACCOUNT_SET_AUTO:
        if (!a || user_text(a, name, sizeof(name)))
            result = account_set_auto(self, kernel, a ? name : 0);
        break;
    case ACCOUNT_AUTOLOGIN:
        result = account_login_auto(self);
        break;
    case ACCOUNT_SESSION:
        if (user_buffer(b, sizeof(account_info_t)))
            result = account_session(self, a, (account_info_t *)(uintptr_t)b);
        break;
    case ACCOUNT_UNLOCK:
        if (user_text(b, password, sizeof(password)))
            result = account_unlock(self, a, password);
        break;
    }
    for (unsigned i = 0; i < sizeof(password); ++i)
        ((volatile char *)old)[i] = ((volatile char *)password)[i] = 0;
    return result;
}

/* Calls that read a file or a folder by the path in their first argument */
static bool reads_path(uint32_t call)
{
    return call == SYS_LIST_BATCH || call == SYS_CAT_BATCH || call == SYS_READ_FILE || call == SYS_LIST_LONG ||
           call == SYS_COPY || call == SYS_CWD_SET;
}

void syscall_dispatch(trap_frame_t *f)
{
    uint32_t a = f->rbx, b = f->rcx, c = f->rdx, d = f->rsi, e = f->rdi;
    uint32_t call = f->rax;
    process_t *self = process_current;
    char first_text[TEXT_CAPACITY];
    char second_text[TEXT_CAPACITY];
    char inside[FS_PATH_CAPACITY];
    f->rax = (uint32_t)-1;
    if (!self)
        return;
    power_deferred();
    if (self->login_pending)
    {
        self->login_pending = false;
        accounts_login(self);
    }
    if (reads_path(call) && !ring0(f))
    {
        if (!user_text(a, first_text, TEXT_CAPACITY))
            return;
        if (!account_may_read(self, first_text))
        {
            f->rax = call == SYS_CWD_SET ? 0 : (uint32_t)FAT32_PERMISSION;
            return;
        }
    }
    switch (call)
    {
    case SYS_EXIT:
        process_exit((int32_t)a);
    case SYS_PRINT:
        if (user_text(a, first_text, sizeof(first_text)))
        {
            console_program_output(true);
            console_print(first_text);
            console_program_output(false);
            f->rax = 0;
        }
        break;
    case SYS_PUTC:
    case SYS_CLEAR:
    case SYS_BACKSPACE:
        console_program_output(true);
        if (call == SYS_PUTC)
            console_putc((char)a);
        else if (call == SYS_CLEAR)
            console_clear();
        else
            console_backspace();
        console_program_output(false);
        f->rax = 0;
        break;
    case SYS_READ_LINE:
        if (user_text(a, first_text, sizeof(first_text)) && b <= 8193 && b && user_buffer(c, b))
        {
            kernel_read_line(first_text, (char *)(uintptr_t)c, b);
            app_note_interactive_line((const char *)(uintptr_t)c);
            f->rax = 0;
        }
        break;
    case SYS_RUN:
        if (user_text(a, first_text, PROCESS_PATH_CAPACITY) &&
            user_text(b, second_text, PROCESS_ARGS_CAPACITY))
            f->rax = loader_run(first_text, second_text, c != 0);
        break;
    case SYS_CONTEXT:
        if (user_buffer(a, sizeof(app_context_t)))
        {
            app_context((app_context_t *)(uintptr_t)a);
            f->rax = 0;
        }
        break;
    case SYS_CWD_GET:
        if (user_buffer(a, PROCESS_CWD_CAPACITY))
        {
            const char *source = self->cwd;
            char *target = (char *)(uintptr_t)a;
            unsigned i = 0;
            do
            {
                target[i] = source[i];
            } while (source[i++] && i < PROCESS_CWD_CAPACITY);
            f->rax = 0;
        }
        break;
    case SYS_CWD_SET:
        if (user_text(a, first_text, PROCESS_CWD_CAPACITY))
            f->rax = app_set_cwd(first_text);
        break;
    case SYS_MOUNT_FIRST:
        if (ring0(f) || app_mount_authorized())
            f->rax = fat32_mount_first();
        else
            f->rax = 0;
        break;
    case SYS_MOUNT:
        if (ring0(f) || app_mount_authorized())
            f->rax = fat32_mount(a, b);
        else
            f->rax = 0;
        break;
    case SYS_VOLUME_INFO:
        if (user_buffer(a, sizeof(fat32_volume_info_t)))
            f->rax = fat32_volume_info((fat32_volume_info_t *)(uintptr_t)a);
        break;
    case SYS_LIST_BATCH:
        if (user_text(a, first_text, TEXT_CAPACITY) && d <= 32 && d && c <= 4096 &&
            user_buffer(b, d * sizeof(fat32_entry_t)) && user_buffer(e, sizeof(uint32_t)))
        {
            uint32_t count = 0;
            if (cd_path(first_text, inside))
            {
                f->rax = cd_list(inside, c, (fat32_entry_t *)(uintptr_t)b, d, &count);
                *(uint32_t *)(uintptr_t)e = count;
                break;
            }
            /* The listing state is shared, so the volume is held while it is in use. */
            fat32_lock();
            list_output = (fat32_entry_t *)(uintptr_t)b;
            list_skip = c;
            list_limit = d;
            list_seen = 0;
            fat32_result_t result = fat32_list(first_text, list_visit);
            if (result == FAT32_OK && cd_available() && root_path(first_text))
                list_visit(&(fat32_entry_t){.name = "CD", .directory = true});
            count = list_seen > c ? list_seen - c : 0;
            fat32_unlock();
            if (count > d)
                count = d;
            *(uint32_t *)(uintptr_t)e = count;
            f->rax = result;
        }
        break;
    case SYS_CAT_BATCH:
        if (user_text(a, first_text, TEXT_CAPACITY) && d <= 65536 && d && c <= 0x1000000 &&
            user_buffer(b, d) && user_buffer(e, sizeof(uint32_t)))
        {
            uint32_t count = 0;
            f->rax = cd_path(first_text, inside)
                         ? cd_read(inside, c, (uint8_t *)(uintptr_t)b, d, &count)
                         : fat32_read_range(first_text, c, (uint8_t *)(uintptr_t)b, d, &count);
            *(uint32_t *)(uintptr_t)e = count;
        }
        break;
    case SYS_STAT:
        if (user_text(a, first_text, TEXT_CAPACITY) && user_buffer(b, sizeof(fat32_entry_t)))
            f->rax = cd_path(first_text, inside)
                         ? cd_stat(inside, (fat32_entry_t *)(uintptr_t)b)
                         : fat32_stat(first_text, (fat32_entry_t *)(uintptr_t)b);
        break;
    case SYS_READ_FILE:
        if (user_text(a, first_text, TEXT_CAPACITY) && b <= 128u * 1024u && user_buffer(c, b) &&
            user_buffer(d, sizeof(uint32_t)))
            f->rax = cd_path(first_text, inside)
                         ? cd_read_file(inside, (uint8_t *)(uintptr_t)c, b, (uint32_t *)(uintptr_t)d)
                         : fat32_read_file(first_text, (uint8_t *)(uintptr_t)c, b,
                                           (uint32_t *)(uintptr_t)d);
        break;
    case SYS_CREATE_FILE:
        if (user_text(a, first_text, TEXT_CAPACITY))
            f->rax = may_change_file(f, first_text) || store_may_record(first_text) || store_may_download(first_text)
                         ? fat32_create_file(first_text)
                         : FAT32_PERMISSION;
        break;
    case SYS_WRITE_FILE:
        if (user_text(a, first_text, TEXT_CAPACITY) && c <= WRITE_LIMIT && user_range(b, c))
            f->rax = may_change_file(f, first_text) || store_may_record(first_text) || store_may_download(first_text)
                         ? fat32_write_file(first_text, (const uint8_t *)(uintptr_t)b, c)
                         : FAT32_PERMISSION;
        break;
    case SYS_MKDIR:
        if (user_text(a, first_text, TEXT_CAPACITY))
            f->rax = may_change_file(f, first_text) || store_may_download(first_text)
                         ? fat32_make_directory(first_text)
                         : FAT32_PERMISSION;
        break;
    case SYS_REMOVE:
        if (user_text(a, first_text, TEXT_CAPACITY))
            f->rax = may_change_file(f, first_text) || (!b && store_may_remove(first_text)) ||
                             store_may_download(first_text)
                         ? fat32_remove(first_text, b != 0)
                         : FAT32_PERMISSION;
        break;
    case SYS_COPY:
    case SYS_MOVE:
        if (user_text(a, first_text, TEXT_CAPACITY) && user_text(b, second_text, TEXT_CAPACITY))
        {
            bool store_copy = call == SYS_COPY && store_may_install(first_text, second_text);
            /* a downloaded program leaves /Store/Net only with the checksum of its repository,
               whoever copies it */
            if ((!may_change_file(f, second_text) && !store_copy) ||
                (call == SYS_MOVE && !may_change_file(f, first_text)) ||
                (level_store_from_net(first_text) && !level_store_verified(first_text)))
                f->rax = FAT32_PERMISSION;
            else
            {
                /* an update from the store: the new version takes the place of the old one */
                fs_entry_t entry;
                if (store_copy && vfs_stat(second_text, &entry) == FAT32_OK)
                    (void)fat32_remove(second_text, false);
                f->rax = call == SYS_COPY && cd_path(first_text, inside)
                             ? cd_copy(inside, second_text)
                             : (call == SYS_COPY ? fat32_copy(first_text, second_text)
                                                 : fat32_move(first_text, second_text));
            }
        }
        break;
    case SYS_DEVICE:
        if (user_buffer(b, sizeof(ata_device_t)))
        {
            const ata_device_t *device = ata_get_device(a);
            if (device)
            {
                *(ata_device_t *)(uintptr_t)b = *device;
                f->rax = 1;
            }
        }
        break;
    case SYS_PARTITION:
        if (user_buffer(c, sizeof(mbr_partition_t)))
            f->rax = mbr_get_partition(a, b, (mbr_partition_t *)(uintptr_t)c);
        break;
    case SYS_ENV_SET:
        if (user_text(a, first_text, ENVIRONMENT_NAME_CAPACITY) &&
            user_text(b, second_text, ENVIRONMENT_VALUE_CAPACITY))
            f->rax = environment_set(&self->environment, first_text, second_text);
        break;
    case SYS_ENV_UNSET:
        if (user_text(a, first_text, ENVIRONMENT_NAME_CAPACITY))
            f->rax = environment_unset(&self->environment, first_text);
        break;
    case SYS_ENV_GET:
        if (user_text(a, first_text, ENVIRONMENT_NAME_CAPACITY) &&
            user_buffer(b, ENVIRONMENT_VALUE_CAPACITY))
        {
            const char *value = environment_get(&self->environment, first_text);
            if (value)
            {
                char *target = (char *)(uintptr_t)b;
                unsigned i = 0;
                do
                {
                    target[i] = value[i];
                } while (value[i++] && i < ENVIRONMENT_VALUE_CAPACITY);
                f->rax = 1;
            }
            else
                f->rax = 0;
        }
        break;
    case SYS_ENV_ITEM:
        if (user_buffer(b, ENVIRONMENT_NAME_CAPACITY) && user_buffer(c, ENVIRONMENT_VALUE_CAPACITY))
        {
            env_target = a;
            env_name = (char *)(uintptr_t)b;
            env_value = (char *)(uintptr_t)c;
            env_seen = 0;
            environment_list(&self->environment, env_visit);
            f->rax = a < env_seen;
        }
        break;
    case SYS_LEVEL_GET:
        if (user_text(a, first_text, 128))
            f->rax = level_is_kernel(first_text);
        break;
    case SYS_LEVEL_SET:
        if (user_text(a, first_text, 128))
        {
            if (!ring0(f) && !app_level_change_authorized())
            {
                console_print("Permission denied: level change requires the shell command or Ring 0.\n");
                f->rax = 0;
            }
            else
                f->rax = system_level_set(first_text, b != 0);
        }
        break;
    case SYS_REBOOT:
    case SYS_HALT:
        /* The desktop's session leader too: Start's Restart and Shut down ask it */
        if (ring0(f) || app_power_authorized(call == SYS_REBOOT ? TICKET_REBOOT : TICKET_HALT) ||
            ((self->flags & PROCESS_GUI_CORE) && level_gui_program(self->path) == LEVEL_GUI_DESKTOP))
        {
            if (call == SYS_REBOOT)
                system_reboot();
            system_halt();
        }
        console_print("Permission denied: reboot and halt must be typed at the system shell "
                      "prompt.\n");
        f->rax = 0;
        break;
    case SYS_VIDEO_OPEN:
        if (user_buffer(c, sizeof(video_info_t)))
            f->rax = video_open(a, b, (video_info_t *)(uintptr_t)c);
        break;
    case SYS_VIDEO_CLOSE:
        video_release(self->pid);
        f->rax = 0;
        break;
    case SYS_VIDEO_FONT:
        if (user_buffer(a, VIDEO_FONT_SIZE))
            f->rax = video_font((uint8_t *)(uintptr_t)a);
        break;
    case SYS_INPUT_POLL:
        if (user_buffer(a, sizeof(input_event_t)))
            f->rax = input_poll((input_event_t *)(uintptr_t)a);
        break;
    case SYS_MILLISECONDS:
        f->rax = timer_milliseconds();
        break;
    case SYS_RTC_READ:
        if (user_buffer(a, sizeof(rtc_time_t)))
            f->rax = rtc_read((rtc_time_t *)(uintptr_t)a);
        break;
    case SYS_SPAWN:
        if (user_text(a, first_text, PROCESS_PATH_CAPACITY) &&
            (!b || user_text(b, second_text, PROCESS_ARGS_CAPACITY)))
            f->rax = (uint32_t)loader_spawn(first_text, b ? second_text : "", c);
        break;
    case SYS_WAIT:
        if (!b || user_buffer(b, sizeof(int32_t)))
            f->rax = (uint32_t)process_wait((int32_t)a, (int32_t *)(uintptr_t)b);
        break;
    case SYS_KILL:
        f->rax = (uint32_t)app_kill((int32_t)a);
        break;
    case SYS_GETPID:
        f->rax = self->pid;
        break;
    case SYS_PROCESS_NEXT:
        if (user_buffer(b, sizeof(process_info_t)))
            f->rax = process_next_info(a, (process_info_t *)(uintptr_t)b);
        break;
    case SYS_PROCESS_STATS:
        if (user_buffer(b, sizeof(process_stats_t)))
            f->rax = process_stats(a, (process_stats_t *)(uintptr_t)b);
        break;
    case SYS_BRK:
        f->rax = process_brk(a);
        break;
    case SYS_DISCARD:
        f->rax = (uint32_t)process_discard(a, b);
        break;
    case SYS_MMAP:
        f->rax = 0;
        if (!d || (user_text(d, first_text, TEXT_CAPACITY) && account_may_read(self, first_text)))
            f->rax = (uint32_t)process_mmap(a, b, c, d ? first_text : 0, e);
        break;
    case SYS_MUNMAP:
        f->rax = (uint32_t)process_munmap(a, b);
        break;
    case SYS_FORK:
        f->rax = (uint32_t)process_fork(f);
        break;
    case SYS_CPU:
        f->rax = (uint32_t)PROCESS_INVALID;
        if (a != CPU_INFO || user_buffer(c, sizeof(cpu_info_t)))
            f->rax = (uint32_t)smp_call(a, b, a == CPU_INFO ? (uintptr_t)c : c);
        break;
    case SYS_KILL_ONE:
        f->rax = (uint32_t)((int32_t)a > 0 ? process_kill_one(a) : PROCESS_NO_SUCH);
        break;
    case SYS_PRIORITY:
        f->rax = (uint32_t)((int32_t)a > 0 ? process_set_priority(a, b) : PROCESS_NO_SUCH);
        break;
    case SYS_GPU:
        f->rax = (uint32_t)PROCESS_INVALID;
        if (a == GPU_INFO && user_buffer(b, 4u * sizeof(uint32_t)))
        {
            uint32_t info[4];
            (void)igd_gpu_info(info);
            uint32_t *out = (uint32_t *)(uintptr_t)b;
            for (unsigned i = 0; i < 4; ++i)
                out[i] = info[i];
            f->rax = 0;
        }
        else if (a == GPU_DRAW && user_range(b, sizeof(gpu_draw_t)))
        {
            /* read once into the kernel: another thread of the program may change it */
            static gpu_draw_t request;
            const uint8_t *from = (const uint8_t *)(uintptr_t)b;
            uint8_t *to = (uint8_t *)&request;
            for (uint32_t i = 0; i < sizeof(request); ++i)
                to[i] = from[i];
            f->rax = (uint32_t)igd_gpu_draw(&request, shm_gpu_frames, process_current);
        }
        else if (a == GPU_LENS && user_range(b, sizeof(gpu_lens_t)))
        {
            static gpu_lens_t lens;
            const uint8_t *from = (const uint8_t *)(uintptr_t)b;
            uint8_t *to = (uint8_t *)&lens;
            for (uint32_t i = 0; i < sizeof(lens); ++i)
                to[i] = from[i];
            f->rax = (uint32_t)igd_gpu_lens(&lens, shm_gpu_frames, process_current);
        }
        break;
    case SYS_LOG:
        f->rax = (uint32_t)PROCESS_INVALID;
        if (a == LOG_ADD && user_text(b, first_text, TEXT_CAPACITY))
        {
            char who[KLOG_NAME_CAPACITY];
            klog_program(process_current, who);
            klog_add(who, first_text);
            f->rax = 0;
        }
        else if (a == LOG_READ && c && c <= LOG_CAPACITY && user_buffer(b, c))
        {
            /* read into the kernel first: the user's pages may fault */
            static char copy[LOG_CAPACITY];
            uint32_t count = klog_read(copy, c);
            char *out = (char *)(uintptr_t)b;
            for (uint32_t i = 0; i < count; ++i)
                out[i] = copy[i];
            f->rax = count;
        }
        break;
    case SYS_POWER:
        f->rax = (uint32_t)PROCESS_INVALID;
        if (a == POWER_STATUS)
        {
            /* AML may sleep: the answer is made here first, then checked and copied */
            power_status_t status;
            power_status(&status);
            if (user_buffer(b, sizeof(status)))
            {
                const uint8_t *from = (const uint8_t *)&status;
                uint8_t *to = (uint8_t *)(uintptr_t)b;
                for (unsigned i = 0; i < sizeof(status); ++i)
                    to[i] = from[i];
                f->rax = 0;
            }
        }
        else if (a == POWER_AWAKE)
        {
            input_awake();
            f->rax = 0;
        }
        else if (a == POWER_IDLE)
        {
            uint32_t idle = input_idle_ms();
            f->rax = idle > 0x7FFFFFFFu ? 0x7FFFFFFFu : idle;
        }
        else if (a == POWER_SUSPEND)
        {
            /* who may halt may sleep: the system shell, halt typed at it, the session leader */
            if (!(ring0(f) || app_power_authorized(TICKET_HALT) ||
                  ((self->flags & PROCESS_GUI_CORE) && level_gui_program(self->path) == LEVEL_GUI_DESKTOP)))
                f->rax = (uint32_t)PROCESS_DENIED;
            else if (!power_suspend_allowed())
                f->rax = (uint32_t)PROCESS_NO_SLEEP;
            else
                f->rax = (uint32_t)power_suspend();
        }
        break;
    case SYS_SYSTEM_STATS:
        if (user_buffer(a, sizeof(system_stats_t)))
        {
            process_system_stats((system_stats_t *)(uintptr_t)a);
            f->rax = 1;
        }
        break;
    case SYS_DRIVER_INFO:
    {
        /* c: the size of the caller's structure; programs built before it grew pass 0. */
        uint32_t size = c ? c : DRIVER_INFO_FIRST_SIZE;
        driver_info_t info;
        if (size >= DRIVER_INFO_FIRST_SIZE && size <= sizeof(info) && user_buffer(b, size) &&
            (f->rax = driver_info(a, &info)) != 0)
            for (uint32_t i = 0; i < size; ++i)
                ((uint8_t *)(uintptr_t)b)[i] = ((const uint8_t *)&info)[i];
        break;
    }
    case SYS_DRIVER_CONTROL:
        if (user_text(a, first_text, DRIVER_NAME_CAPACITY) &&
            (!c || user_text(c, second_text, DRIVER_ARGS_CAPACITY)))
        {
            /* driver typed at the system prompt and the driver manager control every driver;
               SYStore installs and removes those of its repository when an administrator
               started it */
            bool store = b == DRIVER_INSTALL || b == DRIVER_REMOVE;
            bool allowed = ring0(f) || self->authorization == TICKET_DRIVER || self->authorization == TICKET_DRIVERS ||
                           (store && self->authorization == TICKET_STORE && account_admin(self));
            f->rax = (uint32_t)(allowed ? driver_control(first_text, b, c ? second_text : "") : PROCESS_DENIED);
        }
        break;
    case SYS_IRQ_ENABLE:
        f->rax = (uint32_t)driver_irq_enable(a);
        break;
    case SYS_DRIVER_DEVICE:
        if (user_buffer(d, 4 * sizeof(uint32_t)))
            f->rax = (uint32_t)driver_device(a, b, c, (uint32_t *)(uintptr_t)d);
        break;
    case SYS_LIST_LONG:
        if (user_text(a, first_text, TEXT_CAPACITY) && d && d <= 16 && c <= 65536 &&
            user_buffer(b, d * sizeof(fs_entry_t)) && user_buffer(e, sizeof(uint32_t)))
        {
            uint32_t count = 0;
            if (cd_path(first_text, inside))
                f->rax = cd_list_long(inside, c, (fs_entry_t *)(uintptr_t)b, d, &count);
            else
            {
                f->rax = vfs_list(first_text, c, (fs_entry_t *)(uintptr_t)b, d, &count);
                /* the CD folder after the volumes, at the end of the root */
                if (f->rax == FAT32_OK && count < d && cd_available() && root_path(first_text))
                {
                    /* the CD folder comes right after the last entry */
                    bool at_end = count > 0 || c == 0;
                    if (!at_end)
                    {
                        fs_entry_t probe;
                        uint32_t got = 0;
                        at_end = vfs_list(first_text, c - 1, &probe, 1, &got) == FAT32_OK && got == 1;
                    }
                    if (at_end)
                    {
                        fs_entry_t *entry = (fs_entry_t *)(uintptr_t)b + count;
                        old_to_long(&(fat32_entry_t){.name = "CD", .directory = true}, entry);
                        entry->flags |= FS_ENTRY_VOLUME;
                        ++count;
                    }
                }
            }
            *(uint32_t *)(uintptr_t)e = count;
        }
        break;
    case SYS_STAT_LONG:
        if (user_text(a, first_text, TEXT_CAPACITY) && user_buffer(b, sizeof(fs_entry_t)))
        {
            if (cd_path(first_text, inside))
                f->rax = cd_stat_long(inside, (fs_entry_t *)(uintptr_t)b);
            else
                f->rax = vfs_stat(first_text, (fs_entry_t *)(uintptr_t)b);
        }
        break;
    case SYS_VOLUME_LIST:
        if (user_buffer(b, sizeof(fs_volume_t)))
            f->rax = vfs_volume(a, (fs_volume_t *)(uintptr_t)b);
        break;
    case SYS_MOUNT_VOLUME:
        f->rax = ring0(f) || app_disks_authorized() ? (uint32_t)(uint8_t)vfs_mount(a, b, (char)c, d != 0) : 0;
        break;
    case SYS_UNMOUNT:
        f->rax = ring0(f) || app_disks_authorized() ? vfs_unmount((char)a) : FAT32_PERMISSION;
        break;
    case SYS_DISK_IO:
        f->rax = 0;
        if ((ring0(f) || app_disks_authorized()) && user_range(a, sizeof(disk_io_t)))
        {
            disk_io_t io = *(const disk_io_t *)(uintptr_t)a;
            uint32_t bytes = io.count * ATA_SECTOR_SIZE;
            if (!io.count || io.count > 128 || !user_buffer((uint32_t)(uintptr_t)io.buffer, bytes))
                break;
            if (io.write)
            {
                if (vfs_disk_in_use(io.disk, io.lba, io.count) || !raw_write_allowed(io.disk, io.lba, io.count))
                    break;
                f->rax = ata_write_sectors(io.disk, io.lba, io.count, io.buffer) && ata_flush(io.disk);
            }
            else
                f->rax = ata_read_sectors(io.disk, io.lba, io.count, io.buffer);
        }
        break;
    case SYS_SET_MODE:
        if (user_text(a, first_text, TEXT_CAPACITY))
            f->rax = may_change_file(f, first_text) ? vfs_set_mode(first_text, (uint16_t)b) : FAT32_PERMISSION;
        break;
    case SYS_SYNC:
        vfs_sync();
        f->rax = 0;
        break;
    case SYS_FS_CHECK:
        if ((ring0(f) || app_disks_authorized()) && user_buffer(a, sizeof(fs_check_t)))
        {
            check_output = (fs_check_t *)(uintptr_t)a;
            check_used = 0;
            check_output->report[0] = '\0';
            uint32_t problems = 0;
            f->rax = vfs_check(check_output->disk, check_output->partition, check_output->repair != 0,
                               check_line, &problems);
            check_output->problems = problems;
            check_output = 0;
        }
        else
            f->rax = FAT32_PERMISSION;
        break;
    case SYS_ACCOUNT:
        f->rax = (uint32_t)account_request(f, a, b, c, d);
        break;
    case SYS_DISK_INFO:
        if (user_buffer(b, sizeof(disk_info_t)))
        {
            const ata_device_t *device = ata_get_device(a);
            disk_info_t *info = (disk_info_t *)(uintptr_t)b;
            if (device)
            {
                for (unsigned i = 0; i < sizeof(*info); ++i)
                    ((uint8_t *)info)[i] = 0;
                for (unsigned i = 0; i < sizeof(info->model); ++i)
                    info->model[i] = device->model[i];
                info->present = device->present;
                info->kind = a == ATA_RAM_DISK      ? DISK_KIND_RAM
                             : a >= ATA_USB_FIRST    ? DISK_KIND_USB
                             : a >= ATA_NVME_FIRST   ? DISK_KIND_NVME
                             : a >= ATA_IDE_DEVICES  ? DISK_KIND_SATA
                                                     : DISK_KIND_IDE;
                info->sectors = device->sectors;
                info->gpt = device->present && mbr_is_gpt(a);
                info->partitions = device->present ? mbr_partition_limit(a) : 0;
                fs_volume_t root;
                info->boot = vfs_volume(0, &root) && root.disk == a;
                f->rax = 1;
            }
        }
        break;
    case SYS_DEVICE_INFO:
    {
        device_info_t info;
        if (c == sizeof(info) && user_buffer(b, c) && (f->rax = device_info(a, &info)) != 0)
            for (uint32_t i = 0; i < c; ++i)
                ((uint8_t *)(uintptr_t)b)[i] = ((const uint8_t *)&info)[i];
        break;
    }
    case SYS_RANDOM:
        if (b <= SYS_RANDOM_LIMIT && (!b || user_buffer(a, b)))
        {
            random_fill((void *)(uintptr_t)a, b);
            f->rax = 1;
        }
        break;
    case SYS_DRIVER_PUBLISH:
    {
        uint8_t data[64];
        /* The answers of the CD driver are large; it is the current process, so the kernel
           reads them where they are. */
        if (a == DRIVER_PUBLISH_CD || a == DRIVER_PUBLISH_USB)
        {
            if (c <= sizeof(driver_cd_answer_t) + DRIVER_CD_DATA_LIMIT && user_range(b, c))
                f->rax = (uint32_t)driver_publish(a, (const void *)(uintptr_t)b, c);
        }
        else if (c <= sizeof(data) && user_range(b, c))
        {
            for (uint32_t i = 0; i < c; ++i)
                data[i] = ((const uint8_t *)(uintptr_t)b)[i];
            f->rax = (uint32_t)driver_publish(a, data, c);
        }
        break;
    }
    case SYS_SLEEP:
        scheduler_sleep(a);
        f->rax = 0;
        break;
    case SYS_YIELD:
        scheduler_yield();
        f->rax = 0;
        break;
    case SYS_MEMORY_INFO:
        if (user_buffer(a, sizeof(memory_info_t)))
        {
            app_memory_info((memory_info_t *)(uintptr_t)a);
            f->rax = 0;
        }
        break;
    case SYS_EXPORT:
        self->flags |= PROCESS_EXPORT;
        f->rax = 0;
        break;
    case SYS_MSG_SEND:
        if (c && c <= MSG_SIZE_LIMIT && user_range(b, c))
            f->rax = (uint32_t)ipc_send(a, (const void *)(uintptr_t)b, c);
        break;
    case SYS_MSG_RECEIVE:
        if (b && user_buffer(a, b) && (!c || user_buffer(c, sizeof(uint32_t))))
        {
            uint32_t sender = 0;
            int32_t size = ipc_receive((void *)(uintptr_t)a, b, &sender, d);
            if (c)
                *(uint32_t *)(uintptr_t)c = sender;
            f->rax = (uint32_t)size;
        }
        break;
    case SYS_SHM_CREATE:
        if (user_buffer(c, sizeof(uint32_t)))
        {
            uint32_t address = 0;
            f->rax = (uint32_t)shm_create(a, b, &address);
            *(uint32_t *)(uintptr_t)c = address;
        }
        break;
    case SYS_SHM_MAP:
        if (user_buffer(c, sizeof(uint32_t)) && user_buffer(d, sizeof(uint32_t)))
        {
            uint32_t address = 0;
            uint32_t size = 0;
            f->rax = (uint32_t)shm_map(a, &address, &size);
            *(uint32_t *)(uintptr_t)c = address;
            *(uint32_t *)(uintptr_t)d = size;
        }
        break;
    case SYS_SHM_UNMAP:
        f->rax = (uint32_t)shm_unmap(a);
        break;
    case SYS_PTY_OPEN:
        f->rax = (uint32_t)pty_open();
        break;
    case SYS_PTY_READ:
        if (c && user_buffer(b, c) && (!d || user_buffer(d, sizeof(uint32_t))))
            f->rax = (uint32_t)pty_read(a, (char *)(uintptr_t)b, c, (uint32_t *)(uintptr_t)d);
        break;
    case SYS_PTY_INPUT:
        if (c && c <= PTY_INPUT_LIMIT && user_range(b, c))
            f->rax = (uint32_t)pty_input(a, (const uint8_t *)(uintptr_t)b, c);
        break;
    case SYS_DISPLAY_OPEN:
        f->rax = (uint32_t)session_display_open(a, b);
        break;
    case SYS_DISPLAY_PRESENT:
        if (c && c <= DISPLAY_RECT_LIMIT && user_range(b, c * sizeof(display_rect_t)))
            f->rax = (uint32_t)session_display_present(a, (const display_rect_t *)(uintptr_t)b, c);
        break;
    case SYS_GUI_START:
        f->rax = (uint32_t)session_start();
        break;
    case SYS_GUI_STOP:
        f->rax = (uint32_t)session_stop();
        break;
    case SYS_GUI_END:
        f->rax = session_end() == 0;
        break;
    case SYS_GUI_INFO:
        if (b == 1 && user_buffer(a, sizeof(gui_screens_t)))
        {
            session_screens((gui_screens_t *)(uintptr_t)a);
            f->rax = 0;
        }
        else if (b == 0 && user_buffer(a, sizeof(gui_info_t)))
        {
            session_info((gui_info_t *)(uintptr_t)a);
            f->rax = 0;
        }
        break;
    default:
        break;
    }
}
