#include "acpi.h"
#include "io.h"
#include "pmm.h"
#include "timer.h"
#include "vmm.h"

/* ACPI tables lie in RAM the firmware keeps, often above the physical map; they are read
   through a window of the device area, one piece at a time. */
#define WINDOW_OFFSET (DEVICE_REGISTERS + 4u * 1024u * 1024u)
#define WINDOW_SIZE (1024u * 1024u)
#define TABLE_LIMIT 64u
#define SLP_EN (1u << 13)
#define SCI_EN 1u

static bool found;
static uint8_t revision;
static uint64_t hpet;
static uint64_t dsdt;
static uint32_t dsdt_length;
static uint32_t smi_command, pm1a_control, pm1b_control;
static uint8_t acpi_enable_value;
static bool hardware_reduced;
static uint8_t sleep_space; /* SLEEP_CONTROL_REG of a hardware-reduced system: 0 memory, 1 I/O */
static uint64_t sleep_control;
static bool s5_known;
static uint8_t s5a, s5b;
/* Power events (PM1), the FACS and the tables of AML (power.c) */
static acpi_hardware_t hardware;
static uint64_t window_base = ~0ull;
static char summary[64];
#define PROCESSOR_LIMIT 16u
static uint8_t processor_ids[PROCESSOR_LIMIT];
static unsigned processor_count;

/* Bytes at physical; valid until the next call. length up to WINDOW_SIZE - PAGE_SIZE. */
static const uint8_t *map(uint64_t physical, uint32_t length)
{
    if (physical + length <= vmm_physmap_top())
        return phys_to_virt((uint32_t)physical);
    if (physical >> 32 || length > WINDOW_SIZE - PAGE_SIZE)
        return 0;
    uint64_t base = physical & ~(uint64_t)(PAGE_SIZE - 1u);
    if (base != window_base || physical + length > base + WINDOW_SIZE)
    {
        if (!vmm_map_device(WINDOW_OFFSET, base, WINDOW_SIZE))
            return 0;
        window_base = base;
    }
    return (const uint8_t *)(uintptr_t)(DEVICE_BASE + WINDOW_OFFSET + (uint32_t)(physical - base));
}

static uint32_t get32(const uint8_t *at)
{
    return at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

static uint64_t get64(const uint8_t *at)
{
    return get32(at) | (uint64_t)get32(at + 4) << 32;
}

static bool sum_zero(const uint8_t *bytes, uint32_t length)
{
    uint8_t sum = 0;
    for (uint32_t i = 0; i < length; ++i)
        sum = (uint8_t)(sum + bytes[i]);
    return sum == 0;
}

static bool same(const uint8_t *bytes, const char *text, unsigned length)
{
    for (unsigned i = 0; i < length; ++i)
        if (bytes[i] != (uint8_t)text[i])
            return false;
    return true;
}

/* An RSDP in [start, start + length), on 16-byte boundaries; the table list's address. */
static bool find_rsdp(uint64_t start, uint64_t length, uint64_t *list, bool *extended)
{
    start = (start + 15u) & ~15ull;
    for (uint64_t at = start; at + 36u <= start + length; at += 16)
    {
        const uint8_t *rsdp = map(at, 36);
        if (!rsdp || !same(rsdp, "RSD PTR ", 8) || !sum_zero(rsdp, 20))
            continue;
        revision = rsdp[15];
        if (rsdp[15] >= 2 && get32(rsdp + 20) >= 36 && sum_zero(rsdp, 36) && get64(rsdp + 24) &&
            !(get64(rsdp + 24) >> 32))
        {
            *list = get64(rsdp + 24);
            *extended = true;
            return true;
        }
        *list = get32(rsdp + 16);
        *extended = false;
        return *list != 0;
    }
    return false;
}

/* Processor local APIC entries (type 0) whose flags say enabled */
static void read_madt(uint64_t address, uint32_t length)
{
    if (length < 44 || length > WINDOW_SIZE - PAGE_SIZE)
        return;
    const uint8_t *table = map(address, length);
    if (!table)
        return;
    for (uint32_t at = 44; at + 2u <= length;)
    {
        uint8_t type = table[at], size = table[at + 1];
        if (size < 2 || at + size > length)
            break;
        if (type == 0 && size >= 8 && (get32(table + at + 4) & 1u) && processor_count < PROCESSOR_LIMIT)
            processor_ids[processor_count++] = table[at + 3];
        at += size;
    }
}

unsigned acpi_processors(uint8_t *ids, unsigned limit)
{
    unsigned count = processor_count < limit ? processor_count : limit;
    for (unsigned i = 0; i < count; ++i)
        ids[i] = processor_ids[i];
    return count;
}

static void read_fadt(uint64_t address, uint32_t length)
{
    const uint8_t *fadt = map(address, length < 276u ? length : 276u);
    if (!fadt)
        return;
    hardware.facs = get32(fadt + 36);
    dsdt = get32(fadt + 40);
    smi_command = get32(fadt + 48);
    acpi_enable_value = fadt[52];
    hardware.pm1a_event = get32(fadt + 56);
    hardware.pm1b_event = get32(fadt + 60);
    pm1a_control = get32(fadt + 64);
    pm1b_control = get32(fadt + 68);
    hardware.pm1_event_length = fadt[88];
    if (length >= 116)
    {
        hardware.fadt_flags = get32(fadt + 112);
        hardware_reduced = (hardware.fadt_flags >> 20) & 1u;
    }
    if (length >= 140 && get64(fadt + 132))
        hardware.facs = get64(fadt + 132);
    if (length >= 148 && get64(fadt + 140))
        dsdt = get64(fadt + 140);
    /* the 64-bit form of PM1a when the old one is empty and it is an I/O port */
    if (length >= 184 && !pm1a_control && fadt[172] == 1 && get64(fadt + 176) < 0x10000u)
        pm1a_control = (uint32_t)get64(fadt + 176);
    if (length >= 256 && get64(fadt + 248) && fadt[244] <= 1)
    {
        sleep_space = fadt[244];
        sleep_control = get64(fadt + 248);
    }
}

static uint8_t package_value(const uint8_t *at, unsigned *used)
{
    if (*at == 0x0A) /* BytePrefix */
    {
        *used = 2;
        return at[1];
    }
    *used = 1;
    return *at == 0x01 ? 1 : *at == 0xFF ? 0xFF : *at <= 0x09 ? *at : 0; /* One, Ones, small */
}

/* \_S5_: Name (_S5_, Package () { SLP_TYPa, SLP_TYPb, ... }) somewhere in the DSDT. */
static void find_s5(void)
{
    if (!dsdt)
        return;
    const uint8_t *header = map(dsdt, 36);
    if (!header || !same(header, "DSDT", 4))
        return;
    dsdt_length = get32(header + 4);
    const uint32_t piece = WINDOW_SIZE / 2u;
    for (uint32_t offset = 36; offset < dsdt_length; offset += piece - 16u)
    {
        uint32_t length = dsdt_length - offset < piece ? dsdt_length - offset : piece;
        const uint8_t *aml = map(dsdt + offset, length);
        if (!aml)
            return;
        for (uint32_t i = 2; i + 12 < length; ++i)
        {
            if (!same(aml + i, "_S5_", 4) || (aml[i - 1] != 0x08 && (aml[i - 2] != 0x08 || aml[i - 1] != '\\')))
                continue;
            const uint8_t *at = aml + i + 4;
            if (*at != 0x12) /* PackageOp */
                continue;
            ++at;
            at += 1u + (*at >> 6); /* PkgLength */
            ++at;                  /* NumElements */
            unsigned used;
            s5a = package_value(at, &used);
            s5b = package_value(at + used, &used);
            s5_known = true;
            return;
        }
        if (length < piece)
            return;
    }
}

static char *append(char *to, const char *text)
{
    while (*text)
        *to++ = *text++;
    *to = '\0';
    return to;
}

void acpi_init(const uint64_t *regions, unsigned count)
{
    uint64_t list = 0;
    bool extended = false;
    const uint8_t *bda = map(0x40E, 2);
    uint64_t ebda = bda ? (uint64_t)(bda[0] | bda[1] << 8) << 4 : 0;
    bool have = (ebda >= 0x80000 && ebda < 0xA0000 && find_rsdp(ebda, 1024, &list, &extended)) ||
                find_rsdp(0xE0000, 0x20000, &list, &extended);
    for (unsigned i = 0; !have && i < count; ++i)
    {
        uint64_t start = regions[2 * i], length = regions[2 * i + 1];
        if (start >> 32)
            continue;
        if (length > 64u * 1024u * 1024u)
            length = 64u * 1024u * 1024u;
        for (uint64_t at = start; !have && at < start + length; at += WINDOW_SIZE / 2u)
        {
            uint64_t part = start + length - at < WINDOW_SIZE / 2u ? start + length - at : WINDOW_SIZE / 2u;
            have = find_rsdp(at, part + (part == WINDOW_SIZE / 2u ? 32u : 0u), &list, &extended);
        }
    }
    if (!have)
        return;
    const uint8_t *header = map(list, 36);
    if (!header || !(same(header, "XSDT", 4) || same(header, "RSDT", 4)))
        return;
    uint32_t entry_size = extended ? 8u : 4u;
    uint32_t length = get32(header + 4);
    uint32_t entries = length > 36 ? (length - 36) / entry_size : 0;
    if (entries > TABLE_LIMIT)
        entries = TABLE_LIMIT;
    uint64_t tables[TABLE_LIMIT];
    const uint8_t *body = map(list + 36, entries * entry_size);
    if (!body)
        return;
    for (uint32_t i = 0; i < entries; ++i)
        tables[i] = extended ? get64(body + i * 8u) : get32(body + i * 4u);
    found = true;
    for (uint32_t i = 0; i < entries; ++i)
    {
        const uint8_t *table = tables[i] ? map(tables[i], 36) : 0;
        if (!table)
            continue;
        uint32_t size = get32(table + 4);
        if (same(table, "FACP", 4))
            read_fadt(tables[i], size);
        else if (same(table, "APIC", 4))
            read_madt(tables[i], size);
        else if (same(table, "SSDT", 4) && hardware.ssdt_count < ACPI_SSDT_LIMIT)
            hardware.ssdts[hardware.ssdt_count++] = tables[i];
        else if (same(table, "ECDT", 4) && size >= 65)
        {
            hardware.ecdt = tables[i];
            hardware.ecdt_length = size;
        }
        else if (same(table, "HPET", 4) && size >= 56)
        {
            table = map(tables[i], 56);
            if (table && table[40] == 0) /* system memory */
                hpet = get64(table + 44);
        }
    }
    find_s5();
    char *end = append(summary, revision >= 2 ? "ACPI 2.0+" : "ACPI 1.0");
    if (hpet)
        end = append(end, ", HPET");
    if (s5_known && (pm1a_control || sleep_control))
        end = append(end, ", power off");
    if (hardware_reduced)
        end = append(end, ", hardware-reduced");
}

bool acpi_found(void)
{
    return found;
}

uint64_t acpi_hpet_address(void)
{
    return hpet;
}

const char *acpi_summary(void)
{
    return found ? summary : "no ACPI tables";
}

static void wait_ms(uint32_t milliseconds)
{
    uint32_t start = timer_milliseconds();
    for (uint32_t spins = 0; timer_milliseconds() - start < milliseconds && spins < 200000000u; ++spins)
        __asm__ volatile("pause");
}

const acpi_hardware_t *acpi_hardware(void)
{
    hardware.dsdt = found ? dsdt : 0;
    hardware.pm1a_control = pm1a_control < 0x10000u ? pm1a_control : 0;
    hardware.pm1b_control = pm1b_control < 0x10000u ? pm1b_control : 0;
    hardware.hardware_reduced = hardware_reduced;
    if (hardware.pm1a_event >= 0x10000u)
        hardware.pm1a_event = 0;
    if (hardware.pm1b_event >= 0x10000u)
        hardware.pm1b_event = 0;
    return &hardware;
}

const uint8_t *acpi_map(uint64_t physical, uint32_t length)
{
    return length <= WINDOW_SIZE / 2u ? map(physical, length) : 0;
}

bool acpi_enable_mode(void)
{
    if (!pm1a_control || pm1a_control > 0xFFFFu || hardware_reduced)
        return false;
    if (!(inw((uint16_t)pm1a_control) & SCI_EN) && smi_command && smi_command < 0x10000u && acpi_enable_value)
    {
        outb((uint16_t)smi_command, acpi_enable_value);
        uint32_t start = timer_milliseconds();
        while (!(inw((uint16_t)pm1a_control) & SCI_EN) && timer_milliseconds() - start < 300u)
            __asm__ volatile("pause");
    }
    return (inw((uint16_t)pm1a_control) & SCI_EN) != 0;
}

void acpi_set_s5(uint8_t a, uint8_t b)
{
    s5a = a;
    s5b = b;
    s5_known = true;
}

void acpi_enter_sleep(uint8_t a, uint8_t b)
{
    if (!pm1a_control || pm1a_control > 0xFFFFu)
        return;
    /* the type first, then the type with SLP_EN, as the specification asks */
    uint16_t value = (uint16_t)((inw((uint16_t)pm1a_control) & ~0x3C00u) | (a & 7u) << 10);
    uint16_t other = 0;
    if (pm1b_control && pm1b_control < 0x10000u)
    {
        other = (uint16_t)((inw((uint16_t)pm1b_control) & ~0x3C00u) | (b & 7u) << 10);
        outw((uint16_t)pm1b_control, other);
    }
    outw((uint16_t)pm1a_control, value);
    __asm__ volatile("wbinvd" ::: "memory");
    if (other)
        outw((uint16_t)pm1b_control, (uint16_t)(other | SLP_EN));
    outw((uint16_t)pm1a_control, (uint16_t)(value | SLP_EN));
}

bool acpi_power_off(void)
{
    if (!found || !s5_known)
        return false;
    if (sleep_control && (hardware_reduced || !pm1a_control))
    {
        uint8_t value = (uint8_t)((s5a & 7u) << 2 | 1u << 5);
        if (sleep_space == 1 && sleep_control < 0x10000u)
            outb((uint16_t)sleep_control, value);
        else if (sleep_space == 0 && !(sleep_control >> 32) && vmm_map_registers(WINDOW_OFFSET, sleep_control & ~0xFFFull, PAGE_SIZE))
        {
            window_base = ~0ull;
            *(volatile uint8_t *)(uintptr_t)(DEVICE_BASE + WINDOW_OFFSET + (sleep_control & 0xFFFu)) = value;
        }
        wait_ms(500);
        return false;
    }
    if (!pm1a_control || pm1a_control > 0xFFFFu)
        return false;
    /* Into ACPI mode first when the firmware still owns the power events */
    if (!(inw((uint16_t)pm1a_control) & SCI_EN) && smi_command && smi_command < 0x10000u && acpi_enable_value)
    {
        outb((uint16_t)smi_command, acpi_enable_value);
        uint32_t start = timer_milliseconds();
        while (!(inw((uint16_t)pm1a_control) & SCI_EN) && timer_milliseconds() - start < 300u)
            __asm__ volatile("pause");
    }
    outw((uint16_t)pm1a_control, (uint16_t)((inw((uint16_t)pm1a_control) & ~0x1C00u) | (s5a & 7u) << 10 | SLP_EN));
    if (pm1b_control && pm1b_control < 0x10000u)
        outw((uint16_t)pm1b_control, (uint16_t)((inw((uint16_t)pm1b_control) & ~0x1C00u) | (s5b & 7u) << 10 | SLP_EN));
    wait_ms(500);
    return false;
}
