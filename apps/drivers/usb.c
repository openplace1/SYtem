#include "runtime.h"

/* The USB driver: ROLE=USB in DRIVERS.CFG, without ports or IRQ. The kernel finds the UHCI
   and xHCI controllers and keeps their schedules, rings and buffers (DRIVER_DEVICE_USB_*);
   this driver knows USB itself. It watches the root ports and the ports of hubs, gives new devices an address,
   reads their descriptors and configures them, then reads the reports of keyboards, mice and
   tablets and hands the kernel keys and pointer moves, as the PS/2 driver does. The kernel
   lists the devices it reports (DRIVER_PUBLISH_USB), for the usb command and Drivers.

   Keyboards use the boot protocol: a report of modifier bits and up to six keys, turned into
   scan codes of set 1, with the repeat that PS/2 keyboards make themselves. Mice and tablets
   use their report descriptor, so relative and absolute pointers both work. Mass storage
   devices (bulk-only, SCSI) on xHCI and UHCI are handed to the kernel, which makes them disks. */

#define TICK_MS 8u         /* how often the reports are read */
#define PORT_CHECK_MS 250u /* how often the ports are looked at */
#define REPEAT_DELAY_MS 500u
#define REPEAT_MS 33u
#define DEVICE_LIMIT DRIVER_USB_DEVICE_LIMIT
#define CONFIG_LIMIT 512u
#define REPORT_DESCRIPTOR_LIMIT 1024u
#define HUB_PORTS 8u
#define BUS_LIMIT DRIVER_USB_BUSES /* UHCI controllers 0-3, xHCI 4-7, EHCI 8-11, as in the kernel */
#define ROOT_PORT_LIMIT 64u

enum
{
    KIND_OTHER,
    KIND_HUB,
    KIND_KEYBOARD,
    KIND_POINTER,
    KIND_STORAGE
};

typedef struct
{
    bool present;
    uint32_t offset; /* bits after the report ID */
    uint32_t size;
    int32_t minimum;
    int32_t maximum;
    bool relative;
} field_t;

typedef struct
{
    bool ids;   /* reports start with an ID byte */
    uint8_t id; /* the report with the fields below */
    field_t x, y, wheel;
    field_t buttons[3];
} layout_t;

typedef struct
{
    bool used;
    uint8_t bus;
    uint8_t port;     /* root port on its controller, from 0 */
    int8_t hub;       /* index of the hub it hangs on, -1 on a root port */
    uint8_t hub_port; /* 1-based */
    uint8_t address;
    uint8_t flags; /* DRIVER_USB_LOW_SPEED, _HIGH_SPEED, _SUPER_SPEED */
    uint8_t depth; /* hubs between it and the root port */
    uint32_t route;
    uint8_t max_packet;
    uint16_t vendor;
    uint16_t product;
    uint32_t class_code;
    uint8_t kind;
    uint8_t interface;
    uint32_t pipe;
    bool piped;
    char name[32];
    /* hubs */
    uint8_t hub_ports;
    /* mass storage */
    driver_usb_storage_t storage;
    /* keyboards */
    uint8_t last[8];
    /* pointers */
    layout_t layout;
    uint32_t buttons;
} device_t;

static device_t devices[DEVICE_LIMIT];
static uint32_t root_ports;
static bool addresses[BUS_LIMIT][128];

/* Requests */

static bool control(const device_t *device, uint8_t type, uint8_t request, uint16_t value,
                    uint16_t index, void *data, uint16_t length, uint32_t *moved)
{
    driver_usb_control_t transfer = {.bus = device->bus,
                                     .address = device->address,
                                     .flags = device->flags,
                                     .max_packet = device->max_packet,
                                     .length = length,
                                     .setup = {type, request, (uint8_t)value, (uint8_t)(value >> 8),
                                               (uint8_t)index, (uint8_t)(index >> 8),
                                               (uint8_t)length, (uint8_t)(length >> 8)},
                                     .buffer = (uint32_t)(uintptr_t)data};
    uint32_t result[4];
    if (app_api->driver_device(DRIVER_DEVICE_USB_CONTROL, (uint32_t)(uintptr_t)&transfer, 0,
                               result) != 0 ||
        result[1])
        return false;
    if (moved)
        *moved = result[0];
    return true;
}

static bool get_descriptor(const device_t *device, uint8_t type, uint8_t index, void *data,
                           uint16_t length, uint32_t *moved)
{
    return control(device, 0x80, 6, (uint16_t)(type << 8 | index), type == 3 ? 0x0409 : 0, data,
                   length, moved);
}

/* result[0]: status, [1]: bus, [2]: number on the bus from 1 */
static uint32_t port_action(uint32_t port, uint32_t action, uint32_t result[4])
{
    result[0] = result[1] = result[2] = 0;
    (void)app_api->driver_device(DRIVER_DEVICE_USB_PORT, port, action, result);
    return result[0];
}

static uint16_t le16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | bytes[1] << 8);
}

static char *append(char *target, const char *text)
{
    while (*text)
        *target++ = *text++;
    *target = '\0';
    return target;
}

static char *append_number(char *target, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + value % 10);
    while ((value /= 10) != 0);
    while (count)
        *target++ = digits[--count];
    *target = '\0';
    return target;
}

/* The product name from its string descriptor, in ASCII */
static void read_name(const device_t *device, uint8_t index, char *name, unsigned capacity)
{
    uint8_t text[64];
    uint32_t moved = 0;
    if (!index || !get_descriptor(device, 3, index, text, sizeof(text), &moved) || moved < 4)
        return;
    unsigned used = 0;
    for (uint32_t i = 2; i + 1 < moved && i < text[0] && used + 1 < capacity; i += 2)
        name[used++] = text[i] >= 32 && text[i] < 127 && !text[i + 1] ? (char)text[i] : '?';
    name[used] = '\0';
}

/* Addresses, one set for each controller */

static uint8_t new_address(uint8_t bus)
{
    for (uint8_t address = 1; address < 128; ++address)
        if (!addresses[bus][address])
        {
            addresses[bus][address] = true;
            return address;
        }
    return 0;
}

/* Publishing */

static void publish(void)
{
    static driver_usb_device_t list[DEVICE_LIMIT];
    uint32_t count = 0;
    for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
    {
        const device_t *d = &devices[i];
        if (!d->used)
            continue;
        driver_usb_device_t *entry = &list[count++];
        *entry = (driver_usb_device_t){.vendor = d->vendor,
                                       .product = d->product,
                                       .class_code = d->class_code,
                                       .bus = d->bus,
                                       .port = (uint8_t)(d->port + 1),
                                       .address = d->address,
                                       .hub_port = d->hub_port};
        for (unsigned k = 0; k < sizeof(entry->name) && d->name[k]; ++k)
            entry->name[k] = d->name[k];
    }
    (void)app_api->driver_publish(DRIVER_PUBLISH_USB, list, count * sizeof(list[0]));
}

static const char *kind_name(const device_t *d)
{
    switch (d->kind)
    {
    case KIND_HUB:
        return "hub";
    case KIND_KEYBOARD:
        return "keyboard";
    case KIND_POINTER:
        return d->layout.x.relative ? "mouse" : "tablet";
    case KIND_STORAGE:
        return "storage";
    default:
        return "device";
    }
}

static void say(const device_t *d, const char *what)
{
    char text[128];
    char *end = append(append(append(text, "USB: "), d->name), " (");
    end = append(append(append(end, kind_name(d)), ") "), what);
    end = append_number(append(end, " port "), d->port + 1u);
    if (d->hub >= 0)
        end = append_number(append(end, "."), d->hub_port);
    append(end, ".\n");
    app_api->print(text);
}

/* Removes a device and everything on it if it is a hub. */
static void remove_device(unsigned index)
{
    device_t *d = &devices[index];
    if (!d->used)
        return;
    for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
        if (devices[i].used && devices[i].hub == (int8_t)index)
            remove_device(i);
    if (d->piped)
        (void)app_api->driver_device(DRIVER_DEVICE_USB_PIPE_CLOSE, d->pipe, 0, (uint32_t[4]){0});
    (void)app_api->driver_device(DRIVER_DEVICE_USB_DETACH, d->bus, d->address, (uint32_t[4]){0});
    addresses[d->bus][d->address] = false;
    say(d, "removed from");
    d->used = false;
}

/* Report descriptors */

static void parse_report(const uint8_t *data, uint32_t size, layout_t *layout)
{
    uint32_t page = 0, report_size = 0, report_count = 0;
    int32_t minimum = 0, maximum = 0;
    uint32_t usages[16];
    uint32_t usage_count = 0, usage_min = 0, usage_max = 0;
    uint32_t offset = 0;
    uint8_t id = 0;
    bool found = false;
    *layout = (layout_t){0};
    for (uint32_t at = 0; at < size;)
    {
        uint8_t prefix = data[at++];
        if (prefix == 0xFE)
        {
            if (at + 1 < size)
                at += 2u + data[at];
            continue;
        }
        uint32_t length = prefix & 3u ? 1u << ((prefix & 3u) - 1u) : 0u;
        if (at + length > size)
            break;
        uint32_t value = 0;
        for (uint32_t i = 0; i < length; ++i)
            value |= (uint32_t)data[at + i] << (8 * i);
        int32_t signed_value = length == 1   ? (int8_t)value
                               : length == 2 ? (int16_t)value
                                             : (int32_t)value;
        at += length;
        uint32_t type = prefix >> 2 & 3u;
        uint32_t tag = prefix >> 4;
        if (type == 1) /* global */
        {
            if (tag == 0)
                page = value;
            else if (tag == 1)
                minimum = signed_value;
            else if (tag == 2)
                maximum = minimum >= 0 && length < 4 ? (int32_t)value : signed_value;
            else if (tag == 7)
                report_size = value;
            else if (tag == 8)
            {
                if (found && id != (uint8_t)value)
                    break; /* only the first report with a pointer counts */
                id = (uint8_t)value;
                layout->ids = true;
                offset = 0;
            }
            else if (tag == 9)
                report_count = value;
        }
        else if (type == 2) /* local */
        {
            if (tag == 0 && usage_count < 16)
                usages[usage_count++] = length == 4 ? value : (page << 16 | value);
            else if (tag == 1)
                usage_min = value;
            else if (tag == 2)
                usage_max = value;
        }
        else if (type == 0) /* main */
        {
            if (tag == 8) /* input */
            {
                bool constant = (value & 1u) != 0;
                bool relative = (value & 4u) != 0;
                for (uint32_t i = 0; i < report_count; ++i)
                {
                    uint32_t usage = i < usage_count              ? usages[i]
                                     : usage_count                ? usages[usage_count - 1]
                                     : usage_min + i <= usage_max ? (page << 16 | (usage_min + i))
                                                                  : 0;
                    if (!(usage >> 16))
                        usage |= page << 16;
                    field_t field = {.present = true,
                                     .offset = offset,
                                     .size = report_size,
                                     .minimum = minimum,
                                     .maximum = maximum,
                                     .relative = relative};
                    field_t *target = 0;
                    if (!constant && report_size <= 32)
                    {
                        if (usage == 0x10030u)
                            target = &layout->x;
                        else if (usage == 0x10031u)
                            target = &layout->y;
                        else if (usage == 0x10038u)
                            target = &layout->wheel;
                        else if (usage >> 16 == 9 && (usage & 0xFFFFu) >= 1 &&
                                 (usage & 0xFFFFu) <= 3)
                            target = &layout->buttons[(usage & 0xFFFFu) - 1];
                    }
                    if (target && !target->present)
                    {
                        *target = field;
                        if (target == &layout->x)
                        {
                            found = true;
                            layout->id = id;
                        }
                    }
                    offset += report_size;
                }
            }
            usage_count = 0;
            usage_min = usage_max = 0;
        }
    }
}

static int32_t field_value(const uint8_t *report, uint32_t length, const field_t *field)
{
    if (!field->present || field->offset + field->size > length * 8u || !field->size)
        return 0;
    uint32_t value = 0;
    for (uint32_t i = 0; i < field->size; ++i)
    {
        uint32_t bit = field->offset + i;
        value |= (uint32_t)(report[bit / 8u] >> (bit % 8u) & 1u) << i;
    }
    if (field->minimum < 0 && field->size < 32 && (value >> (field->size - 1)) & 1u)
        value |= ~0u << field->size;
    return (int32_t)value;
}

/* 0..65535 across the field's range, without 64-bit division */
static int32_t scaled(int32_t value, const field_t *field)
{
    if (field->maximum <= field->minimum)
        return 0;
    uint32_t range = (uint32_t)(field->maximum - field->minimum);
    uint32_t at = value < field->minimum ? 0u : (uint32_t)(value - field->minimum);
    if (at > range)
        at = range;
    while (range > 65535u)
    {
        range >>= 1;
        at >>= 1;
    }
    return (int32_t)(at * 65535u / range);
}

static int32_t clamp(int32_t value, int32_t limit)
{
    return value < -limit ? -limit : value > limit ? limit : value;
}

static void pointer_report(device_t *d, const uint8_t *data, uint32_t length)
{
    const layout_t *layout = &d->layout;
    if (layout->ids)
    {
        if (!length || data[0] != layout->id)
            return;
        ++data;
        --length;
    }
    driver_mouse_t mouse = {0};
    for (unsigned i = 0; i < 3; ++i)
        if (field_value(data, length, &layout->buttons[i]))
            mouse.buttons |= 1u << i;
    int32_t x = field_value(data, length, &layout->x);
    int32_t y = field_value(data, length, &layout->y);
    if (layout->x.relative)
    {
        mouse.x = clamp(x, DRIVER_MOUSE_STEP);
        mouse.y = clamp(y, DRIVER_MOUSE_STEP);
    }
    else
    {
        mouse.flags = DRIVER_MOUSE_ABSOLUTE;
        mouse.x = scaled(x, &layout->x);
        mouse.y = scaled(y, &layout->y);
    }
    /* A wheel turned away from the user scrolls up. */
    mouse.wheel = -clamp(field_value(data, length, &layout->wheel), 127);
    (void)app_api->driver_publish(DRIVER_PUBLISH_MOUSE, &mouse, sizeof(mouse));
}

/* Keyboards: HID usages to scan codes of set 1; 0x100 marks the E0 prefix */

static const uint16_t scan_codes[0x66] = {
    [0x04] = 0x1E,  [0x05] = 0x30,  [0x06] = 0x2E,  [0x07] = 0x20,  [0x08] = 0x12,  [0x09] = 0x21,
    [0x0A] = 0x22,  [0x0B] = 0x23,  [0x0C] = 0x17,  [0x0D] = 0x24,  [0x0E] = 0x25,  [0x0F] = 0x26,
    [0x10] = 0x32,  [0x11] = 0x31,  [0x12] = 0x18,  [0x13] = 0x19,  [0x14] = 0x10,  [0x15] = 0x13,
    [0x16] = 0x1F,  [0x17] = 0x14,  [0x18] = 0x16,  [0x19] = 0x2F,  [0x1A] = 0x11,  [0x1B] = 0x2D,
    [0x1C] = 0x15,  [0x1D] = 0x2C,  [0x1E] = 0x02,  [0x1F] = 0x03,  [0x20] = 0x04,  [0x21] = 0x05,
    [0x22] = 0x06,  [0x23] = 0x07,  [0x24] = 0x08,  [0x25] = 0x09,  [0x26] = 0x0A,  [0x27] = 0x0B,
    [0x28] = 0x1C,  [0x29] = 0x01,  [0x2A] = 0x0E,  [0x2B] = 0x0F,  [0x2C] = 0x39,  [0x2D] = 0x0C,
    [0x2E] = 0x0D,  [0x2F] = 0x1A,  [0x30] = 0x1B,  [0x31] = 0x2B,  [0x32] = 0x2B,  [0x33] = 0x27,
    [0x34] = 0x28,  [0x35] = 0x29,  [0x36] = 0x33,  [0x37] = 0x34,  [0x38] = 0x35,  [0x39] = 0x3A,
    [0x3A] = 0x3B,  [0x3B] = 0x3C,  [0x3C] = 0x3D,  [0x3D] = 0x3E,  [0x3E] = 0x3F,  [0x3F] = 0x40,
    [0x40] = 0x41,  [0x41] = 0x42,  [0x42] = 0x43,  [0x43] = 0x44,  [0x44] = 0x57,  [0x45] = 0x58,
    [0x47] = 0x46,  [0x49] = 0x152, [0x4A] = 0x147, [0x4B] = 0x149, [0x4C] = 0x153, [0x4D] = 0x14F,
    [0x4E] = 0x151, [0x4F] = 0x14D, [0x50] = 0x14B, [0x51] = 0x150, [0x52] = 0x148, [0x53] = 0x45,
    [0x54] = 0x135, [0x55] = 0x37,  [0x56] = 0x4A,  [0x57] = 0x4E,  [0x58] = 0x11C, [0x59] = 0x4F,
    [0x5A] = 0x50,  [0x5B] = 0x51,  [0x5C] = 0x4B,  [0x5D] = 0x4C,  [0x5E] = 0x4D,  [0x5F] = 0x47,
    [0x60] = 0x48,  [0x61] = 0x49,  [0x62] = 0x52,  [0x63] = 0x53,  [0x64] = 0x56,  [0x65] = 0x15D,
};

/* Left Ctrl, Shift, Alt, GUI, then the right ones */
static const uint16_t modifier_codes[8] = {0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C};

static uint8_t held_key; /* the usage that repeats, 0 for none */
static uint32_t repeat_at;

static void send_code(uint16_t code, bool release)
{
    uint8_t bytes[2];
    uint32_t count = 0;
    if (code & 0x100u)
        bytes[count++] = 0xE0;
    bytes[count++] = (uint8_t)(code | (release ? 0x80u : 0u));
    (void)app_api->driver_publish(DRIVER_PUBLISH_KEYS, bytes, count);
}

static bool listed(const uint8_t *report, uint8_t usage)
{
    for (unsigned i = 2; i < 8; ++i)
        if (report[i] == usage)
            return true;
    return false;
}

static void keyboard_report(device_t *d, const uint8_t *report, uint32_t length)
{
    if (length < 8 || report[2] == 0x01) /* too many keys at once */
        return;
    uint8_t changed = report[0] ^ d->last[0];
    for (unsigned bit = 0; bit < 8; ++bit)
        if (changed & (1u << bit))
            send_code(modifier_codes[bit], !(report[0] & (1u << bit)));
    for (unsigned i = 2; i < 8; ++i)
    {
        uint8_t usage = d->last[i];
        if (usage >= 4 && usage < 0x66 && scan_codes[usage] && !listed(report, usage))
        {
            send_code(scan_codes[usage], true);
            if (held_key == usage)
                held_key = 0;
        }
    }
    for (unsigned i = 2; i < 8; ++i)
    {
        uint8_t usage = report[i];
        if (usage >= 4 && usage < 0x66 && scan_codes[usage] && !listed(d->last, usage))
        {
            send_code(scan_codes[usage], false);
            held_key = usage;
            repeat_at = app_api->milliseconds() + REPEAT_DELAY_MS;
        }
    }
    for (unsigned i = 0; i < 8; ++i)
        d->last[i] = report[i];
}

static void repeat_keys(void)
{
    if (held_key && (int32_t)(app_api->milliseconds() - repeat_at) >= 0)
    {
        send_code(scan_codes[held_key], false);
        repeat_at = app_api->milliseconds() + REPEAT_MS;
    }
}

/* Enumeration */

static device_t *free_slot(int *index)
{
    for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
        if (!devices[i].used)
        {
            *index = (int)i;
            return &devices[i];
        }
    return 0;
}

static bool open_pipe(device_t *d, uint8_t endpoint, uint16_t max_packet, uint8_t interval)
{
    driver_usb_pipe_t pipe = {
        .bus = d->bus,
        .address = d->address,
        .endpoint = endpoint,
        .flags = d->flags,
        .max_packet = max_packet > DRIVER_USB_REPORT_LIMIT ? DRIVER_USB_REPORT_LIMIT : max_packet,
        .interval = interval};
    uint32_t result[4];
    if (app_api->driver_device(DRIVER_DEVICE_USB_PIPE_OPEN, (uint32_t)(uintptr_t)&pipe, 0,
                               result) != 0)
        return false;
    d->pipe = result[0];
    d->piped = true;
    return true;
}

/* Reads the configuration, picks the first interface this driver serves and sets it up. */
static void configure(device_t *d)
{
    static uint8_t config[CONFIG_LIMIT];
    uint32_t moved = 0;
    if (!get_descriptor(d, 2, 0, config, 9, &moved) || moved < 9)
        return;
    uint16_t total = le16(config + 2);
    if (total > CONFIG_LIMIT)
        total = CONFIG_LIMIT;
    if (!get_descriptor(d, 2, 0, config, total, &moved) || moved < 9)
        return;
    if (!control(d, 0x00, 9, config[5], 0, 0, 0, 0)) /* SET_CONFIGURATION */
        return;
    uint32_t interface_class = 0;
    uint8_t interface = 0;
    uint16_t report_length = 0;
    bool chosen = false;
    for (uint32_t at = 0; at + 2 <= moved && config[at] >= 2 && at + config[at] <= moved;
         at += config[at])
    {
        const uint8_t *descriptor = config + at;
        if (descriptor[1] == 4 && descriptor[0] >= 9) /* interface */
        {
            if (chosen)
                break;
            interface = descriptor[2];
            interface_class =
                (uint32_t)descriptor[5] << 16 | (uint32_t)descriptor[6] << 8 | descriptor[7];
            report_length = 0;
            d->storage = (driver_usb_storage_t){0};
        }
        else if (descriptor[1] == 5 && descriptor[0] >= 7 && (descriptor[3] & 3u) == 2u &&
                 interface_class == 0x080650u) /* bulk endpoints of SCSI mass storage */
        {
            uint16_t max_packet = le16(descriptor + 4) & 0x7FFu;
            if (descriptor[2] & 0x80u)
            {
                d->storage.endpoint_in = descriptor[2] & 15u;
                d->storage.max_in = max_packet;
            }
            else
            {
                d->storage.endpoint_out = descriptor[2] & 15u;
                d->storage.max_out = max_packet;
            }
            if (d->storage.endpoint_in && d->storage.endpoint_out)
            {
                d->class_code = interface_class;
                d->interface = interface;
                d->kind = KIND_STORAGE;
                d->storage.bus = d->bus;
                d->storage.address = d->address;
                d->storage.interface = interface;
                d->storage.flags = d->flags;
                chosen = true;
            }
        }
        else if (descriptor[1] == 0x21 && descriptor[0] >= 9) /* HID */
            report_length = le16(descriptor + 7);
        else if (descriptor[1] == 5 && descriptor[0] >= 7 && (descriptor[2] & 0x80u) &&
                 (descriptor[3] & 3u) == 3u &&
                 (interface_class >> 16 == 3 || interface_class >> 16 == 9))
        {
            d->class_code = interface_class;
            d->interface = interface;
            chosen = true;
            uint8_t endpoint = descriptor[2] & 15u;
            uint16_t max_packet = le16(descriptor + 4) & 0x7FFu;
            if (interface_class >> 16 == 9)
            {
                d->kind = KIND_HUB;
                continue;
            }
            if (interface_class == 0x030101u)
            {
                (void)control(d, 0x21, 0x0B, 0, interface, 0, 0, 0); /* SET_PROTOCOL boot */
                (void)control(d, 0x21, 0x0A, 0, interface, 0, 0, 0); /* SET_IDLE: only changes */
                if (open_pipe(d, endpoint, max_packet, descriptor[6]))
                    d->kind = KIND_KEYBOARD;
                continue;
            }
            static uint8_t report[REPORT_DESCRIPTOR_LIMIT];
            uint16_t length =
                report_length && report_length <= sizeof(report) ? report_length : 256;
            uint32_t got = 0;
            if (interface_class >> 8 == 0x0301u)
                (void)control(d, 0x21, 0x0B, 1, interface, 0, 0, 0); /* SET_PROTOCOL report */
            if (control(d, 0x81, 6, 0x2200, interface, report, length, &got))
                parse_report(report, got, &d->layout);
            if (d->layout.x.present && d->layout.y.present &&
                open_pipe(d, endpoint, max_packet, descriptor[6]))
                d->kind = KIND_POINTER;
        }
    }
    if (!d->class_code)
        d->class_code = (uint32_t)config[0] ? interface_class : 0;
}

static void setup_hub(device_t *d)
{
    uint8_t descriptor[16];
    uint32_t moved = 0;
    if (!control(d, 0xA0, 6, 0x2900, 0, descriptor, sizeof(descriptor), &moved) || moved < 7)
    {
        d->kind = KIND_OTHER;
        return;
    }
    d->hub_ports = descriptor[2] > HUB_PORTS ? HUB_PORTS : descriptor[2];
    /* xHCI wants to know a hub before the devices on it: ports and TT think time */
    uint32_t think = descriptor[3] >> 5 & 3u;
    (void)app_api->driver_device(DRIVER_DEVICE_USB_HUB, d->bus,
                                 d->address | (uint32_t)descriptor[2] << 8 | think << 16,
                                 (uint32_t[4]){0});
    for (uint8_t port = 1; port <= d->hub_ports; ++port)
        (void)control(d, 0x23, 3, 8, port, 0, 0, 0); /* SET_FEATURE PORT_POWER */
    app_api->sleep(descriptor[5] * 2u + 20u);
}

/* Hands a mass storage device to the kernel, which mounts its volumes. */
static void add_storage(const device_t *d)
{
    uint32_t result[4] = {0};
    int32_t error = app_api->driver_device(DRIVER_DEVICE_USB_STORAGE, (uint32_t)(uintptr_t)&d->storage, 0, result);
    char text[96];
    if (error)
    {
        char *end = append(text, "USB: ");
        end = append(append(end, d->name), error == -3 ? ": no medium, or it does not answer.\n"
                                           : error == -12 ? ": too many USB disks.\n"
                                                          : ": not a disk SYtem can use.\n");
        app_api->print(text);
        return;
    }
    char *end = append_number(append(text, "USB: disk "), result[0]);
    end = append_number(append(end, ", "), result[2] / 2048u);
    end = append(end, " MiB");
    if (result[1])
    {
        end = append(end, ", volume ");
        *end++ = (char)result[1];
        *end++ = ':';
        *end = '\0';
    }
    append(end, ".\n");
    app_api->print(text);
}

/* Gives the device at address 0 its own address and sets it up. parent is the hub it hangs
   on, or 0. */
static void enumerate(uint8_t bus, uint8_t port, int8_t hub, uint8_t hub_port, uint8_t flags)
{
    int index;
    device_t *d = free_slot(&index);
    if (!d)
        return;
    const device_t *parent = hub >= 0 ? &devices[hub] : 0;
    *d = (device_t){.bus = bus,
                    .port = port,
                    .hub = hub,
                    .hub_port = hub_port,
                    .flags = flags,
                    .max_packet = 8};
    if (parent)
    {
        d->depth = (uint8_t)(parent->depth + 1u);
        d->route = parent->route | (uint32_t)(hub_port > 15 ? 15 : hub_port) << (4u * parent->depth);
    }
    driver_usb_attach_t attach = {.bus = bus,
                                  .root_port = (uint8_t)(port + 1u),
                                  .flags = flags,
                                  .hub_address = parent ? parent->address : 0,
                                  .hub_port = hub_port,
                                  .route = d->route};
    if (d->depth > 5 ||
        app_api->driver_device(DRIVER_DEVICE_USB_ATTACH, (uint32_t)(uintptr_t)&attach, 0, (uint32_t[4]){0}) != 0)
        return;
    uint8_t descriptor[18];
    uint32_t moved = 0;
    if (!get_descriptor(d, 1, 0, descriptor, 8, &moved) || moved < 8)
    {
        (void)app_api->driver_device(DRIVER_DEVICE_USB_DETACH, bus, 0, (uint32_t[4]){0});
        return;
    }
    uint8_t max = descriptor[7];
    d->max_packet = max == 16 || max == 32 || max == 64 ? max : 8;
    uint8_t address = new_address(bus);
    if (!address || !control(d, 0x00, 5, address, 0, 0, 0, 0)) /* SET_ADDRESS */
    {
        if (address)
            addresses[bus][address] = false;
        (void)app_api->driver_device(DRIVER_DEVICE_USB_DETACH, bus, 0, (uint32_t[4]){0});
        return;
    }
    d->address = address;
    d->used = true;
    app_api->sleep(5);
    if (!get_descriptor(d, 1, 0, descriptor, 18, &moved) || moved < 18)
    {
        remove_device((unsigned)index);
        return;
    }
    d->vendor = le16(descriptor + 8);
    d->product = le16(descriptor + 10);
    d->class_code = (uint32_t)descriptor[4] << 16 | (uint32_t)descriptor[5] << 8 | descriptor[6];
    append(d->name, "USB device");
    read_name(d, descriptor[15], d->name, sizeof(d->name));
    configure(d);
    if (d->kind == KIND_HUB)
        setup_hub(d);
    say(d, "on");
    publish();
    if (d->kind == KIND_STORAGE)
        add_storage(d);
}

static bool device_on(uint8_t bus, uint8_t port, int8_t hub, uint8_t hub_port, unsigned *index)
{
    for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
        if (devices[i].used && devices[i].bus == bus && devices[i].port == port &&
            devices[i].hub == hub && (hub < 0 || devices[i].hub_port == hub_port))
        {
            *index = i;
            return true;
        }
    return false;
}

static uint8_t speed_flags(uint32_t status)
{
    return status & DRIVER_USB_STATUS_LOW_SPEED     ? DRIVER_USB_LOW_SPEED
           : status & DRIVER_USB_STATUS_HIGH_SPEED  ? DRIVER_USB_HIGH_SPEED
           : status & DRIVER_USB_STATUS_SUPER_SPEED ? DRIVER_USB_SUPER_SPEED
                                                    : 0;
}

static void check_root_ports(void)
{
    for (uint32_t number = 0; number < root_ports; ++number)
    {
        uint32_t result[4];
        uint32_t status = port_action(number, DRIVER_USB_PORT_STATUS, result);
        if (result[1] >= BUS_LIMIT || !result[2] || result[2] > 128u)
            continue;
        uint8_t bus = (uint8_t)result[1];
        uint8_t port = (uint8_t)(result[2] - 1u);
        unsigned index;
        bool known = device_on(bus, port, -1, 0, &index);
        if (status & DRIVER_USB_STATUS_CHANGED)
            (void)port_action(number, DRIVER_USB_PORT_CLEAR, result);
        if (known &&
            (!(status & DRIVER_USB_STATUS_CONNECTED) || (status & DRIVER_USB_STATUS_CHANGED)))
        {
            remove_device(index);
            publish();
            known = false;
        }
        if (!known && (status & DRIVER_USB_STATUS_CONNECTED))
        {
            status = port_action(number, DRIVER_USB_PORT_RESET, result);
            if (status & DRIVER_USB_STATUS_ENABLED)
                enumerate(bus, port, -1, 0, speed_flags(status));
        }
    }
}

static void check_hub(unsigned hub_index)
{
    device_t *hub = &devices[hub_index];
    for (uint8_t port = 1; port <= hub->hub_ports; ++port)
    {
        uint8_t state[4];
        uint32_t moved = 0;
        if (!control(hub, 0xA3, 0, 0, port, state, 4, &moved) || moved < 4)
            continue;
        uint16_t status = le16(state);
        uint16_t change = le16(state + 2);
        unsigned index;
        bool known = device_on(hub->bus, hub->port, (int8_t)hub_index, port, &index);
        if (change & 1u)
            (void)control(hub, 0x23, 1, 16, port, 0, 0, 0); /* CLEAR_FEATURE C_PORT_CONNECTION */
        if (known && (!(status & 1u) || (change & 1u)))
        {
            remove_device(index);
            publish();
            known = false;
        }
        if (known || !(status & 1u))
            continue;
        (void)control(hub, 0x23, 3, 4, port, 0, 0, 0); /* SET_FEATURE PORT_RESET */
        for (unsigned attempt = 0; attempt < 10; ++attempt)
        {
            app_api->sleep(10);
            if (control(hub, 0xA3, 0, 0, port, state, 4, &moved) && moved >= 4 &&
                (le16(state + 2) & 0x10u))
                break;
        }
        (void)control(hub, 0x23, 1, 20, port, 0, 0, 0); /* CLEAR_FEATURE C_PORT_RESET */
        app_api->sleep(10);
        status = le16(state);
        if (status & 2u)
            enumerate(hub->bus, hub->port, (int8_t)hub_index, port,
                      status & 0x200u   ? DRIVER_USB_LOW_SPEED
                      : status & 0x400u ? DRIVER_USB_HIGH_SPEED
                                        : 0);
    }
}

static void read_reports(void)
{
    for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
    {
        device_t *d = &devices[i];
        if (!d->used || !d->piped)
            continue;
        uint8_t report[DRIVER_USB_REPORT_LIMIT];
        uint32_t result[4];
        if (app_api->driver_device(DRIVER_DEVICE_USB_PIPE_READ, d->pipe,
                                   (uint32_t)(uintptr_t)report, result) != 0 ||
            !result[0] || result[1])
            continue;
        if (d->kind == KIND_KEYBOARD)
            keyboard_report(d, report, result[0]);
        else if (d->kind == KIND_POINTER)
            pointer_report(d, report, result[0]);
    }
}

static bool refused(uint32_t request, const void *a)
{
    uint32_t result[4] = {0, 0, 0, 0};
    return app_api->driver_device(request, (uint32_t)(uintptr_t)a, 0, result) != 0;
}

/* driver start usb selftest: the kernel refuses bulk transfers and disks it cannot keep safe,
   on UHCI (bus 0) and xHCI (bus 4) alike. */
static bool selftest(void)
{
    static uint8_t data[64];
    bool all = true;
    for (uint8_t bus = 0; bus <= 4; bus = (uint8_t)(bus + 4))
    {
        driver_usb_bulk_t good = {.bus = bus, .address = 1, .endpoint = 0x81, .max_packet = 64, .length = 64,
                                  .buffer = (uint32_t)(uintptr_t)data};
        driver_usb_bulk_t bad[] = {good, good, good, good, good, good};
        bad[0].buffer = 0xC0100000u;                  /* kernel memory */
        bad[1].length = DRIVER_USB_BULK_LIMIT + 1u;   /* too long */
        bad[2].length = 0;
        bad[3].address = 0;                           /* the address of a device not set up yet */
        bad[4].endpoint = 0x80;                       /* the control endpoint */
        bad[5].bus = DRIVER_USB_BUSES;                /* no such bus */
        for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
            all = refused(DRIVER_DEVICE_USB_BULK, &bad[i]) && all;
        driver_usb_storage_t disk = {.bus = bus, .address = 1, .endpoint_in = 1, .endpoint_out = 2,
                                     .max_in = 64, .max_out = 64, .flags = DRIVER_USB_LOW_SPEED};
        all = refused(DRIVER_DEVICE_USB_STORAGE, &disk) && all; /* low speed has no bulk */
        disk.flags = 0;
        disk.endpoint_in = 16;
        all = refused(DRIVER_DEVICE_USB_STORAGE, &disk) && all;
        all = refused(DRIVER_DEVICE_USB_STORAGE, (const void *)(uintptr_t)0xC0100000u) && all;
    }
    driver_usb_bulk_t slow = {.bus = 0, .address = 1, .endpoint = 0x81, .flags = DRIVER_USB_LOW_SPEED,
                              .max_packet = 8, .length = 8, .buffer = (uint32_t)(uintptr_t)data};
    return refused(DRIVER_DEVICE_USB_BULK, &slow) && all;
}

int main(int argc, char **argv)
{
    uint32_t result[4];
    if (app_api->driver_device(DRIVER_DEVICE_USB_INFO, 0, 0, result) != 0)
    {
        app_api->print("USB: this driver needs ROLE=USB in DRIVERS.CFG.\n");
        return 1;
    }
    if (argc > 1 && argv[1][0] == 's' && argv[1][1] == 'e' && argv[1][2] == 'l' && argv[1][3] == 'f')
        app_api->print(selftest() ? "USB: dangerous requests are refused.\n"
                                  : "USB: FAIL a dangerous request was allowed.\n");
    root_ports = result[0];
    if (root_ports > ROOT_PORT_LIMIT)
        root_ports = ROOT_PORT_LIMIT;
    publish();
    uint32_t checked = app_api->milliseconds() - PORT_CHECK_MS;
    for (;;)
    {
        uint32_t now = app_api->milliseconds();
        if (now - checked >= PORT_CHECK_MS)
        {
            checked = now;
            check_root_ports();
            for (unsigned i = 0; i < DEVICE_LIMIT; ++i)
                if (devices[i].used && devices[i].kind == KIND_HUB)
                    check_hub(i);
        }
        read_reports();
        repeat_keys();
        app_api->sleep(TICK_MS);
    }
}
