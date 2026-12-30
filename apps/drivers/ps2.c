#include "runtime.h"
#include "io.h"
#include "ps2.h"

/* The keyboard and mouse driver: ROLE=INPUT with port 60 and IRQ 1 and 12 in DRIVERS.CFG.
   When a device interrupts, it reads the waiting bytes and hands the kernel the scan codes of
   the keyboard and the movements of the mouse; the kernel turns them into keys and places
   the pointer. Port 64 can reset the computer and the VMware port does more than the mouse
   in some virtual machines, so the driver asks the kernel for those (driver_device), which
   allows only what a keyboard and a mouse need. With the argument selftest it first checks
   that the kernel refuses the rest. */

#define KEYBOARD_IRQ 1u
#define MOUSE_IRQ 12u
#define WAIT_LIMIT 20000u
#define DRAIN_LIMIT 64u

static uint32_t result[4];
static bool absolute; /* the VMware port reports the pointer; PS/2 packets only announce it */
static uint8_t packet[3];
static unsigned packet_used;
static uint8_t keys[DRIVER_KEYS_LIMIT];
static unsigned key_count;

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

static uint8_t status(void)
{
    return app_api->driver_device(DRIVER_DEVICE_PS2_STATUS, 0, 0, result) == 0 ? (uint8_t)result[0] : 0;
}

static void controller(uint8_t command)
{
    (void)app_api->driver_device(DRIVER_DEVICE_PS2_COMMAND, command, 0, result);
}

static void vmware(uint32_t command, uint32_t argument)
{
    if (app_api->driver_device(DRIVER_DEVICE_VMMOUSE, command, argument, result) != 0)
        result[0] = result[1] = result[2] = result[3] = 0;
}

static bool write_data(uint8_t value)
{
    for (unsigned i = 0; i < WAIT_LIMIT; ++i)
        if (!(status() & PS2_INPUT_FULL))
        {
            outb(PS2_DATA, value);
            return true;
        }
    return false;
}

static void flush_keys(void)
{
    if (key_count)
        (void)app_api->driver_publish(DRIVER_PUBLISH_KEYS, keys, key_count);
    key_count = 0;
}

static void key_byte(uint8_t code)
{
    keys[key_count++] = code;
    if (key_count == DRIVER_KEYS_LIMIT)
        flush_keys();
}

/* Waits for a byte from the controller or the mouse; keys typed meanwhile are kept. */
static bool read_answer(bool from_mouse, uint8_t *value)
{
    for (unsigned i = 0; i < WAIT_LIMIT; ++i)
    {
        uint8_t state = status();
        if (!(state & PS2_OUTPUT_FULL))
            continue;
        uint8_t byte = inb(PS2_DATA);
        if (!(state & PS2_FROM_MOUSE) == !from_mouse)
        {
            *value = byte;
            return true;
        }
        if (!(state & PS2_FROM_MOUSE))
            key_byte(byte);
    }
    return false;
}

static bool mouse_command(uint8_t command)
{
    uint8_t answer = 0;
    controller(PS2_TO_MOUSE);
    return write_data(command) && read_answer(true, &answer) && answer == PS2_ACK;
}

static void publish_mouse(uint32_t flags, int32_t x, int32_t y, uint32_t buttons, int32_t wheel)
{
    driver_mouse_t mouse = {.flags = flags, .x = x, .y = y, .buttons = buttons, .wheel = wheel};
    (void)app_api->driver_publish(DRIVER_PUBLISH_MOUSE, &mouse, sizeof(mouse));
}

/* READ_ID puts the version after any older words, so it is the last one read. */
static bool vmmouse_start(void)
{
    vmware(VMWARE_GET_VERSION, 0);
    if (result[1] != VMWARE_MAGIC)
        return false;
    vmware(VMMOUSE_COMMAND, VMMOUSE_READ_ID);
    vmware(VMMOUSE_STATUS, 0);
    uint32_t count = result[0] & 0xFFFFu;
    if (!count || (result[0] & 0xFFFF0000u) == 0xFFFF0000u)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        vmware(VMMOUSE_DATA, 1);
    if (result[0] != VMMOUSE_VERSION)
    {
        vmware(VMMOUSE_COMMAND, VMMOUSE_DISABLE);
        return false;
    }
    vmware(VMMOUSE_COMMAND, VMMOUSE_REQUEST_ABSOLUTE);
    return true;
}

static void vmmouse_read(void)
{
    for (unsigned i = 0; i < DRAIN_LIMIT; ++i)
    {
        vmware(VMMOUSE_STATUS, 0);
        if ((result[0] & 0xFFFF0000u) == 0xFFFF0000u)
        {
            absolute = false;
            return;
        }
        if ((result[0] & 0xFFFFu) < 4)
            return;
        vmware(VMMOUSE_DATA, 4);
        uint32_t buttons = (result[0] & VMMOUSE_LEFT ? MOUSE_LEFT : 0) |
                           (result[0] & VMMOUSE_RIGHT ? MOUSE_RIGHT : 0) |
                           (result[0] & VMMOUSE_MIDDLE ? MOUSE_MIDDLE : 0);
        publish_mouse(DRIVER_MOUSE_ABSOLUTE, (int32_t)(result[1] & 0xFFFFu), (int32_t)(result[2] & 0xFFFFu),
                      buttons, (int8_t)result[3]);
    }
}

/* Three-byte packets: buttons and signs, then the movement right and up. */
static void mouse_byte(uint8_t byte)
{
    if (!packet_used && !(byte & 0x08))
        return;
    packet[packet_used++] = byte;
    if (packet_used < 3)
        return;
    packet_used = 0;
    if (absolute)
    {
        vmmouse_read();
        return;
    }
    int32_t dx = 0;
    int32_t dy = 0;
    if (!(packet[0] & 0xC0))
    {
        dx = packet[1] - (packet[0] & 0x10 ? 256 : 0);
        dy = (packet[0] & 0x20 ? 256 : 0) - packet[2];
    }
    publish_mouse(0, dx, dy, packet[0] & 7u, 0);
}

static void drain(void)
{
    for (unsigned i = 0; i < DRAIN_LIMIT; ++i)
    {
        uint8_t state = status();
        if (!(state & PS2_OUTPUT_FULL))
            break;
        uint8_t byte = inb(PS2_DATA);
        if (state & PS2_FROM_MOUSE)
            mouse_byte(byte);
        else
            key_byte(byte);
    }
    flush_keys();
}

/* Both devices pause while the controller gets interrupts on, then the mouse reports again.
   Keys typed before the pause are kept, so a released Shift is not lost. */
static bool start_devices(void)
{
    uint8_t config = 0;
    controller(PS2_KEYBOARD_OFF);
    controller(PS2_MOUSE_OFF);
    for (unsigned i = 0; i < DRAIN_LIMIT; ++i)
    {
        uint8_t state = status();
        if (!(state & PS2_OUTPUT_FULL))
            break;
        uint8_t byte = inb(PS2_DATA);
        if (!(state & PS2_FROM_MOUSE))
            key_byte(byte);
    }
    controller(PS2_READ_CONFIG);
    if (!read_answer(false, &config))
        return false;
    config = (uint8_t)((config | PS2_CONFIG_KEYBOARD_IRQ | PS2_CONFIG_MOUSE_IRQ) &
                       ~(PS2_CONFIG_KEYBOARD_CLOCK_OFF | PS2_CONFIG_MOUSE_CLOCK_OFF));
    controller(PS2_WRITE_CONFIG);
    if (!write_data(config))
        return false;
    controller(PS2_KEYBOARD_ON);
    controller(PS2_MOUSE_ON);
    if (!mouse_command(PS2_MOUSE_DEFAULTS) || !mouse_command(PS2_MOUSE_STREAM))
        print("PS2: no mouse answers; the keyboard works alone.\n");
    absolute = vmmouse_start();
    return true;
}

static bool refused(uint32_t request, uint32_t a, uint32_t b)
{
    return app_api->driver_device(request, a, b, result) == PROCESS_DENIED;
}

/* Reset (FE, F0), the output port with the reset and A20 lines (D1), controller tests and
   fake bytes (AA, D2), and VMware calls that are not about the mouse must all be refused. */
static void selftest(void)
{
    static const uint8_t commands[] = {0xFE, 0xF0, 0xD1, 0xAA, 0xD2, 0xC0};
    bool passed = true;
    for (unsigned i = 0; i < sizeof(commands); ++i)
        passed = refused(DRIVER_DEVICE_PS2_COMMAND, commands[i], 0) && passed;
    passed = refused(DRIVER_DEVICE_VMMOUSE, 0x1Eu, 0) && refused(DRIVER_DEVICE_VMMOUSE, 0x17u, 0) &&
             refused(DRIVER_DEVICE_VMMOUSE, VMMOUSE_DATA, 5) && refused(DRIVER_DEVICE_VMMOUSE, VMMOUSE_COMMAND, 0x12345678u) &&
             app_api->driver_device(99, 0, 0, result) == PROCESS_INVALID && passed;
    print(passed ? "PS2: dangerous requests are refused.\n" : "PS2: FAIL a dangerous request was allowed.\n");
}

int main(int argc, char **argv)
{
    if (argc > 1 && same(argv[1], "selftest"))
        selftest();
    if (!start_devices())
    {
        print("PS2: the keyboard controller does not answer.\n");
        return 1;
    }
    flush_keys();
    if (app_api->irq_enable(KEYBOARD_IRQ) != 0 || app_api->irq_enable(MOUSE_IRQ) != 0)
    {
        print("PS2: IRQ 1 and 12 are not this driver's; give it IRQ=1,12 in DRIVERS.CFG.\n");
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
        drain();
        (void)app_api->irq_enable(irq->irq);
    }
}
