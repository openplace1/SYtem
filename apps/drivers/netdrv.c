#include "runtime.h"
#include "netdrv.h"
#include "net/stack.h"

/* The loop of a network driver: frames the card received go to the stack, program requests
   come as messages, and the stack's timers decide how long to wait. */

#define RECEIVE_LIMIT 64u

static uint32_t result[4];
static uint8_t frame[DRIVER_FRAME_LIMIT];

static void print(const char *text)
{
    app_api->print(text);
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

uint32_t netdrv_read(uint32_t reg)
{
    return app_api->driver_device(DRIVER_DEVICE_NIC_READ, reg, 0, result) == 0 ? result[0] : 0;
}

void netdrv_write(uint32_t reg, uint32_t value)
{
    (void)app_api->driver_device(DRIVER_DEVICE_NIC_WRITE, reg, value, result);
}

bool nic_send(const void *data, uint32_t length)
{
    return app_api->driver_device(DRIVER_DEVICE_NIC_SEND, (uint32_t)(uintptr_t)data, length, result) == 0;
}

bool netdrv_refused(uint32_t request, uint32_t a, uint32_t b)
{
    int32_t answer = app_api->driver_device(request, a, b, result);
    return answer == PROCESS_DENIED || answer == PROCESS_INVALID;
}

bool netdrv_selftest_common(void)
{
    return netdrv_refused(DRIVER_DEVICE_NIC_SEND, 0xC0100000u, 64) &&
           netdrv_refused(DRIVER_DEVICE_NIC_SEND, (uint32_t)(uintptr_t)frame, DRIVER_FRAME_LIMIT + 1) &&
           netdrv_refused(DRIVER_DEVICE_NIC_SEND, (uint32_t)(uintptr_t)frame, DRIVER_FRAME_MINIMUM - 1) &&
           netdrv_refused(DRIVER_DEVICE_NIC_RECEIVE, 0xC0100000u, DRIVER_FRAME_LIMIT) &&
           netdrv_refused(DRIVER_DEVICE_NIC_RECEIVE, (uint32_t)(uintptr_t)frame, 100) &&
           netdrv_refused(DRIVER_DEVICE_PS2_COMMAND, 0xFE, 0);
}

static void receive_frames(void)
{
    for (unsigned i = 0; i < RECEIVE_LIMIT; ++i)
    {
        result[0] = result[1] = 0;
        if (app_api->driver_device(DRIVER_DEVICE_NIC_RECEIVE, (uint32_t)(uintptr_t)frame, sizeof(frame), result) != 0)
            return;
        if (result[1])
            stack_dropped(result[1]);
        if (!result[0])
            return;
        stack_frame(frame, result[0]);
    }
}

int netdrv_main(const netdrv_card_t *card, int argc, char **argv)
{
    if (argc > 1 && same(argv[1], "selftest"))
        print(card->selftest() && netdrv_selftest_common() ? "NET: dangerous requests are refused.\n"
                                                           : "NET: FAIL a dangerous request was allowed.\n");
    if (app_api->driver_device(DRIVER_DEVICE_NIC_INFO, 0, 0, result) != 0)
    {
        print(card->missing);
        return 1;
    }
    uint32_t irq = result[1];
    uint8_t mac[6];
    card->start(mac);
    stack_start(mac);
    bool link = card->link_up();
    stack_link(link);
    uint32_t polled_at = app_api->milliseconds();
    if (app_api->irq_enable(irq) != 0)
    {
        print("NET: the card's IRQ is not this driver's.\n");
        return 1;
    }
    for (;;)
    {
        static uint8_t message[MSG_SIZE_LIMIT];
        uint32_t sender = 0;
        uint32_t timeout = stack_run();
        if (card->poll_ms && timeout > card->poll_ms)
            timeout = card->poll_ms;
        int32_t size = app_api->msg_receive(message, sizeof(message), &sender, timeout);
        const kernel_irq_t *interrupt = (const kernel_irq_t *)message;
        if (size == (int32_t)sizeof(kernel_irq_t) && !sender && interrupt->type == KERNEL_MSG_IRQ)
        {
            if (card->interrupt())
                stack_link(card->link_up());
            receive_frames();
            (void)app_api->irq_enable(irq);
        }
        else if (size > 0 && sender)
            stack_request(sender, message, (uint32_t)size);
        uint32_t now = app_api->milliseconds();
        if (card->poll_ms && now - polled_at >= card->poll_ms)
        {
            polled_at = now;
            receive_frames();
            bool up = card->link_up();
            if (up != link)
                stack_link(up);
            link = up;
        }
    }
}
