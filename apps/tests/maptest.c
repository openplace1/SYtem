#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "fat32.h"
#include "gui_api.h"
#include "process_api.h"

/* MAPTEST.ELF: memory maps and process_fork (API version 15). Anonymous maps come zeroed and
   take writes; read-only maps and unmapped pages stop the program that touches them; file
   maps hold the file's bytes and keep their own changes; munmap splits a map; the kernel fills
   map pages for system calls; maps never run code. A forked child sees the parent's memory as
   it was and its own writes stay its own, and so do the parent's; a system call that writes
   into a shared page copies it; when both have ended every page is back. The other modes are
   the children it starts. */

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "Memory map test",
};

#define SELF_FALLBACK "/Tests/MAPTEST.ELF"
#define MIB (1024u * 1024u)

static const char *self = SELF_FALLBACK;
static bool all_passed = true;
static uint8_t data_area[3 * 4096];
static volatile uint32_t shared_value = 1234;

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void report(const char *name, bool passed)
{
    console_print(passed ? "PASS " : "FAIL ");
    console_print(name);
    console_putc('\n');
    all_passed = all_passed && passed;
}

static uint32_t free_kib(void)
{
    memory_info_t info;
    app_api->memory_info(&info);
    return info.free_kib;
}

/* Every page is back: reports, and on a failure prints how much is missing */
static void report_memory(const char *name, uint32_t before)
{
    uint32_t now = free_kib();
    if (now != before)
    {
        char text[16];
        uint32_t missing = before > now ? before - now : now - before, length = 0;
        do
            text[length++] = (char)('0' + missing % 10u);
        while ((missing /= 10u) && length < sizeof(text));
        console_print(before > now ? "  missing KiB: " : "  extra KiB: ");
        while (length)
            console_putc(text[--length]);
        console_putc('\n');
    }
    report(name, now == before);
}

static int child(const char *mode)
{
    if (same(mode, "readonly"))
    {
        volatile uint8_t *page = (volatile uint8_t *)app_api->mmap(0, 4096, 0, 0, 0);
        if (!page || page[0] != 0)
            return 100;
        page[0] = 1; /* must fault */
        return 101;
    }
    if (same(mode, "unmapped"))
    {
        volatile uint8_t *page = (volatile uint8_t *)app_api->mmap(0, 8192, MMAP_WRITE, 0, 0);
        if (!page)
            return 100;
        page[0] = 5;
        if (app_api->munmap((uintptr_t)page, 8192) != 0)
            return 102;
        return page[0]; /* must fault */
    }
    if (same(mode, "execute"))
    {
        volatile uint8_t *page = (volatile uint8_t *)app_api->mmap(0, 4096, MMAP_WRITE, 0, 0);
        if (!page)
            return 100;
        static const uint8_t code[] = {0xB8, 7, 0, 0, 0, 0xC3}; /* mov eax, 7; ret */
        for (unsigned i = 0; i < sizeof(code); ++i)
            page[i] = code[i];
        return ((int (*)(void))(uintptr_t)page)(); /* must fault */
    }
    if (same(mode, "fill"))
    {
        /* more than the RAM of the test machine: the kernel warns, gives back its disk cache
           and then stops only this program */
        volatile uint8_t *map = (volatile uint8_t *)app_api->mmap(0, 192u * MIB, MMAP_WRITE, 0, 0);
        if (!map)
            return 100;
        for (uint32_t i = 0; i < 192u * MIB; i += 4096)
            map[i] = 1;
        return 103;
    }
    console_print("Usage: MAPTEST.ELF [readonly | unmapped | execute | fill]\n");
    return 1;
}

static int32_t run_child(const char *mode, kernel_process_t *notice)
{
    char line[96];
    char *out = line;
    for (const char *c = self; *c && out < line + 60; ++c)
        *out++ = *c;
    *out++ = ' ';
    for (const char *c = mode; *c && out < line + sizeof(line) - 1; ++c)
        *out++ = *c;
    *out = '\0';
    int32_t pid = app_api->spawn(self, line, SPAWN_NOTIFY);
    if (pid <= 0)
        return -1000;
    *notice = (kernel_process_t){0};
    for (unsigned tries = 0; tries < 100 && notice->pid != (uint32_t)pid; ++tries)
    {
        uint32_t sender = 1;
        kernel_process_t message;
        if (app_api->msg_receive(&message, sizeof(message), &sender, 100) >= (int32_t)sizeof(message) &&
            sender == 0 && message.type == KERNEL_MSG_CHILD)
            *notice = message;
    }
    int32_t code = -1000;
    return app_api->wait(pid, &code) == pid ? code : -1000;
}

static bool stopped_by_fault(const char *mode)
{
    kernel_process_t notice;
    int32_t code = run_child(mode, &notice);
    return code == -1 && notice.reason == PROCESS_END_FAULT && notice.vector == 14;
}

static void anonymous_maps(void)
{
    uint32_t before = free_kib();
    uint8_t *map = (uint8_t *)app_api->mmap(0, 4 * MIB, MMAP_WRITE, 0, 0);
    bool zero = map != 0;
    for (uint32_t i = 0; zero && i < 4 * MIB; i += 4096)
        zero = map[i] == 0 && map[i + 4095] == 0;
    report("an anonymous map comes zeroed", zero);
    bool kept = map != 0;
    for (uint32_t i = 0; kept && i < 4 * MIB; i += 4096)
        map[i] = (uint8_t)(i >> 12);
    for (uint32_t i = 0; kept && i < 4 * MIB; i += 4096)
        kept = map[i] == (uint8_t)(i >> 12);
    uint32_t during = free_kib();
    report("an anonymous map keeps what is written", kept && before - during >= 4000);
    /* a hole in the middle, then the rest */
    bool split = map && app_api->munmap((uintptr_t)map + MIB, MIB) == 0 && map[0] == 0 && map[2 * MIB] == (uint8_t)(512) &&
                 app_api->munmap((uintptr_t)map, MIB) == 0 && app_api->munmap((uintptr_t)map + 2 * MIB, 2 * MIB) == 0;
    report("munmap removes the middle and the ends of a map", split);
    report_memory("munmap gives every page back", before);
    report("munmap refuses memory that is not a map",
           app_api->munmap((uintptr_t)map, 4096) == PROCESS_INVALID &&
               app_api->munmap((uintptr_t)data_area, 4096) == PROCESS_INVALID &&
               app_api->munmap((uintptr_t)map + 1, 4096) == PROCESS_INVALID);
    report("mmap refuses nothing, too much and unknown flags",
           !app_api->mmap(0, 0, MMAP_WRITE, 0, 0) && !app_api->mmap(0, 0x20000000u, MMAP_WRITE, 0, 0) &&
               !app_api->mmap(0, 4096, 0x80, 0, 0) && !app_api->mmap(0x00500000u, 4096, MMAP_FIXED, 0, 0));
    uintptr_t fixed = app_api->mmap(0x38000000u, 8192, MMAP_WRITE | MMAP_FIXED, 0, 0);
    bool taken = fixed == 0x38000000u && !app_api->mmap(0x38001000u, 4096, MMAP_FIXED, 0, 0);
    report("MMAP_FIXED maps at the address and not over another map", taken && app_api->munmap(fixed, 8192) == 0);
    report("a read-only map stops a program that writes it", stopped_by_fault("readonly"));
    report("an unmapped page stops a program that touches it", stopped_by_fault("unmapped"));
    report("code in a map does not run", stopped_by_fault("execute"));
}

static void file_maps(void)
{
    static uint8_t file[20000];
    uint32_t count = 0;
    bool read = app_api->read_at(self, 0, file, sizeof(file), &count) == FAT32_OK && count == sizeof(file);
    uint8_t *map = (uint8_t *)app_api->mmap(0, sizeof(file), MMAP_WRITE, self, 0);
    bool equal = read && map;
    for (uint32_t i = 0; equal && i < sizeof(file); ++i)
        equal = map[i] == file[i];
    report("a file map holds the bytes of the file", equal);
    uint8_t *second = (uint8_t *)app_api->mmap(0, 8192, 0, self, 8192);
    bool offset = second && second[0] == file[8192] && second[8191] == file[16383];
    report("a file map from an offset", offset);
    if (map)
        map[0] ^= 0xFF;
    uint32_t again = 0;
    uint8_t first = 0;
    bool private_copy = map && app_api->read_at(self, 0, &first, 1, &again) == FAT32_OK && first == file[0] &&
                        map[0] == (uint8_t)(file[0] ^ 0xFF);
    report("writes to a file map stay in memory", private_copy);
    report("a file map of a missing file or past its end fails",
           !app_api->mmap(0, 4096, 0, "/Tests/NO-SUCH.BIN", 0) && !app_api->mmap(0, 4096, 0, self, 0x10000000u) &&
               !app_api->mmap(0, 4096, 0, self, 100));
    /* the kernel writes into a map page that was never touched */
    uint8_t *target = (uint8_t *)app_api->mmap(0, 65536, MMAP_WRITE, 0, 0);
    bool filled = target && app_api->read_at(self, 0, target + 40000, 1000, &again) == FAT32_OK && again == 1000 &&
                  target[40000] == file[0] && target[40999] == file[999];
    report("system calls write into map pages", filled);
    if (map)
        (void)app_api->munmap((uintptr_t)map, sizeof(file));
    if (second)
        (void)app_api->munmap((uintptr_t)second, 8192);
    if (target)
        (void)app_api->munmap((uintptr_t)target, 65536);
}

/* Returns -1 in the parent; a child returns here with its exit code (there is no exit call:
   main returns it). */
static int forks(void)
{
    uint32_t before = free_kib();
    uint8_t *map = (uint8_t *)app_api->mmap(0, 65536, MMAP_WRITE, 0, 0);
    if (map)
        map[100] = 42;
    data_area[5000] = 7;
    shared_value = 1234;
    uintptr_t heap = app_api->brk(0);
    bool heap_grew = app_api->brk(heap + 8192) == heap + 8192;
    if (heap_grew)
        ((uint8_t *)heap)[10] = 99;
    int32_t pid = app_api->process_fork();
    if (pid == 0)
    {
        /* the child: everything as it was at the fork */
        int code = 0;
        if (shared_value != 1234 || data_area[5000] != 7 || !map || map[100] != 42 ||
            (heap_grew && ((uint8_t *)heap)[10] != 99))
            code = 10;
        /* its own writes, by itself and by the kernel */
        shared_value = 999;
        data_area[5000] = 8;
        if (map)
            map[100] = 43;
        uint32_t count = 0;
        if (app_api->read_at(self, 0, data_area, 16, &count) != FAT32_OK || count != 16)
            code = 11;
        app_api->sleep(300); /* the parent writes meanwhile */
        if (shared_value != 999 || (map && map[100] != 43))
            code = 12;
        return code ? code : 77;
    }
    report("process_fork gives the child's pid", pid > 0);
    app_api->sleep(100);
    shared_value = 5555;
    if (map)
        map[100] = 44;
    int32_t code = -1000;
    bool waited = pid > 0 && app_api->wait(pid, &code) == pid;
    report("the child sees the memory as it was and its writes stay its own", waited && code == 77);
    report("the parent's memory keeps its values", shared_value == 5555 && data_area[5000] == 7 && map &&
                                                         map[100] == 44 && data_area[0] == 0);
    if (map)
        (void)app_api->munmap((uintptr_t)map, 65536);
    if (heap_grew)
        (void)app_api->brk(heap);
    report_memory("every page is back after the child", before);

    /* many children at once, each writing a page */
    int32_t children[8];
    unsigned made = 0;
    for (unsigned i = 0; i < 8; ++i)
    {
        int32_t child_pid = app_api->process_fork();
        if (child_pid == 0)
        {
            data_area[i] = (uint8_t)(i + 1);
            app_api->sleep(50);
            bool own = true;
            for (unsigned j = 0; j < 8; ++j)
                own = own && data_area[j] == (j == i ? (uint8_t)(i + 1) : 0);
            return own ? (int)(i + 20) : 1;
        }
        if (child_pid > 0)
            children[made++] = child_pid;
    }
    bool all = made == 8;
    for (unsigned i = 0; i < made; ++i)
    {
        int32_t child_code = -1;
        all = all && app_api->wait(children[i], &child_code) == children[i] && child_code == (int32_t)(i + 20);
    }
    report("eight children each keep their own copy", all);
    report_memory("every page is back after eight children", before);
    return -1;
}

int main(int argc, char **argv)
{
    if (argc > 0 && argv[0][0] == '/')
        self = argv[0];
    if (argc > 1)
        return child(argv[1]);
    if (app_api->version < 15)
    {
        console_print("maptest: the system is older than API version 15\n");
        return 1;
    }
    anonymous_maps();
    file_maps();
    int child_code = forks();
    if (child_code >= 0)
        return child_code;
    console_print(all_passed ? "maptest: all tests passed\n" : "maptest: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
