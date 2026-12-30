#ifndef SYTEM_ACPI_H
#define SYTEM_ACPI_H
#include <stdbool.h>
#include <stdint.h>

/* ACPI tables the kernel reads: the FADT (power off), the HPET table and the MADT. The RSDP
   is looked for in the BIOS areas and in the ACPI regions of the memory map (a UEFI start
   through GRUB puts it there). */

#define ACPI_REGION_LIMIT 16u

/* regions: the ACPI parts of the memory map with their lengths (address, length pairs). */
void acpi_init(const uint64_t *regions, unsigned count);
bool acpi_found(void);
/* Physical address of the HPET registers, 0 without */
uint64_t acpi_hpet_address(void);
/* The local APIC IDs of the enabled processors in the MADT; returns how many (at most limit) */
unsigned acpi_processors(uint8_t *ids, unsigned limit);
/* Turns the computer off (S5); returns only when that did not work. */
bool acpi_power_off(void);
/* A line for the about command: "ACPI 2.0, HPET, S5" and the like */
const char *acpi_summary(void);

/* What power.c needs from the tables: the AML, the power event and control registers (I/O
   ports; 0 when absent), the FACS and the embedded controller's ECDT. */
#define ACPI_SSDT_LIMIT 32u
typedef struct
{
    uint64_t dsdt;
    uint64_t ssdts[ACPI_SSDT_LIMIT];
    unsigned ssdt_count;
    uint64_t ecdt;
    uint32_t ecdt_length;
    uint64_t facs;
    uint32_t pm1a_event, pm1b_event, pm1a_control, pm1b_control;
    uint8_t pm1_event_length;
    uint32_t fadt_flags;
    bool hardware_reduced;
} acpi_hardware_t;
const acpi_hardware_t *acpi_hardware(void);
/* Bytes of physical memory through the tables' window; valid until the next call, length up
   to 512 KiB. 0 when it cannot be mapped. */
const uint8_t *acpi_map(uint64_t physical, uint32_t length);
/* Hands the power events from the firmware (SMM) to the system: SCI_EN. True when it is on. */
bool acpi_enable_mode(void);
/* Writes SLP_TYP and SLP_EN for a sleep state (the \\_Sx values a and b). The processor stops
   there; S3 comes back through the waking vector (sleep.c), so a return means it did not sleep
   yet. */
void acpi_enter_sleep(uint8_t a, uint8_t b);
/* \_S5_ from the AML interpreter, when it found one (power off then uses it) */
void acpi_set_s5(uint8_t a, uint8_t b);

#endif
