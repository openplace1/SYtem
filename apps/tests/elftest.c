#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "elf.h"
#include "gui_api.h"

/* An ELF program built with the SDK (apps/elf_start.c): static x86-64, linked by ld's default
   script at 0x00400000 with read-only code, and over 256 KiB because of its data. Without
   arguments it checks the ELF loader; the other modes are the children it starts. */

#define SELF_FALLBACK "/Tests/ELFTEST.ELF"
#define PLACED_PATH "/Tests/ELFBAD.TMP"
#define DATA_WORDS 76800u /* 300 KiB of data, so the file is larger than 256 KiB */
#define DATA_VALUE 0x5A5A1234u

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "ELF test",
    .keys = "bwagl",
    .colors = {0x24292Fu, 0xFFFFFFu, 0x2F81F7u, 0x1A7F37u, 0xAFB8C1u},
    .pixels = {
        "                                ",
        "                                ",
        "     bbbbbbbbbbbbbbbb           ",
        "     bwwwwwwwwwwwwwwwb          ",
        "     bwwwwwwwwwwwwwwwwb         ",
        "     bwwwwwwwwwwwwwwwwwb        ",
        "     bwwwwwwwwwwwwwwwwwwb       ",
        "     bwwwwwwwwwwwwwwwwwwwb      ",
        "     bwwwwwwwwwwwwwwwbbbbbb     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     baaaaaaaaaaaaaaaaaaaab     ",
        "     baaaaaaaaaaaaaaaaaaaab     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     bggggggwggwwwwwggggggb     ",
        "     bggggggwggwwwwwggggggb     ",
        "     bggwwwwwggwwwwwggwwwwb     ",
        "     bggwwwwwggwwwwwggwwwwb     ",
        "     bggggwwwggwwwwwggggwwb     ",
        "     bggggwwwggwwwwwggggwwb     ",
        "     bggwwwwwggwwwwwggwwwwb     ",
        "     bggwwwwwggwwwwwggwwwwb     ",
        "     bggggggwggggggwggwwwwb     ",
        "     bggggggwggggggwggwwwwb     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     bwwllwllllwllllwlllwwb     ",
        "     bwwllwllllwllllwlllwwb     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     bwwwwwwwwwwwwwwwwwwwwb     ",
        "     bbbbbbbbbbbbbbbbbbbbbb     ",
        "                                ",
        "                                ",
    },
};

static uint32_t data[DATA_WORDS] = {[0 ... DATA_WORDS - 1] = DATA_VALUE};
static uint8_t bss[2u * 1024u * 1024u];
static const char *self = SELF_FALLBACK;
static bool all_passed = true;
static volatile uint32_t depth_limit = 0xFFFFFFFFu;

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

static uint32_t deep(uint32_t level)
{
    volatile uint8_t frame[256];
    frame[level % 256] = (uint8_t)level;
    if (level >= depth_limit)
        return frame[0];
    return deep(level + 1) + frame[level % 256];
}

static uint32_t page_up(uint32_t address)
{
    return (address + 4095u) & ~4095u;
}

static int child(int argc, char **argv)
{
    const char *mode = argv[1];
    if (same(mode, "args"))
        return argc == 5 && same(argv[2], "one") && same(argv[3], "two words") && same(argv[4], "3") &&
                       !argv[5]
                   ? 0
                   : 1;
    if (same(mode, "write-code"))
        *(volatile uint8_t *)(uintptr_t)&deep = 0xC3;
    else if (same(mode, "beyond-heap"))
        *(volatile uint32_t *)(uintptr_t)(page_up(app_api->brk(0)) + 16u * 4096u) = 1;
    else if (same(mode, "deep"))
        return (int)deep(0);
    else
    {
        console_print("Usage: ELFTEST.ELF [args | write-code | beyond-heap | deep]\n");
        return 1;
    }
    return 0;
}

/* Writes a program whose one segment of size bytes lies at address, then starts it: the exit
   code when it runs, the loader's error when it does not. */
static int32_t run_placed(uint64_t address, uint64_t size)
{
    struct
    {
        elf_header_t header;
        elf_segment_t segment;
        uint8_t code[8];
    } file = {
        .header = {.ident = {0x7F, 'E', 'L', 'F', ELF_CLASS_64, ELF_LITTLE_ENDIAN, 1},
                   .type = ELF_TYPE_EXEC,
                   .machine = ELF_X86_64,
                   .version = 1,
                   .entry = address + ELF_HEADER_SIZE + ELF_SEGMENT_SIZE,
                   .segments = ELF_HEADER_SIZE,
                   .header_size = ELF_HEADER_SIZE,
                   .segment_size = ELF_SEGMENT_SIZE,
                   .segment_count = 1},
        .segment = {.type = ELF_LOAD, .address = address, .memory_size = size, .flags = ELF_R | ELF_X},
        /* xor eax, eax (SYS_EXIT); xor ebx, ebx; int 0x80 */
        .code = {0x31, 0xC0, 0x31, 0xDB, 0xCD, 0x80},
    };
    file.segment.file_size = sizeof(file);
    if (app_api->write_file(PLACED_PATH, (const uint8_t *)&file, sizeof(file)) != FAT32_OK)
        return -1000;
    int32_t pid = app_api->spawn(PLACED_PATH, PLACED_PATH, 0);
    int32_t code = pid;
    if (pid > 0 && app_api->wait(pid, &code) != pid)
        code = -1000;
    (void)app_api->remove(PLACED_PATH, false);
    return code;
}

/* Starts this program with arguments and tells how it ended. */
static int32_t run_child(const char *args, kernel_process_t *notice)
{
    char line[96];
    char *out = line;
    for (const char *c = self; *c && out < line + 40; ++c)
        *out++ = *c;
    *out++ = ' ';
    for (const char *c = args; *c && out < line + sizeof(line) - 1; ++c)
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

int main(int argc, char **argv)
{
    if (argc > 0 && argv[0][0] == '/')
        self = argv[0];
    if (argc > 1)
        return child(argc, argv);
    kernel_process_t notice;
    report("argc and argv arrive, quotes keep spaces",
           run_child("args one \"two words\" 3", &notice) == 0 && notice.reason == PROCESS_END_EXIT);
    fat32_entry_t entry;
    report("the file is larger than 256 KiB",
           app_api->stat(self, &entry) == FAT32_OK && entry.size > 256u * 1024u);
    bool loaded = true;
    for (uint32_t i = 0; i < DATA_WORDS; ++i)
        loaded = loaded && data[i] == DATA_VALUE;
    data[DATA_WORDS - 1] = 1;
    report("300 KiB of data loaded and writable", loaded && data[DATA_WORDS - 1] == 1);
    bool clear = true;
    for (uint32_t i = 0; i < sizeof(bss); i += 512)
        clear = clear && bss[i] == 0;
    bss[sizeof(bss) - 1] = 7;
    report("2 MiB of BSS starts clear", clear && bss[sizeof(bss) - 1] == 7);
    report("code lies where ld put it", (uintptr_t)&main >= 0x00400000u && (uintptr_t)&main < 0x00500000u);
    report("a hand-made program in its place runs", run_placed(0x08048000u, 4096u) == 0);
    report("segments in kernel memory are refused", run_placed(0xC0000000u, 4096u) == PROCESS_ELF_UNSUPPORTED);
    report("segments above 4 GiB are refused",
           run_placed(0x100400000ull, 4096u) == PROCESS_ELF_UNSUPPORTED);
    report("segments that wrap around are refused",
           run_placed(0x08048000u, 0xFFFFFFFFFFFF0000ull) == PROCESS_ELF_UNSUPPORTED);
    report("segments over the stack are refused",
           run_placed(ELF_HIGHEST - 4096u, 8192u) == PROCESS_ELF_UNSUPPORTED);
    report("writing its own code stops the program",
           run_child("write-code", &notice) == -1 && notice.reason == PROCESS_END_FAULT && notice.vector == 14);
    uint32_t count = 0;
    report("the kernel does not write into read-only code",
           app_api->read_at(self, 0, (uint8_t *)(uintptr_t)&deep, 16, &count) != FAT32_OK);
    /* A first round leaves the page tables of the heap in place (two when ASLR put the heap
       across a 2 MiB boundary), so the second one shows the pages alone. */
    uint32_t start = app_api->brk(0);
    if (app_api->brk(start + 1024u * 1024u) == start + 1024u * 1024u)
    {
        *(volatile uint32_t *)(uintptr_t)start = 1;
        *(volatile uint32_t *)(uintptr_t)(start + 1024u * 1024u - 4096u) = 1;
    }
    (void)app_api->brk(start);
    memory_info_t before;
    memory_info_t during;
    memory_info_t after;
    app_api->memory_info(&before);
    bool grown = start >= (uintptr_t)(bss + sizeof(bss)) && app_api->brk(start + 1024u * 1024u) == start + 1024u * 1024u;
    for (uint32_t offset = 0; grown && offset < 1024u * 1024u; offset += 4096)
        *(volatile uint32_t *)(uintptr_t)(start + offset) = offset;
    app_api->memory_info(&during);
    bool kept = grown;
    for (uint32_t offset = 0; kept && offset < 1024u * 1024u; offset += 4096)
        kept = *(volatile uint32_t *)(uintptr_t)(start + offset) == offset;
    bool shrunk = app_api->brk(start) == start;
    app_api->memory_info(&after);
    report("brk grows the heap by 1 MiB", grown && kept && before.free_kib - during.free_kib >= 1024);
    report("brk gives the pages back", shrunk && after.free_kib == before.free_kib);
    report("brk stops at the limit of the heap", app_api->brk(start + ELF_HEAP_LIMIT + 4096u) == start);
    report("memory beyond the heap is out of reach",
           run_child("beyond-heap", &notice) == -1 && notice.reason == PROCESS_END_FAULT);
    report("a stack overflow stops the program",
           run_child("deep", &notice) == -1 && notice.reason == PROCESS_END_STACK);
    console_print(all_passed ? "elftest: all tests passed\n" : "elftest: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
