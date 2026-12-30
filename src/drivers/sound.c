#include "sound.h"
#include "ac97.h"
#include "io.h"
#include "pmm.h"
#include "process_api.h"
#include "timer.h"
#include "vmm.h"

/* QEMU has no IOMMU: the card reads wherever its descriptors point. So the descriptor list
   and the PCM buffers are kernel memory, the registers that hold the list's address (and the
   box reset, which clears it) are never the driver's, and the driver's samples are copied.
   The recording boxes would write into memory; they stay reset and stopped. */

typedef struct __attribute__((packed))
{
    uint32_t address;
    uint16_t samples;
    uint16_t flags;
} descriptor_t;

enum
{
    READ = 1,
    WRITE = 2
};

typedef struct
{
    uint8_t reg;
    uint8_t width; /* bytes */
    uint8_t access;
} register_rule_t;

/* Everything else, the descriptor list addresses among it, is refused. */
static const register_rule_t register_rules[] = {
    {AC97_PCM_IN + AC97_BOX_SR, 2, READ},
    {AC97_PCM_IN + AC97_BOX_CR, 1, READ},
    {AC97_PO + AC97_BOX_CIV, 1, READ},
    {AC97_PO + AC97_BOX_LVI, 1, READ | WRITE},
    {AC97_PO + AC97_BOX_SR, 2, READ | WRITE},
    {AC97_PO + AC97_BOX_PICB, 2, READ},
    {AC97_PO + AC97_BOX_PIV, 1, READ},
    {AC97_PO + AC97_BOX_CR, 1, READ | WRITE}, /* not AC97_CR_RR */
    {AC97_MIC_IN + AC97_BOX_SR, 2, READ},
    {AC97_MIC_IN + AC97_BOX_CR, 1, READ},
    {AC97_GLOB_CNT, 4, READ | WRITE},
    {AC97_GLOB_STA, 4, READ | WRITE},
    {AC97_CAS, 1, READ},
};

static const pci_device_t *card;
static uint16_t mixer;
static uint16_t bus;
static uint32_t list_frame;
static uint32_t pcm_frames[AC97_DESCRIPTORS];
static bool allocated;

static void barrier(void)
{
    __asm__ volatile("" ::: "memory");
}

static void release(uint32_t *frame)
{
    if (*frame)
        pmm_free(*frame);
    *frame = 0;
}

/* The memory is taken once and kept: the card may still be reading a buffer when its driver
   ends, so the frames never go back to programs. */
static bool allocate(void)
{
    list_frame = pmm_alloc();
    bool complete = list_frame != 0;
    for (unsigned i = 0; i < AC97_DESCRIPTORS; ++i)
    {
        pcm_frames[i] = pmm_alloc();
        complete = complete && pcm_frames[i];
    }
    if (complete)
    {
        descriptor_t *list = phys_to_virt(list_frame);
        for (unsigned i = 0; i < AC97_DESCRIPTORS; ++i)
        {
            uint8_t *pcm = phys_to_virt(pcm_frames[i]);
            for (unsigned k = 0; k < PAGE_SIZE; ++k)
                pcm[k] = 0;
            list[i].address = pcm_frames[i];
            list[i].samples = (uint16_t)(AC97_PERIOD_FRAMES * 2u);
            list[i].flags = AC97_IOC | AC97_BUP;
        }
        allocated = true;
        return true;
    }
    release(&list_frame);
    for (unsigned i = 0; i < AC97_DESCRIPTORS; ++i)
        release(&pcm_frames[i]);
    return false;
}

/* Stops a box and resets it; the reset clears its descriptor list address. */
static void reset_box(uint16_t box)
{
    outb((uint16_t)(bus + box + AC97_BOX_CR), 0);
    uint32_t start = timer_milliseconds();
    while (!(inw((uint16_t)(bus + box + AC97_BOX_SR)) & AC97_SR_DCH) && timer_milliseconds() - start < 10u)
        ;
    outb((uint16_t)(bus + box + AC97_BOX_CR), AC97_CR_RR);
    start = timer_milliseconds();
    while ((inb((uint16_t)(bus + box + AC97_BOX_CR)) & AC97_CR_RR) && timer_milliseconds() - start < 10u)
        ;
    outw((uint16_t)(bus + box + AC97_BOX_SR), AC97_SR_CLEAR);
}

static void set_list(void)
{
    barrier();
    outl((uint16_t)(bus + AC97_PO + AC97_BOX_BDBAR), list_frame);
    outb((uint16_t)(bus + AC97_PO + AC97_BOX_LVI), 0);
}

static void reset_all(void)
{
    reset_box(AC97_PCM_IN);
    reset_box(AC97_PO);
    reset_box(AC97_MIC_IN);
}

bool sound_attach(const pci_device_t *device)
{
    if (card || !(device->bars[0] & 1u) || !(device->bars[1] & 1u) || device->sizes[0] < AC97_MIXER_SIZE ||
        device->sizes[1] < AC97_BUS_SIZE || (!allocated && !allocate()))
        return false;
    card = device;
    mixer = (uint16_t)(device->bars[0] & 0xFFFCu);
    bus = (uint16_t)(device->bars[1] & 0xFFFCu);
    /* Ports and DMA on; the card has no memory window of its own here. */
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND, (command & ~PCI_COMMAND_MEMORY) | PCI_COMMAND_IO | PCI_COMMAND_MASTER);
    reset_all();
    set_list();
    return true;
}

void sound_detach(void)
{
    if (!card)
        return;
    reset_all();
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    card = 0;
}

int32_t sound_mixer_read(uint32_t reg, uint32_t *value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (reg % 2u || reg >= AC97_MIXER_SIZE)
        return PROCESS_DENIED;
    *value = inw((uint16_t)(mixer + reg));
    return 0;
}

int32_t sound_mixer_write(uint32_t reg, uint32_t value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (reg % 2u || reg >= AC97_MIXER_SIZE || value > 0xFFFFu)
        return PROCESS_DENIED;
    outw((uint16_t)(mixer + reg), (uint16_t)value);
    return 0;
}

static const register_rule_t *rule(uint32_t reg, uint8_t access)
{
    for (unsigned i = 0; i < sizeof(register_rules) / sizeof(register_rules[0]); ++i)
        if (register_rules[i].reg == reg)
            return register_rules[i].access & access ? &register_rules[i] : 0;
    return 0;
}

int32_t sound_read(uint32_t reg, uint32_t *value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    const register_rule_t *found = rule(reg, READ);
    if (!found)
        return PROCESS_DENIED;
    uint16_t port = (uint16_t)(bus + reg);
    *value = found->width == 1 ? inb(port) : found->width == 2 ? inw(port) : inl(port);
    return 0;
}

int32_t sound_write(uint32_t reg, uint32_t value)
{
    if (!card)
        return PROCESS_NO_SUCH;
    const register_rule_t *found = rule(reg, WRITE);
    if (!found || (found->width < 4 && value >> (found->width * 8u)) ||
        (reg == AC97_PO + AC97_BOX_CR && (value & AC97_CR_RR)) ||
        (reg == AC97_PO + AC97_BOX_LVI && value >= AC97_DESCRIPTORS))
        return PROCESS_DENIED;
    uint16_t port = (uint16_t)(bus + reg);
    if (found->width == 1)
        outb(port, (uint8_t)value);
    else if (found->width == 2)
        outw(port, (uint16_t)value);
    else
        outl(port, value);
    /* A cold reset may clear the bus master on some chips; the list goes back in place. */
    if (reg == AC97_GLOB_CNT && (inb((uint16_t)(bus + AC97_PO + AC97_BOX_SR)) & AC97_SR_DCH))
        outl((uint16_t)(bus + AC97_PO + AC97_BOX_BDBAR), list_frame);
    return 0;
}

/* Stops the output and starts it over at descriptor 0. */
int32_t sound_reset(void)
{
    if (!card)
        return PROCESS_NO_SUCH;
    reset_box(AC97_PO);
    set_list();
    return 0;
}

int32_t sound_fill(uint32_t period, const void *samples)
{
    if (!card)
        return PROCESS_NO_SUCH;
    if (period >= AC97_DESCRIPTORS)
        return PROCESS_INVALID;
    uint32_t *target = phys_to_virt(pcm_frames[period]);
    const uint32_t *source = samples;
    for (uint32_t i = 0; i < AC97_PERIOD_BYTES / 4u; ++i)
        target[i] = source[i];
    barrier();
    return 0;
}
