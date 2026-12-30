#include "ehci.h"
#include "pci.h"
#include "pmm.h"
#include "process_api.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

/* EHCI controllers (PCI class 0C:03:20). One asynchronous list: a head that never runs and a
   pool of queue heads, one for each endpoint in use, which stay in the list; a transfer hangs
   its descriptors on an idle queue head (as SeaBIOS does), so it never waits for the
   controller. Only a queue head that leaves the list (the pool is full, its device went or a
   transfer timed out) waits for the doorbell's answer, after which the controller holds
   nothing of it. The periodic list is the same chain of the pipes' queue heads in every
   frame. */

/* The registers come after the HPET's in the device window, one page per controller */
#define REGISTERS_OFFSET (DEVICE_REGISTERS + 3u * 1024u * 1024u)

/* Capability registers */
#define CAP_LENGTH 0x00u
#define CAP_HCSPARAMS 0x04u
#define CAP_HCCPARAMS 0x08u
/* Operational registers */
#define OP_USBCMD 0x00u
#define OP_USBSTS 0x04u
#define OP_USBINTR 0x08u
#define OP_FRINDEX 0x0Cu
#define OP_SEGMENT 0x10u
#define OP_PERIODIC 0x14u
#define OP_ASYNC 0x18u
#define OP_CONFIG 0x40u
#define OP_PORTSC 0x44u

#define CMD_RUN 0x1u
#define CMD_RESET 0x2u
#define CMD_PERIODIC 0x10u
#define CMD_ASYNC 0x20u
#define CMD_DOORBELL 0x40u
#define CMD_THRESHOLD (8u << 16)
#define STS_DOORBELL 0x20u
#define STS_HALTED 0x1000u

#define PORT_CONNECTED 0x0001u
#define PORT_CONNECT_CHANGE 0x0002u
#define PORT_ENABLED 0x0004u
#define PORT_ENABLE_CHANGE 0x0008u
#define PORT_CURRENT_CHANGE 0x0020u
#define PORT_RESET 0x0100u
#define PORT_LINE 0x0C00u
#define PORT_LINE_K 0x0400u /* a low-speed device pulls the line so */
#define PORT_POWER 0x1000u
#define PORT_OWNER 0x2000u
#define PORT_CHANGES (PORT_CONNECT_CHANGE | PORT_ENABLE_CHANGE | PORT_CURRENT_CHANGE)

#define LINK_TERMINATE 0x1u
#define LINK_QH 0x2u

/* The token of a transfer descriptor (qTD) and of the overlay of a queue head */
#define TOKEN_ACTIVE 0x80u
#define TOKEN_HALTED 0x40u
#define TOKEN_ERRORS 0x3Cu /* data buffer, babble, transaction error, missed micro-frame */
#define TOKEN_PING 0x01u
#define TOKEN_THREE_ERRORS (3u << 10)
#define TOKEN_TOGGLE (1u << 31)
#define PID_OUT 0u
#define PID_IN 1u
#define PID_SETUP 2u

/* Endpoint characteristics and capabilities of a queue head */
#define QH_HEAD (1u << 15)
#define QH_TOGGLE_FROM_TD (1u << 14)
#define QH_CONTROL_ENDPOINT (1u << 27)
#define EPS_FULL 0u
#define EPS_LOW 1u
#define EPS_HIGH 2u

#define CONTROL_MS 1000u
#define BULK_MS 8000u
#define BULK_SPIN_MS 4u
#define DOORBELL_MS 20u
#define TD_BYTES (5u * 4096u) /* a descriptor reaches five pages */
#define BULK_PAGES (DRIVER_USB_BULK_LIMIT / 4096u)
#define BULK_TDS ((DRIVER_USB_BULK_LIMIT + TD_BYTES - 1u) / TD_BYTES)
#define PORT_LIMIT 15u

/* The schedule page. Queue heads take 96 bytes and descriptors 64, room for the 64-bit
   forms; every one starts on 32 bytes. */
#define HEAD_QH 0u
#define POOL_QH(index) (2560u + (index) * 96u)
#define POOL 15u
#define PIPE_QH(index) (384u + (index) * 96u)
#define CONTROL_TD(index) (1280u + (index) * 64u)
#define STOP_TD 1536u
#define BULK_TD(index) (1600u + (index) * 64u)
#define PIPE_TD(index) (2048u + (index) * 64u)
/* The buffer page: the data of control transfers, the setup packet, the reports */
#define SETUP_OFFSET DRIVER_USB_CONTROL_LIMIT
#define REPORT_OFFSET 2048u

typedef struct
{
    bool used;
    uint8_t flags;   /* DRIVER_USB_* speed */
    uint8_t tt_hub;  /* the high-speed hub whose Transaction Translator reaches a slower device */
    uint8_t tt_port;
} device_t;

typedef struct
{
    bool open;
    uint8_t address;
    uint8_t endpoint;
    uint8_t flags;
    uint16_t max_packet;
} pipe_t;

/* A queue head of the asynchronous pool: the endpoint it is for */
typedef struct
{
    bool linked;
    bool busy; /* a transfer runs on it: not to be taken for another endpoint */
    uint8_t address;
    uint8_t endpoint; /* with bit 7 for IN; control endpoints have bit 6 */
    uint8_t flags, tt_hub, tt_port;
    uint16_t max_packet;
    uint32_t used; /* when it was last used, to give the oldest away */
} slot_t;

typedef struct
{
    const pci_device_t *pci;
    volatile uint8_t *base;
    volatile uint8_t *op;
    uint32_t ports;
    bool companions; /* full- and low-speed devices on the root ports go to UHCI */
    uint32_t frames, schedule, buffers;
    uint32_t bulk_pages[BULK_PAGES];
    uint32_t generation;
    bool bulk_busy;
    uint16_t toggles[2][128]; /* [in][address]: bit n is the data toggle of endpoint n */
    device_t devices[128];
    device_t pending; /* the device at address 0 before SET_ADDRESS */
    pipe_t pipes[DRIVER_USB_PIPES];
    slot_t slots[POOL];
    uint32_t uses;
} controller_t;

static controller_t controllers[EHCI_CONTROLLER_LIMIT];
static uint32_t controller_count;
static bool running;

static void barrier(void)
{
    __asm__ volatile("" ::: "memory");
}

static uint32_t read32(volatile uint8_t *base, uint32_t offset)
{
    return *(volatile uint32_t *)(base + offset);
}

static void write32(volatile uint8_t *base, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(base + offset) = value;
}

static void wait_ms(uint32_t milliseconds)
{
    uint32_t start = timer_milliseconds();
    while (timer_milliseconds() - start < milliseconds)
        __asm__ volatile("pause");
}

static bool wait_bits(volatile uint8_t *base, uint32_t offset, uint32_t mask, uint32_t value, uint32_t ms)
{
    uint32_t start = timer_milliseconds();
    while ((read32(base, offset) & mask) != value)
    {
        if (timer_milliseconds() - start >= ms)
            return false;
        /* a breath between reads: under a hypervisor each read stops the processor, and
           reading on and on keeps the emulated controller from its own work */
        for (unsigned i = 0; i < 200; ++i)
            __asm__ volatile("pause");
    }
    return true;
}

static void clear_page(uint32_t frame)
{
    uint32_t *words = phys_to_virt(frame);
    for (unsigned i = 0; i < 1024; ++i)
        words[i] = 0;
}

/* A queue head or descriptor as words, and its address for the controller */
static volatile uint32_t *words(const controller_t *c, uint32_t offset)
{
    return (volatile uint32_t *)((uint8_t *)phys_to_virt(c->schedule) + offset);
}

static uint32_t address_of(const controller_t *c, uint32_t offset)
{
    return c->schedule + offset;
}

static uint8_t *buffer(const controller_t *c, uint32_t offset)
{
    return (uint8_t *)phys_to_virt(c->buffers) + offset;
}

static void clear_words(volatile uint32_t *at, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        at[i] = 0;
}

/* A transfer descriptor: next, alternate next, token, five buffer pages */
static void td_fill(const controller_t *c, uint32_t offset, uint32_t next, uint32_t alternate, uint32_t pid,
                    uint32_t length, bool toggle, const uint32_t *pages, uint32_t first)
{
    volatile uint32_t *td = words(c, offset);
    clear_words(td, 16);
    td[0] = next;
    td[1] = alternate;
    for (unsigned i = 0; i < 5 && pages; ++i)
        td[3 + i] = pages[i] + (i == 0 ? first : 0);
    barrier();
    td[2] = (toggle ? TOKEN_TOGGLE : 0) | length << 16 | TOKEN_THREE_ERRORS | pid << 8 | TOKEN_ACTIVE;
}

static uint32_t td_token(const controller_t *c, uint32_t offset)
{
    return words(c, offset)[2];
}

static uint32_t error_of(uint32_t token)
{
    if (!(token & TOKEN_HALTED))
        return 0;
    /* halted without a bus error: the endpoint stalled */
    return token & TOKEN_ERRORS ? DRIVER_USB_ERROR_OTHER : DRIVER_USB_ERROR_STALL;
}

/* Fills a queue head for one endpoint of a device; the transfer starts with first */
static void qh_fill(controller_t *c, uint32_t offset, uint8_t address, uint8_t endpoint, uint16_t max_packet,
                    uint8_t flags, const device_t *device, bool control, uint32_t first, bool toggle,
                    uint32_t smask)
{
    volatile uint32_t *qh = words(c, offset);
    uint32_t speed = flags & DRIVER_USB_HIGH_SPEED ? EPS_HIGH : flags & DRIVER_USB_LOW_SPEED ? EPS_LOW : EPS_FULL;
    uint32_t link = qh[0];
    clear_words(qh, 24);
    qh[0] = link;
    qh[1] = (uint32_t)address | (uint32_t)endpoint << 8 | speed << 12 | (control ? QH_TOGGLE_FROM_TD : 0) |
            (uint32_t)max_packet << 16 | (control && speed != EPS_HIGH ? QH_CONTROL_ENDPOINT : 0) |
            (speed == EPS_HIGH && !smask ? 4u << 28 : 0);
    uint32_t split = 0;
    if (speed != EPS_HIGH && device && device->tt_hub)
        split = (uint32_t)device->tt_port << 23 | (uint32_t)device->tt_hub << 16 | (smask ? 0x1Cu << 8 : 0);
    qh[2] = 1u << 30 | split | smask;
    qh[3] = 0;
    qh[4] = first;
    qh[5] = LINK_TERMINATE;
    qh[6] = toggle ? TOKEN_TOGGLE : 0;
    barrier();
}

/* The asynchronous list */

static void link_async(controller_t *c, uint32_t offset)
{
    volatile uint32_t *head = words(c, HEAD_QH), *qh = words(c, offset);
    qh[0] = head[0];
    barrier();
    head[0] = address_of(c, offset) | LINK_QH;
    barrier();
}

/* Takes a queue head out of the list and rings the doorbell: once the controller answers,
   it holds nothing of it any more. */
static void unlink_async(controller_t *c, uint32_t offset)
{
    uint32_t target = address_of(c, offset) | LINK_QH;
    uint32_t at = HEAD_QH;
    for (unsigned guard = 0; guard < POOL + 2u; ++guard)
    {
        volatile uint32_t *qh = words(c, at);
        if (qh[0] == target)
        {
            qh[0] = words(c, offset)[0];
            break;
        }
        uint32_t next = qh[0] & ~0x1Fu;
        if (next == address_of(c, HEAD_QH))
            return;
        at = next - c->schedule;
    }
    barrier();
    /* an earlier ring is answered first: its answer says nothing about this queue head */
    (void)wait_bits(c->op, OP_USBCMD, CMD_DOORBELL, 0, DOORBELL_MS);
    write32(c->op, OP_USBSTS, STS_DOORBELL);
    write32(c->op, OP_USBCMD, read32(c->op, OP_USBCMD) | CMD_DOORBELL);
    (void)wait_bits(c->op, OP_USBSTS, STS_DOORBELL, STS_DOORBELL, DOORBELL_MS);
    write32(c->op, OP_USBSTS, STS_DOORBELL);
}

/* Wakes the controller for a transfer just hung on a queue head: the doorbell, which a real
   controller just answers (unlink_async waits for that answer before it rings), and which
   wakes one that walks an idle list slowly (QEMU's) */
static void kick(controller_t *c)
{
    /* QEMU's controller walks no list while the answer of an earlier ring is unread */
    if (read32(c->op, OP_USBSTS) & STS_DOORBELL)
        write32(c->op, OP_USBSTS, STS_DOORBELL);
    uint32_t command = read32(c->op, OP_USBCMD);
    if (!(command & CMD_DOORBELL))
        write32(c->op, OP_USBCMD, command | CMD_DOORBELL);
}

static void forget_slot(controller_t *c, unsigned index)
{
    if (c->slots[index].linked)
        unlink_async(c, POOL_QH(index));
    c->slots[index].linked = false;
}

/* The queue head of an endpoint, linked in and idle: found in the pool or made there */
static int take_slot(controller_t *c, uint8_t address, uint8_t endpoint, uint16_t max_packet, uint8_t flags,
                     const device_t *device, bool control)
{
    uint8_t tt_hub = device ? device->tt_hub : 0, tt_port = device ? device->tt_port : 0;
    int found = -1, oldest = -1;
    for (unsigned i = 0; i < POOL; ++i)
    {
        slot_t *slot = &c->slots[i];
        if (slot->linked && slot->address == address && slot->endpoint == endpoint &&
            slot->max_packet == max_packet && slot->flags == flags && slot->tt_hub == tt_hub &&
            slot->tt_port == tt_port)
        {
            found = (int)i;
            break;
        }
        if (!slot->busy && (oldest < 0 || !slot->linked ||
                            (c->slots[oldest].linked && slot->used < c->slots[oldest].used)))
            oldest = (int)i;
    }
    if (found < 0)
    {
        if (oldest < 0)
            return -1;
        found = oldest;
        forget_slot(c, (unsigned)found);
        qh_fill(c, POOL_QH(found), address, endpoint & 15u, max_packet, flags, device, control, LINK_TERMINATE,
                false, 0);
        link_async(c, POOL_QH(found));
        c->slots[found] = (slot_t){.linked = true, .address = address, .endpoint = endpoint, .flags = flags,
                                   .tt_hub = tt_hub, .tt_port = tt_port, .max_packet = max_packet};
    }
    c->slots[found].busy = true;
    c->slots[found].used = ++c->uses;
    return found;
}

/* While a transfer waits: an answered ring is read, so the controller goes on walking */
static void read_answer(controller_t *c)
{
    if (read32(c->op, OP_USBSTS) & STS_DOORBELL)
        write32(c->op, OP_USBSTS, STS_DOORBELL);
}

/* Hangs descriptors from first on an idle queue head, the toggle in its copy */
static void start_on(controller_t *c, int slot, uint32_t first, bool toggle)
{
    volatile uint32_t *qh = words(c, POOL_QH(slot));
    qh[5] = LINK_TERMINATE;
    qh[6] = toggle ? TOKEN_TOGGLE : 0; /* idle, and no longer halted */
    barrier();
    qh[4] = first;
    barrier();
    kick(c);
}

/* After a transfer: the queue head is idle again once its copy of the last descriptor was
   written back; then it points nowhere, so no descriptor of a later transfer runs on it.
   False when it still runs (a timeout): it leaves the list. */
static bool end_on(controller_t *c, int slot)
{
    volatile uint32_t *qh = words(c, POOL_QH(slot));
    uint32_t start = timer_milliseconds();
    while (qh[6] & TOKEN_ACTIVE)
        if (timer_milliseconds() - start >= 2u)
        {
            forget_slot(c, (unsigned)slot);
            c->slots[slot].busy = false;
            return false;
        }
    qh[4] = LINK_TERMINATE;
    qh[5] = LINK_TERMINATE;
    barrier();
    c->slots[slot].busy = false;
    return true;
}

/* Devices */

static controller_t *controller_of(uint32_t bus)
{
    if (!running || bus < EHCI_BUS_FIRST || bus - EHCI_BUS_FIRST >= controller_count)
        return 0;
    return &controllers[bus - EHCI_BUS_FIRST];
}

static const device_t *device_of(const controller_t *c, uint32_t address)
{
    if (!address)
        return c->pending.used ? &c->pending : 0;
    return c->devices[address & 127u].used ? &c->devices[address & 127u] : 0;
}

int32_t ehci_device_attach(const driver_usb_attach_t *request)
{
    controller_t *c = controller_of(request->bus);
    if (!c || request->hub_address > 127)
        return PROCESS_INVALID;
    device_t device = {.used = true, .flags = request->flags};
    if (!(request->flags & DRIVER_USB_HIGH_SPEED))
    {
        /* slower devices only behind a hub: the nearest high-speed one translates for them */
        const device_t *hub = request->hub_address ? device_of(c, request->hub_address) : 0;
        if (!hub)
            return PROCESS_INVALID;
        if (hub->flags & DRIVER_USB_HIGH_SPEED)
        {
            device.tt_hub = request->hub_address;
            device.tt_port = request->hub_port;
        }
        else
        {
            device.tt_hub = hub->tt_hub;
            device.tt_port = hub->tt_port;
        }
        if (!device.tt_hub)
            return PROCESS_INVALID;
    }
    c->pending = device;
    return 0;
}

int32_t ehci_device_detach(uint32_t bus, uint32_t address)
{
    controller_t *c = controller_of(bus);
    if (!c || address > 127)
        return PROCESS_INVALID;
    if (address)
        c->devices[address].used = false;
    else
        c->pending.used = false;
    c->toggles[0][address] = c->toggles[1][address] = 0;
    for (unsigned i = 0; i < POOL; ++i)
        if (c->slots[i].linked && c->slots[i].address == address && !c->slots[i].busy)
            forget_slot(c, i);
    return 0;
}

/* Start */

static void take_from_firmware(controller_t *c)
{
    uint32_t offset = read32(c->base, CAP_HCCPARAMS) >> 8 & 0xFFu;
    for (unsigned guard = 0; offset >= 0x40u && guard < 16; ++guard)
    {
        uint32_t value = pci_read(c->pci, offset);
        if ((value & 0xFFu) == 1u) /* USB legacy support */
        {
            pci_write(c->pci, offset, value | 1u << 24);
            uint32_t start = timer_milliseconds();
            while ((pci_read(c->pci, offset) & 1u << 16) && timer_milliseconds() - start < 1000u)
                ;
            /* no SMIs any more; the status bits are cleared by writing them */
            pci_write(c->pci, offset + 4u, 0xE0000000u);
        }
        offset = value >> 8 & 0xFFu;
    }
}

static void stop(controller_t *c)
{
    write32(c->op, OP_USBCMD, read32(c->op, OP_USBCMD) & ~(CMD_RUN | CMD_ASYNC | CMD_PERIODIC));
    (void)wait_bits(c->op, OP_USBSTS, STS_HALTED, STS_HALTED, 20);
    write32(c->op, OP_USBINTR, 0);
    write32(c->op, OP_CONFIG, 0); /* the ports go back to the companion controllers */
}

static bool allocate(controller_t *c)
{
    if (!c->frames)
        c->frames = pmm_alloc();
    if (!c->schedule)
        c->schedule = pmm_alloc();
    if (!c->buffers)
        c->buffers = pmm_alloc();
    bool all = c->frames && c->schedule && c->buffers;
    for (unsigned i = 0; i < BULK_PAGES; ++i)
    {
        if (!c->bulk_pages[i])
            c->bulk_pages[i] = pmm_alloc();
        all = all && c->bulk_pages[i];
    }
    return all;
}

static void build_schedule(controller_t *c)
{
    clear_page(c->schedule);
    clear_page(c->buffers);
    ++c->generation;
    for (unsigned i = 0; i < 128; ++i)
    {
        c->devices[i].used = false;
        c->toggles[0][i] = c->toggles[1][i] = 0;
    }
    c->pending.used = false;
    for (unsigned i = 0; i < POOL; ++i)
        c->slots[i] = (slot_t){.linked = false};
    c->uses = 0;
    /* the head of the asynchronous list points to itself and never runs */
    volatile uint32_t *head = words(c, HEAD_QH);
    head[0] = address_of(c, HEAD_QH) | LINK_QH;
    head[1] = QH_HEAD | EPS_HIGH << 12 | 64u << 16;
    head[2] = 1u << 30;
    head[4] = head[5] = LINK_TERMINATE;
    head[6] = TOKEN_HALTED;
    words(c, STOP_TD)[0] = words(c, STOP_TD)[1] = LINK_TERMINATE;
    /* the pipes' queue heads, one chain, idle until a pipe opens */
    for (unsigned i = 0; i < DRIVER_USB_PIPES; ++i)
    {
        volatile uint32_t *qh = words(c, PIPE_QH(i));
        qh[0] = i + 1 < DRIVER_USB_PIPES ? address_of(c, PIPE_QH(i + 1)) | LINK_QH : LINK_TERMINATE;
        qh[1] = EPS_HIGH << 12 | 64u << 16;
        qh[2] = 1u << 30 | 0x01u; /* a periodic queue head needs a micro-frame even when idle */
        qh[4] = qh[5] = LINK_TERMINATE;
        c->pipes[i].open = false;
    }
    uint32_t *frames = phys_to_virt(c->frames);
    for (unsigned i = 0; i < 1024; ++i)
        frames[i] = address_of(c, PIPE_QH(0)) | LINK_QH;
    barrier();
}

static bool start(controller_t *c, uint32_t window)
{
    const pci_device_t *pci = c->pci;
    uint32_t bar = pci->bars[0];
    if ((bar & 1u) || ((bar & 6u) == 4u && pci_read(pci, 0x14)) || !(bar & ~0xFFFu))
        return false;
    uint32_t physical = bar & ~0xFu;
    if (!vmm_map_registers(window, physical & ~0xFFFu, 4096u))
        return false;
    c->base = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + window + (physical & 0xFFFu));
    uint32_t command = pci_read(pci, PCI_COMMAND) & 0xFFFFu;
    pci_write(pci, PCI_COMMAND, command | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    uint32_t caplength = read32(c->base, CAP_LENGTH) & 0xFFu;
    if (caplength < 0x10u || (physical & 0xFFFu) + caplength + OP_PORTSC + 4u * PORT_LIMIT > 4096u)
        return false;
    c->op = c->base + caplength;
    uint32_t params = read32(c->base, CAP_HCSPARAMS);
    c->ports = params & 0xFu;
    c->companions = (params >> 12 & 0xFu) != 0;
    take_from_firmware(c);
    stop(c);
    write32(c->op, OP_USBCMD, CMD_RESET);
    if (!wait_bits(c->op, OP_USBCMD, CMD_RESET, 0, 250))
        return false;
    if (!allocate(c))
        return false;
    build_schedule(c);
    if (read32(c->base, CAP_HCCPARAMS) & 1u)
        write32(c->op, OP_SEGMENT, 0); /* 64-bit capable: all memory here is below 4 GiB */
    write32(c->op, OP_USBINTR, 0);
    write32(c->op, OP_FRINDEX, 0);
    write32(c->op, OP_PERIODIC, c->frames);
    write32(c->op, OP_ASYNC, address_of(c, HEAD_QH));
    write32(c->op, OP_USBSTS, 0x3Fu);
    write32(c->op, OP_USBCMD, CMD_THRESHOLD | CMD_ASYNC | CMD_PERIODIC | CMD_RUN);
    write32(c->op, OP_CONFIG, 1); /* every port is ours now */
    if (!wait_bits(c->op, OP_USBSTS, STS_HALTED, 0, 20))
        return false;
    if (params & 0x10u) /* the ports are powered one by one */
    {
        for (uint32_t p = 0; p < c->ports; ++p)
        {
            uint32_t value = read32(c->op, OP_PORTSC + 4u * p) & ~PORT_CHANGES;
            write32(c->op, OP_PORTSC + 4u * p, value | PORT_POWER);
        }
    }
    wait_ms(20);
    return true;
}

bool ehci_controller(const void *pci_device)
{
    for (uint32_t i = 0; running && i < controller_count; ++i)
        if (controllers[i].pci == pci_device)
            return true;
    return false;
}

uint32_t ehci_attach(void)
{
    if (running)
        return controller_count;
    controller_count = 0;
    for (unsigned index = 0; controller_count < EHCI_CONTROLLER_LIMIT; ++index)
    {
        const pci_device_t *pci = pci_get(index);
        if (!pci)
            break;
        if (pci->class_code != 0x0C0320u)
            continue;
        controller_t *c = &controllers[controller_count];
        c->pci = pci;
        c->op = 0;
        if (start(c, REGISTERS_OFFSET + controller_count * 4096u))
            ++controller_count;
        else if (c->op)
            stop(c);
    }
    running = controller_count != 0;
    return controller_count;
}

void ehci_detach(void)
{
    for (uint32_t i = 0; running && i < controller_count; ++i)
    {
        controller_t *c = &controllers[i];
        stop(c);
        pci_write(c->pci, PCI_COMMAND, pci_read(c->pci, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    }
    running = false;
}

uint32_t ehci_ports(void)
{
    uint32_t count = 0;
    for (uint32_t i = 0; running && i < controller_count; ++i)
        count += controllers[i].ports;
    return count;
}

/* Ports */

static uint32_t port_status(uint32_t value)
{
    if (value & PORT_OWNER)
        return 0; /* the companion controller has the device */
    return (value & PORT_CONNECTED ? DRIVER_USB_STATUS_CONNECTED : 0) |
           (value & PORT_ENABLED ? DRIVER_USB_STATUS_ENABLED | DRIVER_USB_STATUS_HIGH_SPEED : 0) |
           (value & PORT_CONNECT_CHANGE ? DRIVER_USB_STATUS_CHANGED : 0);
}

/* A device that is not high-speed: its companion controller takes the port */
static void give_away(controller_t *c, uint32_t port)
{
    if (c->companions)
        write32(c->op, port, (read32(c->op, port) & ~PORT_CHANGES) | PORT_OWNER);
}

int32_t ehci_port(uint32_t number, uint32_t action, uint32_t result[4])
{
    uint32_t index = 0;
    while (running && index < controller_count && number >= controllers[index].ports)
        number -= controllers[index++].ports;
    if (!running || index >= controller_count)
        return PROCESS_INVALID;
    controller_t *c = &controllers[index];
    uint32_t port = OP_PORTSC + 4u * number;
    uint32_t value = read32(c->op, port);
    switch (action)
    {
    case DRIVER_USB_PORT_STATUS:
        break;
    case DRIVER_USB_PORT_RESET:
        if (!(value & PORT_CONNECTED) || (value & PORT_OWNER))
            break;
        if ((value & PORT_LINE) == PORT_LINE_K)
        {
            give_away(c, port); /* low speed */
            break;
        }
        write32(c->op, port, (value & ~(PORT_CHANGES | PORT_ENABLED)) | PORT_RESET);
        scheduler_sleep(50);
        write32(c->op, port, read32(c->op, port) & ~(PORT_CHANGES | PORT_RESET));
        (void)wait_bits(c->op, port, PORT_RESET, 0, 10);
        wait_ms(2);
        if (!(read32(c->op, port) & PORT_ENABLED))
        {
            give_away(c, port); /* full speed */
            break;
        }
        scheduler_sleep(10); /* recovery time before the first request */
        break;
    case DRIVER_USB_PORT_DISABLE:
        write32(c->op, port, value & ~(PORT_CHANGES | PORT_ENABLED));
        break;
    case DRIVER_USB_PORT_CLEAR:
        write32(c->op, port, (value & ~PORT_RESET) | PORT_CHANGES);
        break;
    default:
        return PROCESS_INVALID;
    }
    result[0] = port_status(read32(c->op, port));
    result[1] = EHCI_BUS_FIRST + index;
    result[2] = number + 1u;
    return 0;
}

/* Control transfers */

/* Standard requests that start data toggles over at DATA0 (USB 2.0 9.4.5, 9.4.10, 9.1.1) */
static void forget_toggles(controller_t *c, const driver_usb_control_t *request)
{
    const uint8_t *setup = request->setup;
    uint32_t address = request->address;
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0) /* ENDPOINT_HALT */
    {
        c->toggles[setup[4] >> 7 & 1u][address] &= (uint16_t)~(1u << (setup[4] & 15u));
        return;
    }
    if (setup[0] == 0x00 && setup[1] == 5) /* SET_ADDRESS: the device answers there now */
    {
        uint32_t given = setup[2] & 127u;
        if (given && c->pending.used)
        {
            c->devices[given] = c->pending;
            c->pending.used = false;
        }
        c->toggles[0][given] = c->toggles[1][given] = 0;
        return;
    }
    if ((setup[0] == 0x00 && setup[1] == 9) || (setup[0] == 0x01 && setup[1] == 11))
        c->toggles[0][address] = c->toggles[1][address] = 0; /* SET_CONFIGURATION, SET_INTERFACE */
}

int32_t ehci_control(const driver_usb_control_t *request, uint8_t *data, uint32_t result[4])
{
    controller_t *c = controller_of(request->bus);
    uint32_t max = request->max_packet;
    if (!c || request->address > 127 || request->endpoint > 15 ||
        (max != 8 && max != 16 && max != 32 && max != 64) || request->length > DRIVER_USB_CONTROL_LIMIT)
        return PROCESS_INVALID;
    const device_t *device = device_of(c, request->address);
    uint8_t flags = device ? device->flags : request->flags;
    if (!(flags & DRIVER_USB_HIGH_SPEED) && (!device || !device->tt_hub))
        return PROCESS_INVALID; /* a slower device on a root port belongs to the companion */
    bool in = (request->setup[0] & 0x80u) != 0;
    uint32_t length = request->length;
    uint8_t *setup = buffer(c, SETUP_OFFSET);
    for (unsigned i = 0; i < 8; ++i)
        setup[i] = request->setup[i];
    if (!in)
        for (uint32_t i = 0; i < length; ++i)
            buffer(c, 0)[i] = data[i];
    uint32_t page[5] = {c->buffers, 0, 0, 0, 0};
    uint32_t status = CONTROL_TD(2), status_address = address_of(c, status);
    /* SETUP, the data, then the status stage the other way (IN when there was no data) */
    td_fill(c, status, LINK_TERMINATE, LINK_TERMINATE, in && length ? PID_OUT : PID_IN, 0, true, 0, 0);
    if (length)
        td_fill(c, CONTROL_TD(1), status_address, status_address, in ? PID_IN : PID_OUT, length, true, page, 0);
    td_fill(c, CONTROL_TD(0), length ? address_of(c, CONTROL_TD(1)) : status_address, LINK_TERMINATE, PID_SETUP,
            8, false, page, SETUP_OFFSET);
    int slot = take_slot(c, request->address, (uint8_t)(request->endpoint | 0x40u), (uint16_t)max, flags, device,
                         true);
    if (slot < 0)
        return PROCESS_BUSY;
    start_on(c, slot, address_of(c, CONTROL_TD(0)), false);
    uint32_t start = timer_milliseconds();
    result[1] = DRIVER_USB_ERROR_TIMEOUT;
    while (timer_milliseconds() - start < CONTROL_MS)
    {
        uint32_t last = td_token(c, status);
        if (!(last & TOKEN_ACTIVE))
        {
            result[1] = error_of(last);
            break;
        }
        uint32_t error = error_of(td_token(c, CONTROL_TD(0)));
        if (!error && length)
            error = error_of(td_token(c, CONTROL_TD(1)));
        if (error)
        {
            result[1] = error;
            break;
        }
        read_answer(c);
        for (unsigned i = 0; i < 50; ++i)
            __asm__ volatile("pause");
    }
    (void)end_on(c, slot);
    uint32_t moved = 0;
    if (length)
    {
        uint32_t token = td_token(c, CONTROL_TD(1));
        uint32_t left = token >> 16 & 0x7FFFu;
        moved = token & TOKEN_ACTIVE ? 0 : length - (left < length ? left : length);
    }
    if (in && !result[1])
        for (uint32_t i = 0; i < moved; ++i)
            data[i] = buffer(c, 0)[i];
    result[0] = moved;
    if (!result[1])
        forget_toggles(c, request);
    return 0;
}

/* Interrupt pipes: a queue head of the periodic chain and one descriptor each */

static void arm(controller_t *c, unsigned index)
{
    const pipe_t *pipe = &c->pipes[index];
    uint32_t page[5] = {c->buffers, 0, 0, 0, 0};
    td_fill(c, PIPE_TD(index), LINK_TERMINATE, LINK_TERMINATE, PID_IN, pipe->max_packet, false, page,
            REPORT_OFFSET + index * DRIVER_USB_REPORT_LIMIT);
    words(c, PIPE_QH(index))[4] = address_of(c, PIPE_TD(index));
    barrier();
}

int32_t ehci_pipe_open(const driver_usb_pipe_t *request, uint32_t *id)
{
    controller_t *c = controller_of(request->bus);
    if (!c || request->address == 0 || request->address > 127 || request->endpoint == 0 ||
        request->endpoint > 15 || !request->max_packet || request->max_packet > DRIVER_USB_REPORT_LIMIT)
        return PROCESS_INVALID;
    const device_t *device = device_of(c, request->address);
    uint8_t flags = device ? device->flags : request->flags;
    if (!(flags & DRIVER_USB_HIGH_SPEED) && (!device || !device->tt_hub))
        return PROCESS_INVALID;
    for (unsigned i = 0; i < DRIVER_USB_PIPES; ++i)
        if (!c->pipes[i].open)
        {
            c->pipes[i] = (pipe_t){.open = true,
                                   .address = request->address,
                                   .endpoint = request->endpoint,
                                   .flags = flags,
                                   .max_packet = request->max_packet};
            /* polled in the first micro-frame of every frame; split ones complete in 2 to 4 */
            qh_fill(c, PIPE_QH(i), request->address, request->endpoint, request->max_packet, flags, device, false,
                    LINK_TERMINATE, false, 0x01u);
            arm(c, i);
            *id = EHCI_PIPE_FIRST + (uint32_t)(c - controllers) * DRIVER_USB_PIPES + i;
            return 0;
        }
    return PROCESS_BUSY;
}

static controller_t *pipe_controller(uint32_t id, unsigned *index)
{
    if (!running || id < EHCI_PIPE_FIRST)
        return 0;
    id -= EHCI_PIPE_FIRST;
    if (id / DRIVER_USB_PIPES >= controller_count)
        return 0;
    controller_t *c = &controllers[id / DRIVER_USB_PIPES];
    *index = id % DRIVER_USB_PIPES;
    return c->pipes[*index].open ? c : 0;
}

int32_t ehci_pipe_read(uint32_t id, uint8_t *data, uint32_t result[4])
{
    unsigned index;
    controller_t *c = pipe_controller(id, &index);
    if (!c)
        return PROCESS_INVALID;
    /* done once the descriptor and then the queue head's copy of it were written back */
    uint32_t token = td_token(c, PIPE_TD(index));
    if ((token & TOKEN_ACTIVE) || (words(c, PIPE_QH(index))[6] & TOKEN_ACTIVE))
        return 0;
    result[1] = error_of(token);
    if (result[1])
        return 0; /* a stalled endpoint stays quiet until it is opened again */
    uint32_t max = c->pipes[index].max_packet, left = token >> 16 & 0x7FFFu;
    uint32_t length = max - (left < max ? left : max);
    const uint8_t *report = buffer(c, REPORT_OFFSET + index * DRIVER_USB_REPORT_LIMIT);
    for (uint32_t i = 0; i < length; ++i)
        data[i] = report[i];
    result[0] = length;
    arm(c, index);
    return 0;
}

int32_t ehci_pipe_close(uint32_t id)
{
    unsigned index;
    controller_t *c = pipe_controller(id, &index);
    if (!c)
        return PROCESS_INVALID;
    /* the queue head's own copy of the descriptor may be running: both stop, and again after
       a frame, when the controller wrote back what it had */
    volatile uint32_t *qh = words(c, PIPE_QH(index));
    qh[4] = LINK_TERMINATE;
    qh[6] = 0;
    words(c, PIPE_TD(index))[2] &= ~TOKEN_ACTIVE;
    barrier();
    wait_ms(2);
    qh[4] = LINK_TERMINATE;
    qh[6] = 0;
    barrier();
    c->pipes[index].open = false;
    return 0;
}

/* Bulk transfers */

/* One run of up to DRIVER_USB_BULK_LIMIT bytes. *moved gets the bytes, *ended is true after a
   short packet: the device has no more. Returns 0 or DRIVER_USB_ERROR_*. */
static uint32_t bulk_run(controller_t *c, const driver_usb_bulk_t *request, const device_t *device, uint8_t flags,
                         uint8_t *data, uint32_t length, uint32_t *moved, bool *ended)
{
    bool in = (request->endpoint & 0x80u) != 0;
    uint32_t endpoint = request->endpoint & 15u, address = request->address;
    uint16_t *toggles = &c->toggles[in][address];
    if (!in)
        for (uint32_t i = 0; i < length; ++i)
            ((uint8_t *)phys_to_virt(c->bulk_pages[i / 4096u]))[i % 4096u] = data[i];
    uint32_t count = (length + TD_BYTES - 1u) / TD_BYTES;
    for (uint32_t i = count; i-- > 0;)
    {
        uint32_t part = length - i * TD_BYTES < TD_BYTES ? length - i * TD_BYTES : TD_BYTES;
        uint32_t next = i + 1 < count ? address_of(c, BULK_TD(i + 1)) : LINK_TERMINATE;
        uint32_t pages[5] = {0, 0, 0, 0, 0};
        for (uint32_t k = 0; k < 5 && i * 5u + k < BULK_PAGES; ++k)
            pages[k] = c->bulk_pages[i * 5u + k];
        td_fill(c, BULK_TD(i), next, in ? address_of(c, STOP_TD) : LINK_TERMINATE, in ? PID_IN : PID_OUT, part,
                false, pages, 0);
    }
    int slot = take_slot(c, (uint8_t)address, (uint8_t)(endpoint | (in ? 0x80u : 0)), request->max_packet, flags,
                         device, false);
    if (slot < 0)
        return DRIVER_USB_ERROR_OTHER;
    start_on(c, slot, address_of(c, BULK_TD(0)), (*toggles >> endpoint & 1u) != 0);
    uint32_t generation = c->generation, start = timer_milliseconds();
    uint32_t error = DRIVER_USB_ERROR_TIMEOUT, bytes = 0;
    *ended = false;
    for (;;)
    {
        bool finished = true;
        bytes = 0;
        error = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t token = td_token(c, BULK_TD(i));
            if (token & TOKEN_ACTIVE)
            {
                finished = false;
                break;
            }
            uint32_t asked = length - i * TD_BYTES < TD_BYTES ? length - i * TD_BYTES : TD_BYTES;
            uint32_t left = token >> 16 & 0x7FFFu;
            bytes += asked - (left < asked ? left : asked);
            error = error_of(token);
            if (error)
                break;
            if (in && left)
            {
                *ended = true;
                break;
            }
        }
        if (finished || error)
            break;
        if (!running || generation != c->generation)
        {
            error = DRIVER_USB_ERROR_OTHER;
            break;
        }
        uint32_t waited = timer_milliseconds() - start;
        if (waited >= BULK_MS)
        {
            error = DRIVER_USB_ERROR_TIMEOUT;
            break;
        }
        read_answer(c);
        if (waited < BULK_SPIN_MS)
            for (unsigned i = 0; i < 50; ++i)
                __asm__ volatile("pause");
        else
            scheduler_sleep(TIMER_MILLISECONDS_PER_TICK);
    }
    if (generation == c->generation)
    {
        (void)end_on(c, slot);
        /* the queue head kept the toggle of the endpoint; a stall leaves it to CLEAR_FEATURE */
        if (words(c, POOL_QH(slot))[6] & TOKEN_TOGGLE)
            *toggles |= (uint16_t)(1u << endpoint);
        else
            *toggles &= (uint16_t)~(1u << endpoint);
    }
    if (bytes > length)
        bytes = length;
    if (in)
        for (uint32_t i = 0; i < bytes; ++i)
            data[i] = ((const uint8_t *)phys_to_virt(c->bulk_pages[i / 4096u]))[i % 4096u];
    *moved = bytes;
    return error;
}

int32_t ehci_bulk(const driver_usb_bulk_t *request, uint8_t *data, uint32_t result[4])
{
    controller_t *c = controller_of(request->bus);
    uint32_t max = request->max_packet, endpoint = request->endpoint & 0x7Fu;
    if (!c || !request->address || request->address > 127 || !endpoint || endpoint > 15 ||
        (max != 8 && max != 16 && max != 32 && max != 64 && max != 512) || !request->length ||
        request->length > DRIVER_USB_BULK_LIMIT || (request->flags & DRIVER_USB_LOW_SPEED))
        return PROCESS_INVALID; /* low-speed devices have no bulk endpoints */
    const device_t *device = device_of(c, request->address);
    uint8_t flags = device ? device->flags : request->flags;
    if ((flags & DRIVER_USB_LOW_SPEED) || (!(flags & DRIVER_USB_HIGH_SPEED) && (!device || !device->tt_hub)) ||
        (max == 512) != ((flags & DRIVER_USB_HIGH_SPEED) != 0))
        return PROCESS_INVALID;
    while (c->bulk_busy)
        scheduler_block(&c->bulk_busy, 0);
    c->bulk_busy = true;
    uint32_t moved = 0;
    bool ended = false;
    uint32_t error = bulk_run(c, request, device, flags, data, request->length, &moved, &ended);
    c->bulk_busy = false;
    scheduler_wake(&c->bulk_busy);
    result[0] = moved;
    result[1] = error;
    return 0;
}
