#include "xhci.h"
#include "pci.h"
#include "pmm.h"
#include "process_api.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

/* xHCI controllers (PCI class 0C:03:30). One command ring, one event ring that every wait
   reads (events for other waits are kept for them), one transfer ring per endpoint in use.
   Every ring is one page of 256 TRBs, the last a link back to the first. */

/* The registers come after NVMe's in the device window, 128 KiB per controller */
#define REGISTERS_OFFSET (DEVICE_REGISTERS + 1024u * 1024u)
#define REGISTERS_STEP (128u * 1024u)
#define PORT_LIMIT 32u
#define SLOT_LIMIT 32u
#define PIPE_LIMIT 32u
#define ENDPOINTS 32u /* device context indexes: 1 is the default pipe */
#define TRBS 256u
#define COMMAND_MS 3000u
#define CONTROL_MS 1500u
#define BULK_MS 8000u
#define BOUNCE_RUN 31u /* pages: holds 64 KiB on a 64 KiB boundary */
#define REPORT_SIZE DRIVER_USB_REPORT_LIMIT

#define CAP_LENGTH 0x00u
#define CAP_HCSPARAMS1 0x04u
#define CAP_HCSPARAMS2 0x08u
#define CAP_HCCPARAMS1 0x10u
#define CAP_DBOFF 0x14u
#define CAP_RTSOFF 0x18u
#define OP_USBCMD 0x00u
#define OP_USBSTS 0x04u
#define OP_DNCTRL 0x14u
#define OP_CRCR 0x18u
#define OP_DCBAAP 0x30u
#define OP_CONFIG 0x38u
#define OP_PORTSC 0x400u
#define CMD_RUN 0x1u
#define CMD_RESET 0x2u
#define STS_HALTED 0x1u
#define STS_NOT_READY (1u << 11)
#define IR_IMAN 0x20u
#define IR_ERSTSZ 0x28u
#define IR_ERSTBA 0x30u
#define IR_ERDP 0x38u
#define ERDP_BUSY 0x8u

#define PORT_CONNECTED (1u << 0)
#define PORT_ENABLED (1u << 1)
#define PORT_RESET (1u << 4)
#define PORT_POWER (1u << 9)
#define PORT_CONNECT_CHANGE (1u << 17)
#define PORT_WARM_CHANGE (1u << 19)
#define PORT_RESET_CHANGE (1u << 21)
#define PORT_CHANGES (0x7Fu << 17)
#define PORT_WARM_RESET (1u << 31)
/* bits written back as they are: power, indicators and the wake enables */
#define PORT_KEEP (PORT_POWER | (3u << 14) | (7u << 25))

enum
{
    TRB_NORMAL = 1,
    TRB_SETUP = 2,
    TRB_DATA = 3,
    TRB_STATUS = 4,
    TRB_LINK = 6,
    TRB_ENABLE_SLOT = 9,
    TRB_DISABLE_SLOT = 10,
    TRB_ADDRESS_DEVICE = 11,
    TRB_CONFIGURE = 12,
    TRB_EVALUATE = 13,
    TRB_RESET_ENDPOINT = 14,
    TRB_STOP_ENDPOINT = 15,
    TRB_SET_DEQUEUE = 16,
    TRB_TRANSFER_EVENT = 32,
    TRB_COMMAND_EVENT = 33
};
#define TRB_CYCLE 0x1u
#define TRB_TOGGLE 0x2u
#define TRB_ISP (1u << 2)
#define TRB_IOC (1u << 5)
#define TRB_IDT (1u << 6)
#define TRB_TYPE(type) ((uint32_t)(type) << 10)
#define TRB_DIR_IN (1u << 16)
#define CODE_SUCCESS 1u
#define CODE_STALL 6u
#define CODE_SHORT 13u
#define CODE_TIMEOUT 0x100u /* not the controller's: no event came */

enum
{
    SPEED_FULL = 1,
    SPEED_LOW = 2,
    SPEED_HIGH = 3,
    SPEED_SUPER = 4
};

enum
{
    EP_BULK_OUT = 2,
    EP_CONTROL = 4,
    EP_BULK_IN = 6,
    EP_INTERRUPT_IN = 7
};

typedef struct
{
    uint32_t page;
    uint32_t index;
    uint32_t cycle;
} ring_t;

typedef struct
{
    bool used;
    uint8_t address; /* the driver's */
    uint8_t speed;
    uint8_t root_port;
    uint8_t tt_slot, tt_port;
    bool hub;
    uint8_t ports, think;
    uint8_t entries;
    uint16_t mps0;
    uint32_t route;
    uint32_t output, input; /* pages, kept for the next device in this slot */
    uint32_t ring_pages[ENDPOINTS];
    ring_t rings[ENDPOINTS];
    bool configured[ENDPOINTS];
    uint8_t types[ENDPOINTS];
} slot_t;

typedef struct
{
    bool open;
    bool ready; /* a report or an error came */
    uint8_t slot, dci;
    uint16_t max_packet;
    uint32_t code, residual;
} pipe_t;

typedef struct
{
    const pci_device_t *pci;
    volatile uint8_t *base, *op, *runtime;
    volatile uint32_t *doorbells;
    uint32_t context_size;
    uint32_t slots, ports;
    bool usb3[PORT_LIMIT];
    uint32_t dcbaa, scratch;
    ring_t command;
    uint32_t events, erst;
    uint32_t event_index, event_cycle;
    uint32_t control, reports, bounce_run, bounce;
    uint8_t pending; /* the slot that answers at address 0 */
    slot_t slot[SLOT_LIMIT + 1];
    pipe_t pipes[PIPE_LIMIT];
    /* the last command completion */
    bool command_done;
    uint32_t command_code, command_slot;
    uint64_t command_trb;
} controller_t;

static void lock(void);
static void unlock(void);
static controller_t controllers[XHCI_CONTROLLER_LIMIT];
static uint32_t controller_count;
static bool running;

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static uint32_t read32(volatile uint8_t *base, uint32_t offset)
{
    return *(volatile uint32_t *)(base + offset);
}

static void write32(volatile uint8_t *base, uint32_t offset, uint32_t value)
{
    *(volatile uint32_t *)(base + offset) = value;
}

static void write64(volatile uint8_t *base, uint32_t offset, uint64_t value)
{
    write32(base, offset, (uint32_t)value);
    write32(base, offset + 4u, (uint32_t)(value >> 32));
}

static void clear_page(uint32_t frame)
{
    uint64_t *words = phys_to_virt(frame);
    for (unsigned i = 0; i < PAGE_SIZE / 8u; ++i)
        words[i] = 0;
}

static void copy(void *target, const void *source, uint32_t count)
{
    uint8_t *to = target;
    const uint8_t *from = source;
    while (count--)
        *to++ = *from++;
}

static bool wait_bits(volatile uint8_t *base, uint32_t offset, uint32_t mask, uint32_t value,
                      uint32_t milliseconds)
{
    uint32_t start = timer_milliseconds();
    while ((read32(base, offset) & mask) != value)
        if (timer_milliseconds() - start > milliseconds)
            return false;
    return true;
}

/* Rings */

static uint32_t page_or_new(uint32_t *page)
{
    if (!*page)
        *page = pmm_alloc();
    return *page;
}

static void ring_init(ring_t *ring, uint32_t page)
{
    clear_page(page);
    ring->page = page;
    ring->index = 0;
    ring->cycle = 1;
    volatile uint32_t *link = (volatile uint32_t *)phys_to_virt(page) + (TRBS - 1u) * 4u;
    link[0] = page;
    link[1] = 0;
    link[2] = 0;
    link[3] = TRB_TYPE(TRB_LINK) | TRB_TOGGLE; /* the controller's once its cycle bit matches */
}

/* Puts a TRB on the ring and gives it to the controller; returns where it lies. */
static uint32_t ring_put(ring_t *ring, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3)
{
    volatile uint32_t *trbs = phys_to_virt(ring->page);
    volatile uint32_t *trb = trbs + ring->index * 4u;
    uint32_t place = ring->page + ring->index * 16u;
    trb[0] = w0;
    trb[1] = w1;
    trb[2] = w2;
    barrier();
    trb[3] = (w3 & ~TRB_CYCLE) | ring->cycle;
    if (++ring->index == TRBS - 1u)
    {
        volatile uint32_t *link = trbs + (TRBS - 1u) * 4u;
        barrier();
        link[3] = TRB_TYPE(TRB_LINK) | TRB_TOGGLE | ring->cycle;
        ring->index = 0;
        ring->cycle ^= 1u;
    }
    barrier();
    return place;
}

static uint64_t ring_dequeue(const ring_t *ring)
{
    return (uint64_t)(ring->page + ring->index * 16u) | ring->cycle;
}

static void doorbell(controller_t *c, uint32_t slot, uint32_t target)
{
    barrier();
    c->doorbells[slot] = target;
}

/* Events */

static bool next_event(controller_t *c, uint32_t event[4])
{
    volatile uint32_t *trb = (volatile uint32_t *)phys_to_virt(c->events) + c->event_index * 4u;
    if ((trb[3] & TRB_CYCLE) != c->event_cycle)
        return false;
    barrier();
    for (unsigned i = 0; i < 4; ++i)
        event[i] = trb[i];
    if (++c->event_index == TRBS)
    {
        c->event_index = 0;
        c->event_cycle ^= 1u;
    }
    write64(c->runtime, IR_ERDP, (uint64_t)(c->events + c->event_index * 16u) | ERDP_BUSY);
    return true;
}

/* An event nobody waits for right now: a report of a pipe or the end of a command. */
static void keep_event(controller_t *c, const uint32_t event[4])
{
    uint32_t type = event[3] >> 10 & 0x3Fu;
    if (type == TRB_COMMAND_EVENT)
    {
        c->command_done = true;
        c->command_trb = (uint64_t)event[1] << 32 | event[0];
        c->command_code = event[2] >> 24;
        c->command_slot = event[3] >> 24;
    }
    else if (type == TRB_TRANSFER_EVENT)
    {
        uint32_t slot = event[3] >> 24, dci = event[3] >> 16 & 0x1Fu;
        for (unsigned i = 0; i < PIPE_LIMIT; ++i)
        {
            pipe_t *pipe = &c->pipes[i];
            if (pipe->open && pipe->slot == slot && pipe->dci == dci)
            {
                pipe->ready = true;
                pipe->code = event[2] >> 24;
                pipe->residual = event[2] & 0xFFFFFFu;
            }
        }
    }
}

static void drain_events(controller_t *c)
{
    uint32_t event[4];
    while (next_event(c, event))
        keep_event(c, event);
}

/* Runs a command; returns its completion code (CODE_TIMEOUT when none came). */
static uint32_t command(controller_t *c, uint32_t w0, uint32_t w3, uint32_t *slot_id)
{
    c->command_done = false;
    uint32_t place = ring_put(&c->command, w0, 0, 0, w3);
    doorbell(c, 0, 0);
    uint32_t start = timer_milliseconds();
    for (;;)
    {
        drain_events(c);
        if (c->command_done && c->command_trb == place)
            break;
        if (timer_milliseconds() - start > COMMAND_MS)
            return CODE_TIMEOUT;
    }
    if (slot_id)
        *slot_id = c->command_slot;
    return c->command_code;
}

/* Waits for the transfer that ends with the TRB at last; *residual gets the bytes a short
   packet left out. Returns the completion code. */
static uint32_t wait_transfer(controller_t *c, uint32_t slot, uint32_t dci, uint32_t last,
                              uint32_t milliseconds, uint32_t *residual)
{
    uint32_t start = timer_milliseconds();
    *residual = 0;
    for (;;)
    {
        uint32_t event[4];
        if (!next_event(c, event))
        {
            uint32_t passed = timer_milliseconds() - start;
            if (passed > milliseconds)
                return CODE_TIMEOUT;
            if (passed > 2u)
                scheduler_sleep(1);
            continue;
        }
        uint32_t type = event[3] >> 10 & 0x3Fu;
        if (type != TRB_TRANSFER_EVENT || event[3] >> 24 != slot ||
            (event[3] >> 16 & 0x1Fu) != dci)
        {
            keep_event(c, event);
            continue;
        }
        uint32_t code = event[2] >> 24;
        if (code == CODE_SHORT)
        {
            *residual = event[2] & 0xFFFFFFu;
            if (event[0] == last)
                return CODE_SHORT;
            continue;
        }
        if (code != CODE_SUCCESS || event[0] == last)
            return code;
    }
}

/* Contexts */

static volatile uint32_t *input_context(controller_t *c, slot_t *s, unsigned index)
{
    return (volatile uint32_t *)((uint8_t *)phys_to_virt(s->input) + index * c->context_size);
}

static void slot_context(controller_t *c, slot_t *s)
{
    volatile uint32_t *ctx = input_context(c, s, 1);
    ctx[0] = (s->route & 0xFFFFFu) | (uint32_t)s->speed << 20 | (s->hub ? 1u << 26 : 0) |
             (uint32_t)s->entries << 27;
    ctx[1] = (uint32_t)s->root_port << 16 | (s->hub ? (uint32_t)s->ports << 24 : 0);
    ctx[2] = s->tt_slot | (uint32_t)s->tt_port << 8 | (uint32_t)(s->think & 3u) << 16;
    ctx[3] = 0;
}

static void endpoint_context(controller_t *c, slot_t *s, uint32_t dci, uint32_t type,
                             uint32_t max_packet, uint32_t interval)
{
    volatile uint32_t *ctx = input_context(c, s, dci + 1u);
    uint64_t dequeue = ring_dequeue(&s->rings[dci]);
    ctx[0] = interval << 16;
    ctx[1] = 3u << 1 | type << 3 | max_packet << 16;
    ctx[2] = (uint32_t)dequeue;
    ctx[3] = (uint32_t)(dequeue >> 32);
    uint32_t average = type == EP_CONTROL ? 8u : max_packet;
    ctx[4] = average | (type == EP_INTERRUPT_IN ? max_packet << 16 : 0);
}

static void clear_input(controller_t *c, slot_t *s, uint32_t drop, uint32_t add)
{
    clear_page(s->input);
    volatile uint32_t *control = input_context(c, s, 0);
    control[0] = drop;
    control[1] = add;
}

static slot_t *slot_of(controller_t *c, uint32_t address, uint32_t *id)
{
    if (address == 0)
    {
        *id = c->pending;
        return c->pending ? &c->slot[c->pending] : 0;
    }
    for (uint32_t i = 1; i <= c->slots; ++i)
        if (c->slot[i].used && c->slot[i].address == address)
        {
            *id = i;
            return &c->slot[i];
        }
    return 0;
}

static controller_t *bus_controller(uint32_t bus)
{
    if (!running || bus < XHCI_BUS_FIRST || bus - XHCI_BUS_FIRST >= controller_count)
        return 0;
    return &controllers[bus - XHCI_BUS_FIRST];
}

/* After a stall or an error: the endpoint runs again from where the ring stands. */
static void recover(controller_t *c, uint32_t id, uint32_t dci, bool stopped)
{
    slot_t *s = &c->slot[id];
    if (!stopped)
        (void)command(c, 0, TRB_TYPE(TRB_RESET_ENDPOINT) | dci << 16 | id << 24, 0);
    uint64_t dequeue = ring_dequeue(&s->rings[dci]);
    (void)command(c, (uint32_t)dequeue, TRB_TYPE(TRB_SET_DEQUEUE) | dci << 16 | id << 24, 0);
}

static void stop_endpoint(controller_t *c, uint32_t id, uint32_t dci)
{
    (void)command(c, 0, TRB_TYPE(TRB_STOP_ENDPOINT) | dci << 16 | id << 24, 0);
    recover(c, id, dci, true);
}

static uint32_t error_of(uint32_t code)
{
    return code == CODE_STALL ? DRIVER_USB_ERROR_STALL
           : code == CODE_TIMEOUT ? DRIVER_USB_ERROR_TIMEOUT
                                  : DRIVER_USB_ERROR_OTHER;
}

static void after_error(controller_t *c, uint32_t id, uint32_t dci, uint32_t code)
{
    if (code == CODE_TIMEOUT)
        stop_endpoint(c, id, dci);
    else
        recover(c, id, dci, false);
}

/* Start */

static void take_from_firmware(controller_t *c)
{
    uint32_t offset = (read32(c->base, CAP_HCCPARAMS1) >> 16) * 4u;
    for (unsigned guard = 0; offset && guard < 64; ++guard)
    {
        uint32_t value = read32(c->base, offset);
        uint32_t id = value & 0xFFu;
        if (id == 1) /* USB legacy support: the firmware lets go */
        {
            write32(c->base, offset, value | 1u << 24);
            uint32_t start = timer_milliseconds();
            while ((read32(c->base, offset) & 1u << 16) && timer_milliseconds() - start < 1000u)
                ;
            /* no SMIs any more; the three status bits are cleared by writing them */
            uint32_t control = read32(c->base, offset + 4u);
            write32(c->base, offset + 4u, (control & ~0xE000E011u) | 0xE0000000u);
        }
        else if (id == 2) /* supported protocol: which ports are USB 3 */
        {
            uint32_t major = value >> 24;
            uint32_t ports = read32(c->base, offset + 8u);
            uint32_t first = ports & 0xFFu, count = ports >> 8 & 0xFFu;
            for (uint32_t p = first; p && p < first + count && p <= PORT_LIMIT; ++p)
                c->usb3[p - 1u] = major == 3;
        }
        uint32_t next = value >> 8 & 0xFFu;
        offset = next ? offset + next * 4u : 0;
    }
}

static bool start(controller_t *c, uint32_t window)
{
    const pci_device_t *pci = c->pci;
    uint32_t bar = pci->bars[0];
    if ((bar & 1u) || pci->sizes[0] < 0x1000u)
        return false;
    uint64_t physical = (bar & ~0xFull) | ((bar & 6u) == 4u ? (uint64_t)pci_read(pci, 0x14) << 32 : 0);
    if (physical & (PAGE_SIZE - 1u))
        return false;
    uint32_t size = pci->sizes[0] < REGISTERS_STEP ? pci->sizes[0] : REGISTERS_STEP;
    if (!vmm_map_registers(window, physical, size))
        return false;
    c->base = (volatile uint8_t *)(uintptr_t)(DEVICE_BASE + window);
    uint32_t command_register = pci_read(pci, PCI_COMMAND) & 0xFFFFu;
    pci_write(pci, PCI_COMMAND, command_register | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    uint32_t caplength = read32(c->base, CAP_LENGTH) & 0xFFu;
    uint32_t rts = read32(c->base, CAP_RTSOFF) & ~0x1Fu, db = read32(c->base, CAP_DBOFF) & ~3u;
    uint32_t params1 = read32(c->base, CAP_HCSPARAMS1);
    uint32_t params2 = read32(c->base, CAP_HCSPARAMS2);
    c->slots = params1 & 0xFFu;
    if (c->slots > SLOT_LIMIT)
        c->slots = SLOT_LIMIT;
    c->ports = params1 >> 24;
    if (c->ports > PORT_LIMIT)
        c->ports = PORT_LIMIT;
    if (rts + 0x40u > size || db + 4u * (c->slots + 1u) > size || caplength + 0x400u + 16u * c->ports > size)
        return false;
    c->op = c->base + caplength;
    c->runtime = c->base + rts;
    c->doorbells = (volatile uint32_t *)(c->base + db);
    c->context_size = read32(c->base, CAP_HCCPARAMS1) & 4u ? 64u : 32u;
    take_from_firmware(c);
    /* stop and reset */
    write32(c->op, OP_USBCMD, read32(c->op, OP_USBCMD) & ~CMD_RUN);
    if (!wait_bits(c->op, OP_USBSTS, STS_HALTED, STS_HALTED, 100))
        return false;
    write32(c->op, OP_USBCMD, CMD_RESET);
    if (!wait_bits(c->op, OP_USBCMD, CMD_RESET, 0, 1000) ||
        !wait_bits(c->op, OP_USBSTS, STS_NOT_READY, 0, 1000))
        return false;
    /* memory: device context pointers, scratchpad, rings and buffers */
    if (!page_or_new(&c->dcbaa) || !page_or_new(&c->command.page) || !page_or_new(&c->events) ||
        !page_or_new(&c->erst) || !page_or_new(&c->control) || !page_or_new(&c->reports))
        return false;
    if (!c->bounce_run)
    {
        c->bounce_run = pmm_alloc_run(BOUNCE_RUN);
        if (!c->bounce_run)
            return false;
        c->bounce = (c->bounce_run + 0xFFFFu) & ~0xFFFFu;
    }
    clear_page(c->dcbaa);
    uint32_t scratch_count = (params2 >> 27 & 0x1Fu) | (params2 >> 21 & 0x1Fu) << 5;
    if (scratch_count)
    {
        if (!page_or_new(&c->scratch))
            return false;
        uint64_t *list = phys_to_virt(c->scratch);
        for (uint32_t i = 0; i < scratch_count && i < 512u; ++i)
        {
            if (!list[i])
            {
                uint32_t page = pmm_alloc();
                if (!page)
                    return false;
                clear_page(page);
                list[i] = page;
            }
        }
        ((uint64_t *)phys_to_virt(c->dcbaa))[0] = c->scratch;
    }
    ring_init(&c->command, c->command.page);
    clear_page(c->events);
    clear_page(c->erst);
    uint32_t *erst = phys_to_virt(c->erst);
    erst[0] = c->events;
    erst[1] = 0;
    erst[2] = TRBS;
    c->event_index = 0;
    c->event_cycle = 1;
    c->pending = 0;
    for (uint32_t i = 0; i <= SLOT_LIMIT; ++i)
    {
        c->slot[i].used = false;
        for (unsigned d = 0; d < ENDPOINTS; ++d)
            c->slot[i].configured[d] = false;
    }
    for (unsigned i = 0; i < PIPE_LIMIT; ++i)
        c->pipes[i].open = false;
    write32(c->op, OP_CONFIG, c->slots);
    write32(c->op, OP_DNCTRL, 0);
    write64(c->op, OP_DCBAAP, c->dcbaa);
    write64(c->op, OP_CRCR, (uint64_t)c->command.page | 1u);
    write32(c->runtime, IR_ERSTSZ, 1);
    write64(c->runtime, IR_ERDP, c->events);
    write64(c->runtime, IR_ERSTBA, c->erst);
    write32(c->runtime, IR_IMAN, 1u); /* clear a pending interrupt; interrupts stay off */
    write32(c->op, OP_USBCMD, CMD_RUN);
    if (!wait_bits(c->op, OP_USBSTS, STS_HALTED, 0, 100))
        return false;
    /* power the ports */
    bool powered = false;
    for (uint32_t p = 0; p < c->ports; ++p)
    {
        uint32_t value = read32(c->op, OP_PORTSC + 16u * p);
        if (!(value & PORT_POWER))
        {
            write32(c->op, OP_PORTSC + 16u * p, (value & PORT_KEEP) | PORT_POWER);
            powered = true;
        }
    }
    if (powered)
        scheduler_sleep(20);
    return true;
}

static void stop(controller_t *c)
{
    if (!c->op)
        return;
    write32(c->op, OP_USBCMD, read32(c->op, OP_USBCMD) & ~CMD_RUN);
    (void)wait_bits(c->op, OP_USBSTS, STS_HALTED, STS_HALTED, 100);
}

bool xhci_controller(const void *pci_device)
{
    for (uint32_t i = 0; running && i < controller_count; ++i)
        if (controllers[i].pci == pci_device)
            return true;
    return false;
}

uint32_t xhci_attach(void)
{
    if (running)
        return controller_count;
    controller_count = 0;
    for (unsigned index = 0; controller_count < XHCI_CONTROLLER_LIMIT; ++index)
    {
        const pci_device_t *pci = pci_get(index);
        if (!pci)
            break;
        if (pci->class_code != 0x0C0330u)
            continue;
        controller_t *c = &controllers[controller_count];
        c->pci = pci;
        if (start(c, REGISTERS_OFFSET + controller_count * REGISTERS_STEP))
            ++controller_count;
        else
            stop(c);
    }
    running = controller_count != 0;
    return controller_count;
}

void xhci_detach(void)
{
    lock();
    for (uint32_t i = 0; running && i < controller_count; ++i)
    {
        controller_t *c = &controllers[i];
        stop(c);
        pci_write(c->pci, PCI_COMMAND, pci_read(c->pci, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    }
    running = false;
    unlock();
}

uint32_t xhci_ports(void)
{
    uint32_t total = 0;
    for (uint32_t i = 0; running && i < controller_count; ++i)
        total += controllers[i].ports;
    return total;
}

/* Ports */

static uint32_t port_status(uint32_t value)
{
    uint32_t speed = value >> 10 & 0xFu;
    return (value & PORT_CONNECTED ? DRIVER_USB_STATUS_CONNECTED : 0) |
           (value & PORT_ENABLED ? DRIVER_USB_STATUS_ENABLED : 0) |
           (speed == SPEED_LOW ? DRIVER_USB_STATUS_LOW_SPEED : 0) |
           (speed == SPEED_HIGH ? DRIVER_USB_STATUS_HIGH_SPEED : 0) |
           (speed >= SPEED_SUPER ? DRIVER_USB_STATUS_SUPER_SPEED : 0) |
           (value & PORT_CONNECT_CHANGE ? DRIVER_USB_STATUS_CHANGED : 0);
}

static int32_t unlocked_port(uint32_t number, uint32_t action, uint32_t result[4])
{
    uint32_t index = 0;
    while (index < controller_count && number >= controllers[index].ports)
        number -= controllers[index++].ports;
    if (!running || index >= controller_count)
        return PROCESS_INVALID;
    controller_t *c = &controllers[index];
    uint32_t reg = OP_PORTSC + 16u * number;
    uint32_t value = read32(c->op, reg);
    switch (action)
    {
    case DRIVER_USB_PORT_STATUS:
        break;
    case DRIVER_USB_PORT_RESET:
    {
        if (!(value & PORT_CONNECTED))
            break;
        bool usb3 = c->usb3[number];
        if (usb3 && (value & PORT_ENABLED))
            break; /* a USB 3 link trains by itself */
        write32(c->op, reg, (value & PORT_KEEP) | (usb3 ? PORT_WARM_RESET : PORT_RESET));
        uint32_t done = usb3 ? (PORT_WARM_CHANGE | PORT_RESET_CHANGE) : PORT_RESET_CHANGE;
        uint32_t start_ms = timer_milliseconds();
        while (!(read32(c->op, reg) & done) && timer_milliseconds() - start_ms < 300u)
            scheduler_sleep(1);
        value = read32(c->op, reg);
        write32(c->op, reg, (value & PORT_KEEP) | (value & (PORT_WARM_CHANGE | PORT_RESET_CHANGE)));
        scheduler_sleep(10); /* recovery time before the first request */
        break;
    }
    case DRIVER_USB_PORT_DISABLE:
        write32(c->op, reg, (value & PORT_KEEP) | PORT_ENABLED);
        break;
    case DRIVER_USB_PORT_CLEAR:
        write32(c->op, reg, (value & PORT_KEEP) | PORT_CHANGES);
        break;
    default:
        return PROCESS_INVALID;
    }
    result[0] = port_status(read32(c->op, reg));
    result[1] = XHCI_BUS_FIRST + index;
    result[2] = number + 1u;
    return 0;
}

/* Devices */

static void close_pipes(controller_t *c, uint32_t id)
{
    for (unsigned i = 0; i < PIPE_LIMIT; ++i)
        if (c->pipes[i].open && c->pipes[i].slot == id)
            c->pipes[i].open = false;
}

static void disable_slot(controller_t *c, uint32_t id)
{
    if (!id || !c->slot[id].used)
        return;
    close_pipes(c, id);
    (void)command(c, 0, TRB_TYPE(TRB_DISABLE_SLOT) | id << 24, 0);
    ((uint64_t *)phys_to_virt(c->dcbaa))[id] = 0;
    c->slot[id].used = false;
    for (unsigned d = 0; d < ENDPOINTS; ++d)
        c->slot[id].configured[d] = false;
    if (c->pending == id)
        c->pending = 0;
}

static int32_t unlocked_device_attach(const driver_usb_attach_t *request)
{
    controller_t *c = bus_controller(request->bus);
    if (!c || !request->root_port || request->root_port > c->ports)
        return PROCESS_INVALID;
    disable_slot(c, c->pending);
    uint32_t id = 0;
    if (command(c, 0, TRB_TYPE(TRB_ENABLE_SLOT), &id) != CODE_SUCCESS || !id || id > c->slots)
        return PROCESS_BUSY;
    slot_t *s = &c->slot[id];
    s->used = true;
    s->address = 0;
    s->hub = false;
    s->ports = s->think = 0;
    s->entries = 1;
    s->route = request->route;
    s->root_port = request->root_port;
    s->speed = request->flags & DRIVER_USB_LOW_SPEED     ? SPEED_LOW
               : request->flags & DRIVER_USB_HIGH_SPEED  ? SPEED_HIGH
               : request->flags & DRIVER_USB_SUPER_SPEED ? SPEED_SUPER
                                                         : SPEED_FULL;
    if (!request->route && s->speed == SPEED_SUPER)
    {
        uint32_t speed = read32(c->op, OP_PORTSC + 16u * (request->root_port - 1u)) >> 10 & 0xFu;
        if (speed >= SPEED_SUPER)
            s->speed = (uint8_t)speed;
    }
    s->tt_slot = s->tt_port = 0;
    uint32_t hub_id = 0;
    slot_t *hub = request->hub_address ? slot_of(c, request->hub_address, &hub_id) : 0;
    if (hub && hub->speed == SPEED_HIGH && (s->speed == SPEED_LOW || s->speed == SPEED_FULL))
    {
        s->tt_slot = (uint8_t)hub_id;
        s->tt_port = request->hub_port;
    }
    else if (hub && hub->tt_slot)
    {
        s->tt_slot = hub->tt_slot;
        s->tt_port = hub->tt_port;
    }
    s->mps0 = s->speed >= SPEED_SUPER ? 512u : s->speed == SPEED_HIGH ? 64u : 8u;
    if (!page_or_new(&s->output) || !page_or_new(&s->input) || !page_or_new(&s->ring_pages[1]))
    {
        disable_slot(c, id);
        return PROCESS_NO_MEMORY;
    }
    clear_page(s->output);
    ring_init(&s->rings[1], s->ring_pages[1]);
    ((uint64_t *)phys_to_virt(c->dcbaa))[id] = s->output;
    clear_input(c, s, 0, 3u);
    slot_context(c, s);
    endpoint_context(c, s, 1, EP_CONTROL, s->mps0, 0);
    s->configured[1] = true;
    s->types[1] = EP_CONTROL;
    if (command(c, s->input, TRB_TYPE(TRB_ADDRESS_DEVICE) | id << 24, 0) != CODE_SUCCESS)
    {
        disable_slot(c, id);
        return PROCESS_READ_ERROR;
    }
    c->pending = (uint8_t)id;
    return 0;
}

static int32_t unlocked_device_detach(uint32_t bus, uint32_t address)
{
    controller_t *c = bus_controller(bus);
    uint32_t id = 0;
    if (!c || address > 127u)
        return PROCESS_INVALID;
    if (slot_of(c, address, &id))
        disable_slot(c, id);
    return 0;
}

static int32_t unlocked_hub(uint32_t bus, uint32_t value)
{
    controller_t *c = bus_controller(bus);
    uint32_t id = 0;
    slot_t *s = c ? slot_of(c, value & 0x7Fu, &id) : 0;
    if (!s || !(value & 0x7Fu))
        return PROCESS_INVALID;
    s->hub = true;
    s->ports = (uint8_t)(value >> 8);
    s->think = (uint8_t)(value >> 16 & 3u);
    clear_input(c, s, 0, 1u);
    slot_context(c, s);
    return command(c, s->input, TRB_TYPE(TRB_CONFIGURE) | id << 24, 0) == CODE_SUCCESS ? 0 : PROCESS_READ_ERROR;
}

/* A new endpoint for the device, or one with other settings. */
static bool configure_endpoint(controller_t *c, uint32_t id, uint32_t dci, uint32_t type,
                               uint32_t max_packet, uint32_t interval)
{
    slot_t *s = &c->slot[id];
    if (!page_or_new(&s->ring_pages[dci]))
        return false;
    ring_init(&s->rings[dci], s->ring_pages[dci]);
    if (dci > s->entries)
        s->entries = (uint8_t)dci;
    clear_input(c, s, s->configured[dci] ? 1u << dci : 0, 1u | 1u << dci);
    slot_context(c, s);
    endpoint_context(c, s, dci, type, max_packet, interval);
    if (command(c, s->input, TRB_TYPE(TRB_CONFIGURE) | id << 24, 0) != CODE_SUCCESS)
        return false;
    s->configured[dci] = true;
    s->types[dci] = (uint8_t)type;
    return true;
}

/* The default pipe of a full-speed device learns its packet size from the descriptor. */
static void fit_max_packet(controller_t *c, uint32_t id, uint32_t max_packet)
{
    slot_t *s = &c->slot[id];
    if (s->speed != SPEED_FULL || max_packet == s->mps0 ||
        (max_packet != 8 && max_packet != 16 && max_packet != 32 && max_packet != 64))
        return;
    clear_input(c, s, 0, 2u);
    slot_context(c, s);
    endpoint_context(c, s, 1, EP_CONTROL, max_packet, 0);
    if (command(c, s->input, TRB_TYPE(TRB_EVALUATE) | id << 24, 0) == CODE_SUCCESS)
        s->mps0 = (uint16_t)max_packet;
}

static int32_t unlocked_control(const driver_usb_control_t *request, uint8_t *data, uint32_t result[4])
{
    controller_t *c = bus_controller(request->bus);
    if (!c || request->length > DRIVER_USB_CONTROL_LIMIT || request->address > 127u)
        return PROCESS_INVALID;
    uint32_t id = 0;
    slot_t *s = slot_of(c, request->address, &id);
    if (!s)
    {
        result[1] = DRIVER_USB_ERROR_TIMEOUT;
        return 0;
    }
    const uint8_t *setup = request->setup;
    /* SET_ADDRESS: Address Device gave the device an address already; the driver's is kept */
    if (setup[0] == 0 && setup[1] == 5)
    {
        uint32_t address = setup[2] | (uint32_t)setup[3] << 8, other = 0;
        if (!address || address > 127u || request->address || slot_of(c, address, &other))
        {
            result[1] = DRIVER_USB_ERROR_STALL;
            return 0;
        }
        s->address = (uint8_t)address;
        c->pending = 0;
        return 0;
    }
    fit_max_packet(c, id, request->max_packet);
    bool in = (setup[0] & 0x80u) != 0;
    uint32_t length = request->length;
    uint8_t *buffer = phys_to_virt(c->control);
    if (length && !in)
        copy(buffer, data, length);
    ring_t *ring = &s->rings[1];
    uint32_t transfer_type = length ? (in ? 3u : 2u) : 0u;
    ring_put(ring, setup[0] | (uint32_t)setup[1] << 8 | (uint32_t)setup[2] << 16 | (uint32_t)setup[3] << 24,
             setup[4] | (uint32_t)setup[5] << 8 | (uint32_t)setup[6] << 16 | (uint32_t)setup[7] << 24, 8,
             TRB_TYPE(TRB_SETUP) | TRB_IDT | transfer_type << 16);
    if (length)
        ring_put(ring, c->control, 0, length, TRB_TYPE(TRB_DATA) | TRB_ISP | (in ? TRB_DIR_IN : 0));
    uint32_t last = ring_put(ring, 0, 0, 0, TRB_TYPE(TRB_STATUS) | TRB_IOC | (length && in ? 0 : TRB_DIR_IN));
    doorbell(c, id, 1);
    uint32_t residual = 0;
    uint32_t code = wait_transfer(c, id, 1, last, CONTROL_MS, &residual);
    if (code != CODE_SUCCESS && code != CODE_SHORT)
    {
        after_error(c, id, 1, code);
        result[1] = error_of(code);
        return 0;
    }
    uint32_t moved = residual < length ? length - residual : 0;
    if (in && moved)
        copy(data, buffer, moved);
    result[0] = moved;
    return 0;
}

static int32_t unlocked_bulk(const driver_usb_bulk_t *request, uint8_t *data, uint32_t result[4])
{
    controller_t *c = bus_controller(request->bus);
    uint32_t number = request->endpoint & 15u;
    if (!c || !request->length || request->length > DRIVER_USB_BULK_LIMIT || !number ||
        !request->max_packet || request->max_packet > 1024u || request->address > 127u)
        return PROCESS_INVALID;
    uint32_t id = 0;
    slot_t *s = request->address ? slot_of(c, request->address, &id) : 0;
    if (!s)
    {
        result[1] = DRIVER_USB_ERROR_TIMEOUT;
        return 0;
    }
    bool in = (request->endpoint & 0x80u) != 0;
    uint32_t dci = number * 2u + (in ? 1u : 0u);
    uint32_t type = in ? EP_BULK_IN : EP_BULK_OUT;
    if ((!s->configured[dci] || s->types[dci] != type) &&
        !configure_endpoint(c, id, dci, type, request->max_packet, 0))
    {
        result[1] = DRIVER_USB_ERROR_OTHER;
        return 0;
    }
    uint8_t *buffer = phys_to_virt(c->bounce);
    if (!in)
        copy(buffer, data, request->length);
    uint32_t last = ring_put(&s->rings[dci], c->bounce, 0, request->length,
                             TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
    doorbell(c, id, dci);
    uint32_t residual = 0;
    uint32_t code = wait_transfer(c, id, dci, last, BULK_MS, &residual);
    if (code != CODE_SUCCESS && code != CODE_SHORT)
    {
        after_error(c, id, dci, code);
        result[1] = error_of(code);
        return 0;
    }
    uint32_t moved = residual < request->length ? request->length - residual : 0;
    if (in && moved)
        copy(data, buffer, moved);
    result[0] = moved;
    return 0;
}

/* Interrupt pipes: one report TRB waits on each; a read takes the report and sends the next. */

static void arm(controller_t *c, unsigned index)
{
    pipe_t *pipe = &c->pipes[index];
    pipe->ready = false;
    ring_put(&c->slot[pipe->slot].rings[pipe->dci], c->reports + index * REPORT_SIZE, 0,
             pipe->max_packet, TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
    doorbell(c, pipe->slot, pipe->dci);
}

static int32_t unlocked_pipe_open(const driver_usb_pipe_t *request, uint32_t *pipe_number)
{
    controller_t *c = bus_controller(request->bus);
    uint32_t number = request->endpoint & 15u;
    if (!c || !number || !request->max_packet || request->max_packet > REPORT_SIZE ||
        !request->address || request->address > 127u)
        return PROCESS_INVALID;
    uint32_t id = 0;
    slot_t *s = slot_of(c, request->address, &id);
    if (!s)
        return PROCESS_INVALID;
    unsigned index = 0;
    while (index < PIPE_LIMIT && c->pipes[index].open)
        ++index;
    if (index == PIPE_LIMIT)
        return PROCESS_BUSY;
    /* the period in 125 µs frames as a power of two */
    uint32_t interval = request->interval ? request->interval : 10u;
    uint32_t exponent;
    if (s->speed >= SPEED_HIGH)
        exponent = interval > 16u ? 15u : interval - 1u;
    else
    {
        uint32_t frames = interval * 8u;
        exponent = 0;
        while (exponent < 10u && 1u << (exponent + 1u) <= frames)
            ++exponent;
        if (exponent < 3u)
            exponent = 3u;
    }
    uint32_t dci = number * 2u + 1u;
    if (!configure_endpoint(c, id, dci, EP_INTERRUPT_IN, request->max_packet, exponent))
        return PROCESS_READ_ERROR;
    pipe_t *pipe = &c->pipes[index];
    *pipe = (pipe_t){.open = true, .slot = (uint8_t)id, .dci = (uint8_t)dci, .max_packet = request->max_packet};
    arm(c, index);
    *pipe_number = XHCI_PIPE_FIRST + (uint32_t)(c - controllers) * PIPE_LIMIT + index;
    return 0;
}

static pipe_t *pipe_of(uint32_t number, controller_t **owner, unsigned *index)
{
    if (!running || number < XHCI_PIPE_FIRST)
        return 0;
    number -= XHCI_PIPE_FIRST;
    if (number / PIPE_LIMIT >= controller_count)
        return 0;
    controller_t *c = &controllers[number / PIPE_LIMIT];
    pipe_t *pipe = &c->pipes[number % PIPE_LIMIT];
    *owner = c;
    *index = number % PIPE_LIMIT;
    return pipe->open ? pipe : 0;
}

static int32_t unlocked_pipe_read(uint32_t number, uint8_t *data, uint32_t result[4])
{
    controller_t *c;
    unsigned index;
    pipe_t *pipe = pipe_of(number, &c, &index);
    if (!pipe)
        return PROCESS_INVALID;
    drain_events(c);
    if (!pipe->ready)
        return 0;
    if (pipe->code == CODE_SUCCESS || pipe->code == CODE_SHORT)
    {
        uint32_t length = pipe->residual < pipe->max_packet ? pipe->max_packet - pipe->residual : 0;
        copy(data, (uint8_t *)phys_to_virt(c->reports) + index * REPORT_SIZE, length);
        result[0] = length;
    }
    else
    {
        result[1] = error_of(pipe->code);
        recover(c, pipe->slot, pipe->dci, false);
    }
    arm(c, index);
    return 0;
}

static int32_t unlocked_pipe_close(uint32_t number)
{
    controller_t *c;
    unsigned index;
    pipe_t *pipe = pipe_of(number, &c, &index);
    if (!pipe)
        return PROCESS_INVALID;
    pipe->open = false;
    (void)command(c, 0, TRB_TYPE(TRB_STOP_ENDPOINT) | (uint32_t)pipe->dci << 16 | (uint32_t)pipe->slot << 24, 0);
    return 0;
}

/* One request at a time: the USB driver and processes reading USB disks share the event ring. */

static bool locked;

static void lock(void)
{
    while (locked)
        scheduler_block(&locked, 0);
    locked = true;
}

static void unlock(void)
{
    locked = false;
    scheduler_wake(&locked);
}

int32_t xhci_port(uint32_t number, uint32_t action, uint32_t result[4])
{
    lock();
    int32_t answer = unlocked_port(number, action, result);
    unlock();
    return answer;
}

int32_t xhci_device_attach(const driver_usb_attach_t *request)
{
    lock();
    int32_t answer = unlocked_device_attach(request);
    unlock();
    return answer;
}

int32_t xhci_device_detach(uint32_t bus, uint32_t address)
{
    lock();
    int32_t answer = unlocked_device_detach(bus, address);
    unlock();
    return answer;
}

int32_t xhci_hub(uint32_t bus, uint32_t value)
{
    lock();
    int32_t answer = unlocked_hub(bus, value);
    unlock();
    return answer;
}

int32_t xhci_control(const driver_usb_control_t *request, uint8_t *data, uint32_t result[4])
{
    lock();
    int32_t answer = unlocked_control(request, data, result);
    unlock();
    return answer;
}

int32_t xhci_bulk(const driver_usb_bulk_t *request, uint8_t *data, uint32_t result[4])
{
    lock();
    int32_t answer = unlocked_bulk(request, data, result);
    unlock();
    return answer;
}

int32_t xhci_pipe_open(const driver_usb_pipe_t *request, uint32_t *pipe_number)
{
    lock();
    int32_t answer = unlocked_pipe_open(request, pipe_number);
    unlock();
    return answer;
}

int32_t xhci_pipe_read(uint32_t number, uint8_t *data, uint32_t result[4])
{
    lock();
    int32_t answer = unlocked_pipe_read(number, data, result);
    unlock();
    return answer;
}

int32_t xhci_pipe_close(uint32_t number)
{
    lock();
    int32_t answer = unlocked_pipe_close(number);
    unlock();
    return answer;
}
