#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "elf.h"
#include "fat32.h"

/* SECTEST.ELF: the protections of the processor and the kernel. Code put on the stack, on the
   heap or among the data must not run (NX), constants must not change, the kernel must refuse
   buffers in its own memory and buffers whose end wraps around, and two starts of the same
   program must get their stack and heap at different places (ASLR). Without arguments it
   checks all of it; the other modes are the children it starts. "where" prints the addresses
   of one start, for the smoke test, which compares two of them. */

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "Security test",
};

#define SELF_FALLBACK "/Tests/SECTEST.ELF"
#define SCRATCH "/Tests/SECTEST.TMP"

static const char *self = SELF_FALLBACK;
static bool all_passed = true;
static uint8_t data_code[64];
static const uint8_t constant[64] = {1, 2, 3};

typedef int (*code_t)(void);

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

/* mov eax, 7; ret: returns 7 if it runs */
static void put_code(volatile uint8_t *at)
{
    static const uint8_t code[] = {0xB8, 7, 0, 0, 0, 0xC3};
    for (unsigned i = 0; i < sizeof(code); ++i)
        at[i] = code[i];
}

static int run_at(volatile uint8_t *at)
{
    put_code(at);
    return ((code_t)(uintptr_t)at)();
}

static void print_hex(uint32_t value)
{
    static const char digits[] = "0123456789ABCDEF";
    char text[11] = "0x";
    for (unsigned i = 0; i < 8; ++i)
        text[2 + i] = digits[(value >> (28 - 4 * i)) & 15u];
    text[10] = '\0';
    console_print(text);
}

/* Where the stack and the heap of this start lie, as one number for the exit code */
static uint32_t layout(void)
{
    volatile uint8_t local = 0;
    uint32_t stack_page = (uint32_t)((uintptr_t)&local >> 12);
    uint32_t heap_page = (uint32_t)(app_api->brk(0) >> 12);
    return (stack_page * 2654435761u) ^ heap_page;
}

static int child(const char *mode)
{
    if (same(mode, "stack"))
    {
        volatile uint8_t buffer[64];
        return run_at(buffer);
    }
    if (same(mode, "heap"))
    {
        uintptr_t start = app_api->brk(0);
        if (app_api->brk(start + 4096u) != start + 4096u)
            return 100;
        return run_at((volatile uint8_t *)start);
    }
    if (same(mode, "data"))
        return run_at(data_code);
    if (same(mode, "constant"))
    {
        *(volatile uint8_t *)(uintptr_t)constant = 9;
        return constant[0];
    }
    if (same(mode, "where"))
    {
        volatile uint8_t local = 0;
        console_print("sectest where stack ");
        print_hex((uint32_t)(uintptr_t)&local);
        console_print(" heap ");
        print_hex((uint32_t)app_api->brk(0));
        console_putc('\n');
        return 0;
    }
    if (same(mode, "layout"))
        return (int)(layout() & 0x3FFFFFFFu);
    console_print("Usage: SECTEST.ELF [stack | heap | data | constant | where | layout]\n");
    return 1;
}

/* Starts this program with one argument and tells how it ended. */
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

int main(int argc, char **argv)
{
    if (argc > 0 && argv[0][0] == '/')
        self = argv[0];
    if (argc > 1)
        return child(argv[1]);
    report("code on the stack does not run", stopped_by_fault("stack"));
    report("code on the heap does not run", stopped_by_fault("heap"));
    report("code among the data does not run", stopped_by_fault("data"));
    report("constants cannot be changed", stopped_by_fault("constant"));

    /* The kernel refuses buffers in its own memory: the kernel image, all RAM and devices */
    static const uint32_t kernel_places[] = {0x00101000u, 0x00200000u, 0xC0100000u, 0xF8000000u};
    bool refused = true;
    for (unsigned i = 0; i < sizeof(kernel_places) / sizeof(kernel_places[0]); ++i)
    {
        uint8_t *place = (uint8_t *)(uintptr_t)kernel_places[i];
        uint32_t count = 0;
        refused = refused && app_api->write_file(SCRATCH, place, 64) != FAT32_OK;
        refused = refused && app_api->read_at(self, 0, place, 64, &count) != FAT32_OK;
        refused = refused && app_api->stat(self, (fat32_entry_t *)place) != FAT32_OK;
    }
    (void)app_api->remove(SCRATCH, false);
    report("system calls refuse kernel memory", refused);

    /* address + size wraps around 4 GiB, or runs from program memory into the kernel's */
    uint32_t count = 0;
    volatile uint8_t local[16];
    uint8_t *low = (uint8_t *)(uintptr_t)local;
    bool wrapped = app_api->read_at(self, 0, (uint8_t *)(uintptr_t)0xFFFFF000u, 0x2000u, &count) != FAT32_OK &&
                   app_api->read_at(self, 0, low, 0xFFFFFFF0u, &count) != FAT32_OK &&
                   app_api->write_file(SCRATCH, low, 0xFFFFFFFFu) != FAT32_OK;
    (void)app_api->remove(SCRATCH, false);
    report("buffers that wrap around are refused", wrapped);

    kernel_process_t notice;
    int32_t first = run_child("layout", &notice);
    int32_t second = run_child("layout", &notice);
    int32_t third = run_child("layout", &notice);
    report("each start gets other stack and heap addresses (ASLR)",
           first >= 0 && second >= 0 && third >= 0 && (first != second || second != third));
    uintptr_t heap = app_api->brk(0);
    report("the heap still grows", app_api->brk(heap + 8192u) == heap + 8192u && app_api->brk(heap) == heap);
    console_print(all_passed ? "sectest: all tests passed\n" : "sectest: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
