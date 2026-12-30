#ifndef SYTEM_SCHEDULER_H
#define SYTEM_SCHEDULER_H
#include "process.h"
#include <stdbool.h>
#include <stdint.h>

/* A time slice lasts this many ticks of the process's own time, so a timer interrupt held back
   while the kernel worked does not take the processor away from a process that just got it. */
#define SCHEDULER_SLICE_TICKS 2u

void scheduler_initialize(void);
void scheduler_run(void) __attribute__((noreturn));
/* The loop of the other processors (smp.c) */
void scheduler_run_ap(void) __attribute__((noreturn));
void scheduler_make_ready(process_t *process);
/* Drops references to a process that is about to be freed. */
void scheduler_forget(const process_t *process);
/* Processor time spent waiting with nothing to run, and how many times a process got it. */
uint64_t scheduler_idle_cycles(void);
uint32_t scheduler_switches(void);
/* Gives up the processor; the caller runs again later. */
void scheduler_yield(void);
/* Lets other ready processes run first; long kernel work calls it between its steps. */
void scheduler_pause(void);
/* Waits for scheduler_wake(channel); a timeout in ticks (0: none) also ends the wait. */
void scheduler_block(const void *channel, uint32_t timeout_ticks);
void scheduler_wake(const void *channel);
void scheduler_sleep(uint32_t milliseconds);
/* Leaves the current process for good; used by process_exit. */
void scheduler_leave(void) __attribute__((noreturn));
/* Timer interrupt; a tick that interrupted a program ends its time slice. */
void scheduler_tick(bool in_program);
/* The local APIC timer of another processor: only time slices */
void scheduler_tick_ap(bool in_program);
/* Ends the time slice of the interrupted program, so a driver woken by its interrupt runs. */
void scheduler_preempt(void);
/* Called before returning to a program: stops killed processes and ends used time slices. */
void scheduler_return_to_program(void);

#endif
