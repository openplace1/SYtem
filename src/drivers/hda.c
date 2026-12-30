#include "hda.h"
#include "sound.h"
#include "ac97.h"
#include "klog.h"
#include "pmm.h"
#include "process_api.h"
#include "timer.h"
#include "vmm.h"

/* Intel High Definition Audio (hda.h). The command rings, the buffer descriptor list and the PCM
   buffers are kernel memory, and the registers that hold their addresses, the controller reset
   and the stream reset are never the driver's: it sends verbs (which reach only the codec, not
   memory) and starts and stops one output stream. Polled: the responses are read from the RIRB
   the controller writes. */

#define REGISTERS_OFFSET (DEVICE_REGISTERS + 5u * 1024u * 1024u + 64u * 1024u)

#define GCAP 0x00u
#define GCTL 0x08u
#define GCTL_CRST 0x1u
#define STATESTS 0x0Eu
#define INTCTL 0x20u
#define INTSTS 0x24u
#define CORBLBASE 0x40u
#define CORBUBASE 0x44u
#define CORBWP 0x48u
#define CORBRP 0x4Au
#define CORBRP_RESET 0x8000u
#define CORBCTL 0x4Cu
#define CORBSIZE 0x4Eu
#define RIRBLBASE 0x50u
#define RIRBUBASE 0x54u
#define RIRBWP 0x58u
#define RIRBWP_RESET 0x8000u
#define RINTCNT 0x5Au
#define RIRBCTL 0x5Cu
#define RIRBSTS 0x5Du
#define RIRBSIZE 0x5Eu
#define RING_RUN 0x02u
#define RIRB_INTERRUPT 0x01u /* RINTCTL: RIRBSTS flags every RINTCNT responses (GIE stays off) */
#define RING_ENTRIES 256u

/* the output stream descriptor */
#define SD_CTL 0x00u
#define SD_STS 0x03u
#define SD_LPIB 0x04u
#define SD_CBL 0x08u
#define SD_LVI 0x0Cu
#define SD_FMT 0x12u
#define SD_BDPL 0x18u
#define SD_BDPU 0x1Cu
#define SD_SRST 0x01u
#define STREAM_TAG 1u
#define FORMAT_48K_16_STEREO 0x0011u

#define RESPONSE_WAIT_MS 50u

typedef struct __attribute__((packed))
{
    uint64_t address;
    uint32_t length;
    uint32_t flags; /* bit 0: interrupt on completion */
} bdl_entry_t;

static volatile uint8_t *registers;
static const pci_device_t *card;
static uint32_t ring_frame, bdl_frame, pcm_frames[AC97_DESCRIPTORS];
static uint32_t stream_base; /* the first output stream descriptor */
static uint32_t stream_bit;  /* its bit in INTCTL / INTSTS */
static uint16_t corb_write, rirb_read;
static bool allocated;

static const uint16_t supported_devices[] = {0x2668u, 0x27D8u, 0x284Bu, 0x293Eu, 0x3A3Eu, 0x3A6Eu,
                                             0x3B56u, 0x3B57u, 0x1C20u, 0x1E20u, 0x8C20u, 0x8CA0u,
                                             0x9C20u, 0x9C21u, 0xA170u, 0x9D70u, 0xA2F0u};

bool hda_supported(uint16_t vendor, uint16_t device)
{
    if (vendor != 0x8086u)
        return false;
    for (unsigned i = 0; i < sizeof(supported_devices) / sizeof(supported_devices[0]); ++i)
        if (supported_devices[i] == device)
            return true;
    return false;
}

static uint8_t read8(uint32_t reg) { return *(volatile uint8_t *)(registers + reg); }
static uint16_t read16(uint32_t reg) { return *(volatile uint16_t *)(registers + reg); }
static uint32_t read32(uint32_t reg) { return *(volatile uint32_t *)(registers + reg); }
static void write8(uint32_t reg, uint8_t v) { *(volatile uint8_t *)(registers + reg) = v; }
static void write16(uint32_t reg, uint16_t v) { *(volatile uint16_t *)(registers + reg) = v; }
static void write32(uint32_t reg, uint32_t v) { *(volatile uint32_t *)(registers + reg) = v; }

static void barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static bool wait_for(uint32_t reg, uint32_t mask, uint32_t wanted, uint32_t ms)
{
    uint32_t start = timer_milliseconds();
    do
        if ((read32(reg) & mask) == wanted)
            return true;
    while (timer_milliseconds() - start < ms);
    return (read32(reg) & mask) == wanted;
}

static bool allocate(void)
{
    ring_frame = pmm_alloc();
    bdl_frame = pmm_alloc();
    bool complete = ring_frame && bdl_frame;
    for (unsigned i = 0; i < AC97_DESCRIPTORS; ++i)
    {
        pcm_frames[i] = pmm_alloc();
        complete = complete && pcm_frames[i];
    }
    if (!complete)
        return false; /* what was taken stays the kernel's: harmless */
    uint8_t *ring = phys_to_virt(ring_frame);
    for (unsigned k = 0; k < PAGE_SIZE; ++k)
        ring[k] = 0;
    bdl_entry_t *bdl = phys_to_virt(bdl_frame);
    for (unsigned i = 0; i < AC97_DESCRIPTORS; ++i)
    {
        uint8_t *pcm = phys_to_virt(pcm_frames[i]);
        for (unsigned k = 0; k < PAGE_SIZE; ++k)
            pcm[k] = 0;
        bdl[i].address = pcm_frames[i];
        bdl[i].length = AC97_PERIOD_BYTES;
        bdl[i].flags = 1u;
    }
    allocated = true;
    return true;
}

/* Stops the stream and resets it, which clears its position */
static void stream_reset(void)
{
    uint32_t sd = stream_base;
    write8(sd + SD_CTL, read8(sd + SD_CTL) & (uint8_t)~(HDA_RUN | HDA_IOCE | HDA_FEIE | HDA_DEIE));
    uint32_t start = timer_milliseconds();
    while ((read8(sd + SD_CTL) & HDA_RUN) && timer_milliseconds() - start < 10u)
        ;
    write8(sd + SD_CTL, read8(sd + SD_CTL) | SD_SRST);
    start = timer_milliseconds();
    while (!(read8(sd + SD_CTL) & SD_SRST) && timer_milliseconds() - start < 10u)
        ;
    write8(sd + SD_CTL, read8(sd + SD_CTL) & (uint8_t)~SD_SRST);
    start = timer_milliseconds();
    while ((read8(sd + SD_CTL) & SD_SRST) && timer_milliseconds() - start < 10u)
        ;
    write8(sd + SD_STS, HDA_BCIS | HDA_FIFOE | HDA_DESE);
}

static void stream_setup(void)
{
    uint32_t sd = stream_base;
    barrier();
    write32(sd + SD_BDPL, bdl_frame);
    write32(sd + SD_BDPU, 0);
    write32(sd + SD_CBL, AC97_DESCRIPTORS * AC97_PERIOD_BYTES);
    write16(sd + SD_LVI, (uint16_t)(AC97_DESCRIPTORS - 1u));
    write16(sd + SD_FMT, FORMAT_48K_16_STEREO);
    /* stream tag in bits 20..23 (the third byte) */
    write8(sd + SD_CTL + 2u, (uint8_t)(STREAM_TAG << 4));
}

static void rings_stop(void)
{
    write8(CORBCTL, 0);
    write8(RIRBCTL, 0);
    uint32_t start = timer_milliseconds();
    while (((read8(CORBCTL) | read8(RIRBCTL)) & RING_RUN) && timer_milliseconds() - start < 10u)
        ;
}

/* CORB (commands, 4 bytes each) in the first KiB of the ring page, RIRB (responses, 8 bytes)
   from 2 KiB */
static bool rings_start(void)
{
    rings_stop();
    uint8_t corb_sizes = read8(CORBSIZE), rirb_sizes = read8(RIRBSIZE);
    if (!(corb_sizes & 0x40u) || !(rirb_sizes & 0x40u))
        return false; /* every controller this kernel names has 256 entries */
    write8(CORBSIZE, (uint8_t)((corb_sizes & 0xFCu) | 2u));
    write8(RIRBSIZE, (uint8_t)((rirb_sizes & 0xFCu) | 2u));
    write32(CORBLBASE, ring_frame);
    write32(CORBUBASE, 0);
    write32(RIRBLBASE, ring_frame + 2048u);
    write32(RIRBUBASE, 0);
    /* the read pointer goes to 0 through its reset bit */
    write16(CORBRP, CORBRP_RESET);
    uint32_t start = timer_milliseconds();
    while (!(read16(CORBRP) & CORBRP_RESET) && timer_milliseconds() - start < 5u)
        ;
    write16(CORBRP, 0);
    start = timer_milliseconds();
    while ((read16(CORBRP) & CORBRP_RESET) && timer_milliseconds() - start < 5u)
        ;
    write16(CORBWP, 0);
    write16(RIRBWP, RIRBWP_RESET);
    write16(RINTCNT, 1);
    corb_write = 0;
    rirb_read = 0;
    write8(RIRBSTS, 0x05u);
    write8(CORBCTL, RING_RUN);
    /* The controller stops taking commands after RINTCNT responses until software clears
       the response flag in RIRBSTS, and it sets that flag only with RINTCTL on (QEMU does
       exactly this; Linux turns it on too). INTCTL stays 0, so no interrupt comes. */
    write8(RIRBCTL, RING_RUN | RIRB_INTERRUPT);
    return true;
}

bool hda_attach(const pci_device_t *device)
{
    if (registers || (device->bars[0] & 1u) || !(device->bars[0] & ~0xFu) || device->sizes[0] < HDA_REGISTERS_SIZE ||
        ((device->bars[0] & 6u) == 4u && device->bars[1]) || (!allocated && !allocate()))
        return false;
    if (!vmm_map_device(REGISTERS_OFFSET, device->bars[0] & 0xFFFFFFF0u, HDA_REGISTERS_SIZE))
        return false;
    registers = (volatile uint8_t *)(DEVICE_BASE + REGISTERS_OFFSET);
    card = device;
    uint32_t command = pci_read(card, PCI_COMMAND) & 0xFFFFu;
    pci_write(card, PCI_COMMAND, (command & ~(PCI_COMMAND_IO | 0x400u)) | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
    /* Intel: traffic class 0 (TCSEL, against crackling) and snooped DMA on the PCH (DEVC
       NOSNOOP off): the buffers are ordinary cached memory */
    pci_write(card, 0x44u, pci_read(card, 0x44u) & ~7u);
    if (device->device >= 0x3B56u || device->device < 0x2600u)
        pci_write(card, 0x78u, pci_read(card, 0x78u) & ~0x800u);
    /* the controller reset: out of it, the codecs say who they are within half a millisecond */
    write32(GCTL, read32(GCTL) & ~GCTL_CRST);
    bool down = wait_for(GCTL, GCTL_CRST, 0, 100);
    write32(GCTL, read32(GCTL) | GCTL_CRST);
    bool up = wait_for(GCTL, GCTL_CRST, GCTL_CRST, 100);
    uint32_t start = timer_milliseconds();
    while (timer_milliseconds() - start < 2u)
        ;
    uint16_t gcap = read16(GCAP);
    unsigned inputs = gcap >> 8 & 15u, outputs = gcap >> 12 & 15u;
    stream_base = 0x80u + inputs * 0x20u;
    stream_bit = 1u << inputs;
    write32(INTCTL, 0);
    bool rings = up && outputs && rings_start();
    if (!down || !rings || !(read16(STATESTS) & 0x7FFFu))
    {
        klog_add("Sound", !up ? "HD Audio: the controller stays in reset"
                          : !outputs ? "HD Audio: no output stream"
                          : !rings ? "HD Audio: no 256-entry command rings"
                                   : "HD Audio: no codec answered the reset");
        if (!rings || !outputs)
        {
            hda_detach();
            return false;
        }
    }
    stream_reset();
    stream_setup();
    klog_add("Sound", "HD Audio: controller ready");
    return true;
}

void hda_detach(void)
{
    if (!registers)
        return;
    stream_reset();
    rings_stop();
    write32(INTCTL, 0);
    pci_write(card, PCI_COMMAND, pci_read(card, PCI_COMMAND) & 0xFFFFu & ~PCI_COMMAND_MASTER);
    vmm_unmap_device(REGISTERS_OFFSET, HDA_REGISTERS_SIZE);
    registers = 0;
    card = 0;
}

int32_t hda_verb(uint32_t verb, uint32_t *response)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    unsigned codec = verb >> 28;
    if (codec > 14u || !(read16(STATESTS) & (1u << codec)))
        return PROCESS_INVALID;
    volatile uint32_t *corb = phys_to_virt(ring_frame);
    volatile uint32_t *rirb = (volatile uint32_t *)((uint8_t *)phys_to_virt(ring_frame) + 2048u);
    corb_write = (uint16_t)((corb_write + 1u) % RING_ENTRIES);
    corb[corb_write] = verb;
    barrier();
    write16(CORBWP, corb_write);
    uint32_t start = timer_milliseconds();
    for (;;)
    {
        uint16_t written = read16(RIRBWP) & 0xFFu;
        while (rirb_read != written)
        {
            rirb_read = (uint16_t)((rirb_read + 1u) % RING_ENTRIES);
            uint32_t value = rirb[rirb_read * 2u], extended = rirb[rirb_read * 2u + 1u];
            write8(RIRBSTS, 0x05u); /* the next response may come */
            /* unsolicited responses (bit 4 of the extended word) are not answers */
            if (!(extended & 0x10u) && (extended & 15u) == codec)
            {
                *response = value;
                return 0;
            }
        }
        if (timer_milliseconds() - start >= RESPONSE_WAIT_MS)
            return PROCESS_BUSY;
    }
}

int32_t hda_read(uint32_t reg, uint32_t *value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    switch (reg)
    {
    case HDA_STREAM_CONTROL:
        *value = read8(stream_base + SD_CTL);
        return 0;
    case HDA_STREAM_STATUS:
        *value = read8(stream_base + SD_STS);
        return 0;
    case HDA_STREAM_POSITION:
        *value = read32(stream_base + SD_LPIB);
        return 0;
    case HDA_CODECS:
        *value = read16(STATESTS);
        return 0;
    case HDA_INTERRUPTS:
    {
        uint32_t status = read32(INTSTS);
        *value = (status & (HDA_GIE | HDA_CIE)) | (status & stream_bit ? HDA_STREAM_INTERRUPT : 0u);
        return 0;
    }
    default:
        return PROCESS_DENIED;
    }
}

int32_t hda_write(uint32_t reg, uint32_t value)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    switch (reg)
    {
    case HDA_STREAM_CONTROL:
        if (value & ~(uint32_t)(HDA_RUN | HDA_IOCE | HDA_FEIE | HDA_DEIE))
            return PROCESS_DENIED;
        write8(stream_base + SD_CTL, (uint8_t)((read8(stream_base + SD_CTL) & ~(HDA_RUN | HDA_IOCE | HDA_FEIE | HDA_DEIE)) | value));
        return 0;
    case HDA_STREAM_STATUS:
        if (value & ~(uint32_t)(HDA_BCIS | HDA_FIFOE | HDA_DESE))
            return PROCESS_DENIED;
        write8(stream_base + SD_STS, (uint8_t)value);
        return 0;
    case HDA_INTERRUPTS:
        if (value & ~(HDA_GIE | HDA_CIE | HDA_STREAM_INTERRUPT))
            return PROCESS_DENIED;
        write32(INTCTL, (value & (HDA_GIE | HDA_CIE)) | (value & HDA_STREAM_INTERRUPT ? stream_bit : 0u));
        return 0;
    default:
        return PROCESS_DENIED;
    }
}

int32_t hda_reset(void)
{
    if (!registers)
        return PROCESS_NO_SUCH;
    stream_reset();
    stream_setup();
    return 0;
}

int32_t hda_fill(uint32_t period, const void *samples)
{
    if (!registers)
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
