#ifndef SYTEM_TIMER_H
#define SYTEM_TIMER_H
#include <stdbool.h>
#include <stdint.h>

#define TIMER_HZ 250u
#define TIMER_MILLISECONDS_PER_TICK (1000u / TIMER_HZ)

/* Calibrates the time stamp counter (PIT channel 2, else the HPET, else CPUID) and starts
   the PIT at TIMER_HZ; when its interrupts do not come, the local APIC timer takes over. */
void timer_init(void);
void timer_tick(void);
/* For the interrupt handler of IRQ 0 / the APIC timer (end of interrupt at the local APIC) */
void timer_interrupt_done(void);
/* Turns on the local APIC (its timer stays off when the PIT runs) so devices can send message
   signalled interrupts; gives its id for the message address. False without a local APIC. */
bool timer_local_apic(uint32_t *id);
/* "PIT, TSC calibrated by PIT" and the like, for about */
const char *timer_source(void);
/* Time since boot. With a time stamp counter it stays exact even when the kernel worked long
   with interrupts disabled and timer interrupts were lost. */
uint32_t timer_ticks(void);
uint32_t timer_milliseconds(void);
/* Processor cycles since boot (0 without a time stamp counter) and how many make a millisecond. */
uint64_t timer_cycles(void);
/* Before and after S3 (sleep.c) */
void timer_suspend(void);
void timer_resume(void);
uint32_t timer_cycles_per_ms(void);
uint32_t timer_cycles_to_ms(uint64_t cycles);
/* Other processors (smp.c): an interrupt command to a local APIC (vector and delivery mode
   in command), the timer rate measured for them, and the start of their local APIC with its
   timer on SMP_TIMER_VECTOR */
void timer_apic_send(uint32_t apic_id, uint32_t command);
bool timer_ap_prepare(void);
void timer_ap_start(void);
#endif
