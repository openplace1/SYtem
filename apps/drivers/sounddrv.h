#ifndef SYTEM_SOUNDDRV_H
#define SYTEM_SOUNDDRV_H
#include "runtime.h"

/* The part of the sound drivers that is the same for every card (sounddrv.c): the streams of
   programs (sound_api.h), the mixer, the volumes in /GUI/SOUND.CFG and the main loop. A card
   driver (ac97.c, hda.c) names what its hardware does. Both kinds of card play 32 periods of
   960 frames (20 ms) of 48 kHz 16-bit stereo that the kernel copies into its own buffers. */

typedef struct
{
    const char *missing;   /* said when SOUND_INFO finds no card of this kind */
    /* the codec; false (with its own message) when it does not answer */
    bool (*start)(uint32_t vendor_device);
    /* periods 0..AHEAD are filled after a SOUND_RESET: play them */
    void (*run)(void);
    void (*stop)(void);
    /* the last period filled (AC'97 stops there); 0 when the card plays its ring round */
    void (*queued_to)(uint32_t last);
    /* the period playing and the frames of it heard */
    uint32_t (*position)(uint32_t *heard);
    /* AC'97: the card stopped at the last period. 0: the output stops after the silence */
    bool (*played_out)(void);
    void (*interrupt)(void);
    /* every poll_ms (jacks), with whether the output runs; may be 0 */
    void (*poll)(bool running);
    uint32_t poll_ms;
    bool (*selftest)(void);
} sounddrv_card_t;

int sounddrv_main(const sounddrv_card_t *card, int argc, char **argv);

uint32_t sounddrv_read(uint32_t reg);
void sounddrv_write(uint32_t reg, uint32_t value);
/* AC'97: a mixer register. HD Audio: a codec verb, its response */
uint32_t sounddrv_mixer_read(uint32_t reg);
void sounddrv_mixer_write(uint32_t reg, uint32_t value);
/* driver_device's answer to a request, 0 when it worked */
int32_t sounddrv_request(uint32_t type, uint32_t a, uint32_t b, uint32_t *answer);
bool sounddrv_refused(uint32_t type, uint32_t a, uint32_t b);
void sounddrv_print(const char *text);

#endif
