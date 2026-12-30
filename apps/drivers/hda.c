#include "sounddrv.h"
#include "ac97.h"
#include "hda.h"
#include "sound_api.h"

/* The driver of Intel High Definition Audio (the Toshiba Satellite L655's 5 Series chipset,
   PCI=8086:3B56; QEMU -device intel-hda -device hda-duplex), ROLE=SOUND. The kernel resets the
   controller and keeps its rings and buffers (src/drivers/hda.c); this driver walks the codec's
   widgets, finds the speakers, line outputs and headphone jacks, routes each pin to a converter
   that plays the one output stream, and when headphones are plugged in turns the speakers off
   (and back on when they are pulled out). What it found is written to /SYSTEM/SOUND.TXT. */

#define REPORT_PATH "/SYSTEM/SOUND.TXT"
#define NODE_LIMIT 128u
#define CONNECTION_LIMIT 16u
#define OUTPUT_LIMIT 8u
#define PATH_LIMIT 5u
#define POLL_MS 250u
#define STREAM_TAG 1u
#define FORMAT_48K_16_STEREO 0x0011u

/* verbs */
#define GET_PARAMETER 0xF00u
#define SET_CONNECTION 0x701u
#define GET_CONNECTIONS 0xF02u
#define SET_POWER 0x705u
#define SET_STREAM 0x706u
#define SET_PIN 0x707u
#define SENSE 0xF09u
#define TRIGGER_SENSE 0x709u
#define GET_EAPD 0xF0Cu
#define SET_EAPD 0x70Cu
#define GET_CONFIG 0xF1Cu
#define SET_FORMAT 0x2u /* 4-bit verbs */
#define SET_AMP 0x3u

/* parameters */
#define P_VENDOR 0x00u
#define P_NODES 0x04u
#define P_GROUP 0x05u
#define P_WIDGET 0x09u
#define P_PIN 0x0Cu
#define P_IN_AMP 0x0Du
#define P_CONNECTIONS 0x0Eu
#define P_OUT_AMP 0x12u

enum
{
    WIDGET_OUTPUT = 0,
    WIDGET_INPUT = 1,
    WIDGET_MIXER = 2,
    WIDGET_SELECTOR = 3,
    WIDGET_PIN = 4
};
#define CAPS_IN_AMP 0x2u
#define CAPS_OUT_AMP 0x4u
#define CAPS_AMP_OVERRIDE 0x8u
#define CAPS_CONNECTIONS 0x100u
#define CAPS_DIGITAL 0x200u
#define CAPS_POWER 0x400u
#define PIN_CAN_SENSE 0x4u
#define PIN_SENSE_TRIGGER 0x8u
#define PIN_CAN_OUTPUT 0x10u
#define PIN_EAPD 0x10000u
#define PIN_OUT_ENABLE 0x40u
#define PIN_HP_ENABLE 0x80u

enum
{
    KIND_LINE,
    KIND_SPEAKER,
    KIND_HEADPHONE
};

typedef struct
{
    uint8_t type;
    uint8_t count;
    uint32_t caps;
    uint32_t pin_caps;
    uint32_t config;
    uint8_t connections[CONNECTION_LIMIT];
} node_t;

typedef struct
{
    uint8_t kind;
    uint8_t length;
    bool sense;
    bool present;
    uint8_t path[PATH_LIMIT]; /* the pin first, the converter last */
    uint8_t pick[PATH_LIMIT]; /* the connection each node takes to the next */
} output_t;

static node_t nodes[NODE_LIMIT];
static output_t outputs[OUTPUT_LIMIT];
static unsigned output_count;
static uint32_t codec, group, group_out_amp, group_in_amp, vendor_id;
static bool speakers_on = true;
static char report[3072];
static char *report_at = report;

static uint32_t verb(uint32_t node, uint32_t what, uint32_t payload)
{
    return sounddrv_mixer_read(HDA_VERB(codec, node, what, payload));
}

static uint32_t parameter(uint32_t node, uint32_t which)
{
    return verb(node, GET_PARAMETER, which);
}

static void say(const char *text)
{
    while (*text && report_at < report + sizeof(report) - 1)
        *report_at++ = *text++;
    *report_at = '\0';
}

static void say_hex(uint32_t value, unsigned digits)
{
    char text[9];
    for (unsigned i = 0; i < digits && i < 8; ++i)
        text[i] = "0123456789ABCDEF"[value >> (4u * (digits - 1u - i)) & 15u];
    text[digits < 8 ? digits : 8] = '\0';
    say(text);
}

/* The connection list, ranges unrolled */
static void read_connections(uint32_t nid, node_t *node)
{
    uint32_t length = parameter(nid, P_CONNECTIONS);
    bool long_form = (length & 0x80u) != 0;
    unsigned total = length & 0x7Fu, per = long_form ? 2u : 4u, bits = long_form ? 16u : 8u;
    uint32_t previous = 0;
    for (unsigned i = 0; i < total && node->count < CONNECTION_LIMIT; i += per)
    {
        uint32_t entries = verb(nid, GET_CONNECTIONS, i);
        for (unsigned k = 0; k < per && i + k < total && node->count < CONNECTION_LIMIT; ++k)
        {
            uint32_t entry = entries >> (k * bits) & ((1u << bits) - 1u);
            uint32_t id = entry & (long_form ? 0x7FFFu : 0x7Fu);
            bool range = (entry & (long_form ? 0x8000u : 0x80u)) != 0;
            if (range && previous && previous < id)
                for (uint32_t r = previous + 1u; r <= id && node->count < CONNECTION_LIMIT; ++r)
                    node->connections[node->count++] = (uint8_t)r;
            else if (id < NODE_LIMIT)
                node->connections[node->count++] = (uint8_t)id;
            previous = id;
        }
    }
}

/* From node to an analog converter through mixers and selectors */
static bool find_path(output_t *output, uint32_t nid, unsigned depth)
{
    output->path[depth] = (uint8_t)nid;
    const node_t *node = &nodes[nid];
    if (node->type == WIDGET_OUTPUT && depth)
    {
        output->length = (uint8_t)(depth + 1u);
        return !(node->caps & CAPS_DIGITAL);
    }
    if (depth + 1u >= PATH_LIMIT || (depth && node->type != WIDGET_MIXER && node->type != WIDGET_SELECTOR))
        return false;
    /* a converter straight away first, then the longer ways */
    for (unsigned pass = 0; pass < 2; ++pass)
        for (unsigned i = 0; i < node->count; ++i)
        {
            uint32_t next = node->connections[i];
            if (next >= NODE_LIMIT || (nodes[next].type == WIDGET_OUTPUT) != (pass == 0))
                continue;
            output->pick[depth] = (uint8_t)i;
            if (find_path(output, next, depth + 1u))
                return true;
        }
    return false;
}

static uint32_t amp_caps(uint32_t nid, bool out)
{
    if (nodes[nid].caps & CAPS_AMP_OVERRIDE)
        return parameter(nid, out ? P_OUT_AMP : P_IN_AMP);
    return out ? group_out_amp : group_in_amp;
}

/* Both channels at 0 dB, or muted */
static void set_amp(uint32_t nid, bool out, uint32_t index, bool mute)
{
    uint32_t caps = amp_caps(nid, out);
    uint32_t gain = caps & 0x7Fu, steps = caps >> 8 & 0x7Fu;
    if (gain > steps)
        gain = steps;
    uint32_t payload = (out ? 0x8000u : 0x4000u) | 0x3000u | (index & 15u) << 8 | (mute ? 0x80u : 0u) | gain;
    (void)sounddrv_mixer_read(HDA_VERB16(codec, nid, SET_AMP, payload));
}

static void set_pin(const output_t *output, bool on)
{
    uint32_t pin = output->path[0];
    uint32_t control = on ? PIN_OUT_ENABLE | (output->kind == KIND_HEADPHONE ? PIN_HP_ENABLE : 0u) : 0u;
    (void)verb(pin, SET_PIN, control);
    if (nodes[pin].caps & CAPS_OUT_AMP)
        set_amp(pin, true, 0, !on);
}

static void route(const output_t *output)
{
    for (unsigned i = 0; i < output->length; ++i)
    {
        uint32_t nid = output->path[i];
        const node_t *node = &nodes[nid];
        if (node->caps & CAPS_POWER)
            (void)verb(nid, SET_POWER, 0);
        bool last = i + 1u == output->length;
        if (!last && node->type == WIDGET_MIXER)
        {
            /* the converter's input on, the others (loopbacks of the microphones) off */
            if (node->caps & CAPS_IN_AMP)
                for (unsigned k = 0; k < node->count; ++k)
                    set_amp(nid, false, k, k != output->pick[i]);
        }
        else if (!last && node->count > 1u)
            (void)verb(nid, SET_CONNECTION, output->pick[i]);
        if (node->caps & CAPS_OUT_AMP)
            set_amp(nid, true, 0, false);
        if (last)
        {
            (void)sounddrv_mixer_read(HDA_VERB16(codec, nid, SET_FORMAT, FORMAT_48K_16_STEREO));
            (void)verb(nid, SET_STREAM, STREAM_TAG << 4);
        }
    }
    uint32_t pin = output->path[0];
    if (nodes[pin].pin_caps & PIN_EAPD)
        (void)verb(pin, SET_EAPD, (verb(pin, GET_EAPD, 0) & 0xFFu) | 0x02u);
    set_pin(output, true);
}

static bool sense(const output_t *output)
{
    return (verb(output->path[0], SENSE, 0) & 0x80000000u) != 0;
}

/* Headphones in: speakers off. Line outputs stay. */
static void follow_jacks(bool force)
{
    bool headphones = false;
    for (unsigned i = 0; i < output_count; ++i)
    {
        output_t *output = &outputs[i];
        if (output->kind != KIND_HEADPHONE || !output->sense)
            continue;
        output->present = sense(output);
        headphones = headphones || output->present;
        if (nodes[output->path[0]].pin_caps & PIN_SENSE_TRIGGER)
            (void)verb(output->path[0], TRIGGER_SENSE, 0); /* for the next look */
    }
    if (!force && speakers_on == !headphones)
        return;
    speakers_on = !headphones;
    for (unsigned i = 0; i < output_count; ++i)
        if (outputs[i].kind == KIND_SPEAKER)
            set_pin(&outputs[i], speakers_on);
}

static const char *kind_name(unsigned kind)
{
    return kind == KIND_SPEAKER ? "speaker" : kind == KIND_HEADPHONE ? "headphones" : "line out";
}

static void find_outputs(void)
{
    uint32_t count = parameter(group, P_NODES);
    uint32_t first = count >> 16 & 0xFFu, total = count & 0xFFu;
    group_out_amp = parameter(group, P_OUT_AMP);
    group_in_amp = parameter(group, P_IN_AMP);
    for (uint32_t nid = first; nid < first + total && nid < NODE_LIMIT; ++nid)
    {
        node_t *node = &nodes[nid];
        node->caps = parameter(nid, P_WIDGET);
        node->type = (uint8_t)(node->caps >> 20 & 15u);
        if (node->caps & CAPS_CONNECTIONS)
            read_connections(nid, node);
        if (node->type == WIDGET_PIN)
        {
            node->pin_caps = parameter(nid, P_PIN);
            node->config = verb(nid, GET_CONFIG, 0);
        }
    }
    /* speakers and line outputs first: when the converters run short, those get one */
    for (unsigned pass = 0; pass < 2; ++pass)
        for (uint32_t nid = first; nid < first + total && nid < NODE_LIMIT && output_count < OUTPUT_LIMIT; ++nid)
        {
            const node_t *node = &nodes[nid];
            uint32_t connection = node->config >> 30, device = node->config >> 20 & 15u;
            if (node->type != WIDGET_PIN || !(node->pin_caps & PIN_CAN_OUTPUT) || connection == 1u || device > 2u ||
                (device == 2u) != (pass == 1))
                continue;
            output_t *output = &outputs[output_count];
            output->kind = device == 0 ? KIND_LINE : device == 1 ? KIND_SPEAKER : KIND_HEADPHONE;
            /* a line output built into the case is the speaker */
            if (device == 0 && connection == 2u)
                output->kind = KIND_SPEAKER;
            output->sense = (node->pin_caps & PIN_CAN_SENSE) && connection != 2u;
            say("  pin ");
            say_hex(nid, 2);
            say(": ");
            say(kind_name(output->kind));
            say(", config ");
            say_hex(node->config, 8);
            say(output->sense ? ", jack sensed" : "");
            if (!find_path(output, nid, 0))
            {
                say(", no way to a converter\n");
                continue;
            }
            say(", path");
            for (unsigned i = 0; i < output->length; ++i)
            {
                say(" ");
                say_hex(output->path[i], 2);
            }
            say("\n");
            ++output_count;
        }
}

static bool start(uint32_t vendor_device)
{
    uint32_t codecs = 0;
    if (sounddrv_request(DRIVER_DEVICE_SOUND_READ, HDA_CODECS, 0, &codecs) != 0)
    {
        sounddrv_print("SOUND: this card is not an HD Audio controller.\n");
        return false;
    }
    say("HD Audio controller ");
    say_hex(vendor_device >> 16, 4);
    say(":");
    say_hex(vendor_device & 0xFFFFu, 4);
    say(", codecs ");
    say_hex(codecs & 0x7FFFu, 4);
    say("\n");
    /* the first codec with an audio function group and an output (a modem codec has none) */
    for (codec = 0; codec < 15u && !output_count; ++codec)
    {
        if (!(codecs & (1u << codec)))
            continue;
        vendor_id = parameter(0, P_VENDOR);
        say("codec ");
        say_hex(codec, 1);
        say(": ");
        say_hex(vendor_id, 8);
        say("\n");
        uint32_t groups = parameter(0, P_NODES);
        group = 0;
        for (uint32_t nid = groups >> 16 & 0xFFu; nid < (groups >> 16 & 0xFFu) + (groups & 0xFFu); ++nid)
            if ((parameter(nid, P_GROUP) & 0xFFu) == 1u)
            {
                group = nid;
                break;
            }
        if (!group)
            continue;
        (void)verb(group, SET_POWER, 0);
        for (unsigned i = 0; i < NODE_LIMIT; ++i)
            nodes[i] = (node_t){0};
        find_outputs();
        if (output_count)
            break;
    }
    if (!output_count)
    {
        say("no speaker, line output or headphones\n");
        (void)app_api->write_file(REPORT_PATH, (const uint8_t *)report, (uint32_t)(report_at - report));
        sounddrv_print("SOUND: the codec has no output; see /SYSTEM/SOUND.TXT.\n");
        return false;
    }
    for (unsigned i = 0; i < output_count; ++i)
        route(&outputs[i]);
    follow_jacks(true);
    say(speakers_on ? "speakers on\n" : "headphones in: speakers off\n");
    (void)app_api->write_file(REPORT_PATH, (const uint8_t *)report, (uint32_t)(report_at - report));
    sounddrv_write(HDA_INTERRUPTS, HDA_GIE | HDA_STREAM_INTERRUPT);
    return true;
}

static void run(void)
{
    sounddrv_write(HDA_STREAM_STATUS, HDA_BCIS | HDA_FIFOE | HDA_DESE);
    sounddrv_write(HDA_STREAM_CONTROL, HDA_RUN | HDA_IOCE | HDA_FEIE | HDA_DEIE);
}

static void stop(void)
{
    sounddrv_write(HDA_STREAM_CONTROL, 0);
}

static uint32_t position(uint32_t *heard)
{
    uint32_t bytes = sounddrv_read(HDA_STREAM_POSITION) % (AC97_DESCRIPTORS * AC97_PERIOD_BYTES);
    *heard = bytes % AC97_PERIOD_BYTES / 4u;
    return bytes / AC97_PERIOD_BYTES;
}

static void interrupt(void)
{
    sounddrv_write(HDA_STREAM_STATUS, sounddrv_read(HDA_STREAM_STATUS) & (HDA_BCIS | HDA_FIFOE | HDA_DESE));
}

static void poll(bool running)
{
    (void)running;
    follow_jacks(false);
}

/* The rings, the buffer descriptor list, the resets, the other streams, codecs that are not
   there */
static bool selftest(void)
{
    return sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, HDA_STREAM_CONTROL, 0x01u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, HDA_STREAM_CONTROL, 0x100u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, 0x18u, 0x1000u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, 0x40u, 0x1000u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_READ, 0x40u, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, 0x08u, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, HDA_INTERRUPTS, 0x2u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, HDA_STREAM_POSITION, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, HDA_CODECS, 0x7FFFu) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_MIXER_READ, HDA_VERB(15u, 1u, GET_PARAMETER, 0), 0);
}

static const sounddrv_card_t card = {
    "SOUND: no HD Audio card; give the driver PCI=8086:3B56 (or the card's own) and ROLE=SOUND in DRIVERS.CFG.\n",
    start, run, stop, 0, position, 0, interrupt, poll, POLL_MS, selftest};

int main(int argc, char **argv)
{
    return sounddrv_main(&card, argc, argv);
}
