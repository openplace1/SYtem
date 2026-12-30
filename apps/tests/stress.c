#include "runtime.h"
#include "console.h"
#include "gui/lib/protocol.h"

/* Stress tests: hundreds of processes, full inboxes, shared memory and files, each followed by
   a check that every page comes back; then timing: the clock keeps time and other programs keep
   running while a long copy works. Run without arguments; the other modes are its children. */

#define SELF "/Tests/STRESS.BIN"
#define FOLDER "/Tests/STRESS"
#define BIG "/Tests/STRESS/BIG.DAT"
#define BIG_COPY "/Tests/STRESS/BIG2.DAT"
#define BIG_SIZE (4u * 1024u * 1024u)
#define FILE_LIMIT 48000u
#define FILE_COUNT 40u
#define FAILED INT32_MIN

static bool all_passed = true;
static uint8_t written[FILE_LIMIT];
static uint8_t read_back[FILE_LIMIT];
static uint32_t seed = 12345;

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static const char *mode_of(const char *line)
{
    while (*line == ' ')
        ++line;
    while (*line && *line != ' ')
        ++line;
    while (*line == ' ')
        ++line;
    return line;
}

static uint32_t next_random(void)
{
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static char *put_number(char *out, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + value % 10);
    while ((value /= 10) != 0);
    while (count)
        *out++ = digits[--count];
    *out = '\0';
    return out;
}

static char *put_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    *out = '\0';
    return out;
}

static void report(const char *name, bool passed)
{
    console_print(passed ? "PASS " : "FAIL ");
    console_print(name);
    console_putc('\n');
    all_passed = all_passed && passed;
}

static void note(const char *what, uint32_t value, const char *unit)
{
    console_print("     ");
    console_print(what);
    console_print_u32(value);
    console_print(unit);
    console_putc('\n');
}

/* Grows the stack until the guard above the program's data stops it; the window is far too
   small for the limit to be reached. */
static volatile uint32_t depth_limit = 0xFFFFFFFFu;

static uint32_t deep(uint32_t level)
{
    volatile uint8_t frame[256];
    frame[level & 255u] = (uint8_t)level;
    if (level >= depth_limit)
        return level;
    return deep(level + 1) + frame[0];
}

/* For the desktop checks: a window whose program stops reading its messages (hang) or ends
   with a page fault (crash). Run them from a Terminal window. */
static int faulty_window(bool crash)
{
    gui_info_t gui;
    app_api->gui_info(&gui);
    uintptr_t address = 0;
    int32_t shm = gui.compositor ? app_api->shm_create(360 * 100 * 4, gui.compositor, &address) : -1;
    if (shm <= 0)
    {
        console_print("The desktop is not running.\n");
        return 1;
    }
    for (uint32_t i = 0; i < 360 * 100; ++i)
        ((volatile uint32_t *)(uintptr_t)address)[i] = crash ? 0xD04040u : 0x4060D0u;
    gui_create_t request = {.type = GUI_REQ_CREATE, .tag = 1, .shm = (uint32_t)shm, .x = GUI_PLACE,
                            .y = GUI_PLACE, .width = 360, .height = 100, .role = WINDOW_NORMAL};
    put_text(request.title, crash ? "Crash test" : "Hang test");
    if (app_api->msg_send(gui.compositor, &request, sizeof(request)) != 0)
        return 1;
    app_api->sleep(1500);
    if (crash)
    {
        /* Below the first program page nothing is mapped. */
        volatile uint32_t null_page = 16u;
        return (int)*(volatile uint32_t *)(uintptr_t)null_page;
    }
    for (;;)
        __asm__ volatile("");
}

static int bench(void);

static int child(const char *mode)
{
    if (same(mode, "hang") || same(mode, "crash"))
        return faulty_window(same(mode, "crash"));
    if (same(mode, "quick"))
        return 3;
    if (same(mode, "spin"))
        for (;;)
            __asm__ volatile("");
    if (same(mode, "deep"))
        return (int)deep(0);
    if (same(mode, "copy"))
        return app_api->copy(BIG, BIG_COPY) == FAT32_OK ? 0 : 1;
    if (same(mode, "bench"))
        return bench();
    console_print("Usage: STRESS.BIN [bench | hang | crash]\n");
    return 1;
}

static int32_t start(const char *mode, uint32_t flags)
{
    char args[32];
    put_text(put_text(args, "STRESS.BIN "), mode);
    return app_api->spawn(SELF, args, flags);
}

static int32_t finish(int32_t pid)
{
    int32_t code = 0;
    return pid > 0 && app_api->wait(pid, &code) == pid ? code : FAILED;
}

static bool same_memory(const memory_info_t *before)
{
    memory_info_t after;
    app_api->memory_info(&after);
    if (after.free_kib != before->free_kib)
        note("free memory changed by KiB: ", after.free_kib > before->free_kib ? after.free_kib - before->free_kib : before->free_kib - after.free_kib, "");
    return after.free_kib == before->free_kib && after.processes == before->processes;
}

static bool wave(unsigned count)
{
    int32_t children[40];
    bool passed = true;
    for (unsigned i = 0; i < count; ++i)
        children[i] = start("quick", 0);
    for (unsigned i = 0; i < count; ++i)
        passed = finish(children[i]) == 3 && passed;
    return passed;
}

static void test_processes(void)
{
    bool passed = wave(40);
    memory_info_t before;
    app_api->memory_info(&before);
    for (unsigned round = 0; round < 6; ++round)
        passed = wave(40) && passed;
    report("240 processes come and go", passed && same_memory(&before));

    int32_t spinning[16];
    for (unsigned i = 0; i < 16; ++i)
        spinning[i] = start("spin", 0);
    app_api->sleep(50);
    for (unsigned i = 0; i < 16; ++i)
        passed = app_api->kill(spinning[i]) == 0 && passed;
    for (unsigned i = 0; i < 16; ++i)
        passed = finish(spinning[i]) == -1 && passed;
    report("16 busy processes are killed", passed && same_memory(&before));
}

static void test_messages(void)
{
    memory_info_t before;
    app_api->memory_info(&before);
    uint32_t self = app_api->get_pid();
    uint32_t sent = 0;
    while (sent < 1000 && app_api->msg_send(self, &sent, sizeof(sent)) == 0)
        ++sent;
    bool limited = sent > 0 && sent < 1000 && app_api->msg_send(self, &sent, sizeof(sent)) == PROCESS_BUSY;
    process_stats_t stats;
    app_api->sleep(100);
    bool waited = app_api->process_stats(self, &stats) && stats.inbox == sent && stats.inbox_wait_ms >= 90;
    bool ordered = true;
    for (uint32_t i = 0; i < sent; ++i)
    {
        uint32_t value = 0;
        uint32_t sender = 0;
        ordered = app_api->msg_receive(&value, sizeof(value), &sender, 0) == sizeof(value) && value == i &&
                  sender == self && ordered;
    }
    report("a full inbox refuses more, then drains in order", limited && ordered);
    report("the oldest waiting message shows its age", waited);
    report("messages give their memory back", same_memory(&before));
}

static bool shared_round(unsigned round)
{
    uintptr_t address = 0;
    int32_t id = app_api->shm_create(64u * 1024u + round * 4096u, 0, &address);
    if (id <= 0)
        return false;
    ((volatile uint32_t *)(uintptr_t)address)[round] = round;
    return app_api->shm_unmap((uint32_t)id) == 0;
}

/* The first round makes the page table for shared memory, which the process keeps. */
static void test_shared_memory(void)
{
    bool passed = shared_round(0);
    memory_info_t before;
    app_api->memory_info(&before);
    for (unsigned round = 1; round <= 100 && passed; ++round)
        passed = shared_round(round);
    report("100 rounds of shared memory", passed && same_memory(&before));
}

static void file_name(char *out, const char *prefix, unsigned number)
{
    put_text(put_number(put_text(put_text(out, FOLDER "/"), prefix), number), ".DAT");
}

static bool file_matches(const char *path, uint32_t size)
{
    uint32_t count = 0;
    if (app_api->read_at(path, 0, read_back, sizeof(read_back), &count) != FAT32_OK || count != size)
        return false;
    for (uint32_t i = 0; i < size; ++i)
        if (read_back[i] != written[i])
            return false;
    return true;
}

static void fill(uint32_t size, unsigned number)
{
    seed = 777u + number;
    for (uint32_t i = 0; i < size; ++i)
        written[i] = (uint8_t)next_random();
}

static void test_files(void)
{
    (void)app_api->make_directory(FOLDER);
    memory_info_t before;
    app_api->memory_info(&before);
    bool passed = true;
    uint32_t sizes[FILE_COUNT];
    char path[64];
    char other[64];
    for (unsigned i = 0; i < FILE_COUNT; ++i)
    {
        sizes[i] = i == 0 ? 0 : (i * 7919u) % FILE_LIMIT;
        fill(sizes[i], i);
        file_name(path, "F", i);
        passed = app_api->write_file(path, written, sizes[i]) == FAT32_OK && passed;
    }
    for (unsigned i = 0; i < FILE_COUNT; ++i)
    {
        fill(sizes[i], i);
        file_name(path, "F", i);
        passed = file_matches(path, sizes[i]) && passed;
    }
    report("40 files keep their contents", passed);
    passed = true;
    for (unsigned i = 0; i < FILE_COUNT; i += 4)
    {
        fill(sizes[i], i);
        file_name(path, "F", i);
        file_name(other, "C", i);
        passed = app_api->copy(path, other) == FAT32_OK && file_matches(other, sizes[i]) && passed;
        file_name(other, "M", i);
        passed = app_api->move(path, other) == FAT32_OK && file_matches(other, sizes[i]) && passed;
    }
    report("copied and moved files keep their contents", passed);
    passed = true;
    for (unsigned i = 0; i < FILE_COUNT; ++i)
    {
        const char *prefixes[] = {"F", "C", "M"};
        for (unsigned p = 0; p < 3; ++p)
        {
            file_name(path, prefixes[p], i);
            fat32_entry_t entry;
            if (app_api->stat(path, &entry) == FAT32_OK)
                passed = app_api->remove(path, false) == FAT32_OK && passed;
        }
    }
    report("files are removed", passed && same_memory(&before));
}

static bool wait_rtc_second(rtc_time_t *time)
{
    rtc_time_t first;
    if (!app_api->rtc_read(&first))
        return false;
    for (unsigned tries = 0; tries < 3000; ++tries)
    {
        if (!app_api->rtc_read(time))
            return false;
        if (time->second != first.second)
            return true;
        app_api->sleep(1);
    }
    return false;
}

static uint32_t seconds_of(const rtc_time_t *time)
{
    return (uint32_t)time->hour * 3600u + (uint32_t)time->minute * 60u + time->second;
}

/* A child copies a 4 MiB file; meanwhile this program wakes every 4 ms and notes the longest
   gap, and the clock is compared with the RTC across whole seconds. */
static void test_timing(void)
{
    uintptr_t address = 0;
    int32_t id = app_api->shm_create(BIG_SIZE, 0, &address);
    bool made = id > 0;
    if (made)
    {
        uint8_t *bytes = (uint8_t *)(uintptr_t)address;
        for (uint32_t i = 0; i < BIG_SIZE; i += 4096)
            bytes[i] = (uint8_t)(i >> 12);
        made = app_api->write_file(BIG, bytes, BIG_SIZE) == FAT32_OK;
        (void)app_api->shm_unmap((uint32_t)id);
    }
    report("a 4 MiB file is written", made);
    rtc_time_t from_rtc, to_rtc;
    bool timed = wait_rtc_second(&from_rtc);
    uint32_t from_ms = app_api->milliseconds();
    int32_t copier = made ? start("copy", SPAWN_NOTIFY) : -1;
    uint32_t longest = 0;
    uint32_t copy_ms = 0;
    bool copied = false;
    uint32_t began = app_api->milliseconds();
    while (copier > 0)
    {
        uint32_t before = app_api->milliseconds();
        kernel_process_t notice;
        uint32_t sender = 1;
        int32_t size = app_api->msg_receive(&notice, sizeof(notice), &sender, 4);
        uint32_t gap = app_api->milliseconds() - before;
        if (gap > longest)
            longest = gap;

        if (size >= (int32_t)sizeof(notice) && sender == 0 && notice.type == KERNEL_MSG_CHILD &&
            notice.pid == (uint32_t)copier)
        {
            copy_ms = app_api->milliseconds() - began;
            copied = finish(copier) == 0;
            break;
        }
    }
    /* At least three whole seconds pass before the clock is read again. */
    while (timed && app_api->milliseconds() - from_ms < 2500)
        app_api->sleep(50);
    timed = timed && wait_rtc_second(&to_rtc);
    uint32_t to_ms = app_api->milliseconds();
    uint32_t expected = (seconds_of(&to_rtc) - seconds_of(&from_rtc)) * 1000u;
    uint32_t measured = to_ms - from_ms;
    note("copy took ", copy_ms, " ms");
    note("longest wait for the processor meanwhile: ", longest, " ms");
    note("RTC measured ", expected, " ms");
    note("the clock measured ", measured, " ms");
    report("a 4 MiB copy completes", copied);
    /* A copy that held the processor would leave a gap near its whole time; under emulation on
       a busy host a vCPU thread loses the host's processor now and then, so a gap up to a quarter
       of the copy still shows that programs ran (seen: 110 to 180 ms of a 1500 ms copy). */
    report("programs run during a long copy", copied && (longest < 100 || longest * 4u < copy_ms));
    report("the clock keeps time with the RTC", timed && measured + 60 >= expected && measured <= expected + 60);
    (void)app_api->remove(BIG, false);
    (void)app_api->remove(BIG_COPY, false);
}

static void test_stack_guard(void)
{
    memory_info_t before;
    app_api->memory_info(&before);
    int32_t pid = start("deep", SPAWN_NOTIFY);
    kernel_process_t notice = {0};
    uint32_t sender = 1;
    bool told = false;
    for (unsigned tries = 0; tries < 50 && !told; ++tries)
        told = app_api->msg_receive(&notice, sizeof(notice), &sender, 100) >= (int32_t)sizeof(notice) &&
               sender == 0 && notice.type == KERNEL_MSG_CHILD && notice.pid == (uint32_t)pid;
    report("a stack overflow stops only that program",
           finish(pid) == -1 && told && notice.reason == PROCESS_END_STACK && same_memory(&before));
}

/* STRESS.BIN bench: how long common work on files and programs takes, in milliseconds. */
static uint32_t listed;

static void count_entry(const fat32_entry_t *entry)
{
    (void)entry;
    ++listed;
}

static void timed(const char *what, uint32_t from, bool passed)
{
    console_print(passed ? "bench " : "bench FAILED ");
    console_print(what);
    console_print(": ");
    console_print_u32(app_api->milliseconds() - from);
    console_print(" ms\n");
}

static int bench(void)
{
    (void)app_api->make_directory(FOLDER);
    uintptr_t address = 0;
    int32_t id = app_api->shm_create(BIG_SIZE, 0, &address);
    if (id <= 0)
        return 1;
    uint8_t *bytes = (uint8_t *)(uintptr_t)address;
    for (uint32_t i = 0; i < BIG_SIZE; ++i)
        bytes[i] = (uint8_t)(i * 7u + (i >> 12));
    uint32_t from = app_api->milliseconds();
    timed("write a 4 MiB file", from, app_api->write_file(BIG, bytes, BIG_SIZE) == FAT32_OK);
    for (unsigned step = 0; step < 2; ++step)
    {
        uint32_t chunk = step ? 4096u : 65536u;
        bool passed = true;
        from = app_api->milliseconds();
        for (uint32_t offset = 0; offset < BIG_SIZE && passed; offset += chunk)
        {
            uint32_t count = 0;
            passed = app_api->read_at(BIG, offset, bytes + offset, chunk, &count) == FAT32_OK && count == chunk;
        }
        timed(step ? "read it 4 KiB at a time" : "read it 64 KiB at a time", from, passed);
    }
    bool intact = true;
    for (uint32_t i = 0; i < BIG_SIZE && intact; ++i)
        intact = bytes[i] == (uint8_t)(i * 7u + (i >> 12));
    report("bench: the file reads back intact", intact);
    from = app_api->milliseconds();
    timed("copy it", from, app_api->copy(BIG, BIG_COPY) == FAT32_OK);
    (void)app_api->shm_unmap((uint32_t)id);
    from = app_api->milliseconds();
    bool started = true;
    for (unsigned i = 0; i < 50; ++i)
        started = finish(start("quick", 0)) == 3 && started;
    timed("start and end 50 programs", from, started);
    from = app_api->milliseconds();
    started = true;
    for (unsigned i = 0; i < 20; ++i)
    {
        int32_t code = 0;
        int32_t pid = app_api->spawn("/GUI/Apps/Paint.bin", "", 0);
        started = pid > 0 && app_api->wait(pid, &code) == pid && started;
    }
    timed("start and end Paint (104 KiB) 20 times", from, started);
    char path[48];
    from = app_api->milliseconds();
    bool made = true;
    for (unsigned i = 0; i < 200; ++i)
    {
        file_name(path, "F", i);
        made = app_api->write_file(path, (const uint8_t *)"x", 1) == FAT32_OK && made;
    }
    timed("create 200 files in one folder", from, made);
    from = app_api->milliseconds();
    bool found = true;
    for (unsigned round = 0; round < 5; ++round)
        for (unsigned i = 0; i < 200; ++i)
        {
            fat32_entry_t entry;
            file_name(path, "F", i);
            found = app_api->stat(path, &entry) == FAT32_OK && found;
        }
    timed("find each of them 5 times", from, found);
    from = app_api->milliseconds();
    listed = 0;
    for (unsigned round = 0; round < 20; ++round)
        (void)app_api->list(FOLDER, count_entry);
    timed("list that folder 20 times", from, listed == 20u * 202u);
    from = app_api->milliseconds();
    for (unsigned i = 0; i < 200; ++i)
    {
        file_name(path, "F", i);
        (void)app_api->remove(path, false);
    }
    timed("remove the 200 files", from, true);
    (void)app_api->remove(BIG, false);
    (void)app_api->remove(BIG_COPY, false);
    (void)app_api->remove(FOLDER, true);
    return all_passed ? 0 : 1;
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 9)
        return -1;
    app_bind(api);
    const char *mode = mode_of(api->command_line ? api->command_line : "");
    if (*mode)
        return child(mode);
    test_processes();
    test_messages();
    test_shared_memory();
    test_files();
    test_stack_guard();
    test_timing();
    (void)app_api->remove(FOLDER, true);
    console_print(all_passed ? "stress: all tests passed\n" : "stress: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
