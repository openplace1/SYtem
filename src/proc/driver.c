#include "driver.h"
#include "ac97.h"
#include "arch.h"
#include "ata.h"
#include "cd.h"
#include "console.h"
#include "fat32.h"
#include "gui_api.h"
#include "igd.h"
#include "gpu_extend.h"
#include "session.h"
#include "video.h"
#include "input.h"
#include "io.h"
#include "ipc.h"
#include "kernel_app.h"
#include "levels.h"
#include "mouse.h"
#include "nic.h"
#include "pci.h"
#include "process.h"
#include "ps2.h"
#include "rtc.h"
#include "scheduler.h"
#include "sound.h"
#include "timer.h"
#include "ehci.h"
#include "uhci.h"
#include "vfs.h"
#include "xhci.h"

#define STOP_WAIT_MS 2000u /* driver stop waits this long for the driver to end */

#define CONFIG_PATH "/DRIVERS/DRIVERS.CFG"
#define DRIVER_LIMIT 24u
#define CONFIG_CAPACITY 4096u
/* A driver that stops on a fault starts again after a short pause, but not more than
   RESTART_LIMIT times within RESTART_WINDOW_MS. */
#define RESTART_DELAY_MS 250u
#define RESTART_LIMIT 3u
#define RESTART_WINDOW_MS 60000u

typedef struct driver
{
    char name[DRIVER_NAME_CAPACITY];
    char path[DRIVER_PATH_CAPACITY];
    char args[DRIVER_ARGS_CAPACITY];
    uint16_t ports[DRIVER_PORT_RANGES][2];
    uint32_t port_ranges;
    uint16_t irqs;
    uint32_t role;
    bool manual;
    uint16_t pci_vendor;
    uint16_t pci_device;
    const pci_device_t *pci; /* the card PCI= names, found at boot */
    uint32_t pid;
    uint32_t state;
    uint32_t interrupts;
    uint32_t restarts;      /* automatic restarts since it was started */
    uint32_t recent;        /* automatic restarts in the current window */
    uint32_t window_start;
    uint32_t restart_at;
    bool restart_requested; /* driver restart: start it again once it has stopped */
    uint32_t end_reason;
    uint32_t end_vector;
    uint32_t end_address;
    int32_t end_code;
} driver_t;

/* Ports the kernel keeps: a driver gets them only with the role in the rule, and then the
   kernel leaves the device alone while the driver runs. */
typedef struct
{
    uint16_t first;
    uint16_t last;
    uint32_t role;
    const char *owner;
} port_rule_t;

static const port_rule_t port_rules[] = {
    {0x0000, 0x001F, DRIVER_ROLE_NONE, "DMA controller"},
    {0x0020, 0x0021, DRIVER_ROLE_NONE, "interrupt controller"},
    {0x0040, 0x0043, DRIVER_ROLE_NONE, "timer"},
    {0x0060, 0x0060, DRIVER_ROLE_INPUT, "keyboard controller"},
    {0x0061, 0x0061, DRIVER_ROLE_NONE, "timer"},
    {0x0064, 0x0064, DRIVER_ROLE_NONE, "keyboard controller"},
    {0x0070, 0x0071, DRIVER_ROLE_CLOCK, "real-time clock"},
    {0x0081, 0x008F, DRIVER_ROLE_NONE, "DMA controller"},
    {0x0092, 0x0092, DRIVER_ROLE_NONE, "reset control"},
    {0x00A0, 0x00A1, DRIVER_ROLE_NONE, "interrupt controller"},
    {0x00C0, 0x00DF, DRIVER_ROLE_NONE, "DMA controller"},
    {0x0170, 0x0177, DRIVER_ROLE_NONE, "disk controller"},
    {0x01CE, 0x01CF, DRIVER_ROLE_NONE, "display adapter"},
    {0x01F0, 0x01F7, DRIVER_ROLE_NONE, "disk controller"},
    {0x0376, 0x0376, DRIVER_ROLE_NONE, "disk controller"},
    {0x03C0, 0x03DF, DRIVER_ROLE_NONE, "display adapter"},
    {0x03F6, 0x03F6, DRIVER_ROLE_NONE, "disk controller"},
    {0x03F8, 0x03FF, DRIVER_ROLE_NONE, "serial console"},
    {0x0CF8, 0x0CFF, DRIVER_ROLE_NONE, "PCI configuration and reset"},
    {0x5658, 0x5658, DRIVER_ROLE_NONE, "mouse"},
};

/* Interrupts of the devices the kernel drives itself; like the ports, a driver gets one only
   with the role in the rule. */
typedef struct
{
    uint8_t irq;
    uint32_t role;
    const char *owner;
} irq_rule_t;

static const irq_rule_t irq_rules[] = {
    {0, DRIVER_ROLE_NONE, "timer"},
    {1, DRIVER_ROLE_INPUT, "keyboard"},
    {2, DRIVER_ROLE_NONE, "interrupt controller"},
    {4, DRIVER_ROLE_NONE, "serial console"},
    {12, DRIVER_ROLE_INPUT, "mouse"},
    {14, DRIVER_ROLE_NONE, "disk controller"},
    {15, DRIVER_ROLE_NONE, "disk controller"},
};

static driver_t drivers[DRIVER_LIMIT];
static driver_usb_device_t usb_devices[DRIVER_USB_DEVICE_LIMIT]; /* what the USB driver reported */
static uint32_t usb_device_count;
static unsigned driver_count;
static driver_t *ports_open; /* the driver whose ports the TSS opens now */
static bool restart_pending;

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool same_word(const char *a, const char *b)
{
    while (*a && upper(*a) == upper(*b))
    {
        ++a;
        ++b;
    }
    return !*a && !*b;
}

static void copy_text(char *target, const char *source, unsigned capacity)
{
    unsigned i = 0;
    while (source[i] && i + 1 < capacity)
    {
        target[i] = source[i];
        ++i;
    }
    target[i] = '\0';
}

static void print_hex(uint32_t value)
{
    char digits[8];
    unsigned count = 0;
    do
    {
        digits[count++] = "0123456789ABCDEF"[value & 15u];
        value >>= 4;
    } while (value);
    if (count < 2)
        digits[count++] = '0';
    while (count)
        console_putc(digits[--count]);
}

static void print_pci(uint16_t vendor, uint16_t device)
{
    for (int shift = 28; shift >= 0; shift -= 4)
    {
        if (shift == 12)
            console_putc(':');
        console_putc("0123456789ABCDEF"[((uint32_t)vendor << 16 | device) >> shift & 15u]);
    }
}

static void print_range(uint32_t first, uint32_t last)
{
    print_hex(first);
    if (last != first)
    {
        console_putc('-');
        print_hex(last);
    }
}

static void say(const driver_t *driver, const char *text)
{
    console_print("Driver ");
    console_print(driver->name);
    console_print(text);
}

bool driver_file(const char *path)
{
    /* The volume reads a path without the leading slash from the root too. Paths that do not
       come out canonical cannot name a file there either. */
    char absolute[LEVEL_PATH_CAPACITY] = "/";
    char canonical[LEVEL_PATH_CAPACITY];
    const char *folder = "/DRIVERS/";
    copy_text(absolute + (*path != '/'), path, sizeof(absolute) - 1);
    if (!level_canonical_path(absolute, canonical))
        return false;
    unsigned i = 0;
    while (folder[i] && canonical[i] == folder[i])
        ++i;
    return !folder[i] && canonical[i];
}

static driver_t *find(const char *name)
{
    for (unsigned i = 0; i < driver_count; ++i)
        if (drivers[i].name[0] && same_word(drivers[i].name, name))
            return &drivers[i];
    return 0;
}

/* The driver of the calling process, if it is one. */
static driver_t *own_driver(void)
{
    process_t *self = process_current;
    return self && self->driver && self->driver->pid == self->pid ? self->driver : 0;
}

static void set_ports(const driver_t *driver, bool open)
{
    for (uint32_t i = 0; i < driver->port_ranges; ++i)
        arch_ports(driver->ports[i][0], driver->ports[i][1], open);
}

void drivers_switch(const process_t *next)
{
    driver_t *wanted = next && next->driver && next->driver->pid == next->pid ? next->driver : 0;
    if (wanted == ports_open)
        return;
    if (ports_open)
        set_ports(ports_open, false);
    if (wanted)
        set_ports(wanted, true);
    ports_open = wanted;
}

/* The kernel keeps the DMA of the network and sound cards. */
static bool hda_card(const driver_t *driver)
{
    return driver->pci && hda_supported(driver->pci->vendor, driver->pci->device);
}

static bool card_supported(uint32_t role, uint16_t vendor, uint16_t device)
{
    return role == DRIVER_ROLE_SOUND     ? ac97_supported(vendor, device) || hda_supported(vendor, device)
           : role == DRIVER_ROLE_DISPLAY ? igd_supported(vendor, device)
                                         : nic_supported(vendor, device);
}

static bool card_attach(const driver_t *driver)
{
    return driver->role == DRIVER_ROLE_SOUND     ? (hda_card(driver) ? hda_attach(driver->pci) : sound_attach(driver->pci))
           : driver->role == DRIVER_ROLE_DISPLAY ? igd_attach(driver->pci)
                                                 : nic_attach(driver->pci);
}

static void card_detach(const driver_t *driver)
{
    if (driver->role == DRIVER_ROLE_SOUND)
    {
        sound_detach();
        hda_detach();
    }
    else if (driver->role == DRIVER_ROLE_DISPLAY)
        igd_detach();
    else
        nic_detach();
}

static int32_t start(driver_t *driver)
{
    /* A command line starts with the program's own name, which becomes argv[0]. */
    char line[DRIVER_PATH_CAPACITY + DRIVER_ARGS_CAPACITY];
    unsigned length = 0;
    for (const char *c = driver->path; *c; ++c)
        line[length++] = *c;
    if (driver->args[0])
        line[length++] = ' ';
    copy_text(line + length, driver->args, sizeof(line) - length);
    /* A card is reset and gets its rings before its driver runs. */
    if (driver->pci && !card_attach(driver))
    {
        driver->state = DRIVER_FAILED;
        say(driver, " cannot start: its card does not answer.\n");
        return PROCESS_NO_SUCH;
    }
    /* The USB controllers are reset and get their schedules. */
    if (driver->role == DRIVER_ROLE_USB && !uhci_attach() + !xhci_attach() + !ehci_attach() == 3)
    {
        driver->state = DRIVER_FAILED;
        say(driver, " cannot start: no USB controller (UHCI, EHCI or xHCI).\n");
        return PROCESS_NO_SUCH;
    }
    int32_t pid = loader_start_driver(driver->path, line);
    if (pid < 0)
    {
        if (driver->pci)
            card_detach(driver);
        if (driver->role == DRIVER_ROLE_USB)
        {
            ehci_detach();
            uhci_detach();
            xhci_detach();
        }
        driver->state = DRIVER_FAILED;
        say(driver, " cannot start: ");
        loader_report(pid);
        return pid;
    }
    process_t *process = process_find((uint32_t)pid);
    process->driver = driver;
    driver->pid = (uint32_t)pid;
    driver->state = DRIVER_RUNNING;
    if (driver->role == DRIVER_ROLE_INPUT)
        input_handover(true);
    return pid;
}

static void schedule(driver_t *driver, uint32_t delay)
{
    driver->state = DRIVER_RESTARTING;
    driver->restart_at = timer_milliseconds() + delay;
    restart_pending = true;
}

void drivers_poll(void)
{
    if (!restart_pending || fat32_busy())
        return;
    restart_pending = false;
    uint32_t now = timer_milliseconds();
    for (unsigned i = 0; i < driver_count; ++i)
    {
        driver_t *driver = &drivers[i];
        if (driver->state != DRIVER_RESTARTING)
            continue;
        if ((int32_t)(now - driver->restart_at) < 0)
            restart_pending = true;
        else
            (void)start(driver);
    }
}

/* PCI cards may share a line. Each driver on it gets the interrupt, and the line stays masked
   until every one that got it has called irq_enable. */
static uint32_t irq_waiting[16]; /* bit n: drivers[n] */

void drivers_interrupt(unsigned irq)
{
    bool posted = false;
    for (unsigned i = 0; i < driver_count; ++i)
    {
        driver_t *driver = &drivers[i];
        if (!(driver->irqs & (1u << irq)))
            continue;
        process_t *process = driver->pid ? process_find(driver->pid) : 0;
        if (!process)
            continue;
        ++driver->interrupts;
        kernel_irq_t message = {.type = KERNEL_MSG_IRQ, .irq = irq};
        if (ipc_post(process, &message, sizeof(message)))
        {
            irq_waiting[irq] |= 1u << i;
            process->urgent = true;
            posted = true;
        }
    }
    if (posted)
        scheduler_preempt();
}

/* A driver that ended no longer holds its lines; one still used by another driver opens
   again once nobody else is handling it. */
static void release_irqs(const driver_t *driver)
{
    unsigned index = (unsigned)(driver - drivers);
    for (unsigned irq = 0; irq < 16; ++irq)
    {
        if (!(driver->irqs & (1u << irq)))
            continue;
        irq_waiting[irq] &= ~(1u << index);
        bool shared = false;
        for (unsigned i = 0; i < driver_count; ++i)
            shared = shared || (i != index && drivers[i].pid && (drivers[i].irqs & (1u << irq)));
        arch_irq_mask(irq, !shared || irq_waiting[irq] != 0);
    }
}

void driver_process_exit(process_t *process)
{
    driver_t *driver = process->driver;
    if (!driver || driver->pid != process->pid)
        return;
    driver->pid = 0;
    if (ports_open == driver)
    {
        set_ports(driver, false);
        ports_open = 0;
    }
    if (driver->pci)
        card_detach(driver);
    release_irqs(driver);
    if (driver->role == DRIVER_ROLE_CD)
        cd_driver_gone();
    if (driver->role == DRIVER_ROLE_USB)
    {
        usb_disk_gone(0xFFu, 0);
        ehci_detach();
        uhci_detach();
        xhci_detach();
        usb_device_count = 0;
    }
    driver->end_reason = process->end_reason;
    driver->end_vector = process->end_vector;
    driver->end_address = process->end_address;
    driver->end_code = process->exit_code;
    /* The kernel drives the keyboard and the mouse again until the driver is back. */
    if (driver->role == DRIVER_ROLE_INPUT)
        input_handover(false);
    if (driver->restart_requested)
    {
        driver->restart_requested = false;
        schedule(driver, 0);
        return;
    }
    if (process->end_reason != PROCESS_END_FAULT && process->end_reason != PROCESS_END_MEMORY &&
        process->end_reason != PROCESS_END_STACK)
    {
        driver->state = DRIVER_STOPPED;
        return;
    }
    uint32_t now = timer_milliseconds();
    if (now - driver->window_start > RESTART_WINDOW_MS)
    {
        driver->recent = 0;
        driver->window_start = now;
    }
    if (driver->recent >= RESTART_LIMIT)
    {
        driver->state = DRIVER_FAILED;
        say(driver, " keeps failing; it stays stopped.\n");
        return;
    }
    ++driver->recent;
    ++driver->restarts;
    say(driver, " stopped on a fault; restarting.\n");
    schedule(driver, RESTART_DELAY_MS);
}

/* After S3 the devices forgot what their drivers set up: every running driver starts again
   (as driver restart), the kernel's part of its device with it. */
void drivers_resume(void)
{
    for (unsigned i = 0; i < driver_count; ++i)
    {
        process_t *process = drivers[i].pid ? process_find(drivers[i].pid) : 0;
        if (!process)
            continue;
        drivers[i].restart_requested = true;
        process_stop(process);
    }
}

bool driver_role_running(uint32_t role)
{
    return driver_role_process(role) != 0;
}

struct process *driver_role_process(uint32_t role)
{
    for (unsigned i = 0; i < driver_count; ++i)
        if (drivers[i].role == role && drivers[i].pid)
            return process_find(drivers[i].pid);
    return 0;
}

/* Configuration */

static char *next_word(char **text)
{
    char *word = *text;
    while (*word == ' ' || *word == '\t')
        ++word;
    if (!*word)
        return 0;
    char *end = word;
    while (*end && *end != ' ' && *end != '\t')
        ++end;
    *text = *end ? end + 1 : end;
    *end = '\0';
    return word;
}

static bool hex_number(const char **text, uint32_t *value)
{
    uint32_t result = 0;
    unsigned digits = 0;
    for (;; ++*text)
    {
        char c = upper(**text);
        uint32_t digit;
        if (c >= '0' && c <= '9')
            digit = (uint32_t)(c - '0');
        else if (c >= 'A' && c <= 'F')
            digit = (uint32_t)(c - 'A' + 10);
        else
            break;
        if (++digits > 4)
            return false;
        result = result * 16u + digit;
    }
    *value = result;
    return digits > 0;
}

static bool parse_ports(const char *text, driver_t *driver)
{
    while (*text)
    {
        uint32_t first, last;
        if (driver->port_ranges == DRIVER_PORT_RANGES || !hex_number(&text, &first))
            return false;
        last = first;
        if (*text == '-' && (++text, !hex_number(&text, &last)))
            return false;
        if (last < first || (*text && *text != ','))
            return false;
        driver->ports[driver->port_ranges][0] = (uint16_t)first;
        driver->ports[driver->port_ranges][1] = (uint16_t)last;
        ++driver->port_ranges;
        if (*text == ',')
            ++text;
    }
    return driver->port_ranges > 0;
}

static bool parse_irqs(const char *text, driver_t *driver)
{
    if (same_word(text, "NONE"))
        return true;
    while (*text)
    {
        uint32_t irq = 0;
        unsigned digits = 0;
        for (; *text >= '0' && *text <= '9'; ++text, ++digits)
            irq = irq * 10u + (uint32_t)(*text - '0');
        if (!digits || irq > 15 || (*text && *text != ','))
            return false;
        driver->irqs |= (uint16_t)(1u << irq);
        if (*text == ',')
            ++text;
    }
    return driver->irqs != 0;
}

/* NAME=/Drivers/FILE.DRV [PORTS=70-71,80] [IRQ=8] [ROLE=CLOCK] [MANUAL] */
static const char *parse_line(char *line, driver_t *driver)
{
    char *word = next_word(&line);
    char *path = word;
    while (*path && *path != '=')
        ++path;
    if (!*path)
        return "expected NAME=/Drivers/FILE";
    *path++ = '\0';
    unsigned length = 0;
    for (; word[length]; ++length)
    {
        char c = upper(word[length]);
        if (length + 1 >= DRIVER_NAME_CAPACITY ||
            !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return "a name has up to 15 letters, digits, _ and -";
        driver->name[length] = c;
    }
    if (!length)
        return "the name is missing";
    unsigned path_length = 0;
    while (path[path_length])
        ++path_length;
    if (!driver_file(path) || path_length >= DRIVER_PATH_CAPACITY)
        return "drivers are files in /Drivers";
    copy_text(driver->path, path, sizeof(driver->path));
    while ((word = next_word(&line)))
    {
        if (same_word(word, "MANUAL"))
        {
            driver->manual = true;
            continue;
        }
        char *value = word;
        while (*value && *value != '=')
            ++value;
        if (!*value)
            return "unknown word";
        *value++ = '\0';
        if (same_word(word, "PORTS"))
        {
            if (!parse_ports(value, driver))
                return "PORTS takes up to 8 hexadecimal ports or ranges, such as 70-71,80";
        }
        else if (same_word(word, "IRQ"))
        {
            if (!parse_irqs(value, driver))
                return "IRQ takes numbers from 1 to 15, such as 8 or 3,5";
        }
        else if (same_word(word, "ROLE"))
        {
            if (same_word(value, "CLOCK"))
                driver->role = DRIVER_ROLE_CLOCK;
            else if (same_word(value, "INPUT"))
                driver->role = DRIVER_ROLE_INPUT;
            else if (same_word(value, "NETWORK"))
                driver->role = DRIVER_ROLE_NETWORK;
            else if (same_word(value, "CD"))
                driver->role = DRIVER_ROLE_CD;
            else if (same_word(value, "USB"))
                driver->role = DRIVER_ROLE_USB;
            else if (same_word(value, "SOUND"))
                driver->role = DRIVER_ROLE_SOUND;
            else if (same_word(value, "DISPLAY"))
                driver->role = DRIVER_ROLE_DISPLAY;
            else if (!same_word(value, "NONE"))
                return "ROLE is CLOCK, INPUT, NETWORK, CD, USB, SOUND, DISPLAY or NONE";
        }
        else if (same_word(word, "PCI"))
        {
            const char *text = value;
            uint32_t vendor, device;
            if (!hex_number(&text, &vendor) || *text++ != ':' || !hex_number(&text, &device) || *text ||
                !vendor || vendor == 0xFFFFu)
                return "PCI takes the vendor and device numbers, such as 8086:100E";
            driver->pci_vendor = (uint16_t)vendor;
            driver->pci_device = (uint16_t)device;
        }
        else
            return "unknown setting";
    }
    if (driver->pci_vendor && driver->irqs)
        return "a PCI card brings its own IRQ; leave out IRQ";
    if (!driver->pci_vendor != (driver->role != DRIVER_ROLE_NETWORK && driver->role != DRIVER_ROLE_SOUND &&
                                driver->role != DRIVER_ROLE_DISPLAY))
        return "PCI=VVVV:DDDD goes with ROLE=NETWORK, SOUND or DISPLAY, a network or sound card or a graphics chip";
    if (driver->role == DRIVER_ROLE_CD && (driver->port_ranges || driver->irqs))
        return "ROLE=CD gets no ports or IRQ; the kernel drives the disk controller";
    if (driver->role == DRIVER_ROLE_USB && (driver->port_ranges || driver->irqs))
        return "ROLE=USB gets no ports or IRQ; the kernel finds the USB controllers";
    return 0;
}

static void report_card(const driver_t *driver, const char *problem)
{
    say(driver, problem);
    print_pci(driver->pci_vendor, driver->pci_device);
    console_print(".\n");
}

/* The card must be there, and its DMA must be one the kernel can keep safe; its interrupt
   comes from its PCI configuration. A missing card is reported by the caller: one of several
   network drivers finds its card, the others say nothing. */
static bool find_card(driver_t *driver, bool *absent)
{
    *absent = false;
    if (!driver->pci_vendor)
        return true;
    driver->pci = pci_find(driver->pci_vendor, driver->pci_device);
    if (!driver->pci)
    {
        *absent = true;
        return false;
    }
    const char *problem = !card_supported(driver->role, driver->pci_vendor, driver->pci_device)
                              ? ": the kernel cannot keep the DMA safe of PCI device "
                          : driver->pci->irq == PCI_NO_IRQ && driver->role != DRIVER_ROLE_DISPLAY
                              ? ": no IRQ for PCI device "
                              : 0;
    if (problem)
    {
        report_card(driver, problem);
        return false;
    }
    /* the display driver needs no interrupt */
    driver->irqs = driver->role == DRIVER_ROLE_DISPLAY ? 0 : (uint16_t)(1u << driver->pci->irq);
    return true;
}

static bool overlaps(uint32_t first, uint32_t last, uint32_t other_first, uint32_t other_last)
{
    return first <= other_last && other_first <= last;
}

/* Ports, interrupts and roles go to one driver each, and never the kernel's own. */
static bool resources_free(const driver_t *driver)
{
    for (unsigned i = 0; i < driver_count; ++i)
        if (same_word(drivers[i].name, driver->name))
        {
            say(driver, ": the name is used twice.\n");
            return false;
        }
    for (uint32_t range = 0; range < driver->port_ranges; ++range)
    {
        uint32_t first = driver->ports[range][0];
        uint32_t last = driver->ports[range][1];
        for (unsigned i = 0; i < sizeof(port_rules) / sizeof(port_rules[0]); ++i)
            if (overlaps(first, last, port_rules[i].first, port_rules[i].last) &&
                (!port_rules[i].role || port_rules[i].role != driver->role))
            {
                say(driver, ": ports ");
                print_range(port_rules[i].first, port_rules[i].last);
                console_print(" belong to the ");
                console_print(port_rules[i].owner);
                console_print(".\n");
                return false;
            }
        /* The ports of a PCI card can reach its DMA registers. */
        const pci_device_t *card = pci_port_owner(first, last);
        if (card)
        {
            say(driver, ": ports ");
            print_range(first, last);
            console_print(" belong to PCI device ");
            print_pci(card->vendor, card->device);
            console_print(".\n");
            return false;
        }
        for (unsigned i = 0; i < driver_count; ++i)
            for (uint32_t other = 0; other < drivers[i].port_ranges; ++other)
                if (overlaps(first, last, drivers[i].ports[other][0], drivers[i].ports[other][1]))
                {
                    say(driver, ": ports ");
                    print_range(first, last);
                    console_print(" already belong to driver ");
                    console_print(drivers[i].name);
                    console_print(".\n");
                    return false;
                }
    }
    for (unsigned i = 0; i < sizeof(irq_rules) / sizeof(irq_rules[0]); ++i)
        if ((driver->irqs & (1u << irq_rules[i].irq)) &&
            (!irq_rules[i].role || irq_rules[i].role != driver->role))
        {
            say(driver, ": IRQ ");
            console_print_u32(irq_rules[i].irq);
            console_print(" belongs to the ");
            console_print(irq_rules[i].owner);
            console_print(".\n");
            return false;
        }
    for (unsigned i = 0; i < driver_count; ++i)
    {
        if (driver->pci && drivers[i].pci == driver->pci)
        {
            say(driver, ": its card already belongs to driver ");
            console_print(drivers[i].name);
            console_print(".\n");
            return false;
        }
        /* PCI interrupts are level-triggered, so cards may share one. */
        if ((drivers[i].irqs & driver->irqs) && !(driver->pci && drivers[i].pci))
        {
            say(driver, ": its IRQ already belongs to driver ");
            console_print(drivers[i].name);
            console_print(".\n");
            return false;
        }
        if (driver->role && drivers[i].role == driver->role)
        {
            say(driver, ": driver ");
            console_print(drivers[i].name);
            console_print(" already has its role.\n");
            return false;
        }
    }
    return true;
}

void drivers_boot(void)
{
    static char config[CONFIG_CAPACITY];
    uint32_t size = 0;
    fat32_result_t result = fat32_read_file(CONFIG_PATH, (uint8_t *)config, sizeof(config) - 1, &size);
    if (result == FAT32_NOT_FOUND)
        return;
    if (result != FAT32_OK)
    {
        console_print("Cannot read " CONFIG_PATH ".\n");
        return;
    }
    config[size] = '\0';
    unsigned number = 0;
    static driver_t absent_cards[DRIVER_LIMIT];
    unsigned absent_count = 0;
    for (char *line = config; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        if (*end == '\r' && *next == '\n')
            ++next;
        *end = '\0';
        ++number;
        while (*line == ' ' || *line == '\t')
            ++line;
        if (*line && *line != '#')
        {
            driver_t candidate = {0};
            const char *problem = driver_count == DRIVER_LIMIT ? "too many drivers" : parse_line(line, &candidate);
            if (problem)
            {
                console_print("DRIVERS.CFG line ");
                console_print_u32(number);
                console_print(": ");
                console_print(problem);
                console_print(".\n");
            }
            else
            {
                bool absent;
                if (find_card(&candidate, &absent) && resources_free(&candidate))
                    drivers[driver_count++] = candidate;
                else if (absent && absent_count < DRIVER_LIMIT)
                    absent_cards[absent_count++] = candidate;
            }
        }
        line = next;
    }
    for (unsigned i = 0; i < absent_count; ++i)
    {
        bool found = false;
        for (unsigned j = 0; j < driver_count; ++j)
            found = found || (drivers[j].pci && drivers[j].role == absent_cards[i].role);
        for (unsigned j = 0; j < i; ++j)
            found = found || absent_cards[j].role == absent_cards[i].role;
        /* without the Intel chip the firmware's framebuffer is all there is: nothing to say */
        if (!found && absent_cards[i].role != DRIVER_ROLE_DISPLAY)
            report_card(&absent_cards[i], ": no PCI device ");
    }
    bool listed = false;
    for (unsigned i = 0; i < driver_count; ++i)
    {
        if (drivers[i].manual)
            continue;
        console_print(listed ? ", " : "Starting drivers: ");
        console_print(drivers[i].name);
        listed = true;
    }
    if (listed)
        console_putc('\n');
    for (unsigned i = 0; i < driver_count; ++i)
        if (!drivers[i].manual)
            (void)start(&drivers[i]);
}

/* Calls */

bool driver_info(uint32_t index, driver_info_t *info)
{
    /* places of removed drivers (DRIVER_REMOVE) are skipped */
    unsigned at = 0;
    for (; at < driver_count; ++at)
        if (drivers[at].name[0] && index-- == 0)
            break;
    if (at >= driver_count)
        return false;
    const driver_t *driver = &drivers[at];
    *info = (driver_info_t){.pid = driver->pid,
                            .state = driver->state,
                            .role = driver->role,
                            .irqs = driver->irqs,
                            .port_ranges = driver->port_ranges,
                            .interrupts = driver->interrupts,
                            .restarts = driver->restarts,
                            .manual = driver->manual,
                            .end_reason = driver->end_reason,
                            .end_vector = driver->end_vector,
                            .end_address = driver->end_address,
                            .end_code = driver->end_code,
                            .pci_vendor = driver->pci_vendor,
                            .pci_device = driver->pci_device};
    copy_text(info->name, driver->name, sizeof(info->name));
    copy_text(info->path, driver->path, sizeof(info->path));
    copy_text(info->args, driver->args, sizeof(info->args));
    for (uint32_t i = 0; i < driver->port_ranges; ++i)
    {
        info->ports[i][0] = driver->ports[i][0];
        info->ports[i][1] = driver->ports[i][1];
    }
    return true;
}

static bool space(char c)
{
    return c == ' ' || c == '\t';
}

/* Writes the driver's line of DRIVERS.CFG again with or without the word MANUAL; the other
   lines and the comments stay as they are. */
static int32_t set_manual(driver_t *driver, bool manual)
{
    static char config[CONFIG_CAPACITY];
    static char changed[CONFIG_CAPACITY + 8];
    uint32_t size = 0;
    if (fat32_read_file(CONFIG_PATH, (uint8_t *)config, sizeof(config) - 1, &size) != FAT32_OK)
        return PROCESS_INVALID;
    config[size] = '\0';
    uint32_t out = 0;
    bool found = false;
    for (char *line = config; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *start = line;
        while (space(*start))
            ++start;
        unsigned length = 0;
        while (driver->name[length] && start + length < end &&
               upper(start[length]) == upper(driver->name[length]))
            ++length;
        bool own = !found && *start != '#' && !driver->name[length] && start + length < end &&
                   start[length] == '=';
        if (!own)
        {
            while (line < end && out < sizeof(changed))
                changed[out++] = *line++;
        }
        else
        {
            found = true;
            /* The words of the line without MANUAL, one space between them */
            for (char *word = start; word < end;)
            {
                char *after = word;
                while (after < end && !space(*after))
                    ++after;
                bool flag = after - word == 6;
                for (unsigned i = 0; flag && i < 6; ++i)
                    flag = upper(word[i]) == "MANUAL"[i];
                if (!flag)
                {
                    if (word != start && out < sizeof(changed))
                        changed[out++] = ' ';
                    while (word < after && out < sizeof(changed))
                        changed[out++] = *word++;
                }
                word = after;
                while (word < end && space(*word))
                    ++word;
            }
            for (const char *word = manual ? " MANUAL" : ""; *word && out < sizeof(changed); ++word)
                changed[out++] = *word;
            line = end;
        }
        while ((*line == '\n' || *line == '\r') && out < sizeof(changed))
            changed[out++] = *line++;
    }
    if (!found || out >= CONFIG_CAPACITY)
        return PROCESS_INVALID;
    if (fat32_write_file(CONFIG_PATH, (const uint8_t *)changed, out) != FAT32_OK)
        return PROCESS_INVALID;
    driver->manual = manual;
    return 0;
}

/* Drivers from the store (DRIVER_INSTALL, DRIVER_REMOVE) */

#define STORE_DRIVERS "/STORE/DRIVERS/"
#define STORE_RECORD "/DRIVERS/STORE.CFG"
#define STORE_LINES 4u
#define STORE_TEXT 2048u

/* The system's own drivers: without them there is no keyboard, clock, CD or USB */
static bool system_driver(const char *name)
{
    static const char *const names[] = {"RTC", "PS2", "CD", "USB", "DRVTEST"};
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (same_word(names[i], name))
            return true;
    return false;
}

static bool store_id(const char *id)
{
    unsigned length = 0;
    for (; id[length]; ++length)
    {
        char c = upper(id[length]);
        if (length >= 8u || !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return false;
    }
    return length > 0;
}

/* FILE=: one 8.3 name ending in .DRV */
static bool driver_file_name(const char *name)
{
    unsigned length = 0, dot = 0;
    for (; name[length]; ++length)
    {
        char c = upper(name[length]);
        if (c == '.')
        {
            if (dot)
                return false;
            dot = length;
        }
        else if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return dot >= 1u && dot <= 8u && length == dot + 4u && same_word(name + dot, ".DRV");
}

static void append_text(char *target, unsigned *at, unsigned capacity, const char *text)
{
    while (*text && *at + 1u < capacity)
        target[(*at)++] = *text++;
    target[*at] = '\0';
}

/* The value of KEY= on its own line of text, copied into value; false without it */
static bool config_value(const char *text, const char *key, unsigned skip, char *value, unsigned capacity)
{
    for (const char *line = text; *line;)
    {
        unsigned i = 0;
        while (key[i] && upper(line[i]) == key[i])
            ++i;
        if (!key[i] && line[i] == '=' && skip-- == 0)
        {
            const char *from = line + i + 1;
            unsigned n = 0;
            while (from[n] && from[n] != '\r' && from[n] != '\n' && n + 1 < capacity)
            {
                value[n] = from[n];
                ++n;
            }
            value[n] = '\0';
            return n > 0;
        }
        while (*line && *line != '\n')
            ++line;
        if (*line)
            ++line;
    }
    return false;
}

/* The name before = of a DRIVERS.CFG line, upper case */
static void line_name(const char *line, char name[DRIVER_NAME_CAPACITY])
{
    while (space(*line))
        ++line;
    unsigned n = 0;
    while (line[n] && line[n] != '=' && !space(line[n]) && n + 1 < DRIVER_NAME_CAPACITY)
    {
        name[n] = upper(line[n]);
        ++n;
    }
    name[n] = '\0';
}

/* Writes path again without the lines whose first word is in names (DRIVERS.CFG: NAME=...;
   STORE.CFG: ID=...) and with extra at the end */
static int32_t rewrite(const char *path, const char names[][DRIVER_NAME_CAPACITY], unsigned count, const char *extra)
{
    static char text[CONFIG_CAPACITY];
    static char changed[CONFIG_CAPACITY];
    uint32_t size = 0;
    fat32_result_t result = fat32_read_file(path, (uint8_t *)text, sizeof(text) - 1, &size);
    if (result == FAT32_NOT_FOUND)
        size = 0;
    else if (result != FAT32_OK)
        return PROCESS_INVALID;
    text[size] = '\0';
    unsigned out = 0;
    for (char *line = text; *line;)
    {
        char *end = line;
        while (*end && *end != '\n')
            ++end;
        if (*end)
            ++end;
        char name[DRIVER_NAME_CAPACITY];
        line_name(line, name);
        bool drop = false;
        for (unsigned i = 0; i < count && *line != '#'; ++i)
            drop = drop || same_word(name, names[i]);
        if (!drop)
            for (; line < end && out + 1 < sizeof(changed); ++line)
                changed[out++] = *line;
        line = end;
    }
    if (out && changed[out - 1] != '\n' && out + 2 < sizeof(changed))
        changed[out++] = '\r', changed[out++] = '\n';
    changed[out] = '\0';
    append_text(changed, &out, sizeof(changed), extra);
    if (out + 1 >= sizeof(changed))
        return PROCESS_INVALID;
    return fat32_write_file(path, (const uint8_t *)changed, out) == FAT32_OK ? 0 : PROCESS_INVALID;
}

/* Stops a driver and frees its place: its name goes, so find and driver_info skip it */
static void forget(driver_t *driver)
{
    if (driver->pid || driver->state == DRIVER_RESTARTING)
        (void)driver_control(driver->name, DRIVER_STOP, "");
    if (driver->pid)
        return; /* still ending: the place stays its own */
    *driver = (driver_t){0};
}

/* Reads a line written by the store into a place of drivers[] (a free one, or the driver's
   own on an update) and starts it */
static void take_line(const char *text)
{
    static char line[256];
    copy_text(line, text, sizeof(line));
    driver_t candidate = {0};
    if (parse_line(line, &candidate))
        return;
    driver_t *place = find(candidate.name);
    if (place)
        forget(place);
    if (place && place->name[0])
        return;
    if (!place)
        for (unsigned i = 0; i < driver_count && !place; ++i)
            if (!drivers[i].name[0] && !drivers[i].pid)
                place = &drivers[i];
    if (!place && driver_count < DRIVER_LIMIT)
        place = &drivers[driver_count++];
    bool absent;
    if (!place || !find_card(&candidate, &absent) || !resources_free(&candidate))
        return;
    *place = candidate;
    if (!place->manual)
        (void)start(place);
}

static int32_t store_install(const char *id)
{
    static char config[STORE_TEXT];
    char path[96] = STORE_DRIVERS, file[16], version[24], source[96], target[48] = "/DRIVERS/";
    unsigned at = sizeof(STORE_DRIVERS) - 1;
    if (!store_id(id))
        return PROCESS_INVALID;
    append_text(path, &at, sizeof(path), id);
    append_text(path, &at, sizeof(path), "/DRIVER.CFG");
    uint32_t size = 0;
    if (fat32_read_file(path, (uint8_t *)config, sizeof(config) - 1, &size) != FAT32_OK)
        return PROCESS_NOT_FOUND;
    config[size] = '\0';
    if (!config_value(config, "FILE", 0, file, sizeof(file)) || !driver_file_name(file) ||
        !config_value(config, "VERSION", 0, version, sizeof(version)))
        return PROCESS_INVALID;
    for (unsigned i = 0; version[i]; ++i)
        if (space(version[i]) || version[i] == ',')
            return PROCESS_INVALID;
    unsigned target_at = 9;
    append_text(target, &target_at, sizeof(target), file);
    /* the lines: each names this file and no driver of the system */
    static char lines[STORE_LINES][256];
    char names[STORE_LINES][DRIVER_NAME_CAPACITY];
    unsigned count = 0;
    for (; count < STORE_LINES && config_value(config, "LINE", count, lines[count], sizeof(lines[count])); ++count)
    {
        static char scratch[256];
        copy_text(scratch, lines[count], sizeof(scratch));
        driver_t candidate = {0};
        char want[LEVEL_PATH_CAPACITY], have[LEVEL_PATH_CAPACITY];
        if (parse_line(scratch, &candidate) || system_driver(candidate.name))
            return PROCESS_INVALID;
        copy_text(have, candidate.path, sizeof(have));
        if (!level_canonical_path(have, want) || !same_word(want, target))
            return PROCESS_INVALID;
        copy_text(names[count], candidate.name, DRIVER_NAME_CAPACITY);
        for (unsigned k = 0; k < count; ++k)
            if (same_word(names[k], names[count]))
                return PROCESS_INVALID;
    }
    if (!count)
        return PROCESS_INVALID;
    /* the drivers stop before their file changes */
    for (unsigned i = 0; i < count; ++i)
    {
        driver_t *driver = find(names[i]);
        if (driver && (driver->pid || driver->state == DRIVER_RESTARTING))
            (void)driver_control(driver->name, DRIVER_STOP, "");
        if (driver && driver->pid)
            return PROCESS_BUSY;
    }
    at = sizeof(STORE_DRIVERS) - 1;
    copy_text(source, STORE_DRIVERS, sizeof(source));
    append_text(source, &at, sizeof(source), id);
    append_text(source, &at, sizeof(source), "/");
    append_text(source, &at, sizeof(source), file);
    fat32_entry_t entry;
    if (fat32_stat(source, &entry) != FAT32_OK || entry.directory)
        return PROCESS_NOT_FOUND;
    (void)fat32_remove(target, false);
    if (fat32_copy(source, target) != FAT32_OK)
        return PROCESS_INVALID;
    static char extra[STORE_LINES * 258u];
    unsigned out = 0;
    extra[0] = '\0';
    for (unsigned i = 0; i < count; ++i)
    {
        append_text(extra, &out, sizeof(extra), lines[i]);
        append_text(extra, &out, sizeof(extra), "\r\n");
    }
    if (rewrite(CONFIG_PATH, (const char(*)[DRIVER_NAME_CAPACITY])names, count, extra) != 0)
        return PROCESS_INVALID;
    char record[160];
    out = 0;
    record[0] = '\0';
    char upper_id[DRIVER_NAME_CAPACITY];
    unsigned n = 0;
    for (; id[n] && n + 1 < sizeof(upper_id); ++n)
        upper_id[n] = upper(id[n]);
    upper_id[n] = '\0';
    append_text(record, &out, sizeof(record), upper_id);
    append_text(record, &out, sizeof(record), "=");
    append_text(record, &out, sizeof(record), version);
    append_text(record, &out, sizeof(record), " ");
    append_text(record, &out, sizeof(record), file);
    for (unsigned i = 0; i < count; ++i)
    {
        append_text(record, &out, sizeof(record), i ? "," : " ");
        append_text(record, &out, sizeof(record), names[i]);
    }
    append_text(record, &out, sizeof(record), "\r\n");
    char ids[1][DRIVER_NAME_CAPACITY];
    copy_text(ids[0], upper_id, DRIVER_NAME_CAPACITY);
    if (rewrite(STORE_RECORD, (const char(*)[DRIVER_NAME_CAPACITY])ids, 1, record) != 0)
        return PROCESS_INVALID;
    for (unsigned i = 0; i < count; ++i)
        take_line(lines[i]);
    return 0;
}

static int32_t store_remove(const char *id)
{
    static char record[STORE_TEXT];
    if (!store_id(id))
        return PROCESS_INVALID;
    char upper_id[DRIVER_NAME_CAPACITY], value[120];
    unsigned n = 0;
    for (; id[n] && n + 1 < sizeof(upper_id); ++n)
        upper_id[n] = upper(id[n]);
    upper_id[n] = '\0';
    uint32_t size = 0;
    if (fat32_read_file(STORE_RECORD, (uint8_t *)record, sizeof(record) - 1, &size) != FAT32_OK)
        return PROCESS_NOT_FOUND;
    record[size] = '\0';
    if (!config_value(record, upper_id, 0, value, sizeof(value)))
        return PROCESS_NOT_FOUND;
    /* VERSION FILE NAME,NAME */
    char *cursor = value;
    char *version = next_word(&cursor), *file = next_word(&cursor), *list = next_word(&cursor);
    if (!version || !file || !list || !driver_file_name(file))
        return PROCESS_INVALID;
    char names[STORE_LINES][DRIVER_NAME_CAPACITY];
    unsigned count = 0;
    for (char *name = list; *name && count < STORE_LINES;)
    {
        unsigned k = 0;
        while (name[k] && name[k] != ',' && k + 1 < DRIVER_NAME_CAPACITY)
        {
            names[count][k] = upper(name[k]);
            ++k;
        }
        names[count][k] = '\0';
        if (system_driver(names[count]))
            return PROCESS_INVALID;
        ++count;
        name += k;
        while (*name && *name != ',')
            ++name;
        if (*name)
            ++name;
    }
    for (unsigned i = 0; i < count; ++i)
    {
        driver_t *driver = find(names[i]);
        if (driver)
            forget(driver);
        if (driver && driver->name[0])
            return PROCESS_BUSY;
    }
    if (rewrite(CONFIG_PATH, (const char(*)[DRIVER_NAME_CAPACITY])names, count, "") != 0)
        return PROCESS_INVALID;
    char ids[1][DRIVER_NAME_CAPACITY];
    copy_text(ids[0], upper_id, DRIVER_NAME_CAPACITY);
    if (rewrite(STORE_RECORD, (const char(*)[DRIVER_NAME_CAPACITY])ids, 1, "") != 0)
        return PROCESS_INVALID;
    /* the file goes when no line of DRIVERS.CFG starts it any more */
    static char config[CONFIG_CAPACITY];
    char target[48] = "/DRIVERS/";
    unsigned at = 9;
    append_text(target, &at, sizeof(target), file);
    size = 0;
    bool used = false;
    if (fat32_read_file(CONFIG_PATH, (uint8_t *)config, sizeof(config) - 1, &size) == FAT32_OK)
    {
        config[size] = '\0';
        for (unsigned i = 0; config[i] && !used; ++i)
        {
            unsigned k = 0;
            while (file[k] && upper(config[i + k]) == upper(file[k]))
                ++k;
            used = !file[k] && (i == 0 || config[i - 1] == '/');
        }
    }
    if (!used)
        (void)fat32_remove(target, false);
    return 0;
}

/* Returns the PID of a started driver, 0 for the other actions, or a PROCESS_* error:
   NOT_FOUND for an unknown name, BUSY when it runs already, NO_SUCH when it does not run,
   INVALID when DRIVERS.CFG cannot be changed. */
int32_t driver_control(const char *name, uint32_t action, const char *args)
{
    if (action == DRIVER_INSTALL)
        return store_install(name);
    if (action == DRIVER_REMOVE)
        return store_remove(name);
    driver_t *driver = find(name);
    if (!driver)
        return PROCESS_NOT_FOUND;
    if (action == DRIVER_AUTOSTART || action == DRIVER_MANUAL)
        return set_manual(driver, action == DRIVER_MANUAL);
    process_t *process = driver->pid ? process_find(driver->pid) : 0;
    if (action == DRIVER_START || (action == DRIVER_RESTART && !process))
    {
        if (process)
            return PROCESS_BUSY;
        if (action == DRIVER_START)
            copy_text(driver->args, args ? args : "", sizeof(driver->args));
        driver->restarts = 0;
        driver->recent = 0;
        return start(driver);
    }
    if (action != DRIVER_STOP && action != DRIVER_RESTART)
        return PROCESS_INVALID;
    if (!process)
    {
        if (driver->state != DRIVER_RESTARTING)
            return PROCESS_NO_SUCH;
        driver->state = DRIVER_STOPPED;
        return 0;
    }
    driver->restart_requested = action == DRIVER_RESTART;
    process_stop(process);
    /* A stop is done once the driver has ended: its ports and IRQs are the kernel's again,
       and a key pressed right after "driver stop" no longer reaches a driver being stopped. */
    uint32_t pid = driver->pid, start = timer_milliseconds();
    if (action == DRIVER_STOP && process_current && process_current != process)
        while (driver->pid == pid && timer_milliseconds() - start < STOP_WAIT_MS)
            scheduler_sleep(TIMER_MILLISECONDS_PER_TICK);
    return 0;
}

bool device_info(uint32_t index, device_info_t *info)
{
    *info = (device_info_t){.irq = PCI_NO_IRQ};
    const pci_device_t *card = pci_get(index);
    if (card)
    {
        info->kind = DEVICE_PCI;
        info->vendor = card->vendor;
        info->device = card->device;
        info->class_code = card->class_code;
        info->bus = card->bus;
        info->slot = card->slot;
        info->function = card->function;
        info->irq = card->irq;
        for (unsigned i = 0; i < driver_count; ++i)
            if (drivers[i].pci == card || (drivers[i].role == DRIVER_ROLE_USB && drivers[i].pid &&
                                             (uhci_controller(card) || xhci_controller(card) || ehci_controller(card))))
                copy_text(info->driver, drivers[i].name, sizeof(info->driver));
        return true;
    }
    unsigned cards = 0;
    while (pci_get(cards))
        ++cards;
    index -= cards;
    for (unsigned i = 0; i < 2 * ATA_MAX_DEVICES; ++i)
    {
        bool packet = i >= ATA_MAX_DEVICES;
        const ata_device_t *drive =
            packet ? ata_packet_device(i - ATA_MAX_DEVICES) : ata_get_device(i);
        if (!drive || !drive->present || index--)
            continue;
        info->kind = packet ? DEVICE_CD : DEVICE_DISK;
        for (unsigned k = 0; packet && k < driver_count; ++k)
            if (drivers[k].role == DRIVER_ROLE_CD)
                copy_text(info->driver, drivers[k].name, sizeof(info->driver));
        info->bus = drive->io_base == 0x1F0 ? 0 : 1;
        info->slot = drive->drive;
        info->irq = drive->io_base == 0x1F0 ? 14 : 15;
        info->sectors = drive->sectors;
        copy_text(info->name, drive->model, sizeof(info->name));
        return true;
    }
    if (index >= usb_device_count)
        return false;
    const driver_usb_device_t *usb = &usb_devices[index];
    info->kind = DEVICE_USB;
    info->vendor = usb->vendor;
    info->device = usb->product;
    info->class_code = usb->class_code;
    info->bus = usb->bus;
    info->slot = usb->port;
    info->function = usb->address;
    info->sectors = usb->hub_port;
    copy_text(info->name, usb->name, sizeof(info->name));
    for (unsigned k = 0; k < driver_count; ++k)
        if (drivers[k].role == DRIVER_ROLE_USB)
            copy_text(info->driver, drivers[k].name, sizeof(info->driver));
    return true;
}

int32_t driver_irq_enable(uint32_t irq)
{
    driver_t *driver = own_driver();
    if (!driver || irq >= 16 || !(driver->irqs & (1u << irq)))
        return PROCESS_DENIED;
    irq_waiting[irq] &= ~(1u << (unsigned)(driver - drivers));
    if (!irq_waiting[irq])
        arch_irq_mask(irq, false);
    return 0;
}

int32_t driver_publish(uint32_t kind, const void *data, uint32_t size)
{
    driver_t *driver = own_driver();
    if (!driver)
        return PROCESS_DENIED;
    if (kind == DRIVER_PUBLISH_CLOCK)
    {
        if (driver->role != DRIVER_ROLE_CLOCK)
            return PROCESS_DENIED;
        return size == sizeof(rtc_time_t) && rtc_publish((const rtc_time_t *)data) ? 0 : PROCESS_INVALID;
    }
    if (kind == DRIVER_PUBLISH_CD)
    {
        if (driver->role != DRIVER_ROLE_CD)
            return PROCESS_DENIED;
        return cd_answer(data, size) ? 0 : PROCESS_INVALID;
    }
    if (kind == DRIVER_PUBLISH_USB)
    {
        if (driver->role != DRIVER_ROLE_USB)
            return PROCESS_DENIED;
        if (size % sizeof(driver_usb_device_t) || size / sizeof(driver_usb_device_t) > DRIVER_USB_DEVICE_LIMIT)
            return PROCESS_INVALID;
        usb_device_count = size / sizeof(driver_usb_device_t);
        for (uint32_t i = 0; i < size; ++i)
            ((uint8_t *)usb_devices)[i] = ((const uint8_t *)data)[i];
        for (uint32_t i = 0; i < usb_device_count; ++i)
            usb_devices[i].name[sizeof(usb_devices[i].name) - 1] = '\0';
        return 0;
    }
    /* USB keyboards and mice type and point like the PS/2 ones. */
    if (kind == DRIVER_PUBLISH_KEYS || kind == DRIVER_PUBLISH_MOUSE)
    {
        if (driver->role != DRIVER_ROLE_INPUT && driver->role != DRIVER_ROLE_USB)
            return PROCESS_DENIED;
        if (kind == DRIVER_PUBLISH_KEYS)
        {
            if (!size || size > DRIVER_KEYS_LIMIT)
                return PROCESS_INVALID;
            input_driver_keys(data, size);
            return 0;
        }
        const driver_mouse_t *mouse = data;
        bool absolute = size == sizeof(driver_mouse_t) && (mouse->flags & DRIVER_MOUSE_ABSOLUTE);
        int32_t low = absolute ? 0 : -DRIVER_MOUSE_STEP;
        int32_t high = absolute ? (int32_t)DRIVER_MOUSE_SCALE - 1 : DRIVER_MOUSE_STEP;
        if (size != sizeof(driver_mouse_t) || (mouse->flags & ~DRIVER_MOUSE_ABSOLUTE) || mouse->x < low ||
            mouse->x > high || mouse->y < low || mouse->y > high || (mouse->buttons & ~7u) ||
            mouse->wheel < -127 || mouse->wheel > 127)
            return PROCESS_INVALID;
        input_driver_mouse(mouse);
        return 0;
    }
    return PROCESS_INVALID;
}

/* Controller commands that cannot reset the computer or change its memory lines. */
static bool ps2_command_allowed(uint32_t command)
{
    return command == PS2_READ_CONFIG || command == PS2_WRITE_CONFIG || command == PS2_MOUSE_OFF ||
           command == PS2_MOUSE_ON || command == PS2_KEYBOARD_OFF || command == PS2_KEYBOARD_ON ||
           command == PS2_TO_MOUSE;
}

/* Only the mouse commands of the VMware port; it can do much more in some virtual machines. */
static bool vmmouse_allowed(uint32_t command, uint32_t argument)
{
    if (command == VMWARE_GET_VERSION || command == VMMOUSE_STATUS)
        return true;
    if (command == VMMOUSE_DATA)
        return argument >= 1 && argument <= 4;
    return command == VMMOUSE_COMMAND &&
           (argument == VMMOUSE_READ_ID || argument == VMMOUSE_DISABLE ||
            argument == VMMOUSE_REQUEST_RELATIVE || argument == VMMOUSE_REQUEST_ABSOLUTE);
}

/* Packets that only read the disc or ask the drive; none of them writes. */
static bool cd_packet_allowed(const uint8_t packet[12])
{
    static const uint8_t allowed[] = {0x00, 0x03, 0x12, 0x1B, 0x1E, 0x25, 0x28, 0x43, 0x4A, 0x51, 0x5A};
    for (unsigned i = 0; i < sizeof(allowed); ++i)
        if (packet[0] == allowed[i])
            return true;
    return false;
}

int32_t driver_device(uint32_t request, uint32_t a, uint32_t b, uint32_t result[4])
{
    driver_t *driver = own_driver();
    bool input = request >= DRIVER_DEVICE_PS2_STATUS && request <= DRIVER_DEVICE_VMMOUSE;
    bool network = request >= DRIVER_DEVICE_NIC_INFO && request <= DRIVER_DEVICE_NIC_RECEIVE;
    bool cd = request == DRIVER_DEVICE_CD_INFO || request == DRIVER_DEVICE_CD_PACKET;
    bool usb = (request >= DRIVER_DEVICE_USB_INFO && request <= DRIVER_DEVICE_USB_PIPE_CLOSE) ||
               (request >= DRIVER_DEVICE_USB_ATTACH && request <= DRIVER_DEVICE_USB_STORAGE);
    bool sound = request >= DRIVER_DEVICE_SOUND_INFO && request <= DRIVER_DEVICE_SOUND_FILL;
    bool display = request >= DRIVER_DEVICE_GPU_INFO && request <= DRIVER_DEVICE_GPU_RECOVER;
    if (driver && !input && !network && !cd && !usb && !sound && !display)
        return PROCESS_INVALID;
    uint32_t role = input     ? DRIVER_ROLE_INPUT
                    : network ? DRIVER_ROLE_NETWORK
                    : cd      ? DRIVER_ROLE_CD
                    : sound   ? DRIVER_ROLE_SOUND
                    : display ? DRIVER_ROLE_DISPLAY
                              : DRIVER_ROLE_USB;
    if (!driver || driver->role != role || ((network || sound || display) && !driver->pci))
        return PROCESS_DENIED;
    result[0] = result[1] = result[2] = result[3] = 0;
    switch (request)
    {
    case DRIVER_DEVICE_PS2_STATUS:
        result[0] = inb(PS2_CONTROL);
        return 0;
    case DRIVER_DEVICE_PS2_COMMAND:
        if (!ps2_command_allowed(a))
            return PROCESS_DENIED;
        for (unsigned i = 0; i < 100000 && (inb(PS2_CONTROL) & PS2_INPUT_FULL); ++i)
            ;
        outb(PS2_CONTROL, (uint8_t)a);
        return 0;
    case DRIVER_DEVICE_VMMOUSE:
        if (!vmmouse_allowed(a, b))
            return PROCESS_DENIED;
        mouse_vmware_call(a, b, result);
        return 0;
    case DRIVER_DEVICE_NIC_INFO:
        result[0] = (uint32_t)driver->pci->vendor << 16 | driver->pci->device;
        result[1] = driver->pci->irq;
        return 0;
    case DRIVER_DEVICE_NIC_READ:
        return nic_read(a, &result[0]);
    case DRIVER_DEVICE_NIC_WRITE:
        return nic_write(a, b);
    case DRIVER_DEVICE_NIC_SEND:
        if (b < DRIVER_FRAME_MINIMUM || b > DRIVER_FRAME_LIMIT || !process_user_range(a, b, false))
            return PROCESS_INVALID;
        return nic_send((const void *)(uintptr_t)a, b);
    case DRIVER_DEVICE_NIC_RECEIVE:
        if (b < DRIVER_FRAME_LIMIT || !process_user_range(a, b, true))
            return PROCESS_INVALID;
        return nic_receive((void *)(uintptr_t)a, b, result);
    case DRIVER_DEVICE_GPU_INFO:
        return igd_info(a, result);
    case DRIVER_DEVICE_GPU_READ:
        return igd_read(a, &result[0]);
    case DRIVER_DEVICE_GPU_WRITE:
        return igd_write(a, b);
    case DRIVER_DEVICE_GPU_RESIZE:
        if (!video_firmware_resize(a >> 16, a & 0xFFFFu, b))
            return PROCESS_INVALID;
        session_display_changed(true);
        return 0;
    case DRIVER_DEVICE_GPU_FLIP: /* a: bit 0 page flipping, bit 1 acceleration, bit 2 the 3D pipeline,
                                    bit 3 programs give the GPU all it can draw (DRAW=ALL), bit 4 no
                                    blur on the GPU (BLUR=OFF), bit 5 no lens on it (LENS=OFF), bit 6 recovery after a hang (RECOVER=ON) */
        igd_flip_allow((a & 1u) != 0, (a & 3u) == 3u, (a & 7u) == 7u);
        igd_draw_everything((a & 15u) == 15u);
        igd_blur_off((a & 16u) != 0);
        igd_lens_off((a & 32u) != 0);
        (void)igd_gpu_recover((a & 64u) != 0);
        if (a & 1u)
            session_flip_allowed();
        return 0;
    case DRIVER_DEVICE_GPU_CLOCK:
        if (a > 2u)
            return PROCESS_INVALID;
        igd_gpu_clock(a);
        igd_gpu_rc6((b & 1u) != 0);
        return 0;
    case DRIVER_DEVICE_GPU_MIRROR:
        if (a > 1u)
            return PROCESS_INVALID;
        return igd_mirror(a != 0);
    case DRIVER_DEVICE_GPU_HANG_TEST:
        return igd_gpu_hang_test();
    case DRIVER_DEVICE_GPU_RECOVER:
        if (a > 1u)
            return PROCESS_INVALID;
        return igd_gpu_recover(a != 0);
    case DRIVER_DEVICE_GPU_EXTEND:
    {
        /* a: the layout (0 off, EXTEND_* + 1); bit 8: plane A off for EXTEND_MONITOR; bit 9:
           the compositor is not told yet, and a of only bit 9 tells it (GPUDEBUG.CFG's slow steps) */
        if (a == 0x200u)
        {
            session_trace_begin();
            session_display_changed(true);
            return 0;
        }
        uint32_t layout = a & 0xFFu;
        if (layout > EXTEND_LAYOUTS || (a & ~0x3FFu) || (layout && !session_compositor()))
            return layout > EXTEND_LAYOUTS || (a & ~0x3FFu) ? PROCESS_INVALID : PROCESS_NO_DESKTOP;
        bool was = igd_extended(0, 0);
        int32_t done = igd_extend(layout, b >> 16, b & 0xFFFFu, (a & 0x100u) != 0);
        if (done == 0 || was != igd_extended(0, 0))
            session_display_changed((a & 0x200u) == 0);
        return done;
    }
    case DRIVER_DEVICE_SOUND_INFO:
        result[0] = (uint32_t)driver->pci->vendor << 16 | driver->pci->device;
        result[1] = driver->pci->irq;
        result[2] = AC97_DESCRIPTORS;
        result[3] = AC97_PERIOD_BYTES;
        return 0;
    case DRIVER_DEVICE_SOUND_MIXER_READ:
        return hda_card(driver) ? hda_verb(a, &result[0]) : sound_mixer_read(a, &result[0]);
    case DRIVER_DEVICE_SOUND_MIXER_WRITE:
        if (hda_card(driver))
            return b ? PROCESS_INVALID : hda_verb(a, &result[0]);
        return sound_mixer_write(a, b);
    case DRIVER_DEVICE_SOUND_READ:
        return hda_card(driver) ? hda_read(a, &result[0]) : sound_read(a, &result[0]);
    case DRIVER_DEVICE_SOUND_WRITE:
        return hda_card(driver) ? hda_write(a, b) : sound_write(a, b);
    case DRIVER_DEVICE_SOUND_RESET:
        return hda_card(driver) ? hda_reset() : sound_reset();
    case DRIVER_DEVICE_SOUND_FILL:
        if (!process_user_range(b, AC97_PERIOD_BYTES, false))
            return PROCESS_INVALID;
        return hda_card(driver) ? hda_fill(a, (const void *)(uintptr_t)b) : sound_fill(a, (const void *)(uintptr_t)b);
    case DRIVER_DEVICE_USB_INFO:
        result[0] = uhci_ports() + xhci_ports() + ehci_ports();
        return 0;
    case DRIVER_DEVICE_USB_PORT:
        if (a >= uhci_ports() + xhci_ports())
            return ehci_port(a - uhci_ports() - xhci_ports(), b, result);
        if (a >= uhci_ports())
            return xhci_port(a - uhci_ports(), b, result);
        result[1] = a / 2u;
        result[2] = a % 2u + 1u;
        return uhci_port(a, b, &result[0]);
    case DRIVER_DEVICE_USB_CONTROL:
    {
        if (!process_user_range(a, sizeof(driver_usb_control_t), false))
            return PROCESS_INVALID;
        driver_usb_control_t control = *(const driver_usb_control_t *)(uintptr_t)a;
        bool in = (control.setup[0] & 0x80u) != 0;
        if (control.length && !process_user_range(control.buffer, control.length, in))
            return PROCESS_INVALID;
        if (control.bus >= EHCI_BUS_FIRST)
            return ehci_control(&control, (uint8_t *)(uintptr_t)control.buffer, result);
        if (control.bus >= XHCI_BUS_FIRST)
            return xhci_control(&control, (uint8_t *)(uintptr_t)control.buffer, result);
        return uhci_control(&control, (uint8_t *)(uintptr_t)control.buffer, result);
    }
    case DRIVER_DEVICE_USB_PIPE_OPEN:
    {
        if (!process_user_range(a, sizeof(driver_usb_pipe_t), false))
            return PROCESS_INVALID;
        driver_usb_pipe_t pipe = *(const driver_usb_pipe_t *)(uintptr_t)a;
        if (pipe.bus >= EHCI_BUS_FIRST)
            return ehci_pipe_open(&pipe, &result[0]);
        if (pipe.bus >= XHCI_BUS_FIRST)
            return xhci_pipe_open(&pipe, &result[0]);
        return uhci_pipe_open(&pipe, &result[0]);
    }
    case DRIVER_DEVICE_USB_PIPE_READ:
        if (!process_user_range(b, DRIVER_USB_REPORT_LIMIT, true))
            return PROCESS_INVALID;
        if (a >= EHCI_PIPE_FIRST)
            return ehci_pipe_read(a, (uint8_t *)(uintptr_t)b, result);
        if (a >= XHCI_PIPE_FIRST)
            return xhci_pipe_read(a, (uint8_t *)(uintptr_t)b, result);
        return uhci_pipe_read(a, (uint8_t *)(uintptr_t)b, result);
    case DRIVER_DEVICE_USB_PIPE_CLOSE:
        if (a >= EHCI_PIPE_FIRST)
            return ehci_pipe_close(a);
        if (a >= XHCI_PIPE_FIRST)
            return xhci_pipe_close(a);
        return uhci_pipe_close(a);
    case DRIVER_DEVICE_USB_ATTACH:
    {
        if (!process_user_range(a, sizeof(driver_usb_attach_t), false))
            return PROCESS_INVALID;
        driver_usb_attach_t attach = *(const driver_usb_attach_t *)(uintptr_t)a;
        if (attach.bus >= EHCI_BUS_FIRST)
            return ehci_device_attach(&attach);
        return attach.bus >= XHCI_BUS_FIRST ? xhci_device_attach(&attach) : 0;
    }
    case DRIVER_DEVICE_USB_DETACH:
        if (b)
            usb_disk_gone(a, b);
        if (a >= EHCI_BUS_FIRST)
            return ehci_device_detach(a, b);
        return a < XHCI_BUS_FIRST ? 0 : xhci_device_detach(a, b);
    case DRIVER_DEVICE_USB_STORAGE:
    {
        if (!process_user_range(a, sizeof(driver_usb_storage_t), false))
            return PROCESS_INVALID;
        driver_usb_storage_t storage = *(const driver_usb_storage_t *)(uintptr_t)a;
        if (storage.bus >= DRIVER_USB_BUSES || (storage.flags & DRIVER_USB_LOW_SPEED) || !storage.address ||
            storage.address > 127u ||
            !storage.endpoint_in || storage.endpoint_in > 15u || !storage.endpoint_out ||
            storage.endpoint_out > 15u || !storage.max_in || !storage.max_out)
            return PROCESS_INVALID;
        int32_t disk = usb_disk_add(&storage, &result[2]);
        if (disk < 0)
            return disk == -1 ? PROCESS_BUSY : disk == -3 ? PROCESS_READ_ERROR : PROCESS_NO_SUCH;
        result[0] = (uint32_t)disk;
        result[1] = (uint8_t)vfs_disk_added((unsigned)disk);
        return 0;
    }
    case DRIVER_DEVICE_USB_HUB:
        return a >= XHCI_BUS_FIRST && a < EHCI_BUS_FIRST ? xhci_hub(a, b) : 0;
    case DRIVER_DEVICE_USB_BULK:
    {
        if (!process_user_range(a, sizeof(driver_usb_bulk_t), false))
            return PROCESS_INVALID;
        driver_usb_bulk_t bulk = *(const driver_usb_bulk_t *)(uintptr_t)a;
        bool in = (bulk.endpoint & 0x80u) != 0;
        if (!bulk.length || bulk.length > DRIVER_USB_BULK_LIMIT ||
            !process_user_range(bulk.buffer, bulk.length, in))
            return PROCESS_INVALID;
        if (bulk.bus >= EHCI_BUS_FIRST)
            return ehci_bulk(&bulk, (uint8_t *)(uintptr_t)bulk.buffer, result);
        if (bulk.bus < XHCI_BUS_FIRST)
            return uhci_bulk(&bulk, (uint8_t *)(uintptr_t)bulk.buffer, result);
        return xhci_bulk(&bulk, (uint8_t *)(uintptr_t)bulk.buffer, result);
    }
    case DRIVER_DEVICE_CD_INFO:
        for (unsigned i = 0; i < ATA_MAX_DEVICES; ++i)
            if (ata_packet_device(i)->present)
                result[0] |= 1u << i;
        return 0;
    case DRIVER_DEVICE_CD_PACKET:
    {
        if (!process_user_range(a, sizeof(driver_cd_packet_t), false))
            return PROCESS_INVALID;
        driver_cd_packet_t request_copy = *(const driver_cd_packet_t *)(uintptr_t)a;
        const driver_cd_packet_t *packet = &request_copy;
        if (packet->drive >= ATA_MAX_DEVICES || !ata_packet_device(packet->drive)->present ||
            packet->size > DRIVER_CD_DATA_LIMIT ||
            (packet->size && !process_user_range(packet->buffer, packet->size, true)))
            return PROCESS_INVALID;
        if (!cd_packet_allowed(packet->packet))
            return PROCESS_DENIED;
        uint8_t error;
        if (!ata_packet(packet->drive, packet->packet, (uint8_t *)(uintptr_t)packet->buffer, packet->size,
                        &result[0], &error))
            result[1] = 0x100u | error;
        return 0;
    }
    default:
        return PROCESS_INVALID;
    }
}

bool driver_network_settings(const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    const char *settings = "/DRIVERS/NETWORK.CFG";
    if (!level_canonical_path(path, canonical))
        return false;
    unsigned i = 0;
    while (settings[i] && canonical[i] == settings[i])
        ++i;
    return !settings[i] && !canonical[i];
}
