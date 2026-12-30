#include "runtime.h"
#include "console.h"
#include "app_info.h"
#include "process_api.h"

/* SMPTEST.ELF: several processors (API version 16). Processor information is complete and
   refuses a wrong index or buffer; a process may pin itself to each processor and then runs
   only there; children inherit the mask; busy children spread over the processors and finish
   sooner together than one after another; a mask of no processor, of processors that do not
   run, or for a process that does not exist is refused, and so is changing a driver, a kl
   program or a system process. The other modes are the children it starts. On one processor
   the tests that need more are skipped and said so. */

__attribute__((section(".app_info"), used, aligned(4))) const app_info_t app_info = {
    .magic = APP_INFO_MAGIC,
    .name = "Processor test",
};

#define SELF_FALLBACK "/Tests/SMPTEST.ELF"
#define WORK_ROUNDS 30000000u

static const char *self = SELF_FALLBACK;
static bool all_passed = true;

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

static void print_number(uint32_t value)
{
    char text[12];
    unsigned length = 0;
    do
        text[length++] = (char)('0' + value % 10u);
    while ((value /= 10u) && length < sizeof(text));
    while (length)
        console_putc(text[--length]);
}

static uint32_t number(const char *text)
{
    uint32_t value = 0;
    while (*text >= '0' && *text <= '9')
        value = value * 10u + (uint32_t)(*text++ - '0');
    return value;
}

static uint32_t bits(uint32_t mask)
{
    uint32_t count = 0;
    for (; mask; mask &= mask - 1u)
        ++count;
    return count;
}

static int32_t cpu(uint32_t op, uint32_t a, uintptr_t b)
{
    return app_api->cpu(op, a, b);
}

/* Spins for a time or a number of rounds; the result is the mask of processors it ran on. */
static uint32_t spin(uint32_t milliseconds, uint32_t rounds)
{
    uint32_t seen = 0, start = app_api->milliseconds();
    volatile uint32_t sink = 0;
    for (uint32_t round = 0;; ++round)
    {
        if ((round & 4095u) == 0)
        {
            int32_t here = cpu(CPU_CURRENT, 0, 0);
            if (here >= 0 && here < 31)
                seen |= 1u << here;
            if (milliseconds && app_api->milliseconds() - start >= milliseconds)
                break;
        }
        if (rounds && round >= rounds)
            break;
        sink = sink + round;
    }
    return seen;
}

static int child(int argc, char **argv)
{
    const char *mode = argv[1];
    if (same(mode, "spin") && argc > 2)
        return (int)spin(number(argv[2]), 0);
    if (same(mode, "work"))
        return (int)spin(0, WORK_ROUNDS);
    if (same(mode, "pin") && argc > 3)
    {
        uint32_t index = number(argv[2]);
        if (cpu(CPU_SET_AFFINITY, 0, 1u << index) != 0)
            return -2;
        app_api->yield(); /* moves now when this processor is not allowed */
        return (int)spin(number(argv[3]), 0);
    }
    if (same(mode, "affinity"))
        return cpu(CPU_GET_AFFINITY, 0, 0);
    return -1;
}

static int32_t start(const char *mode)
{
    char line[96];
    char *out = line;
    for (const char *c = self; *c && out < line + 60; ++c)
        *out++ = *c;
    *out++ = ' ';
    for (const char *c = mode; *c && out < line + sizeof(line) - 1; ++c)
        *out++ = *c;
    *out = '\0';
    return app_api->spawn(self, line, 0);
}

static int32_t finish(int32_t pid)
{
    int32_t code = -1000;
    if (pid <= 0 || app_api->wait(pid, &code) != pid)
        return -1000;
    return code;
}

static int32_t run(const char *mode)
{
    return finish(start(mode));
}

/* The first process with any of these flags, 0 when none runs */
static uint32_t find_process(uint32_t flags)
{
    process_info_t info;
    for (uint32_t after = 0; app_api->process_next(after, &info); after = info.pid)
        if ((info.flags & flags) && info.state != PROCESS_STATE_EXITED)
            return info.pid;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 0 && argv[0][0] == '/')
        self = argv[0];
    if (argc > 1)
        return child(argc, argv);
    if (app_api->version < 16)
    {
        console_print("smptest: the system is older than API version 16\n");
        return 1;
    }

    cpu_info_t info = {0};
    int32_t count = cpu(CPU_INFO, 0, (uintptr_t)&info);
    console_print("     processors: ");
    print_number(count > 0 ? (uint32_t)count : 0);
    console_putc('\n');
    report("processor 0 is described", count >= 1 && count <= 16 && info.index == 0);
    if (count < 1 || count > 16)
    {
        console_print("smptest: some tests FAILED\n");
        return 1;
    }
    uint32_t online = count == 32 ? 0xFFFFFFFFu : (1u << count) - 1u;
    bool described = true;
    for (int32_t i = 1; i < count; ++i)
        described = described && cpu(CPU_INFO, (uint32_t)i, (uintptr_t)&info) == count && info.index == (uint32_t)i;
    report("every processor is described", described);
    report("a processor that does not run is refused", cpu(CPU_INFO, (uint32_t)count, (uintptr_t)&info) == PROCESS_INVALID);
    report("a buffer outside the program is refused", cpu(CPU_INFO, 0, 0x1000u) == PROCESS_INVALID);
    int32_t here = cpu(CPU_CURRENT, 0, 0);
    report("the current processor is one that runs", here >= 0 && here < count);
    report("it shows this process as the one it runs",
           here >= 0 && cpu(CPU_INFO, (uint32_t)here, (uintptr_t)&info) == count &&
               info.pid == app_api->get_pid() && !info.idle);
    report("a process may use every processor at first", (uint32_t)cpu(CPU_GET_AFFINITY, 0, 0) == online);

    /* refusals */
    report("a mask of no processor is refused", cpu(CPU_SET_AFFINITY, 0, 0) == PROCESS_INVALID);
    if (count < 32)
        report("a mask of processors that do not run is refused",
               cpu(CPU_SET_AFFINITY, 0, 1u << count) == PROCESS_INVALID);
    report("a process that does not exist is refused",
           cpu(CPU_SET_AFFINITY, 0x7FFFFFF0u, 1) == PROCESS_NO_SUCH &&
               cpu(CPU_GET_AFFINITY, 0x7FFFFFF0u, 0) == PROCESS_NO_SUCH);
    report("an unknown operation is refused", cpu(77, 0, 0) == PROCESS_INVALID);
    uint32_t driver = find_process(PROCESS_INFO_DRIVER);
    if (driver)
        report("a driver's processor cannot be changed",
               cpu(CPU_SET_AFFINITY, driver, online) == PROCESS_DENIED && cpu(CPU_GET_AFFINITY, driver, 0) == 1);
    else
        console_print("SKIP no driver runs\n");
    uint32_t system = find_process(PROCESS_INFO_KL | PROCESS_INFO_SYSTEM | PROCESS_INFO_SHELL);
    if (system)
        report("a system process's processor cannot be changed", cpu(CPU_SET_AFFINITY, system, online) == PROCESS_DENIED);
    else
        console_print("SKIP no system process runs\n");
    report("the refusals left the mask alone", (uint32_t)cpu(CPU_GET_AFFINITY, 0, 0) == online);

    /* pinning: each processor in turn, and children inherit */
    bool pinned = true;
    for (int32_t i = 0; i < count; ++i)
    {
        char mode[24] = "pin ";
        unsigned at = 4;
        if (i >= 10)
            mode[at++] = (char)('0' + i / 10);
        mode[at++] = (char)('0' + i % 10);
        const char *rest = " 150";
        while (*rest)
            mode[at++] = *rest++;
        mode[at] = '\0';
        int32_t seen = run(mode);
        if (seen != (int32_t)(1u << i))
        {
            console_print("     pinned to ");
            print_number((uint32_t)i);
            console_print(" it ran on mask ");
            print_number((uint32_t)seen);
            console_putc('\n');
            pinned = false;
        }
    }
    report("a pinned process runs only on its processor", pinned);
    uint32_t last = 1u << (count - 1);
    bool inherited = cpu(CPU_SET_AFFINITY, 0, last) == 0;
    inherited = inherited && run("affinity") == (int32_t)last;
    report("a child inherits the mask", inherited);
    report("the mask goes back to every processor", cpu(CPU_SET_AFFINITY, 0, online) == 0 &&
                                                        (uint32_t)cpu(CPU_GET_AFFINITY, 0, 0) == online);

    if (count == 1)
    {
        console_print("SKIP spreading over processors: only one runs\n");
        console_print(all_passed ? "smptest: all tests passed\n" : "smptest: some tests FAILED\n");
        return all_passed ? 0 : 1;
    }

    /* busy children spread over the processors */
    int32_t children[16];
    for (int32_t i = 0; i < count; ++i)
        children[i] = start("spin 400");
    uint32_t used = 0;
    bool ended = true;
    for (int32_t i = 0; i < count; ++i)
    {
        int32_t seen = finish(children[i]);
        ended = ended && seen > 0;
        if (seen > 0)
            used |= (uint32_t)seen;
    }
    console_print("     busy children ran on ");
    print_number(bits(used));
    console_print(" processors\n");
    report("busy children spread over the processors", ended && bits(used) >= 2);

    /* the same work, one after another and together; one after another would take count *
       alone, real overlap is well below that. Up to three tries: under emulation on a busy host
       the virtual processors do not always get host processors of their own at once. */
    bool done = true, parallel = false;
    for (int attempt = 0; attempt < 3 && done && !parallel; ++attempt)
    {
        uint32_t from = app_api->milliseconds();
        done = run("work") > 0;
        uint32_t alone = app_api->milliseconds() - from;
        from = app_api->milliseconds();
        for (int32_t i = 0; i < count; ++i)
            children[i] = start("work");
        for (int32_t i = 0; i < count; ++i)
            done = finish(children[i]) > 0 && done;
        uint32_t together = app_api->milliseconds() - from;
        console_print("     one work took ");
        print_number(alone);
        console_print(" ms, ");
        print_number((uint32_t)count);
        console_print(" together ");
        print_number(together);
        console_print(" ms\n");
        parallel = together * 10u < (uint32_t)count * alone * 8u;
    }
    report("work runs in parallel", done && parallel);

    console_print(all_passed ? "smptest: all tests passed\n" : "smptest: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
