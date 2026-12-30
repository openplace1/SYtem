#ifndef SYTEM_RANDOM_H
#define SYTEM_RANDOM_H
#include <stdint.h>

/* Random bytes for keys, such as those of TLS. Every interrupt adds the moment it came, read
   from the time stamp counter, to a SHA-256 pool; each request turns the pool and the last key
   into the key of a ChaCha20 stream that gives the bytes and the next key. */

void random_initialize(void);
void random_interrupt(uint32_t irq);
/* Safe with interrupts enabled, as kl programs call it. */
void random_fill(void *buffer, uint32_t size);
#endif
