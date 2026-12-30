#ifndef SYTEM_LIB_REGION_H
#define SYTEM_LIB_REGION_H
#include <stdbool.h>
#include <stdint.h>
#include "rtc.h"

/* The language, keyboard layout and time zone of the system, in /System/REGION.CFG:
     LANGUAGE=pl        en (the default) or pl: texts come from /System/Languages/PL.TXT
     KEYBOARD=pl        us (the default) or pl: Polish (programmer's), AltGr makes ą ć ę ł ń ó ś ź ż
     TIMEZONE=Europe/Warsaw   one of region_zone_name(); the default UTC
   The clock chip keeps UTC; region_local_time gives the time of the zone with its summer time.

   /System/Languages/PL.TXT has "English=Polish" lines ('#' starts a comment; \n in either side is a
   line break). tr(text) gives the line's translation, or text itself when there is none, so
   programs pass their English texts through it. */

#define REGION_FILE "/System/REGION.CFG"

typedef struct
{
    char language[4]; /* "en", "pl", "de", "fr", "es", "it" */
    char keyboard[4]; /* "us", "pl" */
    char zone[32];
} region_t;

/* Read once; region_reload reads the file again (after Setup or the welcome changed it) */
const region_t *region(void);
void region_reload(void);
bool region_save(const region_t *settings);
bool region_polish(void); /* the language is Polish */
/* The languages SYtem has texts for (/System/Languages/XX.TXT; English is built in), in the
   order Settings shows them: their codes, their names in themselves, and the place of the
   language chosen (0, English, for one without texts) */
#define REGION_LANGUAGE_COUNT 6u
const char *region_language_code(unsigned index);
const char *region_language_name(unsigned index);
unsigned region_language_index(void);

const char *tr(const char *english);

unsigned region_zone_count(void);
const char *region_zone_name(unsigned index);
/* The offset of the zone from UTC in minutes at that UTC time, with summer time */
int region_zone_offset(const char *zone, const rtc_time_t *utc);
/* The same at a moment in milliseconds since 1970 (UTC), as scripts count time */
int region_zone_offset_at(const char *zone, int64_t utc_ms);
bool region_zone_known(const char *zone); /* one of region_zone_name() */
/* Moves a UTC time of the clock chip to the time of the zone of the system */
void region_local_time(rtc_time_t *time);
/* app_api->rtc_read and region_local_time together */
bool region_now(rtc_time_t *time);
#endif
