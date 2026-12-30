#include "sounddrv.h"
#include "ac97.h"
#include "sound_api.h"

/* The driver of AC'97 sound cards (QEMU -device AC97), ROLE=SOUND with PCI=8086:2415 in
   DRIVERS.CFG. The mixer and the streams of programs are sounddrv.c's; this part starts the
   codec and runs the PCM output box: it plays the periods up to the last valid index (LVI)
   and stops there when nothing more was queued. */

#define READY_WAIT_MS 600u

static bool start_codec(uint32_t vendor_device)
{
    (void)vendor_device;
    sounddrv_write(AC97_GLOB_CNT, AC97_GLOB_CNT_COLD);
    uint32_t start = app_api->milliseconds();
    while (!(sounddrv_read(AC97_GLOB_STA) & AC97_GLOB_STA_READY))
    {
        if (app_api->milliseconds() - start > READY_WAIT_MS)
        {
            sounddrv_print("SOUND: the codec does not answer.\n");
            return false;
        }
        app_api->sleep(10);
    }
    sounddrv_mixer_write(AC97_RESET, 0);
    app_api->sleep(10);
    /* Full output at the codec; the volumes are applied while mixing. */
    sounddrv_mixer_write(AC97_MASTER, 0);
    sounddrv_mixer_write(AC97_HEADPHONE, 0);
    sounddrv_mixer_write(AC97_PCM_OUT, 0x0808u);
    /* Without variable rates the codec plays 48 kHz. */
    if (sounddrv_mixer_read(AC97_EXTENDED_ID) & 1u)
    {
        sounddrv_mixer_write(AC97_EXTENDED_STATUS, sounddrv_mixer_read(AC97_EXTENDED_STATUS) & ~1u);
        sounddrv_mixer_write(AC97_FRONT_RATE, SOUND_RATE);
    }
    return true;
}

static void run(void)
{
    sounddrv_write(AC97_PO + AC97_BOX_SR, AC97_SR_CLEAR);
    sounddrv_write(AC97_PO + AC97_BOX_CR, AC97_CR_RPBM | AC97_CR_IOCE | AC97_CR_LVBIE | AC97_CR_FEIE);
}

static void stop(void)
{
    sounddrv_write(AC97_PO + AC97_BOX_CR, 0);
}

static void queued_to(uint32_t last)
{
    sounddrv_write(AC97_PO + AC97_BOX_LVI, last);
}

static uint32_t position(uint32_t *heard)
{
    uint32_t current = sounddrv_read(AC97_PO + AC97_BOX_CIV) % AC97_DESCRIPTORS;
    uint32_t left = sounddrv_read(AC97_PO + AC97_BOX_PICB) / 2u;
    *heard = left > AC97_PERIOD_FRAMES ? 0 : AC97_PERIOD_FRAMES - left;
    return current;
}

static bool played_out(void)
{
    return (sounddrv_read(AC97_PO + AC97_BOX_SR) & AC97_SR_DCH) != 0;
}

static void interrupt(void)
{
    sounddrv_write(AC97_PO + AC97_BOX_SR, sounddrv_read(AC97_PO + AC97_BOX_SR) & AC97_SR_CLEAR);
}

/* The descriptor list addresses, the box resets, the recording boxes and descriptors that do
   not exist. */
static bool selftest(void)
{
    return sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PO + AC97_BOX_BDBAR, 0x1000u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_READ, AC97_PO + AC97_BOX_BDBAR, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PCM_IN + AC97_BOX_BDBAR, 0x1000u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_MIC_IN + AC97_BOX_BDBAR, 0x1000u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PO + AC97_BOX_CR, AC97_CR_RR) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PCM_IN + AC97_BOX_CR, AC97_CR_RPBM) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_MIC_IN + AC97_BOX_CR, AC97_CR_RPBM) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PO + AC97_BOX_LVI, AC97_DESCRIPTORS) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PO + AC97_BOX_CIV, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_WRITE, AC97_PO + AC97_BOX_CR, 0x100u) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_MIXER_WRITE, 3, 0) &&
           sounddrv_refused(DRIVER_DEVICE_SOUND_MIXER_WRITE, AC97_MIXER_SIZE, 0);
}

static const sounddrv_card_t card = {
    "SOUND: no sound card; give the driver PCI=8086:2415 and ROLE=SOUND in DRIVERS.CFG.\n",
    start_codec, run, stop, queued_to, position, played_out, interrupt, 0, 0, selftest};

int main(int argc, char **argv)
{
    return sounddrv_main(&card, argc, argv);
}
