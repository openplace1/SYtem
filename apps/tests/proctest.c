#include "runtime.h"
#include "console.h"
#include "gui/lib/protocol.h"

/* Process tests: run without arguments for the full suite. The other modes are the child
   programs the suite starts, plus "background [mode]", which leaves one child running for
   ps and kill (hold by default), "gui", the desktop checks for a Terminal window, and
   "clock", which watches the real-time clock for three seconds. */

#define SELF "/Tests/PROCTEST.BIN"
#define CLOCK_WAIT_MS 3000u
#define HOLD_LIMIT 4096u
/* 128-192 KiB into the program window: above any image, below the stack. */
#define FREE_AREA 0x420000u
#define FREE_AREA_SIZE 0x10000u
#define FAILED INT32_MIN

extern uint8_t __memory_end[];

static volatile uint32_t marker = 1111;
static int32_t held[HOLD_LIMIT];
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

static bool starts(const char *text, const char *prefix)
{
    while (*prefix)
        if (*text++ != *prefix++)
            return false;
    return true;
}

static uint32_t number(const char *text)
{
    uint32_t value = 0;
    while (*text >= '0' && *text <= '9')
        value = value * 10 + (uint32_t)(*text++ - '0');
    return value;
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

static void spin(void)
{
    for (;;)
        __asm__ volatile("");
}

static int touch_free_area(void)
{
    volatile uint32_t *words = (volatile uint32_t *)FREE_AREA;
    for (uint32_t i = 0; i < FREE_AREA_SIZE / 4; ++i)
        if (words[i])
            return 1;
    for (uint32_t i = 0; i < FREE_AREA_SIZE / 4; ++i)
        words[i] = i * 2654435761u;
    for (uint32_t i = 0; i < FREE_AREA_SIZE / 4; ++i)
        if (words[i] != i * 2654435761u)
            return 2;
    return 0;
}

/* Touches every page between the program image and its stack. */
static int fill_window(void)
{
    uintptr_t stack = (uintptr_t)__builtin_frame_address(0);
    uintptr_t page = (((uintptr_t)__memory_end + 0xFFFu) & ~(uintptr_t)0xFFFu) + PROCESS_STACK_GUARD;
    for (; page + 0x2000u < stack; page += 0x1000u)
        *(volatile uintptr_t *)page = page;
    return 0;
}

/* Adds 1.0 count times on the x87 stack; another process switching in between must not
   disturb the registers. */
static int fpu_count(uint32_t count)
{
    uint32_t total = count;
    int32_t result;
    __asm__ volatile("fld1\n"
                     "fldz\n"
                     "1: fadd %%st(1), %%st\n"
                     "dec %%ecx\n"
                     "jnz 1b\n"
                     "fistpl %0\n"
                     "fstp %%st(0)\n"
                     : "=m"(result), "+c"(count)
                     :
                     : "cc");
    return result == (int32_t)total ? 0 : 1;
}

static uint32_t clock_seconds(const rtc_time_t *time)
{
    return ((uint32_t)time->day * 24u + time->hour) * 3600u + (uint32_t)time->minute * 60u + time->second;
}

static void print_time(const rtc_time_t *time)
{
    const uint8_t parts[3] = {time->hour, time->minute, time->second};
    for (unsigned i = 0; i < 3; ++i)
    {
        if (i)
            console_putc(':');
        console_putc((char)('0' + parts[i] / 10));
        console_putc((char)('0' + parts[i] % 10));
    }
}

/* The clock must give a valid time that moves with the timer, whether the clock driver or the
   kernel itself reads the chip. */
static int clock_check(void)
{
    rtc_time_t first, last;
    bool read = app_api->rtc_read(&first);
    app_api->sleep(CLOCK_WAIT_MS);
    read = read && app_api->rtc_read(&last);
    uint32_t passed = read ? clock_seconds(&last) - clock_seconds(&first) : 0;
    bool good = read && first.year >= 2000 && passed + 1 >= CLOCK_WAIT_MS / 1000 && passed <= CLOCK_WAIT_MS / 1000 + 1;
    console_print("proctest clock: ");
    if (read)
    {
        print_time(&first);
        console_print(" -> ");
        print_time(&last);
    }
    console_print(good ? " ok\n" : " FAIL\n");
    return good ? 0 : 1;
}

static int child(const char *mode)
{
    if (same(mode, "spin"))
        spin();
    if (same(mode, "tick"))
    {
        app_api->sleep(100);
        return 7;
    }
    if (same(mode, "quick"))
        return 3;
    if (same(mode, "hold"))
        for (;;)
            app_api->sleep(1000);
    if (same(mode, "nest"))
    {
        (void)app_api->spawn(SELF, "PROCTEST.BIN spin", 0);
        for (;;)
            app_api->sleep(1000);
    }
    if (same(mode, "isolate"))
    {
        uint32_t seen = marker;
        marker = 2222;
        return (int)seen;
    }
    if (same(mode, "env"))
    {
        const char *value = app_api->env_get("PROCTEST");
        bool inherited = value && same(value, "parent");
        return app_api->env_set("PROCTEST", "child") && inherited ? 0 : 1;
    }
    if (same(mode, "touch"))
        return touch_free_area();
    if (same(mode, "fill"))
        return fill_window();
    if (same(mode, "fpu"))
        return fpu_count(3000000);
    if (same(mode, "outside"))
        return (int)*(volatile uint32_t *)0x700000u; /* above the 3 MiB window */
    if (starts(mode, "shm "))
    {
        /* Someone else's shared memory must stay out of reach. */
        uintptr_t address = 0;
        uint32_t size = 0;
        return app_api->shm_map(number(mode + 4), &address, &size) < 0 ? 0 : 1;
    }
    if (same(mode, "peer"))
    {
        /* The parent shares memory with this process and sends its id. */
        uint32_t id = 0;
        uint32_t sender = 0;
        uintptr_t address = 0;
        uint32_t size = 0;
        if (app_api->msg_receive(&id, sizeof(id), &sender, 5000) != sizeof(id) ||
            app_api->shm_map(id, &address, &size) < 0)
            return 1;
        return (int)*(volatile uint32_t *)(uintptr_t)address;
    }
    if (same(mode, "kernel"))
        return (int)*(volatile uint32_t *)0xC0100000u;
    if (same(mode, "background") || same(mode, "background spin"))
    {
        int32_t pid = app_api->spawn(SELF, mode[10] ? "PROCTEST.BIN spin" : "PROCTEST.BIN hold",
                                     SPAWN_DETACHED);
        if (pid <= 0)
        {
            console_print("Cannot start a background process.\n");
            return 1;
        }
        console_print("Background PID ");
        console_print_u32((uint32_t)pid);
        console_putc('\n');
        return 0;
    }
    if (same(mode, "clock"))
        return clock_check();
    console_print("Usage: PROCTEST.BIN [background [spin] | gui | clock]\n");
    return 1;
}

static void report(const char *name, bool passed)
{
    console_print(passed ? "PASS " : "FAIL ");
    console_print(name);
    console_putc('\n');
    all_passed = all_passed && passed;
}

static int32_t start(const char *mode)
{
    char args[32] = "PROCTEST.BIN ";
    unsigned used = 13;
    while (*mode && used + 1 < sizeof(args))
        args[used++] = *mode++;
    args[used] = '\0';
    return app_api->spawn(SELF, args, 0);
}

static int32_t finish(int32_t pid)
{
    int32_t code = 0;
    return pid > 0 && app_api->wait(pid, &code) == pid ? code : FAILED;
}

static int32_t run(const char *mode)
{
    return finish(start(mode));
}

static void test_identity(void)
{
    uint32_t self = app_api->get_pid();
    bool listed = false;
    process_info_t info;
    for (uint32_t pid = 0; app_api->process_next(pid, &info); pid = info.pid)
        if (info.pid == self && info.state == PROCESS_STATE_RUNNING && info.parent)
            listed = true;
    report("PID and process list", self > 1 && listed);
}

/* Two programs that never call the kernel must not stop a third one from finishing first. */
static void test_preemption(void)
{
    int32_t spinners[2] = {start("spin"), start("spin")};
    int32_t ticker = start("tick");
    int32_t code = 0;
    int32_t first = app_api->wait(-1, &code);
    bool passed = spinners[0] > 0 && spinners[1] > 0 && ticker > 0 && first == ticker && code == 7;
    for (unsigned i = 0; i < 2; ++i)
    {
        passed = app_api->kill(spinners[i]) == 0 && passed;
        passed = finish(spinners[i]) == -1 && passed;
    }
    if (first != ticker)
        (void)finish(ticker);
    report("busy programs are preempted and killed", passed);
}

static void test_fpu(void)
{
    int32_t children[2] = {start("fpu"), start("fpu")};
    bool passed = fpu_count(1000000) == 0;
    passed = finish(children[0]) == 0 && passed;
    passed = finish(children[1]) == 0 && passed;
    report("x87 registers are kept per process", passed);
}

static void test_isolation(void)
{
    marker = 3333;
    report("separate address spaces", run("isolate") == 1111 && marker == 3333);
}

static void test_environment(void)
{
    bool set = app_api->env_set("PROCTEST", "parent");
    int32_t code = run("env");
    const char *value = app_api->env_get("PROCTEST");
    report("private copy of variables", set && code == 0 && value && same(value, "parent"));
    (void)app_api->env_unset("PROCTEST");
}

static void test_memory_limits(void)
{
    report("memory on demand", run("touch") == 0);
    report("access outside the window stops the program", run("outside") == -1);
    report("kernel memory is not readable", run("kernel") == -1);
}

static void test_permissions(void)
{
    report("PID 1 cannot be killed", app_api->kill(1) == PROCESS_DENIED);
    report("wait accepts only own children", app_api->wait(1, 0) == PROCESS_NOT_CHILD);
}

/* Only drivers may take interrupts and hand the kernel the time; only the driver command
   typed at the prompt starts and stops them, and programs cannot kill them. */
static void test_drivers(void)
{
    rtc_time_t time = {.year = 2001, .month = 1, .day = 1};
    report("a program cannot take an IRQ",
           app_api->irq_enable(8) == PROCESS_DENIED && app_api->irq_enable(1) == PROCESS_DENIED);
    if (app_api->version >= 17)
    {
        /* the battery is everybody's to read; sleep is for who may halt */
        power_status_t status;
        report("a program reads the power status",
               app_api->power(POWER_STATUS, (uintptr_t)&status) == 0 && (status.flags & POWER_ACPI));
        report("a program cannot put the computer to sleep",
               app_api->power(POWER_SUSPEND, 0) == PROCESS_DENIED &&
                   app_api->power(POWER_STATUS, 0xC0100000u) == PROCESS_INVALID &&
                   app_api->power(POWER_STATUS, 0) == PROCESS_INVALID && app_api->power(7, 0) == PROCESS_INVALID);
        /* a video keeps the screens lit: POWER_AWAKE counts as a key, POWER_IDLE tells the rest */
        int32_t before = app_api->power(POWER_IDLE, 0);
        app_api->sleep(300);
        int32_t later = app_api->power(POWER_IDLE, 0);
        int32_t awake = app_api->power(POWER_AWAKE, 0);
        int32_t after = app_api->power(POWER_IDLE, 0);
        report("POWER_AWAKE counts as a key for the screens' rest",
               before >= 0 && later >= before + 250 && awake == 0 && after >= 0 && after < 100);
    }
    report("a program cannot set the clock",
           app_api->driver_publish(DRIVER_PUBLISH_CLOCK, &time, sizeof(time)) == PROCESS_DENIED);
    uint8_t key = 0x1E;
    uint32_t result[4];
    report("a program cannot type keys or reach the keyboard controller",
           app_api->driver_publish(DRIVER_PUBLISH_KEYS, &key, 1) == PROCESS_DENIED &&
               app_api->driver_device(DRIVER_DEVICE_PS2_COMMAND, 0xFE, 0, result) == PROCESS_DENIED &&
               app_api->driver_device(DRIVER_DEVICE_VMMOUSE, 10, 0, result) == PROCESS_DENIED);
    static uint8_t frame[DRIVER_FRAME_LIMIT];
    report("a program cannot reach the network card",
           app_api->driver_device(DRIVER_DEVICE_NIC_INFO, 0, 0, result) == PROCESS_DENIED &&
               app_api->driver_device(DRIVER_DEVICE_NIC_WRITE, 0, 0, result) == PROCESS_DENIED &&
               app_api->driver_device(DRIVER_DEVICE_NIC_RECEIVE, (uint32_t)(uintptr_t)frame, sizeof(frame),
                                      result) == PROCESS_DENIED);
    report("a program cannot change the network settings",
           app_api->write_file("/Drivers/NETWORK.CFG", (const uint8_t *)"MODE=DHCP\n", 10) == FAT32_PERMISSION);
    report("a program cannot change the trusted certificates",
           app_api->write_file("/Drivers/ROOTS.PEM", (const uint8_t *)"\n", 1) == FAT32_PERMISSION &&
               app_api->remove("/Drivers/ROOTS.PEM", false) == FAT32_PERMISSION);
    report("a program cannot replace Setup, which may save the network settings",
           app_api->write_file("/GUI/Apps/Setup.bin", (const uint8_t *)"SYB4", 4) == FAT32_PERMISSION &&
               app_api->remove("/GUI/Apps/Setup.bin", false) == FAT32_PERMISSION &&
               app_api->move("/GUI/Apps", "/APPS2") == FAT32_PERMISSION);
    report("a program cannot add drivers or replace commands that get tickets",
           app_api->create_file("/Drivers/EVIL.DRV") == FAT32_PERMISSION &&
               app_api->create_file("/BIN/NET.BIN") == FAT32_PERMISSION &&
               app_api->create_file("/BIN/KILL.BIN") == FAT32_PERMISSION);
    report("a program cannot stop a driver", app_api->driver_control("RTC", DRIVER_STOP, 0) == PROCESS_DENIED &&
                                                 app_api->driver_control("RTC", DRIVER_START, "") == PROCESS_DENIED);
    bool protected = true;
    driver_info_t info;
    for (uint32_t i = 0; app_api->driver_info(i, &info); ++i)
        if (info.pid && app_api->kill((int32_t)info.pid) != PROCESS_DENIED)
            protected = false;
    report("drivers cannot be killed by programs", protected);
    report("drivers do not start as programs",
           app_api->spawn("/Drivers/RTC.DRV", "", 0) == PROCESS_DRIVER_FILE &&
               app_api->spawn("/drivers/../DRIVERS/RTC.DRV", "", 0) == PROCESS_DRIVER_FILE &&
               app_api->spawn("drivers//rtc.drv", "", 0) == PROCESS_DRIVER_FILE);
}

/* What Tasks relies on: one process ends alone, priorities only go down, a low one yields to
   normal ones without starving, and the totals of the system add up. The test lowers its own
   priority, so it runs last. */
/* Bytes of the kernel's generator differ between calls, and its buffer must be the program's. */
static void test_random(void)
{
    static uint8_t first[600], second[600];
    bool filled = app_api->random(first, sizeof(first)) && app_api->random(second, sizeof(second));
    uint32_t equal = 0, zeros = 0;
    for (uint32_t i = 0; i < sizeof(first); ++i)
    {
        equal += first[i] == second[i];
        zeros += first[i] == 0;
    }
    report("random bytes differ between calls", filled && equal < 20 && zeros < 20);
    report("random bytes go only into the program's memory", !app_api->random((void *)0x1000, 16));
}

static void test_tasks(void)
{
    int32_t nest = start("nest");
    uint32_t spinner = 0;
    process_info_t info;
    for (unsigned tries = 0; tries < 50 && nest > 0 && !spinner; ++tries)
    {
        app_api->sleep(20);
        for (uint32_t pid = 0; app_api->process_next(pid, &info); pid = info.pid)
            if (info.parent == (uint32_t)nest)
                spinner = info.pid;
    }
    process_stats_t stats = {0};
    bool alone = spinner && app_api->kill_one(nest) == 0 && finish(nest) == -1 &&
                 app_api->process_stats(spinner, &stats) && stats.state != PROCESS_STATE_EXITED;
    report("End task stops one process; the programs it started go on", alone);
    report("they stop with kill", spinner && app_api->kill((int32_t)spinner) == 0);

    int32_t low = start("spin");
    int32_t normal = start("spin");
    /* priorities share one processor: with several, both go to the first */
    if (app_api->version >= 16)
    {
        (void)app_api->cpu(CPU_SET_AFFINITY, (uint32_t)low, 1u);
        (void)app_api->cpu(CPU_SET_AFFINITY, (uint32_t)normal, 1u);
    }
    bool lowered = app_api->set_priority(low, PROCESS_PRIORITY_LOW) == 0;
    app_api->sleep(1000);
    process_stats_t slow = {0};
    process_stats_t fast = {0};
    bool measured = app_api->process_stats((uint32_t)low, &slow) && app_api->process_stats((uint32_t)normal, &fast);
    (void)app_api->kill(low);
    (void)app_api->kill(normal);
    (void)finish(low);
    (void)finish(normal);
    report("a low priority process yields but is not starved",
           lowered && measured && slow.cpu_ms > 0 && slow.cpu_ms * 4 < fast.cpu_ms);

    system_stats_t system = {0};
    report("system totals add up", app_api->system_stats(&system) && system.uptime_ms &&
                                       system.busy_ms <= system.uptime_ms && system.switches &&
                                       system.free_kib < system.total_kib && system.processes >= 2);

    uint32_t self = app_api->get_pid();
    report("PID 1 keeps its priority", app_api->set_priority(1, PROCESS_PRIORITY_LOW) == PROCESS_DENIED);
    bool down = app_api->set_priority((int32_t)self, PROCESS_PRIORITY_LOW) == 0;
    bool kept = app_api->set_priority((int32_t)self, PROCESS_PRIORITY_NORMAL) == PROCESS_DENIED;
    int32_t heir = start("hold");
    bool inherited = heir > 0 && app_api->process_stats((uint32_t)heir, &stats) &&
                     stats.priority == PROCESS_PRIORITY_LOW;
    (void)app_api->kill(heir);
    (void)finish(heir);
    report("a program lowers its priority but cannot raise it", down && kept);
    report("new processes get the priority of their parent", inherited);
}

static bool ring3(void)
{
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    return (cs & 3u) == 3;
}

/* Ring 3 programs reach the screen only through the desktop compositor. */
static void test_display(void)
{
    video_info_t video;
    if (ring3())
        report("Ring 3 cannot open the display", !app_api->video_open(800, 600, &video));
    report("the display needs the desktop", app_api->display_open(800, 600) == PROCESS_NO_DESKTOP);
    report("only /GUI/Desktop.bin starts the desktop", app_api->gui_start() == PROCESS_DENIED);
}

/* Messages name their sender; shared memory reaches only the process it is shared with. */
static void test_sharing(void)
{
    uint32_t value = 0x5E5Eu;
    uint32_t back = 0;
    uint32_t sender = 0;
    bool sent = app_api->msg_send(app_api->get_pid(), &value, sizeof(value)) == 0;
    int32_t size = app_api->msg_receive(&back, sizeof(back), &sender, 1000);
    report("messages carry the sender", sent && size == sizeof(back) && back == value &&
                                            sender == app_api->get_pid());
    report("messages to a missing process fail", app_api->msg_send(4000000, &value, sizeof(value)) < 0);
    uintptr_t address = 0;
    int32_t own = app_api->shm_create(4096, 0, &address);
    char mode[16] = "shm ";
    char *end = mode + 4;
    uint32_t id = own > 0 ? (uint32_t)own : 0;
    char digits[10];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + id % 10);
    while ((id /= 10) != 0);
    while (count)
        *end++ = digits[--count];
    *end = '\0';
    report("private shared memory stays private", own > 0 && run(mode) == 0);
    int32_t child_pid = start("peer");
    int32_t shared = child_pid > 0 ? app_api->shm_create(4096, (uint32_t)child_pid, &address) : -1;
    if (shared > 0)
        *(volatile uint32_t *)(uintptr_t)address = 77;
    uint32_t shared_id = shared > 0 ? (uint32_t)shared : 0;
    if (child_pid > 0)
        (void)app_api->msg_send((uint32_t)child_pid, &shared_id, sizeof(shared_id));
    report("memory shared with a child", shared > 0 && finish(child_pid) == 77);
    if (own > 0)
        (void)app_api->shm_unmap((uint32_t)own);
    if (shared > 0)
        (void)app_api->shm_unmap((uint32_t)shared);
}

/* Waits for the compositor's answer to a window request. */
static uint32_t shared_glyphs; /* the compositor's public, read-only glyphs */

static uint32_t created_window(uint32_t compositor, uint32_t tag)
{
    static uint8_t message[MSG_SIZE_LIMIT];
    for (unsigned tries = 0; tries < 50; ++tries)
    {
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, 100);
        const gui_created_t *reply = (const gui_created_t *)message;
        if (size >= (int32_t)sizeof(*reply) && sender == compositor && reply->type == GUI_EVT_CREATED &&
            reply->tag == tag)
        {
            shared_glyphs = reply->glyphs;
            return reply->window;
        }
    }
    return 0;
}

/* Run from a Terminal window: an ordinary desktop program gets its own window and nothing
   that belongs to the desktop or to other programs. */
static int gui_checks(void)
{
    video_info_t video;
    gui_info_t gui;
    static gui_create_t request;
    app_api->gui_info(&gui);
    report("desktop session is running", gui.state == GUI_RUNNING && gui.compositor && gui.width >= 640);
    uintptr_t address = 0;
    int32_t shm = app_api->shm_create(120 * 80 * 4, gui.compositor, &address);
    for (uint32_t i = 0; shm > 0 && i < 120 * 80; ++i)
        ((volatile uint32_t *)(uintptr_t)address)[i] = 0x00FF00u;
    request = (gui_create_t){.type = GUI_REQ_CREATE, .tag = 1, .shm = (uint32_t)shm, .x = GUI_PLACE,
                             .y = GUI_PLACE, .width = 120, .height = 80, .role = WINDOW_NORMAL,
                             .title = "proctest"};
    bool sent = shm > 0 && app_api->msg_send(gui.compositor, &request, sizeof(request)) == 0;
    uint32_t window = sent ? created_window(gui.compositor, 1) : 0;
    gui_area_t present = {.type = GUI_REQ_PRESENT, .window = window, .width = 120, .height = 80};
    report("own window from shared memory",
           window && app_api->msg_send(gui.compositor, &present, sizeof(present)) == 0);
    request.tag = 2;
    request.role = WINDOW_PANEL;
    bool refused = app_api->msg_send(gui.compositor, &request, sizeof(request)) == 0 &&
                   !created_window(gui.compositor, 2);
    report("desktop roles are refused", refused);
    bool foreign = true;
    for (uint32_t id = 1; id < 512; ++id)
    {
        uint32_t size = 0;
        uintptr_t other = 0;
        if (id != (uint32_t)shm && id != shared_glyphs && app_api->shm_map(id, &other, &size) >= 0)
            foreign = false;
    }
    report("pixels of other programs are out of reach", foreign);
    /* The glyphs are for everyone to read, but not to write, also not through the kernel */
    uintptr_t glyphs = 0;
    uint32_t glyphs_size = 0, got = 0;
    bool readable = shared_glyphs && app_api->shm_map(shared_glyphs, &glyphs, &glyphs_size) >= 0 &&
                    glyphs_size >= 32 && ((volatile const char *)(uintptr_t)glyphs)[0] == 'G';
    report("shared glyphs are read-only",
           readable && app_api->read_at("/GUI/EMOJI.TXT", 0, (uint8_t *)(uintptr_t)glyphs, 16,
                                        &got) != FAT32_OK);
    report("the display belongs to the compositor", app_api->display_open(800, 600) == PROCESS_DENIED);
    report("the compositor cannot be stopped", app_api->kill((int32_t)gui.compositor) == PROCESS_DENIED);
    report("Exit to shell is refused", !app_api->gui_end());
    report("a second desktop is refused", app_api->gui_start() == PROCESS_DENIED);
    report("Ring 3 cannot open the display", !app_api->video_open(800, 600, &video));
    gui_header_t destroy = {.type = GUI_REQ_DESTROY, .window = window};
    report("own window closes", window && app_api->msg_send(gui.compositor, &destroy, sizeof(destroy)) == 0);
    console_print(all_passed ? "proctest gui: all tests passed\n"
                             : "proctest gui: some tests FAILED\n");
    return all_passed ? 0 : 1;
}

static bool round_of_children(void)
{
    int32_t children[8];
    bool passed = true;
    for (unsigned i = 0; i < 8; ++i)
        children[i] = start("quick");
    for (unsigned i = 0; i < 8; ++i)
        passed = finish(children[i]) == 3 && passed;
    return passed;
}

static void test_reclaim(void)
{
    /* The first round maps the pages this test itself needs, so it is not counted. */
    bool passed = round_of_children();
    memory_info_t before, after;
    app_api->memory_info(&before);
    for (unsigned round = 0; round < 8; ++round)
        passed = round_of_children() && passed;
    app_api->memory_info(&after);
    report("memory returns after exit",
           passed && after.free_kib == before.free_kib && after.processes == before.processes);
}

/* Background programs fill memory; foreground commands must still run, a program that grows
   past the limit is stopped, and everything comes back once the programs end. */
static void test_out_of_memory(void)
{
    memory_info_t before, after;
    app_api->memory_info(&before);
    unsigned count = 0;
    int32_t result = 0;
    while (count < HOLD_LIMIT && (result = start("hold")) > 0)
        held[count++] = result;
    console_print("Started ");
    console_print_u32(count);
    console_print(" processes before memory ran out.\n");
    bool filled = result == PROCESS_NO_MEMORY && count > 3;
    report("spawn fails cleanly without memory", filled);
    report("foreground command runs with memory full",
           app_api->run_program("/BIN/ECHO.BIN", "echo Foreground command still runs", false));
    unsigned stopped = filled ? 3 : 0;
    bool passed = true;
    for (unsigned i = 0; i < stopped; ++i)
        passed = app_api->kill(held[i]) == 0 && finish(held[i]) == -1 && passed;
    report("growing program is stopped without memory", passed && run("fill") == -1);
    for (unsigned i = stopped; i < count; ++i)
        passed = app_api->kill(held[i]) == 0 && passed;
    for (unsigned i = stopped; i < count; ++i)
        passed = finish(held[i]) == -1 && passed;
    app_api->memory_info(&after);
    report("memory recovered after out of memory",
           passed && after.free_kib == before.free_kib && after.processes == before.processes);
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 6)
        return -1;
    app_bind(api);
    const char *mode = mode_of(api->command_line ? api->command_line : "");
    if (same(mode, "gui"))
        return api->version >= 8 ? gui_checks() : 1;
    if (*mode)
        return child(mode);
    test_identity();
    test_preemption();
    test_fpu();
    test_isolation();
    test_environment();
    test_memory_limits();
    test_permissions();
    if (api->version >= 10)
        test_drivers();
    if (api->version >= 11)
        test_random();
    if (api->version >= 8)
    {
        test_display();
        test_sharing();
    }
    test_reclaim();
    test_out_of_memory();
    if (api->version >= 9)
        test_tasks();
    console_print(all_passed ? "proctest: all tests passed\n" : "proctest: some tests FAILED\n");
    return all_passed ? 0 : 1;
}
