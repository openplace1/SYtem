#include "uhci.h"
#include "io.h"
#include "pci.h"
#include "pmm.h"
#include "process_api.h"
#include "scheduler.h"
#include "timer.h"
#include "vmm.h"

/* Registers, from the I/O ports in base address 4 */
#define USBCMD 0x00u
#define USBSTS 0x02u
#define USBINTR 0x04u
#define FRNUM 0x06u
#define FRBASEADD 0x08u
#define SOFMOD 0x0Cu
#define PORTSC 0x10u

#define CMD_RUN 0x0001u
#define CMD_RESET 0x0002u
#define CMD_CONFIGURED 0x0040u
#define CMD_MAX_PACKET 0x0080u
#define STS_HALTED 0x0020u

#define PORT_CONNECTED 0x0001u
#define PORT_CONNECT_CHANGE 0x0002u
#define PORT_ENABLED 0x0004u
#define PORT_ENABLE_CHANGE 0x0008u
#define PORT_LOW_SPEED 0x0100u
#define PORT_RESET 0x0200u

#define LINK_TERMINATE 0x1u
#define LINK_QH 0x2u
#define LINK_DEPTH 0x4u

#define TD_ACTIVE (1u << 23)
#define TD_STALLED (1u << 22)
#define TD_ERRORS (0x7Eu << 16) /* stalled, buffer, babble, (NAK), timeout, bit stuffing */
#define TD_NAK (1u << 19)
#define TD_LOW_SPEED (1u << 26)
#define TD_THREE_ERRORS (3u << 27)
#define TD_SHORT_PACKET (1u << 29)

#define PID_SETUP 0x2Du
#define PID_IN 0x69u
#define PID_OUT 0xE1u

#define CONTROL_TDS (2u + DRIVER_USB_CONTROL_LIMIT / 8u)
#define CONTROL_MS 1000u

/* The schedule page: queue heads first, then the descriptors, each 16 bytes */
#define QH_OFFSET 0u
#define CONTROL_QH DRIVER_USB_PIPES
#define BULK_QH (CONTROL_QH + 1u)
#define CONTROL_TD_OFFSET 256u
#define PIPE_TD_OFFSET (CONTROL_TD_OFFSET + CONTROL_TDS * 16u + 16u)
/* The buffer page: the control data, the setup packet, then the reports of the pipes */
#define SETUP_OFFSET DRIVER_USB_CONTROL_LIMIT
#define REPORT_OFFSET 2048u
/* Bulk runs: a page of descriptors and pages of data; a packet never crosses a page */
#define BULK_PAGES (UHCI_BULK_PACKETS * 64u / 4096u)
#define BULK_MS 8000u
#define BULK_SPIN_MS 1u

typedef struct
{
    uint32_t link;
    uint32_t status;
    uint32_t token;
    uint32_t buffer;
} td_t;

typedef struct
{
    uint32_t head;
    uint32_t element;
    uint32_t unused[2];
} qh_t;

typedef struct
{
    bool open;
    uint8_t address;
    uint8_t endpoint;
    uint8_t flags;
    uint16_t max_packet;
    uint8_t toggle;
} pipe_t;

typedef struct
{
    const pci_device_t *pci;
    uint16_t io;
    uint32_t frames; /* physical pages: the frame list, the schedule and the buffers */
    uint32_t schedule;
    uint32_t buffers;
    uint32_t bulk_tds;
    uint32_t bulk_pages[BULK_PAGES];
    uint32_t generation; /* counts starts: a bulk run that slept knows the schedule is new */
    bool bulk_busy;
    uint16_t toggles[2][128]; /* [in][address]: bit n is the data toggle of endpoint n */
    pipe_t pipes[DRIVER_USB_PIPES];
} controller_t;

static controller_t controllers[UHCI_CONTROLLER_LIMIT];
static uint32_t controller_count;
static bool running;

static void barrier(void)
{
    __asm__ volatile("" ::: "memory");
}

static volatile qh_t *queue_head(const controller_t *c, unsigned index)
{
    return (volatile qh_t *)((uint8_t *)phys_to_virt(c->schedule) + QH_OFFSET + index * 16u);
}

static uint32_t queue_head_address(const controller_t *c, unsigned index)
{
    return c->schedule + QH_OFFSET + index * 16u;
}

static volatile td_t *control_td(const controller_t *c, unsigned index)
{
    return (volatile td_t *)((uint8_t *)phys_to_virt(c->schedule) + CONTROL_TD_OFFSET +
                             index * 16u);
}

static uint32_t control_td_address(const controller_t *c, unsigned index)
{
    return c->schedule + CONTROL_TD_OFFSET + index * 16u;
}

static volatile td_t *pipe_td(const controller_t *c, unsigned index)
{
    return (volatile td_t *)((uint8_t *)phys_to_virt(c->schedule) + PIPE_TD_OFFSET + index * 16u);
}

static uint32_t pipe_td_address(const controller_t *c, unsigned index)
{
    return c->schedule + PIPE_TD_OFFSET + index * 16u;
}

static uint8_t *buffer(const controller_t *c, uint32_t offset)
{
    return (uint8_t *)phys_to_virt(c->buffers) + offset;
}

static void clear_page(uint32_t frame)
{
    uint32_t *words = phys_to_virt(frame);
    for (unsigned i = 0; i < 1024; ++i)
        words[i] = 0;
}

static void wait_ms(uint32_t milliseconds)
{
    uint32_t start = timer_milliseconds();
    while (timer_milliseconds() - start < milliseconds)
        ;
}

/* The memory stays the controllers' once taken: a controller may still be reading it when
   its driver ends. */
static bool allocate(controller_t *c)
{
    if (!c->frames)
        c->frames = pmm_alloc();
    if (!c->schedule)
        c->schedule = pmm_alloc();
    if (!c->buffers)
        c->buffers = pmm_alloc();
    if (!c->bulk_tds)
        c->bulk_tds = pmm_alloc();
    bool all = c->frames && c->schedule && c->buffers && c->bulk_tds;
    for (unsigned i = 0; i < BULK_PAGES; ++i)
    {
        if (!c->bulk_pages[i])
            c->bulk_pages[i] = pmm_alloc();
        all = all && c->bulk_pages[i];
    }
    return all;
}

/* Every frame visits the pipes' queue heads, then the one for control transfers and the one
   for bulk transfers. */
static void build_schedule(controller_t *c)
{
    clear_page(c->schedule);
    clear_page(c->buffers);
    clear_page(c->bulk_tds);
    for (unsigned i = 0; i < 2; ++i)
        for (unsigned k = 0; k < 128; ++k)
            c->toggles[i][k] = 0;
    ++c->generation;
    for (unsigned i = 0; i <= BULK_QH; ++i)
    {
        volatile qh_t *qh = queue_head(c, i);
        qh->head = i < BULK_QH ? queue_head_address(c, i + 1) | LINK_QH : LINK_TERMINATE;
        qh->element = LINK_TERMINATE;
    }
    uint32_t *frames = phys_to_virt(c->frames);
    for (unsigned i = 0; i < 1024; ++i)
        frames[i] = queue_head_address(c, 0) | LINK_QH;
    for (unsigned i = 0; i < DRIVER_USB_PIPES; ++i)
        c->pipes[i].open = false;
    barrier();
}

static void stop(controller_t *c)
{
    outw(c->io + USBCMD, 0);
    uint32_t start = timer_milliseconds();
    while (!(inw(c->io + USBSTS) & STS_HALTED) && timer_milliseconds() - start < 20u)
        ;
    outw(c->io + USBCMD, CMD_RESET);
    start = timer_milliseconds();
    while ((inw(c->io + USBCMD) & CMD_RESET) && timer_milliseconds() - start < 50u)
        ;
    outw(c->io + USBINTR, 0);
}

static bool start(controller_t *c)
{
    /* The firmware lets go: no more keyboard emulation or SMIs from the controller. */
    uint32_t legacy = pci_read(c->pci, 0xC0);
    pci_write(c->pci, 0xC0, (legacy & 0xFFFF0000u) | 0x8F00u);
    uint32_t command = pci_read(c->pci, PCI_COMMAND) & 0xFFFFu;
    pci_write(c->pci, PCI_COMMAND, command | PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    stop(c);
    build_schedule(c);
    outw(c->io + USBINTR, 0);
    outw(c->io + FRNUM, 0);
    outl(c->io + FRBASEADD, c->frames);
    outb(c->io + SOFMOD, 0x40);
    outw(c->io + USBSTS, 0xFFFF);
    outw(c->io + USBCMD, CMD_RUN | CMD_CONFIGURED | CMD_MAX_PACKET);
    wait_ms(2);
    return !(inw(c->io + USBSTS) & STS_HALTED);
}

bool uhci_controller(const void *pci_device)
{
    for (uint32_t i = 0; running && i < controller_count; ++i)
        if (controllers[i].pci == pci_device)
            return true;
    return false;
}

uint32_t uhci_attach(void)
{
    if (running)
        return controller_count;
    controller_count = 0;
    for (unsigned index = 0; controller_count < UHCI_CONTROLLER_LIMIT; ++index)
    {
        const pci_device_t *pci = pci_get(index);
        if (!pci)
            break;
        uint32_t bar = pci->bars[4];
        if (pci->class_code != 0x0C0300u || !(bar & 1u) || (bar & 0xFFFCu) == 0)
            continue;
        controller_t *c = &controllers[controller_count];
        c->pci = pci;
        c->io = (uint16_t)(bar & 0xFFFCu);
        if (allocate(c) && start(c))
            ++controller_count;
        else
            stop(c);
    }
    running = controller_count != 0;
    return controller_count;
}

void uhci_detach(void)
{
    for (uint32_t i = 0; running && i < controller_count; ++i)
    {
        controller_t *c = &controllers[i];
        stop(c);
        pci_write(c->pci, PCI_COMMAND,
                  pci_read(c->pci, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    }
    running = false;
}

uint32_t uhci_ports(void)
{
    return running ? 2u * controller_count : 0u;
}

/* Ports */

static uint32_t port_status(uint16_t port)
{
    uint16_t value = inw(port);
    return (value & PORT_CONNECTED ? DRIVER_USB_STATUS_CONNECTED : 0) |
           (value & PORT_ENABLED ? DRIVER_USB_STATUS_ENABLED : 0) |
           (value & PORT_LOW_SPEED ? DRIVER_USB_STATUS_LOW_SPEED : 0) |
           (value & PORT_CONNECT_CHANGE ? DRIVER_USB_STATUS_CHANGED : 0);
}

/* Writing a change bit as 1 clears it; the others are written back as they are. */
static void port_write(uint16_t port, uint16_t set, uint16_t clear)
{
    uint16_t value = inw(port) & ~(PORT_CONNECT_CHANGE | PORT_ENABLE_CHANGE);
    outw(port, (uint16_t)((value | set) & ~clear));
}

int32_t uhci_port(uint32_t number, uint32_t action, uint32_t *status)
{
    if (number >= uhci_ports())
        return PROCESS_INVALID;
    uint16_t port = (uint16_t)(controllers[number / 2u].io + PORTSC + 2u * (number % 2u));
    switch (action)
    {
    case DRIVER_USB_PORT_STATUS:
        break;
    case DRIVER_USB_PORT_RESET:
        port_write(port, PORT_RESET, 0);
        scheduler_sleep(50);
        port_write(port, 0, PORT_RESET);
        wait_ms(1);
        for (unsigned attempt = 0; attempt < 10; ++attempt)
        {
            uint16_t value = inw(port);
            if (!(value & PORT_CONNECTED))
                break;
            if (value & (PORT_CONNECT_CHANGE | PORT_ENABLE_CHANGE))
                outw(port, value & (uint16_t)~PORT_RESET);
            if (value & PORT_ENABLED)
                break;
            port_write(port, PORT_ENABLED, 0);
            scheduler_sleep(10);
        }
        scheduler_sleep(10); /* recovery time before the first request */
        break;
    case DRIVER_USB_PORT_DISABLE:
        port_write(port, 0, PORT_ENABLED);
        break;
    case DRIVER_USB_PORT_CLEAR:
        outw(port,
             (uint16_t)((inw(port) & ~PORT_RESET) | PORT_CONNECT_CHANGE | PORT_ENABLE_CHANGE));
        break;
    default:
        return PROCESS_INVALID;
    }
    *status = port_status(port);
    return 0;
}

/* Transfers */

static uint32_t token(uint32_t pid, uint32_t address, uint32_t endpoint, uint32_t toggle,
                      uint32_t length)
{
    uint32_t encoded = length ? length - 1u : 0x7FFu;
    return encoded << 21 | (toggle & 1u) << 19 | (endpoint & 15u) << 15 | (address & 127u) << 8 |
           pid;
}

static uint32_t actual_length(uint32_t status)
{
    return ((status & 0x7FFu) + 1u) & 0x7FFu;
}

static uint32_t error_of(uint32_t status)
{
    if (status & TD_STALLED)
        return DRIVER_USB_ERROR_STALL;
    return status & (TD_ERRORS & ~TD_NAK) ? DRIVER_USB_ERROR_OTHER : 0;
}

/* Standard requests that start data toggles over at DATA0 (USB 2.0 9.4.5, 9.4.10, 9.1.1) */
static void forget_toggles(controller_t *c, const driver_usb_control_t *request)
{
    const uint8_t *setup = request->setup;
    uint32_t address = request->address;
    if (setup[0] == 0x02 && setup[1] == 1 && setup[2] == 0 && setup[3] == 0) /* ENDPOINT_HALT */
    {
        uint32_t endpoint = setup[4] & 15u;
        c->toggles[setup[4] >> 7 & 1u][address] &= (uint16_t)~(1u << endpoint);
        return;
    }
    if ((setup[0] == 0x00 && setup[1] == 5) || /* SET_ADDRESS */
        (setup[0] == 0x00 && setup[1] == 9) || /* SET_CONFIGURATION */
        (setup[0] == 0x01 && setup[1] == 11))  /* SET_INTERFACE */
    {
        if (setup[1] == 5)
            address = setup[2] & 127u;
        c->toggles[0][address] = c->toggles[1][address] = 0;
    }
}

int32_t uhci_control(const driver_usb_control_t *request, uint8_t *data, uint32_t result[4])
{
    uint32_t max = request->max_packet;
    if (request->bus >= controller_count || !running || request->address > 127 ||
        request->endpoint > 15 || (max != 8 && max != 16 && max != 32 && max != 64) ||
        request->length > DRIVER_USB_CONTROL_LIMIT)
        return PROCESS_INVALID;
    controller_t *c = &controllers[request->bus];
    bool in = (request->setup[0] & 0x80u) != 0;
    uint32_t length = request->length;
    uint32_t speed = request->flags & DRIVER_USB_LOW_SPEED ? TD_LOW_SPEED : 0;
    uint8_t *setup = buffer(c, SETUP_OFFSET);
    for (unsigned i = 0; i < 8; ++i)
        setup[i] = request->setup[i];
    if (!in)
        for (uint32_t i = 0; i < length; ++i)
            buffer(c, 0)[i] = data[i];
    /* SETUP, the data in packets of the endpoint's size, then the status the other way */
    unsigned count = 0;
    volatile td_t *td = control_td(c, count);
    td->status = TD_ACTIVE | TD_THREE_ERRORS | speed;
    td->token = token(PID_SETUP, request->address, request->endpoint, 0, 8);
    td->buffer = c->buffers + SETUP_OFFSET;
    ++count;
    uint32_t toggle = 1;
    for (uint32_t done = 0; done < length; done += max)
    {
        uint32_t part = length - done < max ? length - done : max;
        td = control_td(c, count++);
        td->status = TD_ACTIVE | TD_THREE_ERRORS | speed | (in ? TD_SHORT_PACKET : 0);
        td->token = token(in ? PID_IN : PID_OUT, request->address, request->endpoint, toggle, part);
        td->buffer = c->buffers + done;
        toggle ^= 1u;
    }
    unsigned status_index = count;
    td = control_td(c, count++);
    td->status = TD_ACTIVE | TD_THREE_ERRORS | speed;
    td->token = token(in && length ? PID_OUT : PID_IN, request->address, request->endpoint, 1, 0);
    td->buffer = 0;
    for (unsigned i = 0; i < count; ++i)
        control_td(c, i)->link =
            i + 1 < count ? control_td_address(c, i + 1) | LINK_DEPTH : LINK_TERMINATE;
    barrier();
    volatile qh_t *qh = queue_head(c, CONTROL_QH);
    qh->element = control_td_address(c, 0);
    barrier();
    uint32_t start = timer_milliseconds();
    result[1] = DRIVER_USB_ERROR_TIMEOUT;
    while (timer_milliseconds() - start < CONTROL_MS)
    {
        uint32_t last = control_td(c, status_index)->status;
        if (!(last & TD_ACTIVE))
        {
            result[1] = error_of(last);
            break;
        }
        bool failed = false;
        for (unsigned i = 0; i < status_index; ++i)
        {
            uint32_t status = control_td(c, i)->status;
            if (status & TD_ACTIVE)
                break;
            if (error_of(status))
            {
                result[1] = error_of(status);
                failed = true;
                break;
            }
            /* A short packet ends the data stage early; the status stage follows. */
            if (i > 0 && in && actual_length(status) < ((control_td(c, i)->token >> 21) + 1u) &&
                (qh->element & ~0xFu) == control_td_address(c, i))
                qh->element = control_td_address(c, status_index);
        }
        if (failed)
            break;
    }
    qh->element = LINK_TERMINATE;
    barrier();
    for (unsigned i = 0; i < count; ++i)
        control_td(c, i)->status &= ~TD_ACTIVE;
    wait_ms(1); /* the controller may still hold a descriptor of this frame */
    uint32_t moved = 0;
    for (unsigned i = 1; i < status_index; ++i)
    {
        uint32_t status = control_td(c, i)->status;
        moved += actual_length(status);
        if (actual_length(status) < ((control_td(c, i)->token >> 21) + 1u))
            break;
    }
    if (moved > length)
        moved = length;
    if (in && !result[1])
        for (uint32_t i = 0; i < moved; ++i)
            data[i] = buffer(c, 0)[i];
    result[0] = moved;
    if (!result[1])
        forget_toggles(c, request);
    return 0;
}

static void arm(controller_t *c, unsigned index)
{
    pipe_t *pipe = &c->pipes[index];
    volatile td_t *td = pipe_td(c, index);
    td->link = LINK_TERMINATE;
    td->buffer = c->buffers + REPORT_OFFSET + index * DRIVER_USB_REPORT_LIMIT;
    td->token = token(PID_IN, pipe->address, pipe->endpoint, pipe->toggle, pipe->max_packet);
    td->status =
        TD_ACTIVE | TD_THREE_ERRORS | (pipe->flags & DRIVER_USB_LOW_SPEED ? TD_LOW_SPEED : 0);
    barrier();
    queue_head(c, index)->element = pipe_td_address(c, index);
}

int32_t uhci_pipe_open(const driver_usb_pipe_t *request, uint32_t *id)
{
    if (request->bus >= controller_count || !running || request->address == 0 ||
        request->address > 127 || request->endpoint == 0 || request->endpoint > 15 ||
        !request->max_packet || request->max_packet > DRIVER_USB_REPORT_LIMIT)
        return PROCESS_INVALID;
    controller_t *c = &controllers[request->bus];
    for (unsigned i = 0; i < DRIVER_USB_PIPES; ++i)
        if (!c->pipes[i].open)
        {
            c->pipes[i] = (pipe_t){.open = true,
                                   .address = request->address,
                                   .endpoint = request->endpoint,
                                   .flags = request->flags,
                                   .max_packet = request->max_packet};
            arm(c, i);
            *id = request->bus * DRIVER_USB_PIPES + i;
            return 0;
        }
    return PROCESS_BUSY;
}

static controller_t *pipe_controller(uint32_t id)
{
    if (!running || id / DRIVER_USB_PIPES >= controller_count)
        return 0;
    controller_t *c = &controllers[id / DRIVER_USB_PIPES];
    return c->pipes[id % DRIVER_USB_PIPES].open ? c : 0;
}

int32_t uhci_pipe_read(uint32_t id, uint8_t *data, uint32_t result[4])
{
    controller_t *c = pipe_controller(id);
    if (!c)
        return PROCESS_INVALID;
    unsigned index = id % DRIVER_USB_PIPES;
    uint32_t status = pipe_td(c, index)->status;
    if (status & TD_ACTIVE)
        return 0;
    result[1] = error_of(status);
    if (result[1])
        return 0; /* a stalled endpoint stays quiet until it is opened again */
    uint32_t length = actual_length(status);
    if (length > c->pipes[index].max_packet)
        length = c->pipes[index].max_packet;
    const uint8_t *report = buffer(c, REPORT_OFFSET + index * DRIVER_USB_REPORT_LIMIT);
    for (uint32_t i = 0; i < length; ++i)
        data[i] = report[i];
    result[0] = length;
    c->pipes[index].toggle ^= 1u;
    arm(c, index);
    return 0;
}

int32_t uhci_pipe_close(uint32_t id)
{
    controller_t *c = pipe_controller(id);
    if (!c)
        return PROCESS_INVALID;
    unsigned index = id % DRIVER_USB_PIPES;
    queue_head(c, index)->element = LINK_TERMINATE;
    barrier();
    pipe_td(c, index)->status &= ~TD_ACTIVE;
    c->pipes[index].open = false;
    return 0;
}

/* Bulk transfers */

static volatile td_t *bulk_td(const controller_t *c, unsigned index)
{
    return (volatile td_t *)((uint8_t *)phys_to_virt(c->bulk_tds) + index * 16u);
}

static uint32_t bulk_address(const controller_t *c, uint32_t offset)
{
    return c->bulk_pages[offset / 4096u] + offset % 4096u;
}

static uint8_t *bulk_byte(const controller_t *c, uint32_t offset)
{
    return (uint8_t *)phys_to_virt(c->bulk_pages[offset / 4096u]) + offset % 4096u;
}

/* One run of up to UHCI_BULK_PACKETS packets. *moved gets the bytes, *ended is true after a
   short packet: the device has no more. Returns 0 or DRIVER_USB_ERROR_*. */
static uint32_t bulk_run(controller_t *c, const driver_usb_bulk_t *request, uint8_t *data, uint32_t length,
                         uint32_t *moved, bool *ended)
{
    bool in = (request->endpoint & 0x80u) != 0;
    uint32_t max = request->max_packet, endpoint = request->endpoint & 15u, address = request->address;
    uint16_t *toggles = &c->toggles[in][address];
    uint32_t toggle = *toggles >> endpoint & 1u;
    uint32_t count = (length + max - 1u) / max;
    if (!in)
        for (uint32_t i = 0; i < length; ++i)
            *bulk_byte(c, i) = data[i];
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t part = length - i * max < max ? length - i * max : max;
        volatile td_t *td = bulk_td(c, i);
        td->link = i + 1 < count ? (c->bulk_tds + (i + 1) * 16u) | LINK_DEPTH : LINK_TERMINATE;
        td->status = TD_ACTIVE | TD_THREE_ERRORS | (in ? TD_SHORT_PACKET : 0);
        td->token = token(in ? PID_IN : PID_OUT, address, endpoint, toggle ^ (i & 1u), part);
        td->buffer = bulk_address(c, i * max);
    }
    barrier();
    volatile qh_t *qh = queue_head(c, BULK_QH);
    qh->element = c->bulk_tds;
    barrier();
    uint32_t generation = c->generation, start = timer_milliseconds();
    uint32_t error = DRIVER_USB_ERROR_TIMEOUT, done = 0, bytes = 0;
    *ended = false;
    for (;;)
    {
        bool finished = false;
        while (done < count)
        {
            uint32_t status = bulk_td(c, done)->status;
            if (status & TD_ACTIVE)
                break;
            if (error_of(status))
            {
                error = error_of(status);
                finished = true;
                break;
            }
            uint32_t got = actual_length(status), asked = (bulk_td(c, done)->token >> 21) + 1u;
            bytes += got < asked ? got : asked;
            ++done;
            if (in && got < asked)
            {
                *ended = true;
                break;
            }
        }
        if (done == count || *ended)
        {
            error = 0;
            break;
        }
        if (finished)
            break;
        if (!running || generation != c->generation)
        {
            error = DRIVER_USB_ERROR_OTHER;
            break;
        }
        uint32_t waited = timer_milliseconds() - start;
        if (waited >= BULK_MS)
            break;
        if (waited < BULK_SPIN_MS)
            __asm__ volatile("pause");
        else
            scheduler_sleep(TIMER_MILLISECONDS_PER_TICK);
    }
    if (generation == c->generation)
    {
        qh->element = LINK_TERMINATE;
        barrier();
        for (uint32_t i = 0; i < count; ++i)
            bulk_td(c, i)->status &= ~TD_ACTIVE;
        wait_ms(1); /* the controller may still hold a descriptor of this frame */
        /* each packet the other side took flips the toggle; a stall leaves it to CLEAR_FEATURE */
        if (done & 1u)
            *toggles ^= (uint16_t)(1u << endpoint);
    }
    if (in)
        for (uint32_t i = 0; i < bytes; ++i)
            data[i] = *bulk_byte(c, i);
    *moved = bytes;
    return error;
}

int32_t uhci_bulk(const driver_usb_bulk_t *request, uint8_t *data, uint32_t result[4])
{
    uint32_t max = request->max_packet, endpoint = request->endpoint & 0x7Fu;
    if (!running || request->bus >= controller_count || !request->address || request->address > 127 ||
        !endpoint || endpoint > 15 || (max != 8 && max != 16 && max != 32 && max != 64) || !request->length ||
        request->length > DRIVER_USB_BULK_LIMIT || (request->flags & DRIVER_USB_LOW_SPEED))
        return PROCESS_INVALID; /* low-speed devices have no bulk endpoints */
    controller_t *c = &controllers[request->bus];
    while (c->bulk_busy)
        scheduler_block(&c->bulk_busy, 0);
    c->bulk_busy = true;
    uint32_t total = 0, error = 0;
    while (total < request->length && !error)
    {
        uint32_t left = request->length - total;
        uint32_t piece = left < UHCI_BULK_PACKETS * max ? left : UHCI_BULK_PACKETS * max;
        uint32_t moved = 0;
        bool ended = false;
        error = bulk_run(c, request, data + total, piece, &moved, &ended);
        total += moved;
        if (ended)
            break;
    }
    c->bulk_busy = false;
    scheduler_wake(&c->bulk_busy);
    result[0] = total;
    result[1] = error;
    return 0;
}
