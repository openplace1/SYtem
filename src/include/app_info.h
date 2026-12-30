#ifndef SYTEM_APP_INFO_H
#define SYTEM_APP_INFO_H
#include <stdint.h>

/* Optional block right after the SYB4 header (file offset 24). Programs in /GUI/Apps use it
   for their name and icon on the desktop and in the Start menu. */
#define APP_INFO_MAGIC 0x49415953u /* "SYAI" */
#define APP_INFO_OFFSET 24u
#define APP_INFO_WINDOW 0x01u      /* opens its own windows; others get a console window */
#define APP_INFO_CLOSE 0x02u       /* the console window closes when the program ends */
#define APP_INFO_MENU 0x04u        /* a new desktop gets no shortcut to it; Start lists it */
#define APP_ICON_SIZE 32

typedef struct
{
    uint32_t magic;
    uint32_t flags;
    char name[24];
    char keys[16];      /* pixel characters for colors[]; ' ' is transparent */
    uint32_t colors[16];
    char pixels[APP_ICON_SIZE][APP_ICON_SIZE] __attribute__((nonstring)); /* rows, no NUL */
} app_info_t;

#endif
