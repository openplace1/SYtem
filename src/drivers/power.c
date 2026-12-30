#include "power.h"
#include "acpi.h"
#include "aml.h"
#include "console.h"
#include "gui_api.h"
#include "heap.h"
#include "input.h"
#include "io.h"
#include "ipc.h"
#include "pci.h"
#include "pmm.h"
#include "process.h"
#include "scheduler.h"
#include "session.h"
#include "timer.h"
#include "vmm.h"

/* Batteries, the AC adapter and the power button through ACPI (power_api.h). At the start the
   DSDT and SSDTs are copied to kernel memory and loaded into the AML interpreter (aml.c);
   battery (PNP0C0A) and adapter (ACPI0003) devices are looked for in the namespace and read
   when a program asks, at most every 5 s. AML runs on its own 64 KiB stack, one evaluation at
   a time: whoever asks meanwhile gets the last answer. The power button is the fixed one of
   the PM1 registers, polled every 100 ms (no SCI handler: a button that is a control method
   device and battery notifications through the embedded controller are not seen). */

#define AML_STACK_PAGES 16u
#define REFRESH_MS 5000u
#define BUTTON_POLL_TICKS (100u / TIMER_MILLISECONDS_PER_TICK)
#define BATTERY_LIMIT 4u
#define ADAPTER_LIMIT 2u
#define LID_REFRESH_MS 500u
#define PWRBTN (1u << 8)
#define WAK_STS (1u << 15)
#define EC_OBF 1u
#define EC_IBF 2u
#define EC_TIMEOUT_MS 5u
/* a page of SystemMemory regions above the physical map, uncached */
#define MEMORY_WINDOW (DEVICE_REGISTERS + 5u * 1024u * 1024u)

extern void system_halt(void);
extern uint64_t aml_stack_call(uint64_t (*function)(void *), void *argument, uintptr_t stack_top);

static bool loaded;
static bool busy;
static uintptr_t stack_top;
static uint16_t ec_data, ec_command;
static aml_node_t *batteries[BATTERY_LIMIT];
static aml_node_t *adapters[ADAPTER_LIMIT];
static unsigned battery_count, adapter_count;
static aml_node_t *lid;
static bool lid_read, lid_closed;
static uint32_t lid_at;
static power_status_t status;
static uint32_t refreshed_at, seen_notifications;
static bool refreshed;
static char load_message[96];
static uint16_t pm1_status, pm1_enable;
static volatile bool button_pending;
static uint32_t button_presses;
static uint32_t poll_ticks;
static uint8_t button_action = POWER_BUTTON_OFF;
static bool s3_enabled, s3_known;
static uint8_t s3a, s3b;
static uint64_t memory_page = ~0ull;

/* Text */

static void copy_text(char *to, const char *from, unsigned capacity)
{
    unsigned i = 0;
    for (; from && from[i] && i + 1 < capacity; ++i)
        to[i] = from[i];
    to[i] = '\0';
}

static char *append(char *at, const char *end, const char *text)
{
    while (*text && at + 1 < end)
        *at++ = *text++;
    *at = '\0';
    return at;
}

/* The environment of the interpreter */

static bool memory_access(uint64_t address, uint32_t bytes, uint64_t *value, bool write)
{
    volatile uint8_t *at;
    if (address + bytes <= PHYSMAP_LIMIT)
        at = phys_to_virt((uint32_t)address);
    else
    {
        if (address >> 32)
            return false;
        uint64_t page = address & ~(uint64_t)(PAGE_SIZE - 1u);
        if (page != memory_page)
        {
            if (!vmm_map_registers(MEMORY_WINDOW, page, 2u * PAGE_SIZE))
                return false;
            memory_page = page;
        }
        at = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + MEMORY_WINDOW + (uint32_t)(address - page));
    }
    switch (bytes)
    {
    case 1:
        if (write)
            *at = (uint8_t)*value;
        else
            *value = *at;
        return true;
    case 2:
        if (write)
            *(volatile uint16_t *)at = (uint16_t)*value;
        else
            *value = *(volatile uint16_t *)at;
        return true;
    case 4:
        if (write)
            *(volatile uint32_t *)at = (uint32_t)*value;
        else
            *value = *(volatile uint32_t *)at;
        return true;
    case 8:
        if (write)
            *(volatile uint64_t *)at = *value;
        else
            *value = *(volatile uint64_t *)at;
        return true;
    default:
        return false;
    }
}

static bool port_access(uint64_t address, uint32_t bytes, uint64_t *value, bool write)
{
    if (address + bytes > 0x10000u)
        return false;
    uint16_t port = (uint16_t)address;
    if (bytes == 8)
        return false; /* I/O ports are at most 32 bits wide */
    if (write)
    {
        if (bytes == 1)
            outb(port, (uint8_t)*value);
        else if (bytes == 2)
            outw(port, (uint16_t)*value);
        else
            outl(port, (uint32_t)*value);
    }
    else
        *value = bytes == 1 ? inb(port) : bytes == 2 ? inw(port) : inl(port);
    return true;
}

static bool pci_access(uint64_t offset, uint32_t bytes, uint32_t pci, uint64_t *value, bool write)
{
    if (offset + bytes > 256u)
        return false;
    pci_device_t device = {.bus = (uint8_t)(pci >> 16), .slot = (uint8_t)(pci >> 11 & 31u), .function = (uint8_t)(pci >> 8 & 7u)};
    for (uint32_t i = 0; i < bytes; ++i)
    {
        uint32_t at = (uint32_t)offset + i;
        uint32_t dword = pci_read(&device, at & ~3u);
        unsigned shift = 8u * (at & 3u);
        if (write)
        {
            dword = (dword & ~(0xFFu << shift)) | (uint32_t)(uint8_t)(*value >> (8 * i)) << shift;
            pci_write(&device, at & ~3u, dword);
        }
        else
        {
            if (!i)
                *value = 0;
            *value |= (uint64_t)(dword >> shift & 0xFFu) << (8 * i);
        }
    }
    return true;
}

static bool ec_wait(uint8_t mask, uint8_t wanted)
{
    uint32_t start = timer_milliseconds();
    for (uint32_t spins = 0; spins < 10000000u; ++spins)
    {
        if ((inb(ec_command) & mask) == wanted)
            return true;
        if (timer_milliseconds() - start > EC_TIMEOUT_MS)
            break;
        __asm__ volatile("pause");
    }
    return false;
}

/* ACPI 12.3: read 0x80 and write 0x81, a byte at a time */
static bool ec_access(uint64_t address, uint32_t bytes, uint64_t *value, bool write)
{
    if (!ec_command || address + bytes > 256u)
        return false;
    if (!write)
        *value = 0;
    for (uint32_t i = 0; i < bytes; ++i)
    {
        if (!ec_wait(EC_IBF, 0))
            return false;
        outb(ec_command, write ? 0x81 : 0x80);
        if (!ec_wait(EC_IBF, 0))
            return false;
        outb(ec_data, (uint8_t)(address + i));
        if (write)
        {
            if (!ec_wait(EC_IBF, 0))
                return false;
            outb(ec_data, (uint8_t)(*value >> (8 * i)));
        }
        else
        {
            if (!ec_wait(EC_OBF, EC_OBF))
                return false;
            *value |= (uint64_t)inb(ec_data) << (8 * i);
        }
    }
    return true;
}

static bool host_access(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t *value, bool write)
{
    if (bytes != 1 && bytes != 2 && bytes != 4 && bytes != 8)
        return false;
    switch (space)
    {
    case AML_SPACE_MEMORY:
        return memory_access(address, bytes, value, write);
    case AML_SPACE_IO:
        return port_access(address, bytes, value, write);
    case AML_SPACE_PCI:
        return pci_access(address, bytes, pci, value, write);
    case AML_SPACE_EC:
        return ec_access(address, bytes, value, write);
    default:
        return false;
    }
}

bool aml_host_read(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t *value)
{
    return host_access(space, address, bytes, pci, value, false);
}

bool aml_host_write(uint8_t space, uint64_t address, uint32_t bytes, uint32_t pci, uint64_t value)
{
    return host_access(space, address, bytes, pci, &value, true);
}

void *aml_host_allocate(uint32_t size)
{
    uint8_t *memory = size <= AML_ALLOCATION_LIMIT ? kmalloc(size) : 0;
    for (uint32_t i = 0; memory && i < size; ++i)
        memory[i] = 0;
    return memory;
}

void aml_host_free(void *memory)
{
    kfree(memory);
}

uint32_t aml_host_milliseconds(void)
{
    return timer_milliseconds();
}

/* A program waits and others run (busy keeps them out of AML); at the start the processor spins. */
void aml_host_sleep(uint32_t milliseconds)
{
    if (process_current && milliseconds >= TIMER_MILLISECONDS_PER_TICK)
    {
        scheduler_sleep(milliseconds);
        return;
    }
    uint32_t start = timer_milliseconds();
    for (uint32_t spins = 0; timer_milliseconds() - start < milliseconds && spins < 100000000u; ++spins)
        __asm__ volatile("pause");
}

void aml_host_stall(uint32_t microseconds)
{
    uint64_t per_ms = timer_cycles_per_ms();
    if (!per_ms)
    {
        for (uint32_t i = 0; i < microseconds; ++i)
            (void)inb(0x80); /* about 1 us each */
        return;
    }
    uint64_t start = timer_cycles(), wait = per_ms * microseconds / 1000u;
    while (timer_cycles() - start < wait)
        __asm__ volatile("pause");
}

void aml_host_debug(const char *text)
{
    console_print("ACPI: ");
    console_print(text);
    console_putc('\n');
}

/* Running AML */

typedef struct
{
    void (*work)(void *context);
    void *context;
} aml_job_t;

static uint64_t run_job(void *argument)
{
    aml_job_t *job = argument;
    job->work(job->context);
    return 0;
}

/* False when AML is busy elsewhere (a method sleeps) or there is none */
static bool on_aml_stack(void (*work)(void *context), void *context)
{
    if (!loaded || busy || !stack_top)
        return false;
    busy = true;
    aml_job_t job = {work, context};
    (void)aml_stack_call(run_job, &job, stack_top);
    busy = false;
    return true;
}

/* Loading */

static bool copy_table(uint64_t physical, const char *signature)
{
    const uint8_t *header = acpi_map(physical, 36);
    if (!header || header[0] != (uint8_t)signature[0] || header[1] != (uint8_t)signature[1] ||
        header[2] != (uint8_t)signature[2] || header[3] != (uint8_t)signature[3])
        return false;
    uint32_t length = header[4] | (uint32_t)header[5] << 8 | (uint32_t)header[6] << 16 | (uint32_t)header[7] << 24;
    if (length <= 36 || length > 4u * 1024u * 1024u)
        return false;
    unsigned pages = (length + PAGE_SIZE - 1u) / PAGE_SIZE;
    uint32_t frames = pmm_alloc_run(pages);
    if (!frames || frames + pages * PAGE_SIZE > PHYSMAP_LIMIT)
        return false;
    uint8_t *copy = phys_to_virt(frames);
    for (uint32_t done = 0; done < length;)
    {
        uint32_t piece = length - done < 256u * 1024u ? length - done : 256u * 1024u;
        const uint8_t *from = acpi_map(physical + done, piece);
        if (!from)
            return false;
        for (uint32_t i = 0; i < piece; ++i)
            copy[done + i] = from[i];
        done += piece;
    }
    if (!aml_load(copy + 36, length - 36, copy[8]))
    {
        char text[160];
        char *end = text + sizeof(text);
        char *at = append(text, end, signature);
        at = append(at, end, " has AML SYtem skipped: ");
        append(at, end, aml_error());
        aml_host_debug(text);
    }
    return true;
}

/* The embedded controller's ports: the ECDT, else the first two I/O descriptors of _CRS */
static void find_ec_crs(aml_node_t *device)
{
    aml_node_t *crs = aml_find(device, "_CRS");
    aml_object_t *value = 0;
    if (!crs || !aml_evaluate(crs, 0, 0, &value) || !value || value->type != AML_BUFFER)
    {
        aml_release(value);
        return;
    }
    uint16_t ports[2] = {0, 0};
    unsigned count = 0;
    const uint8_t *bytes = value->buffer.bytes;
    for (uint32_t at = 0; at < value->buffer.length && count < 2;)
    {
        uint8_t tag = bytes[at];
        if (tag & 0x80)
        {
            if (at + 3 > value->buffer.length)
                break;
            at += 3u + (bytes[at + 1] | (uint32_t)bytes[at + 2] << 8);
            continue;
        }
        uint8_t type = tag >> 3 & 15u, length = tag & 7u;
        if (type == 0x0F || at + 1u + length > value->buffer.length)
            break;
        if (type == 0x08 && length >= 7) /* I/O port */
            ports[count++] = (uint16_t)(bytes[at + 2] | bytes[at + 3] << 8);
        else if (type == 0x09 && length >= 3) /* fixed I/O port */
            ports[count++] = (uint16_t)((bytes[at + 1] | bytes[at + 2] << 8) & 0x3FFu);
        at += 1u + length;
    }
    aml_release(value);
    if (count == 2)
    {
        ec_data = ports[0];
        ec_command = ports[1];
    }
}

static bool find_devices(aml_node_t *node, void *context)
{
    (void)context;
    if (aml_node_type(node) != AML_DEVICE || !aml_find(node, "_HID"))
        return true;
    if (battery_count < BATTERY_LIMIT && aml_device_is(node, "PNP0C0A"))
        batteries[battery_count++] = node;
    else if (adapter_count < ADAPTER_LIMIT && aml_device_is(node, "ACPI0003"))
        adapters[adapter_count++] = node;
    else if (!lid && aml_device_is(node, "PNP0C0D") && aml_find(node, "_LID"))
        lid = node;
    else if (!ec_command && aml_device_is(node, "PNP0C09") && (aml_device_status(node) & 1u))
        find_ec_crs(node);
    return true;
}

static bool sleep_values(const char *name, uint8_t *a, uint8_t *b)
{
    aml_node_t *node = aml_find(0, name);
    aml_object_t *value = 0;
    bool done = node && aml_evaluate(node, 0, 0, &value) && value && value->type == AML_PACKAGE &&
                value->package.count >= 1 && value->package.items[0] && value->package.items[0]->type == AML_INTEGER;
    if (done)
    {
        *a = (uint8_t)value->package.items[0]->integer;
        aml_object_t *second = value->package.count >= 2 ? value->package.items[1] : 0;
        *b = second && second->type == AML_INTEGER ? (uint8_t)second->integer : *a;
    }
    aml_release(value);
    return done;
}

static void load_all(void *context)
{
    (void)context;
    const acpi_hardware_t *hardware = acpi_hardware();
    if (hardware->ecdt)
    {
        const uint8_t *table = acpi_map(hardware->ecdt, 65);
        /* EC_CONTROL and EC_DATA, generic addresses in I/O space */
        if (table && table[44] == 1 && table[56] == 1)
        {
            ec_command = (uint16_t)(table[48] | table[49] << 8);
            ec_data = (uint16_t)(table[60] | table[61] << 8);
        }
    }
    loaded = copy_table(hardware->dsdt, "DSDT");
    for (unsigned i = 0; loaded && i < hardware->ssdt_count; ++i)
        (void)copy_table(hardware->ssdts[i], "SSDT");
    if (!loaded)
        return;
    aml_walk(find_devices, 0);
    aml_initialize(ec_command != 0);
    uint8_t a, b;
    if (sleep_values("\\_S5_", &a, &b))
        acpi_set_s5(a, b);
    s3_known = sleep_values("\\_S3_", &s3a, &s3b);
}

/* Started by the kernel after the PCI scan; settings come from BOOT.CFG (kernel.c). */
void power_init(bool aml, uint8_t button, bool s3)
{
    button_action = button;
    s3_enabled = s3;
    const acpi_hardware_t *hardware = acpi_hardware();
    if (!hardware->dsdt)
    {
        copy_text(load_message, "No ACPI tables with AML: battery and power button are unknown.", sizeof(load_message));
        return;
    }
    if (!aml)
    {
        copy_text(load_message, "AML=0 in BOOT.CFG: ACPI methods are off.", sizeof(load_message));
        return;
    }
    uint32_t frames = pmm_alloc_run(AML_STACK_PAGES);
    if (!frames || frames + AML_STACK_PAGES * PAGE_SIZE > PHYSMAP_LIMIT)
    {
        copy_text(load_message, "No memory for the AML interpreter.", sizeof(load_message));
        return;
    }
    stack_top = (uintptr_t)phys_to_virt(frames) + AML_STACK_PAGES * PAGE_SIZE;
    loaded = true; /* on_aml_stack wants it; load_all says whether the DSDT came in */
    (void)on_aml_stack(load_all, 0);
    if (!loaded)
    {
        copy_text(load_message, "The DSDT could not be read.", sizeof(load_message));
        return;
    }
    /* the fixed power button: into ACPI mode, its status cleared and its event enabled */
    if (!(hardware->fadt_flags & (1u << 4)) && hardware->pm1a_event && hardware->pm1_event_length >= 4 &&
        acpi_enable_mode())
    {
        pm1_status = (uint16_t)hardware->pm1a_event;
        pm1_enable = (uint16_t)(hardware->pm1a_event + hardware->pm1_event_length / 2u);
        outw(pm1_status, PWRBTN);
        outw(pm1_enable, (uint16_t)(inw(pm1_enable) | PWRBTN));
    }
    console_print("ACPI: ");
    console_print_u32(aml_nodes());
    console_print(" names");
    if (battery_count)
    {
        console_print(", ");
        console_print_u32(battery_count);
        console_print(battery_count == 1 ? " battery" : " batteries");
    }
    if (adapter_count)
        console_print(", AC adapter");
    if (ec_command)
        console_print(", embedded controller");
    if (lid)
        console_print(", lid");
    if (pm1_status)
        console_print(", power button");
    console_print(".\n");
}

/* Battery and adapter */

static uint32_t item(aml_object_t *package, uint32_t index)
{
    if (!package || package->type != AML_PACKAGE || index >= package->package.count)
        return POWER_UNKNOWN;
    aml_object_t *value = package->package.items[index];
    return value && value->type == AML_INTEGER ? (uint32_t)value->integer : POWER_UNKNOWN;
}

static void item_text(aml_object_t *package, uint32_t index, char *text, unsigned capacity)
{
    text[0] = '\0';
    if (!package || package->type != AML_PACKAGE || index >= package->package.count)
        return;
    aml_object_t *value = package->package.items[index];
    if (!value || (value->type != AML_STRING && value->type != AML_BUFFER))
        return;
    unsigned i = 0;
    for (; i < value->buffer.length && i + 1 < capacity && value->buffer.bytes[i]; ++i)
    {
        uint8_t c = value->buffer.bytes[i];
        text[i] = c >= 32 && c < 127 ? (char)c : '?';
    }
    text[i] = '\0';
    while (i && text[i - 1] == ' ')
        text[--i] = '\0';
}

static void failed(power_status_t *result, aml_node_t *device, const char *method)
{
    if (result->flags & POWER_FAILED)
        return;
    result->flags |= POWER_FAILED;
    char path[64];
    aml_path(device, path, sizeof(path));
    char *end = result->message + sizeof(result->message);
    char *at = append(result->message, end, path);
    at = append(at, end, ".");
    at = append(at, end, method);
    at = append(at, end, ": ");
    append(at, end, aml_error());
}

static aml_object_t *evaluate(aml_node_t *device, const char *method)
{
    aml_node_t *node = aml_find(device, method);
    aml_object_t *value = 0;
    if (!node)
        return 0;
    if (!aml_evaluate(node, 0, 0, &value))
        return 0;
    if (value && value->type == AML_PACKAGE)
        return value;
    aml_release(value);
    return 0;
}

static void refresh(void *context)
{
    power_status_t *result = context;
    uint32_t full_sum = 0, remaining_sum = 0, rate_sum = 0, design_sum = 0;
    bool full_known = true, remaining_known = true, rate_known = true;
    for (unsigned i = 0; i < battery_count; ++i)
    {
        aml_node_t *battery = batteries[i];
        result->flags |= POWER_BATTERY_DEVICE;
        uint32_t present = aml_device_status(battery);
        if (!(present & 0x10u))
            continue;
        aml_object_t *info = evaluate(battery, "_BIX");
        bool extended = info != 0;
        if (!info)
            info = evaluate(battery, "_BIF");
        aml_object_t *state = info ? evaluate(battery, "_BST") : 0;
        if (!info || !state)
        {
            failed(result, battery, info ? "_BST" : aml_find(battery, "_BIX") ? "_BIX" : "_BIF");
            aml_release(info);
            continue;
        }
        unsigned base = extended ? 1u : 0u; /* _BIX starts with its revision */
        uint32_t unit = item(info, base), design = item(info, base + 1), full = item(info, base + 2);
        uint32_t flags = item(state, 0), rate = item(state, 1), remaining = item(state, 2), voltage = item(state, 3);
        if (!result->batteries)
        {
            if (unit == 1)
                result->flags |= POWER_MILLIAMPS;
            result->voltage = voltage;
            item_text(info, extended ? 16u : 9u, result->model, sizeof(result->model));
            item_text(info, extended ? 18u : 11u, result->technology, sizeof(result->technology));
        }
        ++result->batteries;
        result->flags |= POWER_BATTERY;
        if (flags != POWER_UNKNOWN)
        {
            if (flags & 1u)
                result->flags |= POWER_DISCHARGING;
            if (flags & 2u)
                result->flags |= POWER_CHARGING;
            if (flags & 4u)
                result->flags |= POWER_CRITICAL;
        }
        if (full == POWER_UNKNOWN || !full)
            full = design;
        full_known = full_known && full != POWER_UNKNOWN && full;
        remaining_known = remaining_known && remaining != POWER_UNKNOWN;
        rate_known = rate_known && rate != POWER_UNKNOWN;
        if (full_known)
            full_sum += full;
        if (design != POWER_UNKNOWN)
            design_sum += design;
        if (remaining_known)
            remaining_sum += remaining < full ? remaining : full;
        if (rate_known)
            rate_sum += rate & 0x7FFFFFFFu; /* some firmware gives a negative rate while discharging */
        aml_release(info);
        aml_release(state);
    }
    if (result->batteries)
    {
        result->full = full_known ? full_sum : POWER_UNKNOWN;
        result->design = design_sum ? design_sum : POWER_UNKNOWN;
        result->remaining = remaining_known ? remaining_sum : POWER_UNKNOWN;
        result->rate = rate_known ? rate_sum : POWER_UNKNOWN;
        if (full_known && remaining_known)
            result->percent = (uint32_t)((uint64_t)remaining_sum * 100u / full_sum);
        if (rate_known && rate_sum && remaining_known)
        {
            if (result->flags & POWER_DISCHARGING)
                result->minutes = (uint32_t)((uint64_t)remaining_sum * 60u / rate_sum);
            else if ((result->flags & POWER_CHARGING) && full_known)
                result->minutes = (uint32_t)((uint64_t)(full_sum - remaining_sum) * 60u / rate_sum);
        }
    }
    for (unsigned i = 0; i < adapter_count; ++i)
    {
        uint64_t online = 0;
        if (!(aml_device_status(adapters[i]) & 1u))
            continue;
        result->flags |= POWER_AC_KNOWN;
        if (aml_evaluate_integer(adapters[i], "_PSR", &online))
        {
            if (online)
                result->flags |= POWER_AC_ONLINE;
        }
        else
            failed(result, adapters[i], "_PSR");
    }
}

/* The lid: _LID gives 0 when it is closed */
static void read_lid(void *context)
{
    bool *ok = context;
    uint64_t open = 1;
    *ok = aml_evaluate_integer(lid, "_LID", &open);
    if (*ok)
        lid_closed = open == 0;
}

void power_status(power_status_t *result)
{
    uint32_t now = timer_milliseconds();
    bool stale = !refreshed || now - refreshed_at >= REFRESH_MS || aml_notifications() != seen_notifications;
    if (stale && loaded && !busy)
    {
        power_status_t fresh = {.percent = POWER_UNKNOWN, .minutes = POWER_UNKNOWN, .remaining = POWER_UNKNOWN,
                                .full = POWER_UNKNOWN, .design = POWER_UNKNOWN, .rate = POWER_UNKNOWN,
                                .voltage = POWER_UNKNOWN};
        seen_notifications = aml_notifications();
        if (on_aml_stack(refresh, &fresh))
        {
            status = fresh;
            refreshed = true;
            refreshed_at = now;
        }
    }
    else if (!refreshed)
        status = (power_status_t){.percent = POWER_UNKNOWN, .minutes = POWER_UNKNOWN, .remaining = POWER_UNKNOWN,
                                  .full = POWER_UNKNOWN, .design = POWER_UNKNOWN, .rate = POWER_UNKNOWN,
                                  .voltage = POWER_UNKNOWN};
    if (lid && loaded && !busy && (!lid_read || now - lid_at >= LID_REFRESH_MS))
    {
        bool ok = false;
        lid_at = now;
        if (on_aml_stack(read_lid, &ok) && ok)
            lid_read = true;
    }
    *result = status;
    if (lid_read)
        result->flags |= POWER_LID | (lid_closed ? POWER_LID_CLOSED : 0u);
    if (loaded)
        result->flags |= POWER_ACPI;
    if (pm1_status)
        result->flags |= POWER_BUTTON;
    if (s3_known)
        result->flags |= POWER_S3;
    if (s3_known && s3_enabled)
        result->flags |= POWER_S3_ENABLED;
    result->button_presses = button_presses;
    if (!result->message[0])
    {
        if (!loaded)
            copy_text(result->message, load_message, sizeof(result->message));
        else if (!battery_count)
            copy_text(result->message, "The ACPI tables name no battery (PNP0C0A).", sizeof(result->message));
    }
}

/* The power button */

void power_tick(void)
{
    if (!pm1_status || ++poll_ticks < BUTTON_POLL_TICKS)
        return;
    poll_ticks = 0;
    if (!(inw(pm1_status) & PWRBTN))
        return;
    outw(pm1_status, PWRBTN); /* write one to clear */
    ++button_presses;
    if (button_action == POWER_BUTTON_IGNORE)
        return;
    process_t *leader = session_leader();
    if (leader)
    {
        kernel_power_t message = {.type = KERNEL_MSG_POWER,
                                  .action = button_action == POWER_BUTTON_SUSPEND ? KERNEL_POWER_SUSPEND : KERNEL_POWER_OFF};
        (void)ipc_post(leader, &message, sizeof(message));
        return;
    }
    button_pending = true;
    input_wake(); /* the system shell waits for a line: it looks at the button then */
}

void power_deferred(void)
{
    if (!button_pending || session_active())
        return;
    button_pending = false;
    if (button_action == POWER_BUTTON_SUSPEND && power_suspend_allowed())
    {
        console_print("Power button: going to sleep.\n");
        (void)power_suspend();
        return;
    }
    console_print("Power button: shutting down.\n");
    system_halt();
}

bool power_suspend_allowed(void)
{
    return s3_enabled && s3_known && loaded;
}

/* _PTS before a sleep state and _WAK after it, when the firmware has them */
static void prepare(void *context)
{
    uint64_t state = *(const uint64_t *)context;
    aml_node_t *node = aml_find(0, "\\_PTS");
    if (node && !aml_evaluate(node, &state, 1, 0))
        aml_host_debug(aml_error());
}

static void woken(void *context)
{
    uint64_t state = *(const uint64_t *)context;
    aml_node_t *node = aml_find(0, "\\_WAK");
    if (node && !aml_evaluate(node, &state, 1, 0))
        aml_host_debug(aml_error());
}

void power_before_off(void)
{
    uint64_t state = 5;
    (void)on_aml_stack(prepare, &state);
}

int32_t power_suspend(void)
{
    if (!power_suspend_allowed())
        return -1;
    uint64_t state = 3;
    (void)on_aml_stack(prepare, &state);
    bool done = power_sleep_s3(s3a, s3b);
    (void)on_aml_stack(woken, &state);
    if (pm1_status)
    {
        outw(pm1_status, PWRBTN | WAK_STS);
        outw(pm1_enable, (uint16_t)(inw(pm1_enable) | PWRBTN));
    }
    (void)acpi_enable_mode(); /* firmware may give the events back to SMM after a wake-up */
    refreshed = false;
    return done ? 0 : -1;
}
