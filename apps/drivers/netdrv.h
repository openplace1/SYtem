#ifndef SYTEM_NETDRV_H
#define SYTEM_NETDRV_H
#include <stdbool.h>
#include <stdint.h>

/* What network drivers share (netdrv.c): the TCP/IP stack, frames from the kernel's rings,
   interrupts and program requests. Each card's file says how to start it. */

typedef struct
{
    const char *missing;          /* printed when the kernel gave the driver no card */
    void (*start)(uint8_t mac[6]); /* reads the MAC address and starts the card */
    bool (*link_up)(void);
    /* after an interrupt: true when the link may have changed */
    bool (*interrupt)(void);
    /* argument selftest: checks that the kernel refuses what could point the card at memory
       that is not the driver's; returns whether it did */
    bool (*selftest)(void);
    /* when not 0: frames are collected and the link looked at this often too, for a card
       whose interrupt may not come */
    uint32_t poll_ms;
} netdrv_card_t;

int netdrv_main(const netdrv_card_t *card, int argc, char **argv);
uint32_t netdrv_read(uint32_t reg);
void netdrv_write(uint32_t reg, uint32_t value);
/* true when the kernel answers a driver_device request with PROCESS_DENIED or INVALID */
bool netdrv_refused(uint32_t request, uint32_t a, uint32_t b);
/* The checks every card shares: frames from or into kernel memory, sizes, other roles */
bool netdrv_selftest_common(void);

#endif
