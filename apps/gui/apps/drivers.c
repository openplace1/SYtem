#include "ui.h"

/* /GUI/Apps/Drivers.bin: the drivers of /Drivers/DRIVERS.CFG with their state, and the devices
   of the computer. Drivers start, stop and restart here, and Start with the system writes
   MANUAL into their line of DRIVERS.CFG or takes it out. The kernel lets this program, and the
   driver command typed at the system shell prompt, do that; its file is protected like Setup's
   and it takes input only from the compositor, so it acts only on what the user chooses. It
   cannot end other processes: only the drivers' own. */

#define TICK_MS 250u
#define REFRESH_MS 1000u
#define HEADER_HEIGHT 22
#define TOP 40
#define BOTTOM_ROW (-(UI_STATUS_HEIGHT + 8 + UI_ROW))
#define MAX_DRIVERS 16
#define MAX_DEVICES 48

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Drivers",
    .keys = "bcpgld",
    .colors = {0x24292Fu, 0x57606Au, 0xD0D7DEu, 0x3FB950u, 0x8C959Fu, 0x1F6FEBu},
    .pixels =
        {
            "                                ", "                                ",
            "         p  p  p  p  p  p       ", "         p  p  p  p  p  p       ",
            "         p  p  p  p  p  p       ", "      bbbbbbbbbbbbbbbbbbbbbb    ",
            "      bccccccccccccccccccccb    ", "   pppbccccccccccccccccccccbppp ",
            "      bccllllllllllllllllccb    ", "      bcclccccccccccccccl ccb   ",
            "   pppbcclccddddddddddcclccbppp ", "      bcclccddddddddddcclccb    ",
            "      bcclccddddddddddcclccb    ", "   pppbcclccddddddddddcclccbppp ",
            "      bcclccddddddddddcclccb    ", "      bcclccddddddddddcclccb    ",
            "   pppbcclccddddddddddcclccbppp ", "      bcclccddddddddddcclccb    ",
            "      bcclccccccccccccccclccb   ", "   pppbccllllllllllllllllccbppp ",
            "      bccccccccccccccccccccb    ", "      bcccccccccccccccccgggb    ",
            "   pppbcccccccccccccccccgggbppp ", "      bbbbbbbbbbbbbbbbbbbbbb    ",
            "         p  p  p  p  p  p       ", "         p  p  p  p  p  p       ",
            "         p  p  p  p  p  p       ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
        },
};

static driver_info_t drivers[MAX_DRIVERS];
static int driver_count;
static device_info_t devices[MAX_DEVICES];
static int device_count;
static char selected_name[DRIVER_NAME_CAPACITY];
static uint32_t refreshed_ms;
static bool refresh_soon = true;

static ui_widget_t widgets[20];
static ui_widget_t *tabs;
static ui_widget_t *driver_header;
static ui_widget_t *driver_list;
static ui_widget_t *device_header;
static ui_widget_t *device_list;
static ui_widget_t *start_button;
static ui_widget_t *stop_button;
static ui_widget_t *restart_button;
static ui_widget_t *auto_check;
static ui_widget_t *status;
static char status_text[96];

static gui_menu_item_t driver_items[] = {{"Start", 0},
                                         {"Stop", 0},
                                         {"Restart", 0},
                                         {"Autostart", MENU_SEPARATOR},
                                         {"Properties\tEnter", MENU_SEPARATOR}};

/* Text */

static char *append_hex(char *out, uint32_t value, int digits)
{
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
        *out++ = "0123456789ABCDEF"[value >> shift & 15u];
    *out = '\0';
    return out;
}

static const char *state_name(const driver_info_t *info)
{
    switch (info->state)
    {
    case DRIVER_RUNNING:
        return "Running";
    case DRIVER_RESTARTING:
        return "Restarting";
    case DRIVER_FAILED:
        return "Failed";
    default:
        return "Stopped";
    }
}

static const char *role_name(uint32_t role)
{
    switch (role)
    {
    case DRIVER_ROLE_CLOCK:
        return "Clock";
    case DRIVER_ROLE_INPUT:
        return "Keyboard and mouse";
    case DRIVER_ROLE_NETWORK:
        return "Network";
    case DRIVER_ROLE_CD:
        return "CD drives";
    case DRIVER_ROLE_USB:
        return "USB devices";
    case DRIVER_ROLE_SOUND:
        return "Sound";
    case DRIVER_ROLE_DISPLAY:
        return "Display";
    default:
        return "Other";
    }
}

/* Why the last run of a driver ended, or "" */
static const char *end_text(const driver_info_t *info, char *out)
{
    out[0] = '\0';
    if (info->pid || (info->state == DRIVER_STOPPED && !info->end_reason))
        return out;
    if (info->end_reason == PROCESS_END_FAULT)
    {
        char *end = text_append_number(text_append(out, "Fault "), info->end_vector);
        append_hex(text_append(end, " at "), info->end_address, 8);
    }
    else if (info->end_reason == PROCESS_END_MEMORY)
        text_append(out, "Out of memory");
    else if (info->end_reason == PROCESS_END_STACK)
        text_append(out, "Stack overflow");
    else if (info->end_reason == PROCESS_END_KILLED)
        text_append(out, "Stopped");
    else if (info->end_reason == PROCESS_END_EXIT)
        text_append_number(text_append(out, "Exited with "), (uint32_t)info->end_code);
    return out;
}

static char *append_resources(char *out, const driver_info_t *info)
{
    char *start = out;
    for (uint32_t i = 0; i < info->port_ranges; ++i)
    {
        out = text_append(out, i ? "," : "Ports ");
        out = append_hex(out, info->ports[i][0], 2 + 2 * (info->ports[i][0] > 0xFF));
        if (info->ports[i][1] != info->ports[i][0])
            out = append_hex(text_append(out, "-"), info->ports[i][1],
                             2 + 2 * (info->ports[i][1] > 0xFF));
    }
    bool first = true;
    for (uint32_t irq = 0; irq < 16; ++irq)
        if (info->irqs & (1u << irq))
        {
            out = text_append(out, first ? (out != start ? "  IRQ " : "IRQ ") : ",");
            out = text_append_number(out, irq);
            first = false;
        }
    if (info->pci_vendor)
    {
        out = text_append(out, out != start ? "  PCI " : "PCI ");
        out =
            append_hex(text_append(append_hex(out, info->pci_vendor, 4), ":"), info->pci_device, 4);
    }
    if (out == start)
        out = text_append(out, "None");
    return out;
}

/* Names of devices: the usual vendors and classes, numbers for the others */

static const char *vendor_name(uint16_t vendor)
{
    static const struct
    {
        uint16_t id;
        const char *name;
    } vendors[] = {
        {0x8086, "Intel"},  {0x1022, "AMD"},     {0x1234, "QEMU"},   {0x1B36, "Red Hat"},
        {0x1AF4, "Virtio"}, {0x10EC, "Realtek"}, {0x15AD, "VMware"}, {0x80EE, "VirtualBox"},
        {0x10DE, "NVIDIA"}, {0x1002, "ATI"},     {0x106B, "Apple"},  {0x14E4, "Broadcom"},
        {0x1106, "VIA"},    {0x1039, "SiS"},     {0x0627, "QEMU"},   {0x046D, "Logitech"}};
    for (unsigned i = 0; i < sizeof(vendors) / sizeof(vendors[0]); ++i)
        if (vendors[i].id == vendor)
            return vendors[i].name;
    return 0;
}

static const char *pci_class_name(uint32_t code)
{
    static const struct
    {
        uint32_t code;
        uint32_t mask;
        const char *name;
    } classes[] = {
        {0x010100, 0xFFFF00, "IDE controller"},
        {0x010600, 0xFFFF00, "SATA controller"},
        {0x010000, 0xFF0000, "Storage controller"},
        {0x020000, 0xFFFF00, "Ethernet controller"},
        {0x020000, 0xFF0000, "Network controller"},
        {0x030000, 0xFF0000, "Display adapter"},
        {0x040100, 0xFFFF00, "Audio device"},
        {0x040300, 0xFFFF00, "Audio device"},
        {0x040000, 0xFF0000, "Multimedia device"},
        {0x050000, 0xFF0000, "Memory controller"},
        {0x060000, 0xFFFF00, "Host bridge"},
        {0x060100, 0xFFFF00, "ISA bridge"},
        {0x060400, 0xFFFF00, "PCI bridge"},
        {0x060000, 0xFF0000, "Bridge"},
        {0x070000, 0xFF0000, "Communication controller"},
        {0x080000, 0xFF0000, "System device"},
        {0x0C0300, 0xFFFFFF, "USB controller (UHCI)"},
        {0x0C0310, 0xFFFFFF, "USB controller (OHCI)"},
        {0x0C0320, 0xFFFFFF, "USB controller (EHCI)"},
        {0x0C0330, 0xFFFFFF, "USB controller (xHCI)"},
        {0x0C0500, 0xFFFF00, "SMBus controller"},
        {0x0C0000, 0xFF0000, "Serial bus controller"},
    };
    for (unsigned i = 0; i < sizeof(classes) / sizeof(classes[0]); ++i)
        if ((code & classes[i].mask) == classes[i].code)
            return classes[i].name;
    return "Device";
}

static const char *usb_class_name(uint32_t code)
{
    switch (code >> 16)
    {
    case 0x03:
        return (code & 0xFF) == 1   ? "USB keyboard"
               : (code & 0xFF) == 2 ? "USB mouse"
                                    : "USB input device";
    case 0x08:
        return "USB storage";
    case 0x09:
        return "USB hub";
    default:
        return "USB device";
    }
}

static char *device_name(const device_info_t *d, char *out, unsigned capacity)
{
    if (d->kind == DEVICE_DISK || d->kind == DEVICE_CD)
    {
        const char *what = d->name[0] ? d->name : d->kind == DEVICE_CD ? "CD drive" : "Disk";
        text_copy(out, what, capacity);
        return out;
    }
    const char *vendor = vendor_name(d->vendor);
    const char *kind = d->kind == DEVICE_USB
                           ? (d->name[0] ? d->name : usb_class_name(d->class_code))
                           : pci_class_name(d->class_code);
    out[0] = '\0';
    char *end = out;
    if (vendor && d->kind == DEVICE_PCI)
        end = text_append(text_append(end, vendor), " ");
    text_append(end, kind);
    return out;
}

static const char *device_kind(const device_info_t *d)
{
    return d->kind == DEVICE_PCI    ? "PCI"
           : d->kind == DEVICE_DISK ? "Disk"
           : d->kind == DEVICE_CD   ? "CD"
                                    : "USB";
}

static char *device_place(const device_info_t *d, char *out)
{
    if (d->kind == DEVICE_PCI)
    {
        char *end = append_hex(out, d->bus, 2);
        end = append_hex(text_append(end, ":"), d->slot, 2);
        return text_append_number(text_append(end, "."), d->function);
    }
    if (d->kind == DEVICE_USB)
    {
        char *end = text_append_number(text_append(out, "Port "), d->slot);
        if (d->sectors)
            end = text_append_number(text_append(end, "."), d->sectors);
        return text_append_number(text_append(end, ", address "), d->function);
    }
    return text_append(text_append(out, d->bus ? "Secondary" : "Primary"),
                       d->slot ? " slave" : " master");
}

static char *device_ids(const device_info_t *d, char *out)
{
    if (d->kind == DEVICE_DISK || d->kind == DEVICE_CD)
    {
        if (!d->sectors)
            return text_append(out, d->kind == DEVICE_CD ? "No disc" : "");
        return text_append(text_append_number(out, d->sectors / 2048u), " MiB");
    }
    return append_hex(text_append(append_hex(out, d->vendor, 4), ":"), d->device, 4);
}

/* State */

static const driver_info_t *selected(void)
{
    for (int i = 0; i < driver_count; ++i)
        if (text_same(drivers[i].name, selected_name))
            return &drivers[i];
    return 0;
}

static void set_status(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_refresh(status);
}

static void update_controls(void)
{
    const driver_info_t *info = selected();
    bool running = info && info->pid;
    bool waiting = info && info->state == DRIVER_RESTARTING;
    ui_enable(start_button, info && !running && !waiting);
    ui_enable(stop_button, running || waiting);
    ui_enable(restart_button, info != 0);
    ui_enable(auto_check, info != 0);
    if (info && auto_check->value != !info->manual)
        ui_set_value(auto_check, !info->manual);
    driver_items[0].flags = (uint8_t)(start_button->flags & UI_DISABLED ? MENU_DISABLED : 0);
    driver_items[1].flags = (uint8_t)(stop_button->flags & UI_DISABLED ? MENU_DISABLED : 0);
    driver_items[2].flags = (uint8_t)(info ? 0 : MENU_DISABLED);
    driver_items[3].flags = (uint8_t)(MENU_SEPARATOR | (info ? 0 : MENU_DISABLED) |
                                      (info && !info->manual ? MENU_CHECKED : 0));
    driver_items[4].flags = (uint8_t)(MENU_SEPARATOR | (info ? 0 : MENU_DISABLED));
}

static void refresh(void)
{
    driver_count = 0;
    while (driver_count < MAX_DRIVERS &&
           app_api->driver_info((uint32_t)driver_count, &drivers[driver_count]))
        ++driver_count;
    device_count = 0;
    if (app_api->version >= 12)
        while (device_count < MAX_DEVICES &&
               app_api->device_info((uint32_t)device_count, &devices[device_count]))
            ++device_count;
    driver_list->value = -1;
    for (int i = 0; i < driver_count; ++i)
        if (text_same(drivers[i].name, selected_name))
            driver_list->value = i;
    if (driver_list->value < 0 && driver_count)
    {
        driver_list->value = 0;
        text_copy(selected_name, drivers[0].name, sizeof(selected_name));
    }
    ui_set_items(driver_list, 0, driver_count);
    if (device_list->value >= device_count)
        device_list->value = device_count - 1;
    ui_set_items(device_list, 0, device_count);
    update_controls();
    refreshed_ms = app_api->milliseconds();
    refresh_soon = false;
}

/* Actions */

static void report(const char *name, int32_t result, const char *done)
{
    char text[96];
    char *end = text_append(text_append(text, "Driver "), name);
    if (result >= 0)
        text_append(end, done);
    else if (result == PROCESS_DENIED)
        text_copy(text, "Permission denied: open Drivers from the Start menu.", sizeof(text));
    else if (result == PROCESS_BUSY)
        text_append(end, " is already running.");
    else if (result == PROCESS_NO_SUCH)
        text_append(end, " is not running.");
    else if (result == PROCESS_INVALID)
        text_copy(text, "Cannot change /Drivers/DRIVERS.CFG.", sizeof(text));
    else
        text_append(end, " cannot start; type driver in the Terminal for details.");
    set_status(text);
    refresh_soon = true;
}

/* Without the input driver the kernel drives the keyboard and the mouse itself; without the
   clock or the network driver, their programs stop working until it starts again. */
static bool stop_allowed(const driver_info_t *info, bool restart)
{
    if (restart || info->role == DRIVER_ROLE_NONE)
        return true;
    char text[160];
    char *end = text_append(text_append(text, "Stop "), info->name);
    if (info->role == DRIVER_ROLE_INPUT)
        text_append(end, "? The kernel takes over the keyboard and the mouse; the mouse wheel and "
                         "absolute pointing stop until the driver starts again.");
    else if (info->role == DRIVER_ROLE_NETWORK)
        text_append(end, "? Programs lose the network until the driver starts again.");
    else if (info->role == DRIVER_ROLE_CD)
        text_append(end, "? The /CD folder goes away until the driver starts again.");
    else if (info->role == DRIVER_ROLE_USB)
        text_append(end, "? USB keyboards and mice stop working until the driver starts again.");
    else if (info->role == DRIVER_ROLE_SOUND)
        text_append(end, "? Programs go silent until the driver starts again.");
    else if (info->role == DRIVER_ROLE_DISPLAY)
        text_append(end, "? The picture stays; the backlight keeps its level until the driver starts again.");
    else
        text_append(end, "? The kernel reads the clock chip itself meanwhile.");
    return gui_confirm("Stop driver", text);
}

static void control(uint32_t action)
{
    const driver_info_t *info = selected();
    if (!info)
    {
        set_status("Select a driver first.");
        return;
    }
    char name[DRIVER_NAME_CAPACITY];
    text_copy(name, info->name, sizeof(name));
    if (action == DRIVER_STOP && !stop_allowed(info, false))
        return;
    int32_t result = app_api->driver_control(name, action, action == DRIVER_START ? info->args : 0);
    if (action == DRIVER_START && result > 0)
    {
        char done[40];
        text_append(text_append_number(text_append(done, " started as process "), (uint32_t)result),
                    ".");
        report(name, result, done);
    }
    else
        report(name, result,
               action == DRIVER_STOP        ? " stopped."
               : action == DRIVER_RESTART   ? " is restarting."
               : action == DRIVER_AUTOSTART ? " starts with the system."
                                            : " starts only when asked.");
}

static driver_info_t details;
static char detail_text[10][96];

static void close_details(ui_widget_t *widget)
{
    (void)widget;
    ui_dialog_end(1);
}

static void build_details(void)
{
    static const char *const names[] = {"Name", "File",     "Arguments", "State",      "Process",
                                        "Role", "Hardware", "Start",     "Interrupts", "Restarts"};
    for (int i = 0; i < 10; ++i)
    {
        ui_label(16, 16 + i * 20, 110, names[i])->flags |= UI_MUTED;
        ui_label(130, 16 + i * 20, -16, detail_text[i]);
    }
    ui_button(-96, -40, 80, "Close", close_details)->flags |= UI_DEFAULT | UI_CANCEL;
}

static void show_details(void)
{
    const driver_info_t *info = selected();
    if (!info)
    {
        set_status("Select a driver first.");
        return;
    }
    details = *info;
    char (*t)[96] = detail_text;
    for (int i = 0; i < 10; ++i)
        t[i][0] = '\0';
    text_copy(t[0], details.name, sizeof(t[0]));
    text_copy(t[1], details.path, sizeof(t[1]));
    text_copy(t[2], details.args[0] ? details.args : "None", sizeof(t[2]));
    char reason[48];
    char *end = text_append(t[3], state_name(&details));
    if (end_text(&details, reason)[0])
        text_append(text_append(text_append(end, " ("), reason), ")");
    if (details.pid)
        text_append_number(text_append(t[4], "PID "), details.pid);
    else
        text_copy(t[4], "None", sizeof(t[4]));
    text_copy(t[5], role_name(details.role), sizeof(t[5]));
    append_resources(t[6], &details);
    text_copy(t[7], details.manual ? "Only when asked" : "With the system", sizeof(t[7]));
    text_append_number(t[8], details.interrupts);
    text_append_number(t[9], details.restarts);
    static ui_widget_t dialog[24];
    (void)ui_dialog("Driver properties", 480, 268, dialog, 24, build_details);
}

static void driver_command(int item)
{
    static const uint32_t actions[] = {DRIVER_START, DRIVER_STOP, DRIVER_RESTART};
    if (item >= 0 && item <= 2)
        control(actions[item]);
    else if (item == 3)
    {
        const driver_info_t *info = selected();
        if (info)
            control(info->manual ? DRIVER_AUTOSTART : DRIVER_MANUAL);
    }
    else if (item == 4)
        show_details();
}

static void start_pressed(ui_widget_t *widget)
{
    (void)widget;
    control(DRIVER_START);
}

static void stop_pressed(ui_widget_t *widget)
{
    (void)widget;
    control(DRIVER_STOP);
}

static void restart_pressed(ui_widget_t *widget)
{
    (void)widget;
    control(DRIVER_RESTART);
}

static void auto_changed(ui_widget_t *widget)
{
    control(widget->value ? DRIVER_AUTOSTART : DRIVER_MANUAL);
}

static void details_pressed(ui_widget_t *widget)
{
    (void)widget;
    show_details();
}

/* The lists */

static void right_text(int right, int y, const char *text, uint32_t color)
{
    gfx_text(right - gfx_text_width(text), y, text, color);
}

typedef struct
{
    int name;
    int state;
    int pid; /* right edge */
    int role;
    int start; /* 0 when the list is narrow */
} driver_columns_t;

static driver_columns_t driver_columns(void)
{
    int w = driver_list->area.w - 2 - SCROLLBAR_WIDTH;
    driver_columns_t c = {.name = 8, .state = 8 + 10 * FONT_WIDTH};
    c.pid = c.state + 12 * FONT_WIDTH + 5 * FONT_WIDTH;
    c.role = c.pid + 2 * FONT_WIDTH;
    c.start = w >= 520 ? w - 8 - 11 * FONT_WIDTH : 0;
    return c;
}

static void draw_driver(ui_widget_t *widget, int index, const rect_t *area, uint32_t color)
{
    const driver_info_t *info = &drivers[index];
    driver_columns_t c = driver_columns();
    int x = area->x;
    int y = area->y + (area->h - FONT_HEIGHT) / 2;
    bool chosen = index == widget->value;
    uint32_t quiet = chosen ? color : theme->muted;
    char text[96];
    gfx_text_fit(x + c.name, y, info->name, c.state - c.name - 8, color);
    uint32_t state_color = chosen                         ? color
                           : info->state == DRIVER_FAILED ? theme->error
                           : info->pid                    ? color
                                                          : theme->muted;
    gfx_text(x + c.state, y, state_name(info), state_color);
    if (info->pid)
    {
        text_append_number(text, info->pid);
        right_text(x + c.pid, y, text, quiet);
    }
    int role_end = c.start ? c.start - 8 : area->w - 8;
    char *end = text_append(text_append(text, role_name(info->role)), " - ");
    append_resources(end, info);
    gfx_text_fit(x + c.role, y, text, role_end - c.role, quiet);
    if (c.start)
        gfx_text(x + c.start, y, info->manual ? "Manual" : "Automatic", quiet);
}

static const char *driver_row(ui_widget_t *widget, int index)
{
    (void)widget;
    return drivers[index].name;
}

static void driver_chosen(ui_widget_t *widget)
{
    if (widget->value >= 0 && widget->value < driver_count)
        text_copy(selected_name, drivers[widget->value].name, sizeof(selected_name));
    update_controls();
    if (widget->id)
        show_details();
}

static void paint_driver_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    driver_columns_t c = driver_columns();
    int x = a.x + 1;
    int y = a.y + (a.h - FONT_HEIGHT) / 2;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    gfx_fill(a.x, a.y + a.h - 1, a.w, 1, theme->line);
    gfx_text(x + c.name, y, "Name", theme->muted);
    gfx_text(x + c.state, y, "State", theme->muted);
    right_text(x + c.pid, y, "PID", theme->muted);
    gfx_text(x + c.role, y, "Role and hardware", theme->muted);
    if (c.start)
        gfx_text(x + c.start, y, "Start", theme->muted);
}

typedef struct
{
    int kind;
    int name;
    int ids; /* 0 when narrow */
    int place;
    int driver;
} device_columns_t;

static device_columns_t device_columns(void)
{
    int w = device_list->area.w - 2 - SCROLLBAR_WIDTH;
    device_columns_t c = {.kind = 8, .name = 8 + 6 * FONT_WIDTH};
    c.driver = w - 8 - 9 * FONT_WIDTH;
    c.place = c.driver - 24 * FONT_WIDTH;
    c.ids = w >= 560 ? c.place - 11 * FONT_WIDTH : 0;
    return c;
}

static void draw_device(ui_widget_t *widget, int index, const rect_t *area, uint32_t color)
{
    const device_info_t *d = &devices[index];
    device_columns_t c = device_columns();
    int x = area->x;
    int y = area->y + (area->h - FONT_HEIGHT) / 2;
    uint32_t quiet = index == widget->value ? color : theme->muted;
    char text[96];
    gfx_text(x + c.kind, y, device_kind(d), quiet);
    device_name(d, text, sizeof(text));
    gfx_text_fit(x + c.name, y, text, (c.ids ? c.ids : c.place) - c.name - 8, color);
    if (c.ids)
    {
        device_ids(d, text);
        gfx_text(x + c.ids, y, text, quiet);
    }
    char *end = device_place(d, text);
    if (d->irq != 0xFF)
        text_append_number(text_append(end, ", IRQ "), d->irq);
    gfx_text_fit(x + c.place, y, text, c.driver - c.place - 8, quiet);
    gfx_text_fit(x + c.driver, y,
                 d->driver[0]             ? d->driver
                 : d->kind == DEVICE_DISK ? "kernel"
                                          : "-",
                 area->w - c.driver - 8, d->driver[0] ? color : quiet);
}

static const char *device_row(ui_widget_t *widget, int index)
{
    (void)widget;
    static char text[96];
    return device_name(&devices[index], text, sizeof(text));
}

static void device_chosen(ui_widget_t *widget)
{
    (void)widget;
}

static void paint_device_header(ui_widget_t *widget)
{
    rect_t a = widget->area;
    device_columns_t c = device_columns();
    int x = a.x + 1;
    int y = a.y + (a.h - FONT_HEIGHT) / 2;
    gfx_fill(a.x, a.y, a.w, a.h, theme->window);
    gfx_fill(a.x, a.y + a.h - 1, a.w, 1, theme->line);
    gfx_text(x + c.kind, y, "Bus", theme->muted);
    gfx_text(x + c.name, y, "Device", theme->muted);
    if (c.ids)
        gfx_text(x + c.ids, y, "ID / size", theme->muted);
    gfx_text(x + c.place, y, "Place", theme->muted);
    gfx_text(x + c.driver, y, "Driver", theme->muted);
}

static void tab_changed(ui_widget_t *widget)
{
    set_status(widget->value == 1
                   ? "Devices the kernel found at startup and those the drivers report."
                   : "");
}

/* Window */

static void context(int x, int y)
{
    rect_t a = driver_list->area;
    if (ui_main.page != 1 || x < a.x || x >= a.x + a.w || y < a.y + 1 || y >= a.y + a.h - 1)
        return;
    int index = driver_list->scroll.first + (y - a.y - 1) / UI_LIST_ROW;
    if (index >= driver_list->count)
        return;
    ui_set_value(driver_list, index);
    text_copy(selected_name, drivers[index].name, sizeof(selected_name));
    update_controls();
    int item = gui_menu(x, y, driver_items, 5);
    if (item >= 0)
        driver_command(item);
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == KEY_F5)
        refresh();
    else if (key == 27)
        gui_quit();
}

static void tick(uint32_t now)
{
    if (refresh_soon || now - refreshed_ms >= REFRESH_MS)
        refresh();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 10)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = app_info.name,
                       .width = 640,
                       .height = 420,
                       .min_width = 560,
                       .min_height = 300,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    static const char *const tab_names[] = {"Drivers", "Devices"};
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    tabs = ui_tabs(8, 6, -8, tab_names, 2, tab_changed);
    driver_header = ui_canvas(8, TOP, -8, HEADER_HEIGHT, paint_driver_header, 0);
    driver_header->page = 1;
    driver_list = ui_list(8, TOP + HEADER_HEIGHT, -8, BOTTOM_ROW - 8, 0, 0, driver_chosen);
    driver_list->page = 1;
    driver_list->item = driver_row;
    driver_list->draw = draw_driver;
    auto_check = ui_check(8, BOTTOM_ROW, 150, "Autostart", true, auto_changed);
    auto_check->page = 1;
    ui_button(-424, BOTTOM_ROW, 96, "Properties", details_pressed)->page = 1;
    start_button = ui_button(-320, BOTTOM_ROW, 96, "Start", start_pressed);
    start_button->page = 1;
    stop_button = ui_button(-216, BOTTOM_ROW, 96, "Stop", stop_pressed);
    stop_button->page = 1;
    restart_button = ui_button(-112, BOTTOM_ROW, 104, "Restart", restart_pressed);
    restart_button->page = 1;
    device_header = ui_canvas(8, TOP, -8, HEADER_HEIGHT, paint_device_header, 0);
    device_header->page = 2;
    device_list = ui_list(8, TOP + HEADER_HEIGHT, -8, -(UI_STATUS_HEIGHT + 8), 0, 0, device_chosen);
    device_list->page = 2;
    device_list->item = device_row;
    device_list->draw = draw_device;
    device_list->value = -1;
    status = ui_status(status_text);
    refresh();
    ui_focus(driver_list);
    ui_run(&(gui_handlers_t){.key = key, .context = context, .tick = tick, .tick_ms = TICK_MS});
    return 0;
}
