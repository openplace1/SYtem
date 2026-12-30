#include "shell_internal.h"
#include "app.h"
#include "console.h"
#include "fat32.h"
#include "vfs.h"

#define MAX_MATCHES 64

static char matches[MAX_MATCHES][SHELL_PATH_MAX];
static fs_entry_t match_entries[MAX_MATCHES];
static unsigned match_count;
static bool match_overflow;
static char match_directory[SHELL_PATH_MAX];
static char match_pattern[SHELL_PATH_MAX];
static bool last_file_char_was_newline;
static bool listing_directories;

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static void print_entry(const fat32_entry_t *entry)
{
    console_print(entry->directory ? "<DIR> " : "      ");
    console_print(entry->name);
    if (!entry->directory)
    {
        console_print("  ");
        console_print_u32(entry->size);
        console_print(" B");
    }
    console_putc('\n');
}

static void print_listed(const fat32_entry_t *entry)
{
    if (entry->directory == listing_directories)
        print_entry(entry);
}

/* A folder entry by its long name, as ls shows it */
static void print_long(const fs_entry_t *entry)
{
    bool directory = (entry->flags & FS_ENTRY_DIRECTORY) != 0;
    console_print(directory ? "<DIR> " : "      ");
    console_print(entry->name);
    if (!directory)
    {
        console_print("  ");
        console_print_u32(entry->size);
        console_print(" B");
    }
    console_putc('\n');
}

static bool dot_name(const char *name)
{
    return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

/* The entries of match_directory whose long names fit match_pattern */
static fat32_result_t collect_matches(void)
{
    static fs_entry_t batch[16];
    uint32_t skip = 0;
    for (;;)
    {
        uint32_t count = 0;
        fat32_result_t result = vfs_list(match_directory, skip, batch, 16, &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count; ++i)
        {
            const char *name = batch[i].name;
            if (dot_name(name) || !path_glob_match(match_pattern, name))
                continue;
            if (match_count == MAX_MATCHES || !path_join(match_directory, name, matches[match_count]))
            {
                match_overflow = true;
                return FAT32_OK;
            }
            ++match_count;
        }
        if (count < 16)
            return FAT32_OK;
        skip += count;
    }
}

static fat32_result_t collect_paths(const char *input)
{
    char path[SHELL_PATH_MAX];
    if (!shell_resolve(input, path))
        return FAT32_INVALID_NAME;
    match_count = 0;
    match_overflow = false;
    if (!path_has_glob(path))
    {
        for (unsigned i = 0; i < SHELL_PATH_MAX; ++i)
        {
            matches[0][i] = path[i];
            if (!path[i])
                break;
        }
        match_count = 1;
        return FAT32_OK;
    }
    if (!path_split_pattern(path, match_directory, match_pattern) || path_has_glob(match_directory))
        return FAT32_INVALID_NAME;
    fat32_result_t result = collect_matches();
    if (result != FAT32_OK)
        return result;
    if (match_overflow)
        return FAT32_TOO_LARGE;
    return match_count ? FAT32_OK : FAT32_NOT_FOUND;
}

static void file_char(char c)
{
    if (c == '\r')
        return;
    if (c == '\n')
    {
        console_putc('\n');
        last_file_char_was_newline = true;
    }
    else
    {
        console_putc(c == '\t' ? ' ' : ((c >= 32 && c <= 126) || (uint8_t)c >= 0x80 ? c : '.'));
        last_file_char_was_newline = false;
    }
}

/* Long names, folders first; false when the system has no long names (older kernels). */
static bool list_long(const char *path)
{
    static fs_entry_t batch[16];
    for (unsigned pass = 0; pass < 2; ++pass)
    {
        uint32_t skip = 0;
        for (;;)
        {
            uint32_t count = 0;
            fat32_result_t result = vfs_list(path, skip, batch, 16, &count);
            if (result == FAT32_UNSUPPORTED)
                return false;
            if (result != FAT32_OK)
            {
                shell_report_fs_error(result);
                return true;
            }
            for (uint32_t i = 0; i < count; ++i)
                if (((batch[i].flags & FS_ENTRY_DIRECTORY) != 0) == (pass == 0))
                    print_long(&batch[i]);
            if (count < 16)
                break;
            skip += count;
        }
    }
    return true;
}

void command_ls(const char *input)
{
    char path[SHELL_PATH_MAX];
    if (!shell_resolve(input ? input : "", path))
        return;
    if (path_has_glob(path))
    {
        fat32_result_t result = collect_paths(path);
        if (result != FAT32_OK)
        {
            shell_report_fs_error(result);
            return;
        }
        unsigned found = 0;
        for (unsigned i = 0; i < match_count; ++i)
        {
            result = vfs_stat(matches[i], &match_entries[found]);
            if (result == FAT32_OK)
                ++found;
            else
                shell_report_fs_error(result);
        }
        for (unsigned pass = 0; pass < 2; ++pass)
            for (unsigned i = 0; i < found; ++i)
                if (((match_entries[i].flags & FS_ENTRY_DIRECTORY) != 0) == (pass == 0))
                    print_long(&match_entries[i]);
        return;
    }
    fs_entry_t long_entry;
    if (vfs_stat(path, &long_entry) == FAT32_OK && !(long_entry.flags & FS_ENTRY_DIRECTORY))
    {
        print_long(&long_entry);
        return;
    }
    fat32_entry_t entry;
    fat32_result_t result = fat32_stat(path, &entry);
    if (result != FAT32_OK)
        shell_report_fs_error(result);
    else if (entry.directory && list_long(path))
        return;
    else if (entry.directory)
    {
        /* Directories are listed before files; each group keeps the on-disk order. */
        listing_directories = true;
        result = fat32_list(path, print_listed);
        listing_directories = false;
        if (result == FAT32_OK)
            result = fat32_list(path, print_listed);
        shell_report_fs_error(result);
    }
    else
        print_entry(&entry);
}

void command_cat(const char *input)
{
    fat32_result_t result = collect_paths(input);
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return;
    }
    for (unsigned i = 0; i < match_count; ++i)
    {
        if (match_count > 1)
        {
            console_print("==> ");
            console_print(matches[i]);
            console_print(" <==\n");
        }
        last_file_char_was_newline = false;
        result = fat32_cat(matches[i], file_char);
        if (result != FAT32_OK)
            shell_report_fs_error(result);
        else if (!last_file_char_was_newline)
            console_putc('\n');
    }
}

void command_remove(const char *input, bool directory)
{
    fat32_result_t result = collect_paths(input);
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return;
    }
    for (unsigned i = 0; i < match_count; ++i)
    {
        result = fat32_remove(matches[i], directory);
        if (result == FAT32_OK)
        {
            console_print("Removed ");
            console_print(matches[i]);
            console_putc('\n');
        }
        else
        {
            console_print(matches[i]);
            console_print(": ");
            shell_report_fs_error(result);
        }
    }
}

static bool path_prefix(const char *path, const char *prefix)
{
    while (*path && *prefix && upper(*path) == upper(*prefix))
    {
        ++path;
        ++prefix;
    }
    return !*prefix && (*path == '/' || *path == '\0');
}

static void update_cwd_after_move(const char *source, const char *destination)
{
    if (!path_prefix(shell_cwd, source))
        return;
    const char *suffix = shell_cwd;
    const char *prefix = source;
    while (*prefix)
    {
        ++suffix;
        ++prefix;
    }
    char updated[SHELL_PATH_MAX];
    unsigned length = 0;
    while (destination[length] && length < SHELL_PATH_MAX - 1)
    {
        updated[length] = destination[length];
        ++length;
    }
    while (*suffix && length < SHELL_PATH_MAX - 1)
        updated[length++] = *suffix++;
    updated[length] = '\0';
    if (*suffix)
        return;
    for (unsigned i = 0; i <= length; ++i)
        shell_cwd[i] = updated[i];
    shell_export_state();
}

void command_copy_move(const char *source, const char *destination, bool move)
{
    fat32_result_t result = collect_paths(source);
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return;
    }
    char target[SHELL_PATH_MAX];
    if (!shell_resolve(destination, target))
        return;
    if (path_has_glob(target))
    {
        console_print("Destination cannot contain wildcards.\n");
        return;
    }
    fat32_entry_t target_entry;
    result = fat32_stat(target, &target_entry);
    bool target_is_directory = result == FAT32_OK && target_entry.directory;
    if (result != FAT32_OK && result != FAT32_NOT_FOUND)
    {
        shell_report_fs_error(result);
        return;
    }
    if (match_count > 1 && !target_is_directory)
    {
        console_print("Multiple sources require an existing destination directory.\n");
        return;
    }
    for (unsigned i = 0; i < match_count; ++i)
    {
        char final_path[SHELL_PATH_MAX];
        if (target_is_directory)
        {
            if (!path_join(target, path_basename(matches[i]), final_path))
            {
                console_print("Destination path is too long.\n");
                return;
            }
        }
        else
        {
            unsigned j = 0;
            do
            {
                final_path[j] = target[j];
            } while (target[j++] && j < SHELL_PATH_MAX);
        }
        result = move ? fat32_move(matches[i], final_path) : fat32_copy(matches[i], final_path);
        if (result == FAT32_OK)
        {
            if (move)
                update_cwd_after_move(matches[i], final_path);
            console_print(move ? "Moved " : "Copied ");
            console_print(matches[i]);
            console_print(" -> ");
            console_print(final_path);
            console_putc('\n');
        }
        else
        {
            /* Either side may be the protected or missing one, so both are named. */
            console_print(matches[i]);
            console_print(" -> ");
            console_print(final_path);
            console_print(": ");
            shell_report_fs_error(result);
        }
    }
}

void command_run(const char *input)
{
    char path[SHELL_PATH_MAX];
    if (!shell_resolve(input, path))
        return;
    if (path_has_glob(path))
    {
        console_print("Run expects one file.\n");
        return;
    }
    (void)app_run(path, shell_memory_kib);
}
