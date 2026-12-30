#include "runtime.h"
#include "io.h"

/* The real-time clock driver: ROLE=CLOCK with ports 70-71 and IRQ 8 in DRIVERS.CFG. The chip
   interrupts after each update of its time, once a second, and the driver hands the kernel the
   new time; the kernel carries it forward with its timer in between. While the driver runs
   the kernel leaves the chip alone, and it reads the chip itself again once the driver stops. */

#define CLOCK_IRQ 8u
#define REGISTER_A 0x0Au
#define REGISTER_B 0x0Bu
#define REGISTER_C 0x0Cu
#define UPDATING 0x80u     /* register A: the chip is changing its time */
#define UPDATE_ENDED 0x10u /* register B: interrupt after each update; C: that interrupt came */

static const uint8_t registers[6] = {0x09, 0x08, 0x07, 0x04, 0x02, 0x00};

static uint8_t cmos_read(uint8_t index)
{
    outb(0x70, index);
    return inb(0x71);
}

static void cmos_write(uint8_t index, uint8_t value)
{
    outb(0x70, index);
    outb(0x71, value);
}

static uint8_t from_bcd(uint8_t value)
{
    return (uint8_t)((value >> 4) * 10 + (value & 15));
}

static void read_fields(uint8_t fields[6])
{
    for (unsigned i = 0; i < 100000 && (cmos_read(REGISTER_A) & UPDATING); ++i)
        ;
    for (unsigned i = 0; i < 6; ++i)
        fields[i] = cmos_read(registers[i]);
}

/* The same reading as the kernel's: twice until both agree, then BCD and 12-hour time. */
static bool read_time(rtc_time_t *time)
{
    uint8_t fields[6];
    uint8_t again[6];
    bool stable = false;
    for (unsigned attempt = 0; attempt < 5 && !stable; ++attempt)
    {
        read_fields(fields);
        read_fields(again);
        stable = true;
        for (unsigned i = 0; i < 6; ++i)
            if (fields[i] != again[i])
                stable = false;
    }
    uint8_t status = cmos_read(REGISTER_B);
    bool pm = (fields[3] & 0x80) != 0;
    fields[3] &= 0x7F;
    if (!(status & 4))
        for (unsigned i = 0; i < 6; ++i)
            fields[i] = from_bcd(fields[i]);
    if (!(status & 2))
        fields[3] = (uint8_t)(fields[3] % 12 + (pm ? 12 : 0));
    *time = (rtc_time_t){.year = (uint16_t)(2000 + fields[0]),
                         .month = fields[1],
                         .day = fields[2],
                         .hour = fields[3],
                         .minute = fields[4],
                         .second = fields[5]};
    return stable;
}

static void publish(void)
{
    static bool warned;
    rtc_time_t time;
    if (read_time(&time) && app_api->driver_publish(DRIVER_PUBLISH_CLOCK, &time, sizeof(time)) == 0)
        warned = false;
    else if (!warned)
    {
        app_api->print("RTC: the clock chip shows no valid time.\n");
        warned = true;
    }
}

int main(void)
{
    (void)cmos_read(REGISTER_C);
    cmos_write(REGISTER_B, (uint8_t)(cmos_read(REGISTER_B) | UPDATE_ENDED));
    publish();
    if (app_api->irq_enable(CLOCK_IRQ) != 0)
    {
        app_api->print("RTC: IRQ 8 is not this driver's; give it IRQ=8 in DRIVERS.CFG.\n");
        return 1;
    }
    for (;;)
    {
        static uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, MSG_WAIT);
        const kernel_irq_t *irq = (const kernel_irq_t *)message;
        if (size != (int32_t)sizeof(kernel_irq_t) || sender || irq->type != KERNEL_MSG_IRQ)
            continue;
        if (cmos_read(REGISTER_C) & UPDATE_ENDED)
            publish();
        (void)app_api->irq_enable(CLOCK_IRQ);
    }
}
