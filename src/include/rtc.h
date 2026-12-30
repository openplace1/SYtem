#ifndef SYTEM_RTC_H
#define SYTEM_RTC_H
#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
} rtc_time_t;

bool rtc_read(rtc_time_t *time);
/* Kernel: the clock chip is read once at boot; while a clock driver runs, rtc_read gives the
   time it published last, carried forward by the timer, and never touches the chip. */
void rtc_initialize(void);
bool rtc_publish(const rtc_time_t *time);
#endif
