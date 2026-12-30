#include "runtime.h"
#include "io.h"

/* A driver that breaks the rules on purpose, for the tests. DRIVERS.CFG gives it port 80 and
   starts it only with driver start DRVTEST MODE:
     ports   port 80 works, port 71 of the clock driver stops it
     memory  reading kernel memory stops it
     cli     turning interrupts off stops it
     always  stops on a fault at every start, until the kernel gives up
     calls   the calls of other drivers, of other roles and of the driver command are refused
   After an automatic restart it says so and ends, except in mode always. */

static void print(const char *text)
{
    app_api->print(text);
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool find_driver(const char *name, uint32_t pid, driver_info_t *info)
{
    for (uint32_t i = 0; app_api->driver_info(i, info); ++i)
        if (name ? same(info->name, name) : info->pid == pid)
            return true;
    return false;
}

static void check(const char *what, bool passed)
{
    print(passed ? "DRVTEST: refused " : "DRVTEST: FAIL allowed ");
    print(what);
    print("\n");
}

static int calls(void)
{
    rtc_time_t time = {.year = 2001, .month = 1, .day = 1};
    check("the IRQ of another driver", app_api->irq_enable(8) == PROCESS_DENIED);
    check("an IRQ not in DRIVERS.CFG", app_api->irq_enable(5) == PROCESS_DENIED);
    check("publishing the time without ROLE=CLOCK",
          app_api->driver_publish(DRIVER_PUBLISH_CLOCK, &time, sizeof(time)) == PROCESS_DENIED);
    check("driver stop without the driver command", app_api->driver_control("RTC", DRIVER_STOP, 0) == PROCESS_DENIED);
    uint8_t key = 0x1E;
    driver_mouse_t mouse = {.flags = DRIVER_MOUSE_ABSOLUTE};
    uint32_t result[4];
    check("typing keys without ROLE=INPUT",
          app_api->driver_publish(DRIVER_PUBLISH_KEYS, &key, 1) == PROCESS_DENIED);
    check("moving the mouse without ROLE=INPUT",
          app_api->driver_publish(DRIVER_PUBLISH_MOUSE, &mouse, sizeof(mouse)) == PROCESS_DENIED);
    check("keyboard controller commands without ROLE=INPUT",
          app_api->driver_device(DRIVER_DEVICE_PS2_COMMAND, 0xFE, 0, result) == PROCESS_DENIED &&
              app_api->driver_device(DRIVER_DEVICE_PS2_STATUS, 0, 0, result) == PROCESS_DENIED);
    static uint8_t frame[DRIVER_FRAME_LIMIT];
    check("network card requests without ROLE=NETWORK",
          app_api->driver_device(DRIVER_DEVICE_NIC_INFO, 0, 0, result) == PROCESS_DENIED &&
              app_api->driver_device(DRIVER_DEVICE_NIC_WRITE, 0, 0, result) == PROCESS_DENIED &&
              app_api->driver_device(DRIVER_DEVICE_NIC_SEND, (uint32_t)(uintptr_t)frame, 64, result) ==
                  PROCESS_DENIED &&
              app_api->driver_device(DRIVER_DEVICE_NIC_RECEIVE, (uint32_t)(uintptr_t)frame, sizeof(frame),
                                     result) == PROCESS_DENIED);
    driver_info_t clock;
    check("stopping the clock driver with kill",
          !find_driver("RTC", 0, &clock) || !clock.pid || app_api->kill_one((int32_t)clock.pid) == PROCESS_DENIED);
    print("DRVTEST: calls done.\n");
    return 0;
}

int main(int argc, char **argv)
{
    driver_info_t self;
    if (!find_driver(0, app_api->get_pid(), &self))
    {
        print("DRVTEST runs only as a driver.\n");
        return 1;
    }
    const char *mode = argc > 1 ? argv[1] : "";
    if (self.restarts && !same(mode, "always"))
    {
        print("DRVTEST: restarted after the fault.\n");
        return 0;
    }
    if (same(mode, "ports"))
    {
        outb(0x80, 0);
        print("DRVTEST: port 80 works; now port 71.\n");
        (void)inb(0x71);
        print("DRVTEST: FAIL port 71 is open.\n");
        return 1;
    }
    if (same(mode, "memory"))
    {
        print("DRVTEST: reading kernel memory.\n");
        (void)*(volatile uint32_t *)0xC0100000u;
        print("DRVTEST: FAIL kernel memory is readable.\n");
        return 1;
    }
    if (same(mode, "cli") || same(mode, "always"))
    {
        print("DRVTEST: turning interrupts off.\n");
        __asm__ volatile("cli");
        print("DRVTEST: FAIL interrupts are off.\n");
        return 1;
    }
    if (same(mode, "calls"))
        return calls();
    print("DRVTEST modes: ports, memory, cli, always, calls.\n");
    return 0;
}
