#include "timer.h"
#include "acpi.h"
#include "arch.h"
#include "io.h"
#include "pmm.h"
#include "vmm.h"
#include "smp.h"
#include <stdbool.h>

/* Registers of the HPET and the local APIC, after xHCI's in the device window */
#define HPET_OFFSET (DEVICE_REGISTERS + 2u * 1024u * 1024u)
#define APIC_OFFSET (HPET_OFFSET + PAGE_SIZE)
#define APIC_ID 0x20u
#define APIC_TPR 0x80u
#define APIC_EOI 0xB0u
#define APIC_SVR 0xF0u
#define APIC_TIMER 0x320u
#define APIC_LINT0 0x350u
#define APIC_LINT1 0x360u
#define APIC_INITIAL 0x380u
#define APIC_CURRENT 0x390u
#define APIC_DIVIDE 0x3E0u
#define TIMER_VECTOR 0x20u    /* the vector of IRQ 0 */
#define SPURIOUS_VECTOR 0x2Fu /* that of IRQ 15, which checks for spurious interrupts */

#define PIT_HZ 1193182u
#define CALIBRATION_MS 50u
#define MINIMUM_CYCLES_PER_MS 50000u /* a 64-bit processor runs at 50 MHz or more */

static volatile uint32_t ticks;
static uint64_t boot_cycles;
static uint32_t cycles_per_ms; /* 0: no time stamp counter; time comes from counted interrupts */
static volatile uint8_t *hpet;
static uint64_t hpet_period_fs; /* femtoseconds per count */
static volatile uint32_t *apic;
static uint32_t apic_per_tick; /* counts of the local APIC timer (divided by 16) per tick */
static const char *calibrated_by = "";
static char source[64];
static bool apic_ticks; /* the boot processor's ticks come from its local APIC */

static uint64_t read_cycles(void)
{
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

/* 64-bit by 32-bit division in two divl steps; the kernel has no libgcc. */
static uint64_t divide(uint64_t value, uint32_t divisor)
{
    uint32_t high = (uint32_t)(value >> 32);
    uint32_t remainder = high % divisor;
    uint32_t low;
    __asm__("divl %4" : "=a"(low), "=d"(remainder) : "0"((uint32_t)value), "1"(remainder), "rm"(divisor));
    return ((uint64_t)(high / divisor) << 32) | low;
}

static uint32_t hpet_count(void);

static bool has_cycle_counter(void)
{
    uint32_t eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx >> 4) & 1u;
}

/* Counts cycles while channel 2 of the timer counts down CALIBRATION_MS; its output shows in
   bit 5 of port 0x61. */
static uint32_t measure_cycles_per_ms(void)
{
    uint32_t count = PIT_HZ * CALIBRATION_MS / 1000u;
    outb(0x61, (uint8_t)((inb(0x61) & ~0x02u) | 0x01u));
    outb(0x43, 0xB0);
    outb(0x42, (uint8_t)count);
    outb(0x42, (uint8_t)(count >> 8));
    uint64_t start = read_cycles();
    uint32_t polls = 0;
    uint32_t hpet_start_count = hpet ? hpet_count() : 0;
    uint32_t hpet_limit = hpet ? (uint32_t)divide(4ull * CALIBRATION_MS * 1000000000000ull, (uint32_t)hpet_period_fs) : 0;
    while (!(inb(0x61) & 0x20))
        if (++polls > 5000000u || (hpet && hpet_count() - hpet_start_count > hpet_limit))
            return 0; /* no PIT */
    return (uint32_t)divide(read_cycles() - start, CALIBRATION_MS);
}

static void cpuid(uint32_t leaf, uint32_t out[4])
{
    __asm__ volatile("cpuid" : "=a"(out[0]), "=b"(out[1]), "=c"(out[2]), "=d"(out[3]) : "a"(leaf), "c"(0));
}

/* The HPET's main counter, started if it stood */
static bool hpet_start(void)
{
    uint64_t address = acpi_hpet_address();
    if (!address || (address & (PAGE_SIZE - 1u)) || !vmm_map_registers(HPET_OFFSET, address, PAGE_SIZE))
        return false;
    hpet = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + HPET_OFFSET);
    hpet_period_fs = *(volatile uint32_t *)(hpet + 4);
    if (!hpet_period_fs || hpet_period_fs > 100000000u) /* at most 100 ns a count */
    {
        hpet = 0;
        return false;
    }
    *(volatile uint32_t *)(hpet + 0x10) |= 1u; /* ENABLE_CNF */
    return true;
}

static uint32_t hpet_count(void)
{
    return *(volatile uint32_t *)(hpet + 0xF0);
}

/* Busy-waits milliseconds on the HPET; returns the cycles that passed meanwhile. */
static uint64_t hpet_wait(uint32_t milliseconds)
{
    uint32_t counts = (uint32_t)divide((uint64_t)milliseconds * 1000000000000ull, (uint32_t)hpet_period_fs);
    uint32_t start = hpet_count();
    uint64_t cycles = read_cycles();
    uint32_t guard = 0;
    while (hpet_count() - start < counts)
        if (++guard > 400000000u)
            return 0;
    return read_cycles() - cycles;
}

/* The CMOS clock's seconds: the start of an update cycle (bit 7 of register A) comes once a
   second, so the cycles between two of them make one second. Last resort: up to two seconds. */
static uint32_t rtc_cycles_per_ms(void)
{
    uint64_t start = 0;
    for (unsigned edge = 0; edge < 2; ++edge)
    {
        uint32_t guard = 0;
        bool was = true;
        for (;;)
        {
            outb(0x70, 0x0A);
            bool updating = (inb(0x71) & 0x80u) != 0;
            if (updating && !was)
                break;
            was = updating;
            if (++guard > 20000000u)
                return 0;
        }
        if (edge == 0)
            start = read_cycles();
    }
    return (uint32_t)divide(read_cycles() - start, 1000u);
}

/* The time stamp counter's rate from CPUID (leaf 0x15 crystal ratio, or 0x16 base MHz) */
static uint32_t cpuid_cycles_per_ms(void)
{
    uint32_t r[4];
    cpuid(0, r);
    uint32_t top = r[0];
    if (top >= 0x15u)
    {
        cpuid(0x15u, r);
        if (r[0] && r[1] && r[2])
            return (uint32_t)divide((uint64_t)r[2] * r[1], r[0] * 1000u);
    }
    if (top >= 0x16u)
    {
        cpuid(0x16u, r);
        if (r[0] & 0xFFFFu)
            return (r[0] & 0xFFFFu) * 1000u;
    }
    return 0;
}

static void apic_write(uint32_t reg, uint32_t value)
{
    apic[reg / 4u] = value;
}

static uint32_t apic_read(uint32_t reg)
{
    return apic[reg / 4u];
}

static uint64_t read_msr(uint32_t msr)
{
    uint32_t low, high;
    __asm__ volatile("rdmsr" : "=a"(low), "=d"(high) : "c"(msr));
    return (uint64_t)high << 32 | low;
}

static void write_msr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static void wait_cycles(uint64_t cycles)
{
    uint64_t start = read_cycles();
    while (read_cycles() - start < cycles)
        __asm__ volatile("pause");
}

/* The local APIC switched on in virtual wire mode: the 8259 PIC still reaches the processor
   through LINT0, and its timer is masked. */
static bool apic_enable(void)
{
    uint32_t r[4];
    cpuid(1, r);
    if (!(r[3] & (1u << 9)))
        return false;
    uint64_t base = read_msr(0x1B);
    write_msr(0x1B, base | 1u << 11); /* globally enabled */
    if (!vmm_map_registers(APIC_OFFSET, base & 0xFFFFF000ull, PAGE_SIZE))
        return false;
    apic = (volatile uint32_t *)(uintptr_t)(DEVICE_BASE + APIC_OFFSET);
    apic_write(APIC_TPR, 0);
    apic_write(APIC_LINT0, 0x700u); /* ExtINT: the PIC */
    apic_write(APIC_LINT1, 0x400u); /* NMI */
    apic_write(APIC_TIMER, 1u << 16 | TIMER_VECTOR); /* masked */
    apic_write(APIC_SVR, 0x100u | SPURIOUS_VECTOR);
    return true;
}

bool timer_local_apic(uint32_t *id)
{
    if (!apic && !apic_enable())
        return false;
    *id = apic_read(APIC_ID) >> 24;
    return true;
}

/* The local APIC's timer in periodic mode at TIMER_HZ on the vector of IRQ 0; the 8259 PIC
   still reaches the processor through LINT0. */
static bool apic_start(void)
{
    if (!cycles_per_ms || !apic_enable())
        return false;
    apic_write(APIC_DIVIDE, 0x3u); /* by 16 */
    apic_write(APIC_TIMER, 1u << 16 | TIMER_VECTOR); /* masked, one shot */
    apic_write(APIC_INITIAL, 0xFFFFFFFFu);
    wait_cycles((uint64_t)cycles_per_ms * 10u);
    uint32_t counted = 0xFFFFFFFFu - apic_read(APIC_CURRENT);
    apic_write(APIC_INITIAL, 0);
    uint32_t per_tick = counted / 10u * TIMER_MILLISECONDS_PER_TICK;
    if (per_tick < 100u)
    {
        apic = 0;
        return false;
    }
    apic_write(APIC_TIMER, 1u << 17 | TIMER_VECTOR); /* periodic */
    apic_write(APIC_INITIAL, per_tick);
    apic_per_tick = per_tick;
    return true;
}

void timer_apic_send(uint32_t apic_id, uint32_t command)
{
    if (!apic)
        return;
    apic_write(0x310u, apic_id << 24);
    apic_write(0x300u, command);
    for (unsigned i = 0; i < 100000u && (apic_read(0x300u) & (1u << 12)); ++i)
        __asm__ volatile("pause");
}

/* The rate of the boot processor's local APIC timer, which the others share; measured with it
   masked when the PIT drives the boot processor's ticks. */
bool timer_ap_prepare(void)
{
    if (apic_per_tick)
        return true;
    if (!cycles_per_ms || (!apic && !apic_enable()))
        return false;
    apic_write(APIC_DIVIDE, 0x3u);
    apic_write(APIC_TIMER, 1u << 16 | TIMER_VECTOR); /* masked, one shot */
    apic_write(APIC_INITIAL, 0xFFFFFFFFu);
    wait_cycles((uint64_t)cycles_per_ms * 10u);
    uint32_t counted = 0xFFFFFFFFu - apic_read(APIC_CURRENT);
    apic_write(APIC_INITIAL, 0);
    uint32_t per_tick = counted / 10u * TIMER_MILLISECONDS_PER_TICK;
    if (per_tick < 100u)
        return false;
    apic_per_tick = per_tick;
    return true;
}

/* On another processor: its own local APIC (the same address) on, no PIC and no NMI line,
   the timer periodic on SMP_TIMER_VECTOR */
void timer_ap_start(void)
{
    write_msr(0x1B, read_msr(0x1B) | 1u << 11);
    apic_write(APIC_TPR, 0);
    apic_write(APIC_LINT0, 1u << 16);
    apic_write(APIC_LINT1, 1u << 16);
    apic_write(APIC_SVR, 0x100u | SMP_SPURIOUS_VECTOR);
    apic_write(APIC_DIVIDE, 0x3u);
    apic_write(APIC_TIMER, 1u << 17 | SMP_TIMER_VECTOR);
    apic_write(APIC_INITIAL, apic_per_tick);
}

/* Whether the PIT's interrupt reaches the PIC: IRQ 0 waits in its request register. */
static bool pit_interrupts(void)
{
    if (!cycles_per_ms)
        return true; /* nothing else to measure time with */
    wait_cycles((uint64_t)cycles_per_ms * 3u * TIMER_MILLISECONDS_PER_TICK);
    outb(0x20, 0x0A);
    return (inb(0x20) & 1u) != 0;
}

static char *append(char *to, const char *text)
{
    while (*text)
        *to++ = *text++;
    *to = '\0';
    return to;
}

/* Channel 0 raises IRQ 0 TIMER_HZ times a second; the scheduler runs on these interrupts. */
void timer_init(void)
{
    bool have_hpet = hpet_start();
    if (has_cycle_counter())
    {
        uint32_t measured = measure_cycles_per_ms();
        calibrated_by = "PIT";
        if (measured < MINIMUM_CYCLES_PER_MS && have_hpet)
        {
            measured = (uint32_t)divide(hpet_wait(CALIBRATION_MS), CALIBRATION_MS);
            calibrated_by = "HPET";
        }
        if (measured < MINIMUM_CYCLES_PER_MS)
        {
            measured = cpuid_cycles_per_ms();
            calibrated_by = "CPUID";
        }
        if (measured < MINIMUM_CYCLES_PER_MS)
        {
            measured = rtc_cycles_per_ms();
            calibrated_by = "RTC";
        }
        /* Below 50 MHz the measurement went wrong. */
        cycles_per_ms = measured >= MINIMUM_CYCLES_PER_MS ? measured : 0;
        boot_cycles = read_cycles();
    }
    uint32_t divisor = (PIT_HZ + TIMER_HZ / 2) / TIMER_HZ;
    outb(0x43, 0x34);
    outb(0x40, (uint8_t)divisor);
    outb(0x40, (uint8_t)(divisor >> 8));
    bool pit = pit_interrupts() || !apic_start();
    if (!pit)
        arch_pit_line(false);
    apic_ticks = !pit;
    char *end = append(source, pit ? "PIT" : "local APIC (no PIT interrupts)");
    if (cycles_per_ms)
    {
        char mhz[12];
        unsigned length = 0;
        uint32_t value = cycles_per_ms / 1000u;
        do
            mhz[length++] = (char)('0' + value % 10u);
        while ((value /= 10u) != 0);
        end = append(end, ", TSC ");
        while (length)
            *end++ = mhz[--length];
        end = append(append(append(end, " MHz by "), calibrated_by), "");
    }
    if (have_hpet)
        append(end, ", HPET");
}

/* S3 (sleep.c): the time stands still while the computer sleeps; the processor's counter
   starts again from 0, the HPET, the PIT and the local APIC are reset. */
static uint64_t sleep_cycles;

void timer_suspend(void)
{
    sleep_cycles = cycles_per_ms ? read_cycles() - boot_cycles : 0;
}

void timer_resume(void)
{
    if (cycles_per_ms)
        boot_cycles = read_cycles() - sleep_cycles;
    if (hpet)
        (void)hpet_start();
    uint32_t divisor = (PIT_HZ + TIMER_HZ / 2) / TIMER_HZ;
    outb(0x43, 0x34);
    outb(0x40, (uint8_t)divisor);
    outb(0x40, (uint8_t)(divisor >> 8));
    if (!apic)
        return;
    apic = 0;
    (void)apic_enable();
    if (apic && apic_ticks)
    {
        apic_write(APIC_DIVIDE, 0x3u);
        apic_write(APIC_TIMER, 1u << 17 | TIMER_VECTOR);
        apic_write(APIC_INITIAL, apic_per_tick);
    }
}

void timer_interrupt_done(void)
{
    if (apic)
        apic_write(APIC_EOI, 0);
}

const char *timer_source(void)
{
    return source;
}

/* also without the kernel lock (arch_trap), so counted atomically */
void timer_tick(void)
{
    __atomic_add_fetch(&ticks, 1u, __ATOMIC_RELAXED);
}

uint32_t timer_ticks(void)
{
    if (!cycles_per_ms)
        return ticks;
    return (uint32_t)divide(read_cycles() - boot_cycles, cycles_per_ms * TIMER_MILLISECONDS_PER_TICK);
}

uint32_t timer_milliseconds(void)
{
    if (!cycles_per_ms)
        return ticks * TIMER_MILLISECONDS_PER_TICK;
    return (uint32_t)divide(read_cycles() - boot_cycles, cycles_per_ms);
}

uint64_t timer_cycles(void)
{
    return cycles_per_ms ? read_cycles() - boot_cycles : 0;
}

uint32_t timer_cycles_per_ms(void)
{
    return cycles_per_ms;
}

uint32_t timer_cycles_to_ms(uint64_t cycles)
{
    return cycles_per_ms ? (uint32_t)divide(cycles, cycles_per_ms) : 0;
}
