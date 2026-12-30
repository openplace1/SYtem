#include "mouse.h"
#include "io.h"
#include "ps2.h"

#define QUEUE_SIZE 16u

/* The kernel drives the mouse while no input driver runs; with one, it only places the
   pointer the driver reports. enabled: a graphics mode is on, so events are wanted. */
static bool enabled;
static bool driven; /* an input driver runs and owns the hardware */
static bool absolute;
static uint32_t area_width = 1;
static uint32_t area_height = 1;
static int32_t pointer_x;
static int32_t pointer_y;
static uint8_t current_buttons;
static uint8_t packet[3];
static unsigned packet_used;
static input_event_t queue[QUEUE_SIZE];
static unsigned queue_head;
static unsigned queue_count;
static bool tail_is_motion;

void mouse_vmware_call(uint32_t command, uint32_t argument, uint32_t result[4])
{
    __asm__ volatile("inl %%dx, %%eax"
                     : "=a"(result[0]), "=b"(result[1]), "=c"(result[2]), "=d"(result[3])
                     : "a"(VMWARE_MAGIC), "b"(argument), "c"(command), "d"(VMWARE_PORT)
                     : "esi", "edi", "memory");
}

static void report(uint8_t buttons, int wheel)
{
    bool motion = buttons == current_buttons && !wheel;
    current_buttons = buttons;
    input_event_t event = {.type = INPUT_MOUSE,
                           .buttons = buttons,
                           .wheel = (int8_t)wheel,
                           .x = (uint16_t)pointer_x,
                           .y = (uint16_t)pointer_y};
    /* Consecutive moves collapse into one event; clicks and wheel steps are kept. */
    if (motion && queue_count && tail_is_motion)
    {
        queue[(queue_head + queue_count - 1) % QUEUE_SIZE] = event;
        return;
    }
    if (queue_count == QUEUE_SIZE)
    {
        queue_head = (queue_head + 1) % QUEUE_SIZE;
        --queue_count;
    }
    queue[(queue_head + queue_count++) % QUEUE_SIZE] = event;
    tail_is_motion = motion;
}

static void move_by(int32_t dx, int32_t dy)
{
    pointer_x += dx;
    pointer_y += dy;
    if (pointer_x < 0)
        pointer_x = 0;
    if (pointer_y < 0)
        pointer_y = 0;
    if (pointer_x >= (int32_t)area_width)
        pointer_x = (int32_t)area_width - 1;
    if (pointer_y >= (int32_t)area_height)
        pointer_y = (int32_t)area_height - 1;
}

static void controller_wait(void)
{
    for (unsigned i = 0; i < 100000 && (inb(PS2_CONTROL) & PS2_INPUT_FULL); ++i)
        ;
}

static bool device_command(uint8_t command)
{
    controller_wait();
    outb(PS2_CONTROL, PS2_TO_MOUSE);
    controller_wait();
    outb(PS2_DATA, command);
    for (unsigned i = 0; i < 100000; ++i)
    {
        uint8_t status = inb(PS2_CONTROL);
        if (!(status & PS2_OUTPUT_FULL))
            continue;
        uint8_t data = inb(PS2_DATA);
        if ((status & PS2_FROM_MOUSE) && data == PS2_ACK)
            return true;
    }
    return false;
}

static bool vmware_present(void)
{
    uint32_t result[4];
    mouse_vmware_call(VMWARE_GET_VERSION, 0, result);
    return result[1] == VMWARE_MAGIC;
}

static bool vmmouse_start(void)
{
    uint32_t result[4];
    if (!vmware_present())
        return false;
    mouse_vmware_call(VMMOUSE_COMMAND, VMMOUSE_READ_ID, result);
    mouse_vmware_call(VMMOUSE_STATUS, 0, result);
    uint32_t count = result[0] & 0xFFFFu;
    if (!count || (result[0] & 0xFFFF0000u) == 0xFFFF0000u)
        return false;
    /* Older words left in the queue come first; the version is the last one. */
    for (uint32_t i = 0; i < count; ++i)
        mouse_vmware_call(VMMOUSE_DATA, 1, result);
    if (result[0] != VMMOUSE_VERSION)
    {
        mouse_vmware_call(VMMOUSE_COMMAND, VMMOUSE_DISABLE, result);
        return false;
    }
    mouse_vmware_call(VMMOUSE_COMMAND, VMMOUSE_REQUEST_ABSOLUTE, result);
    return true;
}

static void vmmouse_poll(void)
{
    uint32_t result[4];
    for (unsigned i = 0; i < QUEUE_SIZE; ++i)
    {
        mouse_vmware_call(VMMOUSE_STATUS, 0, result);
        if ((result[0] & 0xFFFF0000u) == 0xFFFF0000u)
        {
            absolute = false;
            return;
        }
        if ((result[0] & 0xFFFFu) < 4)
            return;
        mouse_vmware_call(VMMOUSE_DATA, 4, result);
        pointer_x = (int32_t)((result[1] & 0xFFFFu) * area_width >> 16);
        pointer_y = (int32_t)((result[2] & 0xFFFFu) * area_height >> 16);
        uint8_t buttons = (uint8_t)((result[0] & VMMOUSE_LEFT ? MOUSE_LEFT : 0) |
                                    (result[0] & VMMOUSE_RIGHT ? MOUSE_RIGHT : 0) |
                                    (result[0] & VMMOUSE_MIDDLE ? MOUSE_MIDDLE : 0));
        report(buttons, (int8_t)result[3]);
    }
}

static void hardware_start(void)
{
    packet_used = 0;
    controller_wait();
    outb(PS2_CONTROL, PS2_MOUSE_ON);
    (void)device_command(PS2_MOUSE_DEFAULTS);
    (void)device_command(PS2_MOUSE_STREAM);
    absolute = vmmouse_start();
}

/* The VMware port is turned off even when the kernel did not turn it on: an input driver
   that stopped may have left it on. */
static void hardware_stop(void)
{
    uint32_t result[4];
    if (absolute || vmware_present())
        mouse_vmware_call(VMMOUSE_COMMAND, VMMOUSE_DISABLE, result);
    absolute = false;
    (void)device_command(PS2_MOUSE_QUIET);
}

void mouse_enable(uint32_t width, uint32_t height)
{
    area_width = width ? width : 1;
    area_height = height ? height : 1;
    pointer_x = (int32_t)(area_width / 2);
    pointer_y = (int32_t)(area_height / 2);
    current_buttons = 0;
    queue_head = 0;
    queue_count = 0;
    if (!driven)
        hardware_start();
    enabled = true;
}

void mouse_disable(void)
{
    enabled = false;
    if (!driven)
        hardware_stop();
}

void mouse_handover(bool to_driver)
{
    driven = to_driver;
    packet_used = 0;
    if (to_driver)
        absolute = false;
    else if (enabled)
        hardware_start();
    else
        hardware_stop();
}

void mouse_driver_report(const driver_mouse_t *mouse)
{
    if (!enabled)
        return;
    if (mouse->flags & DRIVER_MOUSE_ABSOLUTE)
    {
        pointer_x = (int32_t)((uint32_t)mouse->x * area_width / DRIVER_MOUSE_SCALE);
        pointer_y = (int32_t)((uint32_t)mouse->y * area_height / DRIVER_MOUSE_SCALE);
    }
    else
        move_by(mouse->x, mouse->y);
    report((uint8_t)mouse->buttons, mouse->wheel);
}

/* Bytes from the auxiliary PS/2 port arrive through the keyboard code. */
void mouse_feed(uint8_t byte)
{
    if (!enabled || driven || (!packet_used && !(byte & 0x08)))
        return;
    packet[packet_used++] = byte;
    if (packet_used < 3)
        return;
    packet_used = 0;
    if (absolute)
        return;
    if (!(packet[0] & 0xC0))
        move_by(packet[1] - (packet[0] & 0x10 ? 256 : 0),
                (packet[0] & 0x20 ? 256 : 0) - packet[2]);
    report(packet[0] & 7u, 0);
}

bool mouse_poll(input_event_t *event)
{
    if (!enabled)
        return false;
    if (absolute && !driven)
        vmmouse_poll();
    if (!queue_count)
        return false;
    *event = queue[queue_head];
    queue_head = (queue_head + 1) % QUEUE_SIZE;
    --queue_count;
    return true;
}
