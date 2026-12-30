#include "pci.h"
#include "io.h"

#define CONFIG_ADDRESS 0xCF8u
#define CONFIG_DATA 0xCFCu

static pci_device_t devices[PCI_DEVICE_LIMIT];
static unsigned device_count;

static uint32_t config_address(uint32_t bus, uint32_t slot, uint32_t function, uint32_t offset)
{
    return 0x80000000u | bus << 16 | slot << 11 | function << 8 | (offset & 0xFCu);
}

static uint32_t config_read(uint32_t bus, uint32_t slot, uint32_t function, uint32_t offset)
{
    outl(CONFIG_ADDRESS, config_address(bus, slot, function, offset));
    return inl(CONFIG_DATA);
}

uint32_t pci_read(const pci_device_t *device, uint32_t offset)
{
    return config_read(device->bus, device->slot, device->function, offset);
}

void pci_write(const pci_device_t *device, uint32_t offset, uint32_t value)
{
    outl(CONFIG_ADDRESS, config_address(device->bus, device->slot, device->function, offset));
    outl(CONFIG_DATA, value);
}

/* Writing ones to a base address register shows which address bits it decodes. Interrupts
   are off meanwhile, so nothing reaches the device while the register holds the ones. */
static void size_bars(pci_device_t *device)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags));
    for (unsigned i = 0; i < PCI_BARS; ++i)
    {
        uint32_t offset = 0x10u + i * 4u;
        uint32_t bar = pci_read(device, offset);
        pci_write(device, offset, 0xFFFFFFFFu);
        uint32_t decoded = pci_read(device, offset);
        pci_write(device, offset, bar);
        device->bars[i] = bar;
        if (bar & 1u)
        {
            decoded &= 0xFFFFFFFCu;
            if (decoded && !(decoded & 0xFFFF0000u))
                decoded |= 0xFFFF0000u; /* devices that decode 16-bit ports leave the top bits 0 */
        }
        else
            decoded &= 0xFFFFFFF0u;
        device->sizes[i] = decoded ? ~decoded + 1u : 0;
        /* A 64-bit memory address takes the next register too. */
        if (!(bar & 1u) && (bar & 6u) == 4u && i + 1 < PCI_BARS)
            ++i;
    }
    if (flags & 0x200u)
        __asm__ volatile("sti");
}

void pci_scan(void)
{
    device_count = 0;
    for (uint32_t bus = 0; bus < 256; ++bus)
        for (uint32_t slot = 0; slot < 32; ++slot)
        {
            uint32_t functions = 1;
            for (uint32_t function = 0; function < functions; ++function)
            {
                uint32_t id = config_read(bus, slot, function, 0);
                if ((id & 0xFFFFu) == 0xFFFFu)
                    continue;
                uint32_t header = config_read(bus, slot, function, 0x0C) >> 16 & 0xFFu;
                if (!function && (header & 0x80u))
                    functions = 8;
                if (device_count == PCI_DEVICE_LIMIT)
                    return;
                pci_device_t *device = &devices[device_count++];
                *device = (pci_device_t){.bus = (uint8_t)bus,
                                         .slot = (uint8_t)slot,
                                         .function = (uint8_t)function,
                                         .vendor = (uint16_t)id,
                                         .device = (uint16_t)(id >> 16),
                                         .class_code = config_read(bus, slot, function, 0x08) >> 8,
                                         .irq = PCI_NO_IRQ};
                /* Only plain devices have six base address registers; bridges keep bus numbers there. */
                if ((header & 0x7Fu) != 0)
                    continue;
                size_bars(device);
                /* An Intel GPU's interrupts stay off from the start: nothing handles them, and a
                   monitor's hotplug the firmware left enabled would hold a line other devices
                   share (igd.c masks the GPU's own interrupt registers too). */
                if (device->vendor == 0x8086u && device->class_code >> 16 == 0x03u)
                    pci_write(device, PCI_COMMAND, (pci_read(device, PCI_COMMAND) & 0xFFFFu) | 0x400u /* INTx off */);
                uint32_t interrupt = config_read(bus, slot, function, 0x3C);
                uint8_t line = (uint8_t)interrupt;
                if (interrupt >> 8 & 0xFFu && line >= 1 && line <= 15)
                    device->irq = line;
            }
        }
}

const pci_device_t *pci_get(unsigned index)
{
    return index < device_count ? &devices[index] : 0;
}

const pci_device_t *pci_find(uint16_t vendor, uint16_t device)
{
    for (unsigned i = 0; i < device_count; ++i)
        if (devices[i].vendor == vendor && devices[i].device == device)
            return &devices[i];
    return 0;
}

const pci_device_t *pci_port_owner(uint32_t first, uint32_t last)
{
    for (unsigned i = 0; i < device_count; ++i)
        for (unsigned bar = 0; bar < PCI_BARS; ++bar)
        {
            const pci_device_t *device = &devices[i];
            uint32_t base = device->bars[bar] & 0xFFFFFFFCu;
            if (!(device->bars[bar] & 1u) || !device->sizes[bar] || !base)
                continue;
            if (first <= base + device->sizes[bar] - 1u && base <= last)
                return device;
        }
    return 0;
}
