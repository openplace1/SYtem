#ifndef SYTEM_IPC_H
#define SYTEM_IPC_H
#include "process.h"
#include <stdbool.h>
#include <stdint.h>

/* Messages wait in the receiver's inbox. The kernel stamps each one with the sender's pid, so
   a receiver can trust it; kernel messages have sender 0. */
int32_t ipc_send(uint32_t pid, const void *data, uint32_t size);
/* A kernel message; a pointer move replaces a move still waiting with the same buttons. */
bool ipc_post(process_t *target, const void *data, uint32_t size);
/* Returns the bytes stored, 0 after the timeout, or a negative PROCESS_* error. */
int32_t ipc_receive(void *buffer, uint32_t capacity, uint32_t *sender, uint32_t timeout_ms);
void ipc_release(process_t *process);
/* When the message arrived, in milliseconds since boot. */
uint32_t ipc_sent_ms(const struct ipc_message *message);

#endif
