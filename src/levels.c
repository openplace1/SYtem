#include "crypto.h"
#include "levels.h"
#include "fat32.h"
#include "vfs.h"
#include <stdint.h>

#define LEVEL_FILE "/LEVELS.CFG"
#define LEVEL_CAPACITY 4096u
static uint8_t data[LEVEL_CAPACITY];
static uint8_t rewritten[LEVEL_CAPACITY];
extern const char *kernel_shell_path(void);

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool valid_path(const char *path)
{
    if (!path || *path != '/')
        return false;
    unsigned size = 0;
    while (path[size])
    {
        char c = path[size++];
        if (size >= 128 || c < 33 || c > 126 || c == '=' || c == '*' || c == '?')
            return false;
    }
    return size > 5 && upper(path[size - 4]) == '.' && upper(path[size - 3]) == 'B' &&
           upper(path[size - 2]) == 'I' && upper(path[size - 1]) == 'N';
}

static bool same_path(const uint8_t *line, unsigned length, const char *path)
{
    unsigned index = 0;
    while (index < length && path[index] && upper((char)line[index]) == upper(path[index]))
        ++index;
    return index == length && !path[index];
}

static bool read_levels(uint32_t *size)
{
    fat32_result_t result = fat32_read_file(LEVEL_FILE, data, LEVEL_CAPACITY, size);
    if (result == FAT32_NOT_FOUND)
    {
        *size = 0;
        return true;
    }
    return result == FAT32_OK;
}

static bool canonical_path(const char *path, char output[LEVEL_PATH_CAPACITY])
{
    if (!path || *path != '/')
        return false;
    unsigned used = 1;
    output[0] = '/';
    unsigned position = 1;
    while (path[position])
    {
        while (path[position] == '/')
            ++position;
        if (!path[position])
            break;
        unsigned start = position;
        while (path[position] && path[position] != '/')
        {
            if (position >= LEVEL_PATH_CAPACITY - 1 || (uint8_t)path[position] < 32 || path[position] == 127 ||
                path[position] == '*' || path[position] == '?')
                return false;
            ++position;
        }
        unsigned length = position - start;
        if (length == 1 && path[start] == '.')
            continue;
        if (length == 2 && path[start] == '.' && path[start + 1] == '.')
        {
            if (used > 1)
            {
                while (used > 1 && output[used - 1] != '/')
                    --used;
                if (used > 1)
                    --used;
            }
            continue;
        }
        if (used > 1)
            output[used++] = '/';
        if (used + length >= LEVEL_PATH_CAPACITY)
            return false;
        for (unsigned i = 0; i < length; ++i)
            output[used++] = upper(path[start + i]);
    }
    output[used] = '\0';
    return true;
}

static bool covers(const char *modified, const char *guarded)
{
    unsigned i = 0;
    while (modified[i] && guarded[i] && modified[i] == guarded[i])
        ++i;
    return !modified[i] && (!guarded[i] || modified[i - 1] == '/' || guarded[i] == '/');
}

/* True for paths inside the directory, not for the directory itself. */
static bool inside(const char *path, const char *directory)
{
    unsigned i = 0;
    while (directory[i] && path[i] == directory[i])
        ++i;
    return !directory[i] && path[i] == '/' && path[i + 1];
}

#define GUI_DESKTOP "/GUI/DESKTOP.BIN"
#define GUI_CORE "/GUI/CORE"
#define GUI_COMPOSITOR "/GUI/CORE/COMPOSITOR.BIN" /* upper case: compared with canonical paths */
#define GUI_SETUP "/GUI/APPS/SETUP.BIN"
#define GUI_DRIVERS "/GUI/APPS/DRIVERS.BIN"
#define GUI_ACCOUNTS "/GUI/APPS/ACCOUNTS.BIN"
#define GUI_DISKS "/GUI/APPS/DISKS.BIN"
#define GUI_INSTALL "/GUI/APPS/INSTALL.BIN"
#define GUI_STORE "/GUI/APPS/STORE.BIN"
#define STORE_FOLDER "/STORE/"
#define STORE_NET "/STORE/NET/"
#define APPS_FOLDER "/GUI/APPS/"
#define STORE_RECORD "/GUI/APPS/STORE.CFG"
#define DRIVER_DIRECTORY "/DRIVERS"

static bool same_text(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool same_prefix(const char *text, const char *prefix)
{
    while (*prefix && *text == *prefix)
    {
        ++text;
        ++prefix;
    }
    return !*prefix;
}

int level_gui_program(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    if (!canonical_path(path, canonical))
        return LEVEL_GUI_NONE;
    if (same_text(canonical, GUI_DESKTOP))
        return LEVEL_GUI_DESKTOP;
    if (same_text(canonical, GUI_COMPOSITOR))
        return LEVEL_GUI_COMPOSITOR;
    return inside(canonical, GUI_CORE) ? LEVEL_GUI_CORE : LEVEL_GUI_NONE;
}

bool level_setup_program(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return canonical_path(path, canonical) && same_text(canonical, GUI_SETUP);
}

bool level_disk_program(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return canonical_path(path, canonical) && (same_text(canonical, GUI_DISKS) || same_text(canonical, GUI_INSTALL));
}

bool level_accounts_program(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return canonical_path(path, canonical) &&
           (same_text(canonical, GUI_ACCOUNTS) || same_text(canonical, "/GUI/CORE/WELCOME.BIN"));
}

bool level_driver_manager(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return canonical_path(path, canonical) && same_text(canonical, GUI_DRIVERS);
}

bool level_store_program(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return canonical_path(path, canonical) && same_text(canonical, GUI_STORE);
}

/* The rest of a canonical path after prefix, when it is one plain name ending in .BIN. */
static const char *program_after(const char *path, const char *prefix)
{
    unsigned i = 0;
    while (prefix[i] && path[i] == prefix[i])
        ++i;
    if (prefix[i])
        return 0;
    const char *name = path + i;
    unsigned length = 0;
    while (name[length])
        if (name[length++] == '/')
            return 0;
    if (length < 5 || !same_text(name + length - 4, ".BIN"))
        return 0;
    return name;
}

/* Paths the store ticket takes have no . or .. parts, so the file system finds the same file. */
static bool plain_path(const char *path)
{
    for (unsigned i = 0; path[i]; ++i)
        if (path[i] == '.' && (i == 0 || path[i - 1] == '/') &&
            (!path[i + 1] || path[i + 1] == '/' || (path[i + 1] == '.' && (!path[i + 2] || path[i + 2] == '/'))))
            return false;
    return true;
}

bool level_store_install(const char *source, const char *target)
{
    char from[LEVEL_PATH_CAPACITY], to[LEVEL_PATH_CAPACITY];
    if (!plain_path(source) || !plain_path(target) || !canonical_path(source, from) ||
        !canonical_path(target, to))
        return false;
    /* /Store/ID/NAME.BIN or /Store/Net/ID/NAME.BIN: the folder of one app */
    if (!same_prefix(from, STORE_FOLDER))
        return false;
    unsigned i = same_prefix(from, STORE_NET) ? sizeof(STORE_NET) - 1 : sizeof(STORE_FOLDER) - 1, id = i;
    while (from[i] && from[i] != '/')
        ++i;
    if (i == id || from[i] != '/')
        return false;
    const char *name = program_after(from + i + 1, "");
    const char *installed = program_after(to, APPS_FOLDER);
    return name && installed && same_text(name, installed) && !same_text(to, GUI_STORE);
}

bool level_store_download(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return plain_path(path) && canonical_path(path, canonical) &&
           (same_text(canonical, "/STORE/NET") || (same_prefix(canonical, STORE_NET) && canonical[sizeof(STORE_NET) - 1]));
}

bool level_store_from_net(const char *source)
{
    char from[LEVEL_PATH_CAPACITY];
    if (!plain_path(source) || !canonical_path(source, from) || !same_prefix(from, STORE_NET))
        return false;
    unsigned i = sizeof(STORE_NET) - 1, id = i;
    while (from[i] && from[i] != '/')
        ++i;
    return i != id && from[i] == '/' && program_after(from + i + 1, "") != 0;
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool level_store_verified(const char *source)
{
    char from[LEVEL_PATH_CAPACITY], config_path[LEVEL_PATH_CAPACITY];
    if (!level_store_from_net(source) || !canonical_path(source, from))
        return false;
    unsigned last = 0;
    for (unsigned i = 0; from[i]; ++i)
        if (from[i] == '/')
            last = i;
    static const char file[] = "/APP.CFG";
    if (last + sizeof(file) > LEVEL_PATH_CAPACITY)
        return false;
    for (unsigned i = 0; i < last; ++i)
        config_path[i] = from[i];
    for (unsigned i = 0; i < sizeof(file); ++i)
        config_path[last + i] = file[i];
    /* the checksum the repository's index gave, which SYStore wrote into APP.CFG */
    static char config[8192];
    uint32_t size = 0;
    if (fat32_read_file(config_path, (uint8_t *)config, sizeof(config) - 1, &size) != FAT32_OK)
        return false;
    config[size] = '\0';
    uint8_t expected[SHA256_SIZE];
    bool found = false;
    for (const char *line = config; *line && !found;)
    {
        static const char key[] = "SHA256=";
        unsigned i = 0;
        while (key[i] && upper(line[i]) == key[i])
            ++i;
        if (!key[i])
        {
            const char *hex = line + i;
            found = true;
            for (unsigned k = 0; k < SHA256_SIZE && found; ++k)
            {
                int high = hex_digit(hex[2 * k]), low = high < 0 ? -1 : hex_digit(hex[2 * k + 1]);
                found = high >= 0 && low >= 0;
                expected[k] = (uint8_t)(high << 4 | low);
            }
            if (!found)
                return false;
        }
        while (*line && *line != '\n')
            ++line;
        if (*line)
            ++line;
    }
    if (!found)
        return false;
    /* the program, a part at a time */
    sha256_t context;
    sha256_start(&context);
    static uint8_t part[4096];
    for (uint32_t offset = 0;;)
    {
        uint32_t count = 0;
        if (fat32_read_range(from, offset, part, sizeof(part), &count) != FAT32_OK)
            return false;
        if (!count)
            break;
        sha256_add(&context, part, count);
        offset += count;
        if (count < sizeof(part))
            break;
    }
    uint8_t digest[SHA256_SIZE];
    sha256_finish(&context, digest);
    uint8_t difference = 0;
    for (unsigned k = 0; k < SHA256_SIZE; ++k)
        difference |= (uint8_t)(digest[k] ^ expected[k]);
    return difference == 0;
}

bool level_store_record_file(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    return plain_path(path) && canonical_path(path, canonical) && same_text(canonical, STORE_RECORD);
}

bool level_store_recorded(const char *target)
{
    char to[LEVEL_PATH_CAPACITY];
    if (!plain_path(target) || !canonical_path(target, to))
        return false;
    const char *name = program_after(to, APPS_FOLDER);
    if (!name || same_text(to, GUI_STORE))
        return false;
    static char record[4096];
    uint32_t size = 0;
    if (fat32_read_file(STORE_RECORD, (uint8_t *)record, sizeof(record) - 1, &size) != FAT32_OK)
        return false;
    record[size] = '\0';
    /* each line ID=NAME.BIN VERSION: the word after = is the program */
    for (const char *line = record; *line;)
    {
        const char *value = line;
        while (*value && *value != '\n' && *value != '=')
            ++value;
        if (*value == '=' && line[0] != '#')
        {
            ++value;
            unsigned i = 0;
            while (name[i] && upper(value[i]) == name[i])
                ++i;
            if (!name[i] && (!value[i] || value[i] == ' ' || value[i] == '\r' || value[i] == '\n'))
                return true;
        }
        while (*line && *line != '\n')
            ++line;
        if (*line)
            ++line;
    }
    return false;
}

/* The folder of the app whose program is name (NAME.BIN) among the folders of list (/STORE or
   /STORE/NET, whose paths start with prefix) */
static bool store_folder_in(const char *list, const char *prefix, const char *name, char folder[LEVEL_PATH_CAPACITY])
{
    fs_entry_t entries[4];
    for (uint32_t skip = 0;; skip += 4)
    {
        uint32_t count = 0;
        if (vfs_list(list, skip, entries, 4, &count) != FAT32_OK || !count)
            return false;
        for (uint32_t k = 0; k < count; ++k)
        {
            if (!(entries[k].flags & FS_ENTRY_DIRECTORY) || (entries[k].flags & FS_ENTRY_LINK) || entries[k].name[0] == '.')
                continue;
            char path[LEVEL_PATH_CAPACITY];
            unsigned used = 0, kept = 0;
            const char *parts[] = {prefix, entries[k].name, "/", name};
            bool fits = true;
            for (unsigned p = 0; p < 4 && fits; ++p)
            {
                if (p == 2)
                    kept = used;
                for (const char *c = parts[p]; *c && fits; ++c)
                {
                    fits = used + 1 < LEVEL_PATH_CAPACITY;
                    if (fits)
                        path[used++] = *c;
                }
            }
            path[used] = '\0';
            fs_entry_t entry;
            if (fits && vfs_stat(path, &entry) == FAT32_OK && !(entry.flags & (FS_ENTRY_DIRECTORY | FS_ENTRY_LINK)))
            {
                for (unsigned i = 0; i < kept; ++i)
                    folder[i] = path[i];
                folder[kept] = '\0';
                return true;
            }
        }
        if (count < 4)
            return false;
    }
}

/* The folder /STORE/ID or /STORE/NET/ID of the app whose program is name */
static bool store_folder_of(const char *name, char folder[LEVEL_PATH_CAPACITY])
{
    return store_folder_in("/STORE", STORE_FOLDER, name, folder) ||
           store_folder_in("/STORE/NET", STORE_NET, name, folder);
}

static bool word_in(const char *list, const char *word)
{
    for (const char *c = list; *c && *c != '\r' && *c != '\n';)
    {
        while (*c == ' ' || *c == ',')
            ++c;
        unsigned i = 0;
        while (word[i] && upper(c[i]) == upper(word[i]))
            ++i;
        if (!word[i] && (!c[i] || c[i] == ' ' || c[i] == ',' || c[i] == '\r' || c[i] == '\n'))
            return true;
        while (*c && *c != ' ' && *c != ',' && *c != '\r' && *c != '\n')
            ++c;
    }
    return false;
}

bool level_store_no_network(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY], folder[LEVEL_PATH_CAPACITY];
    if (!plain_path(path) || !canonical_path(path, canonical))
        return false;
    const char *name = program_after(canonical, APPS_FOLDER);
    if (!name || same_text(canonical, GUI_STORE) || !store_folder_of(name, folder))
        return false;
    static const char file[] = "/APP.CFG";
    unsigned used = 0;
    while (folder[used])
        ++used;
    if (used + sizeof(file) > LEVEL_PATH_CAPACITY)
        return true;
    for (unsigned i = 0; i < sizeof(file); ++i)
        folder[used + i] = file[i];
    static char config[8192];
    uint32_t size = 0;
    if (fat32_read_file(folder, (uint8_t *)config, sizeof(config) - 1, &size) != FAT32_OK)
        return true;
    config[size] = '\0';
    for (const char *line = config; *line;)
    {
        static const char key[] = "PERMISSIONS=";
        unsigned i = 0;
        while (key[i] && upper(line[i]) == key[i])
            ++i;
        if (!key[i])
            return !word_in(line + i, "network");
        while (*line && *line != '\n')
            ++line;
        if (*line)
            ++line;
    }
    return true; /* no Permissions= line: no permissions */
}

bool level_store_remove(const char *target)
{
    char to[LEVEL_PATH_CAPACITY], folder[LEVEL_PATH_CAPACITY];
    if (!plain_path(target) || !canonical_path(target, to))
        return false;
    const char *name = program_after(to, APPS_FOLDER);
    if (!name || same_text(to, GUI_STORE))
        return false;
    /* Only programs a repository has: a folder of /Store or /Store/Net holds the same name. */
    return store_folder_of(name, folder);
}

static bool path_protected(const char *path)
{
    char modified[LEVEL_PATH_CAPACITY];
    char guard[LEVEL_PATH_CAPACITY];
    if (!canonical_path(path, modified))
        return true;
    /* The commands that get a ticket at the system shell prompt are among them: the ticket
       goes to whatever file has their path. */
    const char *controls[] = {LEVEL_FILE,        "/BOOT.CFG",       "/BIN/LEVEL.BIN",  "/BIN/MOUNT.BIN",
                              "/BIN/KILL.BIN",   "/BIN/REBOOT.BIN", "/BIN/HALT.BIN",   "/BIN/DRIVER.BIN",
                              "/BIN/NET.BIN",    "/SHELL.BIN",      kernel_shell_path(), GUI_DESKTOP,
                              GUI_CORE,          DRIVER_DIRECTORY,  GUI_SETUP,
                              GUI_DRIVERS,       GUI_DISKS,         GUI_INSTALL,       "/BIN/FORMAT.BIN",
                              "/BIN/FDISK.BIN",  "/BIN/FSCK.BIN",   "/BIN/INSTALL.BIN",
                              "/BIN/USER.BIN",   GUI_ACCOUNTS,      "/ACCOUNTS.CFG",   GUI_STORE};
    for (unsigned i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i)
        if (canonical_path(controls[i], guard) && covers(modified, guard))
            return true;
    if (inside(modified, GUI_CORE) || inside(modified, DRIVER_DIRECTORY))
        return true;
    uint32_t size;
    if (!read_levels(&size))
        return true;
    unsigned offset = 0;
    while (offset < size)
    {
        unsigned start = offset;
        while (offset < size && data[offset] != '\n' && data[offset] != '\r')
            ++offset;
        unsigned end = offset;
        while (offset < size && (data[offset] == '\n' || data[offset] == '\r'))
            ++offset;
        unsigned equals = start;
        while (equals < end && data[equals] != '=')
            ++equals;
        if (equals == end || end - equals != 3 || upper((char)data[equals + 1]) != 'K' ||
            upper((char)data[equals + 2]) != 'L' || equals - start >= LEVEL_PATH_CAPACITY)
            continue;
        char config_path[LEVEL_PATH_CAPACITY];
        unsigned length = equals - start;
        for (unsigned i = 0; i < length; ++i)
            config_path[i] = (char)data[start + i];
        config_path[length] = '\0';
        if (canonical_path(config_path, guard) && covers(modified, guard))
            return true;
    }
    return false;
}

static bool is_kernel(const char *path)
{
    if (!valid_path(path))
        return false;
    uint32_t size;
    if (!read_levels(&size))
        return false;
    unsigned offset = 0;
    bool kernel = false;
    while (offset < size)
    {
        unsigned start = offset;
        while (offset < size && data[offset] != '\n' && data[offset] != '\r')
            ++offset;
        unsigned end = offset;
        while (offset < size && (data[offset] == '\n' || data[offset] == '\r'))
            ++offset;
        unsigned equals = start;
        while (equals < end && data[equals] != '=')
            ++equals;
        if (equals < end && same_path(data + start, equals - start, path))
            kernel = end - equals == 3 && upper((char)data[equals + 1]) == 'K' &&
                     upper((char)data[equals + 2]) == 'L';
    }
    return kernel;
}

static bool set_level(const char *path, bool kernel)
{
    if (!valid_path(path))
        return false;
    fat32_entry_t entry;
    if (fat32_stat(path, &entry) != FAT32_OK || entry.directory)
        return false;
    uint32_t size;
    if (!read_levels(&size))
        return false;
    unsigned written = 0;
    unsigned offset = 0;
    while (offset < size)
    {
        unsigned start = offset;
        while (offset < size && data[offset] != '\n' && data[offset] != '\r')
            ++offset;
        unsigned end = offset;
        while (offset < size && (data[offset] == '\n' || data[offset] == '\r'))
            ++offset;
        unsigned equals = start;
        while (equals < end && data[equals] != '=')
            ++equals;
        if (equals < end && same_path(data + start, equals - start, path))
            continue;
        if (written + end - start + 1 > LEVEL_CAPACITY)
            return false;
        for (unsigned i = start; i < end; ++i)
            rewritten[written++] = data[i];
        rewritten[written++] = '\n';
    }
    if (kernel)
    {
        unsigned length = 0;
        while (path[length])
            ++length;
        if (written + length + 4 > LEVEL_CAPACITY)
            return false;
        for (unsigned i = 0; i < length; ++i)
            rewritten[written++] = (uint8_t)upper(path[i]);
        rewritten[written++] = '=';
        rewritten[written++] = 'K';
        rewritten[written++] = 'L';
        rewritten[written++] = '\n';
    }
    if (fat32_stat(LEVEL_FILE, &entry) == FAT32_NOT_FOUND &&
        fat32_create_file(LEVEL_FILE) != FAT32_OK)
        return false;
    return fat32_write_file(LEVEL_FILE, rewritten, written) == FAT32_OK;
}

/* LEVELS.CFG is read into one buffer; holding the volume keeps other programs out of it. */
bool level_path_protected(const char *path)
{
    fat32_lock();
    bool protected = path_protected(path);
    fat32_unlock();
    return protected;
}

bool level_canonical_path(const char *path, char output[LEVEL_PATH_CAPACITY])
{
    return canonical_path(path, output);
}

bool level_is_kernel(const char *path)
{
    fat32_lock();
    bool kernel = is_kernel(path);
    fat32_unlock();
    return kernel;
}

bool level_set(const char *path, bool kernel)
{
    fat32_lock();
    bool changed = set_level(path, kernel);
    fat32_unlock();
    return changed;
}
