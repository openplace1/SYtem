#include "acpi.h"
#include "arch.h"
#include "ata.h"
#include "console.h"
#include "driver.h"
#include "input.h"
#include "io.h"
#include "pci.h"
#include "power.h"
#include "process.h"
#include "serial.h"
#include "session.h"
#include "smp.h"
#include "timer.h"
#include "vfs.h"
#include "video.h"
#include "vmm.h"

/* S3, suspend to RAM (S3=1 in BOOT.CFG; power.c decides when). The memory keeps its contents,
   everything else is reset: the processor starts in the firmware, which jumps to the waking
   vector of the FACS in real mode. There lies the start code of smp.c, which enters long mode
   and comes to sleep_resume64 (arch.asm): the registers saved by sleep_enter come back. Then
   the kernel sets up again what it owns: the GDT, IDT and PIC (arch_resume), the clock
   (timer_resume), COM1, the PCI configuration of every device (base addresses, the command
   register and MSI), the display (video_resume, session_redraw); the running drivers start
   again, so their devices are set up anew (drivers_resume).

   What it does not do: other processors (S3 needs one; SMP=0), SATA (AHCI) and NVMe disks,
   whose controllers the kernel would have to start again with their queues, and a display
   the firmware set up (UEFI GOP) that only a graphics driver could bring back. Those refuse
   S3 with a message instead. */

#define MSR_GS_BASE 0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define CONFIG_DWORDS 64u

extern bool sleep_enter(void (*enter)(void));
extern void sleep_resume64(void);

static uint32_t low_memory;
static uint8_t sleep_a, sleep_b;
static uint32_t pci_saved[PCI_DEVICE_LIMIT][CONFIG_DWORDS];
static unsigned pci_saved_count;
static uint8_t fpu_state[512] __attribute__((aligned(16)));

void power_sleep_low(uint32_t low)
{
    low_memory = low;
}

static void write_msr(uint32_t msr, uint64_t value)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

static bool refused(const char *why)
{
    console_print("Sleep: ");
    console_print(why);
    console_putc('\n');
    return false;
}

/* The disks the kernel drives itself whose controllers lose their queues */
static bool disks_allow(void)
{
    for (unsigned disk = ATA_SATA_FIRST; disk < ATA_SATA_FIRST + ATA_SATA_DEVICES; ++disk)
    {
        const ata_device_t *device = ata_get_device(disk);
        if (device && device->present)
            return false;
    }
    for (unsigned disk = ATA_NVME_FIRST; disk < ATA_NVME_FIRST + ATA_NVME_DEVICES; ++disk)
    {
        const ata_device_t *device = ata_get_device(disk);
        if (device && device->present)
            return false;
    }
    return true;
}

/* MSI keeps its address and data in a capability beyond the first 64 bytes */
static void save_pci(void)
{
    pci_saved_count = 0;
    for (const pci_device_t *device; (device = pci_get(pci_saved_count)) != 0 && pci_saved_count < PCI_DEVICE_LIMIT;
         ++pci_saved_count)
        for (unsigned i = 0; i < CONFIG_DWORDS; ++i)
            pci_saved[pci_saved_count][i] = pci_read(device, i * 4u);
}

static void restore_capability(const pci_device_t *device, const uint32_t *saved)
{
    if (!(saved[1] >> 16 & 0x10u)) /* status: a capability list */
        return;
    uint8_t at = (uint8_t)(saved[13] & 0xFCu);
    for (unsigned guard = 0; at >= 0x40 && guard < 48; ++guard)
    {
        uint32_t head = saved[at / 4u];
        uint8_t id = (uint8_t)head;
        if (id == 0x05) /* MSI: address (64-bit or not), data, then the control word last */
        {
            bool wide = (head >> 16 & 0x80u) != 0;
            pci_write(device, at + 4u, saved[at / 4u + 1]);
            if (wide)
                pci_write(device, at + 8u, saved[at / 4u + 2]);
            pci_write(device, at + (wide ? 12u : 8u), saved[at / 4u + (wide ? 3u : 2u)]);
            pci_write(device, at, head);
        }
        else if (id == 0x11) /* MSI-X: the table lies in the device's memory; its control word */
            pci_write(device, at, head);
        at = (uint8_t)(head >> 8 & 0xFCu);
    }
}

static void restore_pci(void)
{
    for (unsigned index = 0; index < pci_saved_count; ++index)
    {
        const pci_device_t *device = pci_get(index);
        if (!device)
            break;
        const uint32_t *saved = pci_saved[index];
        /* the base addresses, the ROM and the interrupt line while the device is off the bus,
           then MSI, then the command register */
        pci_write(device, 0x04, saved[1] & ~7u);
        for (unsigned i = 3; i < 16; ++i)
            pci_write(device, i * 4u, saved[i]);
        restore_capability(device, saved);
        pci_write(device, 0x04, saved[1] & 0xFFFFu);
    }
}

static bool set_waking_vector(uint32_t vector)
{
    const acpi_hardware_t *hardware = acpi_hardware();
    if (!hardware->facs)
        return false;
    uint8_t *facs = (uint8_t *)acpi_map(hardware->facs, 64);
    if (!facs || facs[0] != 'F' || facs[1] != 'A' || facs[2] != 'C' || facs[3] != 'S')
        return false;
    uint32_t length = facs[4] | (uint32_t)facs[5] << 8;
    for (unsigned i = 0; i < 4; ++i)
        facs[12 + i] = (uint8_t)(vector >> (8 * i));
    if (length >= 32 && facs[32] >= 1) /* X_Firmware_Waking_Vector: unused, the real-mode one counts */
        for (unsigned i = 0; i < 8; ++i)
            facs[24 + i] = 0;
    return true;
}

static void enter(void)
{
    acpi_enter_sleep(sleep_a, sleep_b);
    /* the computer sleeps within moments; it did not when this goes on */
    uint32_t start = timer_milliseconds();
    for (uint32_t spins = 0; timer_milliseconds() - start < 1000u && spins < 400000000u; ++spins)
        __asm__ volatile("pause");
}

bool power_sleep_s3(uint8_t a, uint8_t b)
{
    if (smp_count > 1)
        return refused("it needs one processor (SMP=0 in BOOT.CFG).");
    if (!disks_allow())
        return refused("SATA and NVMe disks do not wake up yet.");
    if (!low_memory)
        return refused("no conventional memory for the wake-up code.");
    if (console_has_framebuffer() && !video_adapter())
        return refused("the display of the firmware would not come back.");
    vfs_sync();
    uint64_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    (void)smp_start_code(low_memory, (uintptr_t)sleep_resume64, cr3);
    if (!set_waking_vector(low_memory))
        return refused("the FACS cannot hold the waking vector.");
    console_print("Sleep: S3.\n");
    for (uint32_t i = 0; i < 100000u && !(inb(0x3FD) & 0x40u); ++i)
        ;
    save_pci();
    sleep_a = a;
    sleep_b = b;
    __asm__ volatile("fxsave %0" : "=m"(fpu_state));
    timer_suspend();
    bool woke = sleep_enter(enter);
    if (!woke)
    {
        (void)set_waking_vector(0);
        return refused("the computer did not go to sleep.");
    }
    /* Awake: the processor first, then the devices */
    arch_resume();
    write_msr(MSR_GS_BASE, (uintptr_t)&smp_cpus[0]);
    write_msr(MSR_KERNEL_GS_BASE, 0);
    __asm__ volatile("fninit\nfxrstor %0" : : "m"(fpu_state));
    timer_resume();
    vmm_pat_init(); /* S3 put PAT back to its power-on values */
    serial_init();
    restore_pci();
    (void)set_waking_vector(0);
    video_resume();
    session_redraw();
    if (!driver_role_running(DRIVER_ROLE_INPUT))
        input_handover(false); /* the keyboard controller was reset: the kernel's keyboard on */
    drivers_resume();
    console_print("Sleep: awake.\n");
    return true;
}
