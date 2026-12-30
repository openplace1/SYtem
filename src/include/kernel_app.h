#ifndef SYTEM_KERNEL_APP_H
#define SYTEM_KERNEL_APP_H
#include <stdbool.h>
#include <stdint.h>
#include "app.h"

void app_initialize(uint32_t memory_above_1mb_kib, uint32_t lower_memory_kib,
                    bool has_memory_info);
bool loader_start_shell(const char *path);
/* A driver of /Drivers/DRIVERS.CFG: an ELF program in Ring 3 without a parent. Returns its
   PID or a negative PROCESS_* error; driver.c gives it its ports. */
int32_t loader_start_driver(const char *path, const char *args);
bool loader_run(const char *path, const char *args, bool report_status);
int32_t loader_spawn(const char *path, const char *args, uint32_t flags);
void loader_report(int32_t error);
/* process_fork (memory.c): a new process like parent with an empty address space, then its
   start: it returns from the parent's system call (frame) with 0. Returns the child's pid. */
struct process;
struct trap_frame;
struct process *loader_fork_process(struct process *parent);
int32_t loader_start_fork(struct process *child, struct process *parent, const struct trap_frame *frame);
int32_t app_kill(int32_t pid);
void app_memory_info(memory_info_t *info);
const char *app_current_cwd(void);
bool app_set_cwd(const char *path);
void app_context(app_context_t *context);
void app_note_interactive_line(const char *line);
bool app_level_change_authorized(void);
bool app_mount_authorized(void);
/* Partitions, formatting and raw sectors: the disks ticket, or the mount ticket */
bool app_disks_authorized(void);
/* True when the current process was started by reboot or halt typed at the system shell. */
bool app_power_authorized(uint8_t ticket);
bool system_level_set(const char *path, bool kernel);

#endif
