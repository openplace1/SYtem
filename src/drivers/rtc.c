#include "rtc.h"
#include "driver.h"
#include "io.h"
#include "timer.h"

static const uint8_t registers[6] = {0x09, 0x08, 0x07, 0x04, 0x02, 0x00};

static uint8_t cmos_read(uint8_t index)
{
    outb(0x70, index);
    return inb(0x71);
}

static void read_fields(uint8_t fields[6])
{
    for (unsigned i = 0; i < 100000 && (cmos_read(0x0A) & 0x80); ++i)
        ;
    for (unsigned i = 0; i < 6; ++i)
        fields[i] = cmos_read(registers[i]);
}

static uint8_t from_bcd(uint8_t value)
{
    return (uint8_t)((value >> 4) * 10 + (value & 15));
}

static rtc_time_t published;
static uint32_t published_ms;
static bool have_published;

static bool leap_year(uint32_t year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static uint32_t month_days(uint32_t year, uint32_t month)
{
    static const uint8_t days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return month == 2 && leap_year(year) ? 29 : days[month - 1];
}

static void advance(rtc_time_t *time, uint32_t seconds)
{
    uint32_t carry = time->second + seconds;
    time->second = (uint8_t)(carry % 60);
    carry = carry / 60 + time->minute;
    time->minute = (uint8_t)(carry % 60);
    carry = carry / 60 + time->hour;
    time->hour = (uint8_t)(carry % 24);
    for (carry /= 24; carry; --carry)
        if (++time->day > month_days(time->year, time->month))
        {
            time->day = 1;
            if (++time->month > 12)
            {
                time->month = 1;
                ++time->year;
            }
        }
}

static bool read_chip(rtc_time_t *time)
{
    uint8_t fields[6];
    uint8_t again[6];
    bool stable = false;
    if (!time)
        return false;
    for (unsigned attempt = 0; attempt < 5 && !stable; ++attempt)
    {
        read_fields(fields);
        read_fields(again);
        stable = true;
        for (unsigned i = 0; i < 6; ++i)
            if (fields[i] != again[i])
                stable = false;
    }
    uint8_t status = cmos_read(0x0B);
    bool pm = (fields[3] & 0x80) != 0;
    fields[3] &= 0x7F;
    if (!(status & 4))
        for (unsigned i = 0; i < 6; ++i)
            fields[i] = from_bcd(fields[i]);
    if (!(status & 2))
        fields[3] = (uint8_t)(fields[3] % 12 + (pm ? 12 : 0));
    if (!stable || fields[0] > 99 || !fields[1] || fields[1] > 12 || !fields[2] || fields[2] > 31 ||
        fields[3] > 23 || fields[4] > 59 || fields[5] > 59)
        return false;
    *time = (rtc_time_t){.year = (uint16_t)(2000 + fields[0]),
                         .month = fields[1],
                         .day = fields[2],
                         .hour = fields[3],
                         .minute = fields[4],
                         .second = fields[5]};
    return true;
}

void rtc_initialize(void)
{
    have_published = read_chip(&published);
    published_ms = timer_milliseconds();
}

bool rtc_publish(const rtc_time_t *time)
{
    if (time->year < 2000 || time->year > 2099 || time->month < 1 || time->month > 12 || time->day < 1 ||
        time->day > month_days(time->year, time->month) || time->hour > 23 || time->minute > 59 ||
        time->second > 59)
        return false;
    published = *time;
    published_ms = timer_milliseconds();
    have_published = true;
    return true;
}

bool rtc_read(rtc_time_t *time)
{
    if (!time)
        return false;
    if (!driver_role_running(DRIVER_ROLE_CLOCK))
        return read_chip(time);
    if (!have_published)
        return false;
    *time = published;
    advance(time, (timer_milliseconds() - published_ms) / 1000u);
    return true;
}
