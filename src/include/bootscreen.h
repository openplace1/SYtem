#ifndef SYTEM_BOOTSCREEN_H
#define SYTEM_BOOTSCREEN_H
#include <stdbool.h>

/* Words of the kernel's command line and of QEMU's opt/sytem/cmdline: "text" (or "recovery")
   starts the system shell in text mode instead of the desktop. */
void boot_options(const char *cmdline);
bool boot_text_mode(void);
/* A word of the boot command line (GRUB's, or QEMU's -fw_cfg opt/sytem/cmdline), such as
   "pio" (IDE disks without DMA) or "polled" (NVMe without interrupts) */
bool boot_option(const char *word);
/* The first word of the boot loader's name: "GRUB", "SYboot" (UEFI) or "SYboot-BIOS" */
const char *boot_loader(void);

/* The boot screen (src/drivers/bootscreen.c), shown from the mounting of the system volume
   until the compositor opens the display */
void bootscreen_begin(void);
void bootscreen_step(unsigned percent);
void bootscreen_program(void); /* a program started: a little more */
bool bootscreen_showing(void);
unsigned bootscreen_progress(void);
void bootscreen_end(void);      /* back to the text of the console */
void bootscreen_handover(void); /* the compositor has the display now */
/* Between two desktop sessions: the screen of the compositor that ended shows it again */
#include "video.h"
bool bootscreen_resume(const video_info_t *video);
#endif
