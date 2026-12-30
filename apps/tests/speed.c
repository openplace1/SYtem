#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "fat32.h"

/* SPEED.ELF [FOLDER [MiB]]: how fast the disk under FOLDER (default /Tests) writes and reads
   a file of MiB mebibytes (default 4). File data is not cached by the kernel, so both numbers
   are the disk's (with the driver's DMA or PIO, interrupts or polling). The file is checked
   byte for byte and removed again. */

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "Disk speed test",
};

#define CHUNK (64u * 1024u)
#define MOST_MIB 8u

static uint8_t data[MOST_MIB * 1024u * 1024u];
static uint8_t chunk[CHUNK];

static uint32_t number(const char *text)
{
    uint32_t value = 0;
    while (*text >= '0' && *text <= '9')
        value = value * 10u + (uint32_t)(*text++ - '0');
    return value;
}

/* bytes per millisecond as KiB/s */
static void print_speed(const char *what, uint32_t bytes, uint32_t milliseconds)
{
    if (!milliseconds)
        milliseconds = 1;
    console_print(what);
    console_print_u32((uint32_t)((uint64_t)bytes * 1000u / 1024u / milliseconds));
    console_print(" KiB/s (");
    console_print_u32(milliseconds);
    console_print(" ms)\n");
}

int main(int argc, char **argv)
{
    const char *folder = argc > 1 ? argv[1] : "/Tests";
    uint32_t mib = argc > 2 ? number(argv[2]) : 4u;
    if (!mib || mib > MOST_MIB)
        mib = 4u;
    char path[FS_PATH_CAPACITY];
    uint32_t length = 0;
    for (const char *c = folder; *c && length < sizeof(path) - 16u; ++c)
        path[length++] = *c;
    if (length && path[length - 1] == '/')
        --length;
    for (const char *c = "/BENCH.TMP"; *c; ++c)
        path[length++] = *c;
    path[length] = '\0';

    uint32_t size = mib * 1024u * 1024u;
    uint32_t seed = 0x9E3779B9u;
    for (uint32_t i = 0; i < size; ++i)
    {
        seed = seed * 1103515245u + 12345u;
        data[i] = (uint8_t)(seed >> 16);
    }
    uint32_t started = app_api->milliseconds();
    if (app_api->write_file(path, data, size) != FAT32_OK)
    {
        console_print("speed: cannot write ");
        console_print(path);
        console_putc('\n');
        return 1;
    }
    uint32_t written = app_api->milliseconds() - started;
    started = app_api->milliseconds();
    bool same = true;
    for (uint32_t at = 0; at < size && same; at += CHUNK)
    {
        uint32_t count = 0;
        same = app_api->read_at(path, at, chunk, CHUNK, &count) == FAT32_OK && count == CHUNK;
        for (uint32_t i = 0; i < CHUNK && same; ++i)
            same = chunk[i] == data[at + i];
    }
    uint32_t read = app_api->milliseconds() - started;
    (void)app_api->remove(path, false);
    if (!same)
    {
        console_print("speed: FAIL the file read back differs\n");
        return 1;
    }
    console_print("speed: ");
    console_print_u32(mib);
    console_print(" MiB in ");
    console_print(folder);
    console_putc('\n');
    print_speed("speed: write ", size, written);
    print_speed("speed: read ", size, read);
    return 0;
}
