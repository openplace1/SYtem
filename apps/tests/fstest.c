#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "fat32.h"
#include "vfs.h"

/* FSTEST.ELF FOLDER: works a volume hard in FOLDER (such as /D) and checks every byte: many
   files with long names so folders grow, removing every other file so space is fragmented, a
   large file across the gaps, renames into nested folders, a new spelling of a name, a copy to
   another volume, and at the end the same free space as at the start. */

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "File system test",
};

#define FILES 150u
#define BIG (300u * 1024u + 123u)

static uint8_t big[BIG];
static uint8_t back[BIG];
static unsigned failures;
static char base[FS_PATH_CAPACITY];

static int32_t last = -1; /* the last result of a file call, shown with a failure */
#define R(call) (last = (int32_t)(call))

static void check(bool passed, const char *what)
{
    if (!passed)
    {
        ++failures;
        console_print("FAIL ");
        console_print(what);
        console_print(" (result ");
        console_print_u32((uint32_t)last);
        console_print(")\n");
    }
}

static char *append(char *at, const char *text)
{
    while (*text)
        *at++ = *text++;
    *at = '\0';
    return at;
}

static char *append_number(char *at, unsigned value)
{
    char digits[12];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + value % 10);
    while (value /= 10);
    while (count)
        *at++ = digits[--count];
    *at = '\0';
    return at;
}

static void file_path(char *out, unsigned index)
{
    char *at = append(append(out, base), "/FSTEST katalog/Plik o długiej nazwie numer ");
    at = append_number(at, index);
    (void)append(at, ".txt");
}

static uint32_t file_size(unsigned index)
{
    return index * 37u + (index % 3 ? 0 : 4096u);
}

static void fill(uint8_t *data, uint32_t size, unsigned seed)
{
    uint32_t value = seed * 2654435761u + 1;
    for (uint32_t i = 0; i < size; ++i)
    {
        value = value * 1103515245u + 12345u;
        data[i] = (uint8_t)(value >> 16);
    }
}

static bool same(const uint8_t *a, const uint8_t *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool read_back(const char *path, const uint8_t *expected, uint32_t size)
{
    fs_entry_t entry;
    if (vfs_stat(path, &entry) != FAT32_OK || entry.size != size)
        return false;
    uint32_t done = 0;
    while (done < size)
    {
        uint32_t got = 0;
        uint32_t part = size - done < 65536u ? size - done : 65536u;
        if (app_api->read_at(path, done, back + done, part, &got) != FAT32_OK || got != part)
            return false;
        done += got;
    }
    return same(back, expected, size);
}

static uint32_t free_kib(void)
{
    char want = '/';
    if (base[0] == '/' && base[1] && !base[2])
        want = base[1] >= 'a' && base[1] <= 'z' ? (char)(base[1] - 32) : base[1];
    fs_volume_t volume;
    for (unsigned i = 0; vfs_volume(i, &volume); ++i)
        if (volume.letter == want)
            return volume.free_kib;
    return 0;
}

static uint32_t count_entries(const char *path)
{
    static fs_entry_t batch[16];
    uint32_t total = 0, count;
    do
    {
        count = 0;
        if (vfs_list(path, total, batch, 16, &count) != FAT32_OK)
            return 0xFFFFFFFFu;
        total += count;
    } while (count == 16);
    return total;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        console_print("Usage: FSTEST.ELF FOLDER\n");
        return 2;
    }
    (void)append(base, argv[1]);
    uint32_t free_before = free_kib();
    char folder[FS_PATH_CAPACITY];
    (void)append(append(folder, base), "/FSTEST katalog");
    check(R(fat32_make_directory(folder)) == FAT32_OK, "make the folder");

    char path[FS_PATH_CAPACITY];
    for (unsigned i = 0; i < FILES; ++i)
    {
        file_path(path, i);
        fill(big, file_size(i), i);
        if (R(fat32_write_file(path, big, file_size(i))) != FAT32_OK)
        {
            check(false, "write a file");
            break;
        }
    }
    last = (int32_t)count_entries(folder);
    check(last == (int32_t)FILES, "list all files");
    fs_entry_t entry;
    file_path(path, 77);
    check(R(vfs_stat(path, &entry)) == FAT32_OK && entry.size == file_size(77), "stat a long name");
    /* the 8.3 name from the old calls opens the same file */
    fat32_entry_t old;
    check(R(fat32_stat(path, &old)) == FAT32_OK, "stat with the old call");
    char alias_path[FS_PATH_CAPACITY];
    (void)append(append(append(alias_path, folder), "/"), old.name);
    fill(big, file_size(77), 77);
    check(read_back(alias_path, big, file_size(77)), "read through the 8.3 name");

    /* a file written again with other content and size */
    file_path(path, 77);
    fill(big, 70000, 7777);
    check(R(fat32_write_file(path, big, 70000)) == FAT32_OK, "write a file again");
    check(read_back(path, big, 70000), "read the new content");
    fill(big, 100, 7778);
    check(R(fat32_write_file(path, big, 100)) == FAT32_OK, "make a file shorter");
    check(read_back(path, big, 100), "read the shorter file");

    for (unsigned i = 0; i < FILES; i += 2)
    {
        file_path(path, i);
        if (fat32_remove(path, false) != FAT32_OK)
        {
            check(false, "remove every other file");
            break;
        }
    }
    char big_path[FS_PATH_CAPACITY];
    (void)append(append(big_path, folder), "/Duży plik.bin");
    fill(big, BIG, 9999);
    check(R(fat32_write_file(big_path, big, BIG)) == FAT32_OK, "write a large file into the gaps");
    check(read_back(big_path, big, BIG), "read the large file");
    for (unsigned i = 1; i < FILES; i += 2)
    {
        if (i == 77)
            continue;
        file_path(path, i);
        fill(big, file_size(i), i);
        if (!read_back(path, big, file_size(i)))
        {
            check(false, "read the remaining files");
            break;
        }
    }
    /* nested folders and renames into them */
    char nested[FS_PATH_CAPACITY];
    char *end = append(append(nested, folder), "/Poziom 1");
    check(R(fat32_make_directory(nested)) == FAT32_OK, "nested folder 1");
    (void)append(end, "/Poziom 2");
    check(R(fat32_make_directory(nested)) == FAT32_OK, "nested folder 2");
    char moved[FS_PATH_CAPACITY];
    (void)append(append(moved, nested), "/Przeniesiony plik.txt");
    file_path(path, 5);
    check(R(fat32_move(path, moved)) == FAT32_OK, "move into a nested folder");
    fill(big, file_size(5), 5);
    check(read_back(moved, big, file_size(5)), "read the moved file");
    char spelled[FS_PATH_CAPACITY];
    (void)append(append(spelled, nested), "/PRZENIESIONY PLIK.TXT");
    check(R(fat32_move(moved, spelled)) == FAT32_OK, "new spelling of a name");
    check(R(vfs_stat(spelled, &entry)) == FAT32_OK && entry.name[1] == 'R', "the new spelling stays");
    /* a folder moves with what it holds */
    char level1[FS_PATH_CAPACITY], renamed[FS_PATH_CAPACITY];
    (void)append(append(level1, folder), "/Poziom 1");
    (void)append(append(renamed, folder), "/Inny poziom");
    check(R(fat32_move(level1, renamed)) == FAT32_OK, "move a folder");
    (void)append(append(spelled, renamed), "/Poziom 2/PRZENIESIONY PLIK.TXT");
    check(read_back(spelled, big, file_size(5)), "read in the moved folder");
    /* a copy to the root volume and back */
    if (base[0] == '/' && base[1] && !base[2])
    {
        fill(big, BIG, 9999);
        check(R(fat32_copy(big_path, "/FSTEST.TMP")) == FAT32_OK, "copy to another volume");
        check(read_back("/FSTEST.TMP", big, BIG), "read the copy");
        check(R(fat32_remove("/FSTEST.TMP", false)) == FAT32_OK, "remove the copy");
    }
    /* everything goes */
    check(R(fat32_remove(spelled, false)) == FAT32_OK, "remove the moved file");
    char level2[FS_PATH_CAPACITY];
    (void)append(append(level2, renamed), "/Poziom 2");
    check(R(fat32_remove(level2, true)) == FAT32_OK, "remove folder 2");
    check(R(fat32_remove(renamed, true)) == FAT32_OK, "remove folder 1");
    check(R(fat32_remove(big_path, false)) == FAT32_OK, "remove the large file");
    for (unsigned i = 1; i < FILES; i += 2)
    {
        if (i == 5)
            continue;
        file_path(path, i);
        if (R(fat32_remove(path, false)) != FAT32_OK)
        {
            check(false, "remove the rest");
            break;
        }
    }
    check(count_entries(folder) == 0, "the folder is empty");
    check(R(fat32_remove(folder, true)) == FAT32_OK, "remove the folder");
    uint32_t free_after = free_kib();
    check(free_after == free_before, "the same free space as before");
    if (free_after != free_before)
    {
        console_print("free before ");
        console_print_u32(free_before);
        console_print(" KiB, after ");
        console_print_u32(free_after);
        console_print(" KiB\n");
    }
    console_print(failures ? "FSTEST FAILED\n" : "FSTEST OK\n");
    return failures ? 1 : 0;
}
