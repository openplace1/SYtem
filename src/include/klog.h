#ifndef SYTEM_KLOG_H
#define SYTEM_KLOG_H
#include <stdbool.h>
#include <stdint.h>
#include "log_api.h"

struct process;
#define KLOG_NAME_CAPACITY 16

/* The system log (log_api.h): who is the program's name, such as SETUP or kernel */
void klog_add(const char *who, const char *text);
uint32_t klog_read(char *out, uint32_t capacity);
void klog_program(const struct process *process, char name[KLOG_NAME_CAPACITY]);

#endif
