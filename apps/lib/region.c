#include "lib/region.h"
#include "runtime.h"

/* See region.h. */

#define TEXT_CAPACITY (96u * 1024u) /* each language file must be smaller (tools/translations.py) */
#define ENTRY_LIMIT 2048u
#define SLOT_COUNT 4096u /* open addressing, a power of two */

static region_t settings;
static bool loaded;

/* The translation file stays in text[]; '=' and line ends become zeros */
static char text[TEXT_CAPACITY];
static uint32_t keys[ENTRY_LIMIT]; /* offsets in text[]: the files are larger than 64 KiB */
static uint32_t values[ENTRY_LIMIT];
static uint16_t slots[SLOT_COUNT]; /* entry + 1, 0 empty */
static unsigned entry_count;
static bool translations_loaded;

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool same_nocase(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b))
        ++a, ++b;
    return lower(*a) == lower(*b);
}

static void copy(char *to, const char *from, unsigned capacity)
{
    unsigned i = 0;
    for (; from[i] && i + 1 < capacity; ++i)
        to[i] = from[i];
    to[i] = '\0';
}

static void load(void)
{
    loaded = true;
    settings = (region_t){.language = "en", .keyboard = "us", .zone = "UTC"};
    static char data[512];
    uint32_t size = 0;
    /* the start of the file: comments after the settings may make it longer than the buffer */
    if (!app_api || app_api->read_at(REGION_FILE, 0, (uint8_t *)data, sizeof(data) - 1, &size) != FAT32_OK)
        return;
    data[size] = '\0';
    for (char *line = data; *line;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        char *equals = line;
        while (*equals && *equals != '=')
            ++equals;
        if (*equals && *line != '#')
        {
            *equals = '\0';
            const char *value = equals + 1;
            if (same_nocase(line, "LANGUAGE"))
                copy(settings.language, value, sizeof(settings.language));
            else if (same_nocase(line, "KEYBOARD"))
                copy(settings.keyboard, value, sizeof(settings.keyboard));
            else if (same_nocase(line, "TIMEZONE"))
                copy(settings.zone, value, sizeof(settings.zone));
        }
        line = next;
    }
    for (char *c = settings.language; *c; ++c)
        *c = lower(*c);
    for (char *c = settings.keyboard; *c; ++c)
        *c = lower(*c);
}

const region_t *region(void)
{
    if (!loaded)
        load();
    return &settings;
}

void region_reload(void)
{
    loaded = false;
    translations_loaded = false;
    entry_count = 0;
}

static const char *const language_codes[REGION_LANGUAGE_COUNT] = {"en", "pl", "de", "fr", "es", "it"};
static const char *const language_names[REGION_LANGUAGE_COUNT] = {
    "English", "Polski", "Deutsch", "Fran\xC3\xA7" "ais", "Espa\xC3\xB1" "ol", "Italiano"};

const char *region_language_code(unsigned index)
{
    return index < REGION_LANGUAGE_COUNT ? language_codes[index] : "en";
}

const char *region_language_name(unsigned index)
{
    return index < REGION_LANGUAGE_COUNT ? language_names[index] : "English";
}

unsigned region_language_index(void)
{
    for (unsigned i = 0; i < REGION_LANGUAGE_COUNT; ++i)
        if (same(region()->language, language_codes[i]))
            return i;
    return 0;
}

bool region_polish(void)
{
    return same(region()->language, "pl");
}

static char *put(char *out, const char *key, const char *value)
{
    while (*key)
        *out++ = *key++;
    *out++ = '=';
    while (*value)
        *out++ = *value++;
    *out++ = '\n';
    return out;
}

bool region_save(const region_t *wanted)
{
    char data[160];
    char *out = put(data, "LANGUAGE", wanted->language);
    out = put(out, "KEYBOARD", wanted->keyboard);
    out = put(out, "TIMEZONE", wanted->zone);
    uint32_t size = (uint32_t)(out - data);
    fat32_result_t result = app_api->write_file(REGION_FILE, (const uint8_t *)data, size);
    if (result != FAT32_OK)
    {
        (void)app_api->create_file(REGION_FILE);
        result = app_api->write_file(REGION_FILE, (const uint8_t *)data, size);
    }
    region_reload();
    return result == FAT32_OK;
}

/* Translations */

static uint32_t hash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

/* "\n" in the file is a line break and "\=" an equals sign (which a key needs, since the
   first plain '=' ends it) */
static void unescape(char *s)
{
    char *out = s;
    for (; *s; ++s)
        if (s[0] == '\\' && (s[1] == 'n' || s[1] == '='))
        {
            *out++ = s[1] == 'n' ? '\n' : '=';
            ++s;
        }
        else
            *out++ = *s;
    *out = '\0';
}

static void load_translations(void)
{
    translations_loaded = true;
    entry_count = 0;
    for (unsigned i = 0; i < SLOT_COUNT; ++i)
        slots[i] = 0;
    const char *language = region()->language;
    if (same(language, "en") || !language[0])
        return;
    static const char folder[] = "/System/Languages/";
    char path[sizeof(folder) + 16];
    unsigned at = 0;
    for (; folder[at]; ++at)
        path[at] = folder[at];
    for (unsigned i = 0; language[i] && at < sizeof(path) - 5; ++i)
        path[at++] = language[i] >= 'a' && language[i] <= 'z' ? (char)(language[i] - 32) : language[i];
    path[at++] = '.';
    path[at++] = 'T';
    path[at++] = 'X';
    path[at++] = 'T';
    path[at] = '\0';
    uint32_t size = 0;
    if (app_api->read_file(path, (uint8_t *)text, TEXT_CAPACITY - 1, &size) != FAT32_OK)
        return;
    text[size] = '\0';
    for (char *line = text; *line && entry_count < ENTRY_LIMIT;)
    {
        char *end = line;
        while (*end && *end != '\n' && *end != '\r')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = '\0';
        char *equals = line;
        while (*equals && (*equals != '=' || (equals > line && equals[-1] == '\\')))
            ++equals;
        if (*line != '#' && *equals && equals != line && equals[1])
        {
            *equals = '\0';
            unescape(line);
            unescape(equals + 1);
            uint32_t slot = hash(line) & (SLOT_COUNT - 1);
            while (slots[slot])
                slot = (slot + 1) & (SLOT_COUNT - 1);
            keys[entry_count] = (uint32_t)(line - text);
            values[entry_count] = (uint32_t)(equals + 1 - text);
            slots[slot] = (uint16_t)++entry_count;
        }
        line = next;
    }
}

const char *tr(const char *english)
{
    if (!english || !english[0] || !app_api)
        return english;
    if (!translations_loaded)
        load_translations();
    if (!entry_count)
        return english;
    for (uint32_t slot = hash(english) & (SLOT_COUNT - 1); slots[slot]; slot = (slot + 1) & (SLOT_COUNT - 1))
    {
        unsigned entry = slots[slot] - 1u;
        if (same(text + keys[entry], english))
            return text + values[entry];
    }
    return english;
}

/* Time zones */

enum
{
    DST_NONE,
    DST_EU, /* last Sunday of March to last Sunday of October, 01:00 UTC */
    DST_US, /* second Sunday of March to first Sunday of November, 02:00 local */
    DST_AU  /* first Sunday of October to first Sunday of April, 02:00 local (south) */
};

typedef struct
{
    const char *name;
    int16_t offset; /* minutes east of UTC, without summer time */
    uint8_t rule;
} zone_t;

static const zone_t zones[] = {
    {"UTC", 0, DST_NONE},
    {"Europe/London", 0, DST_EU},
    {"Europe/Lisbon", 0, DST_EU},
    {"Europe/Warsaw", 60, DST_EU},
    {"Europe/Berlin", 60, DST_EU},
    {"Europe/Paris", 60, DST_EU},
    {"Europe/Madrid", 60, DST_EU},
    {"Europe/Rome", 60, DST_EU},
    {"Europe/Prague", 60, DST_EU},
    {"Europe/Stockholm", 60, DST_EU},
    {"Europe/Kyiv", 120, DST_EU},
    {"Europe/Vilnius", 120, DST_EU},
    {"Europe/Helsinki", 120, DST_EU},
    {"Europe/Athens", 120, DST_EU},
    {"Europe/Istanbul", 180, DST_NONE},
    {"Europe/Moscow", 180, DST_NONE},
    {"Asia/Dubai", 240, DST_NONE},
    {"Asia/Kolkata", 330, DST_NONE},
    {"Asia/Bangkok", 420, DST_NONE},
    {"Asia/Shanghai", 480, DST_NONE},
    {"Asia/Tokyo", 540, DST_NONE},
    {"Australia/Sydney", 600, DST_AU},
    {"Pacific/Auckland", 720, DST_NONE},
    {"America/Sao_Paulo", -180, DST_NONE},
    {"America/New_York", -300, DST_US},
    {"America/Chicago", -360, DST_US},
    {"America/Denver", -420, DST_US},
    {"America/Los_Angeles", -480, DST_US},
};

#define ZONE_COUNT (sizeof(zones) / sizeof(zones[0]))

unsigned region_zone_count(void)
{
    return ZONE_COUNT;
}

const char *region_zone_name(unsigned index)
{
    return index < ZONE_COUNT ? zones[index].name : 0;
}

/* Days from 1970-01-01 (proleptic Gregorian) */
static int32_t days_from_civil(int32_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int32_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int32_t)doe - 719468;
}

static void civil_from_days(int32_t z, rtc_time_t *t)
{
    z += 719468;
    int32_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int32_t y = (int32_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    t->year = (uint16_t)(y + (m <= 2));
    t->month = (uint8_t)m;
    t->day = (uint8_t)d;
}

/* Minutes from 1970 */
static int64_t minutes_of(const rtc_time_t *t)
{
    return (int64_t)days_from_civil(t->year, t->month, t->day) * 1440 + t->hour * 60 + t->minute;
}

/* The day of the month of the nth Sunday (n = 5: the last) */
static unsigned sunday(unsigned year, unsigned month, unsigned n)
{
    static const uint8_t lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    unsigned length = lengths[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 || year % 400 == 0));
    /* 1970-01-01 was a Thursday: (days + 4) % 7 is the week day, Sunday 0 */
    unsigned first = (unsigned)((days_from_civil((int32_t)year, month, 1) % 7 + 11) % 7);
    unsigned day = 1 + (7 - first) % 7 + 7 * (n - 1);
    while (day > length)
        day -= 7;
    return day;
}

static int64_t moment(unsigned year, unsigned month, unsigned day, unsigned hour)
{
    return (int64_t)days_from_civil((int32_t)year, month, day) * 1440 + hour * 60;
}

static bool summer(const zone_t *zone, const rtc_time_t *utc)
{
    int64_t now = minutes_of(utc);
    unsigned y = utc->year;
    switch (zone->rule)
    {
    case DST_EU:
        return now >= moment(y, 3, sunday(y, 3, 5), 1) && now < moment(y, 10, sunday(y, 10, 5), 1);
    case DST_US:
        /* 02:00 standard time to 02:00 summer time (01:00 standard) */
        return now >= moment(y, 3, sunday(y, 3, 2), 2) - zone->offset &&
               now < moment(y, 11, sunday(y, 11, 1), 1) - zone->offset;
    case DST_AU:
        return now < moment(y, 4, sunday(y, 4, 1), 2) - zone->offset - 60 ||
               now >= moment(y, 10, sunday(y, 10, 1), 2) - zone->offset;
    default:
        return false;
    }
}

int region_zone_offset(const char *name, const rtc_time_t *utc)
{
    for (unsigned i = 0; i < ZONE_COUNT; ++i)
        if (same_nocase(zones[i].name, name))
            return zones[i].offset + (summer(&zones[i], utc) ? 60 : 0);
    return 0;
}

bool region_zone_known(const char *name)
{
    for (unsigned i = 0; i < ZONE_COUNT; ++i)
        if (same_nocase(zones[i].name, name))
            return true;
    return false;
}

int region_zone_offset_at(const char *name, int64_t utc_ms)
{
    int64_t seconds = utc_ms >= 0 ? utc_ms / 1000 : (utc_ms - 999) / 1000;
    int64_t days = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
    unsigned in_day = (unsigned)(seconds - days * 86400);
    rtc_time_t t = {0};
    civil_from_days((int32_t)days, &t);
    t.hour = (uint8_t)(in_day / 3600);
    t.minute = (uint8_t)(in_day / 60 % 60);
    t.second = (uint8_t)(in_day % 60);
    return region_zone_offset(name, &t);
}

void region_local_time(rtc_time_t *time)
{
    if (time->month < 1 || time->month > 12 || time->day < 1)
        return;
    int offset = region_zone_offset(region()->zone, time);
    if (!offset)
        return;
    int64_t minutes = minutes_of(time) + offset;
    int64_t days = minutes >= 0 ? minutes / 1440 : (minutes - 1439) / 1440;
    unsigned in_day = (unsigned)(minutes - days * 1440);
    civil_from_days((int32_t)days, time);
    time->hour = (uint8_t)(in_day / 60);
    time->minute = (uint8_t)(in_day % 60);
}

bool region_now(rtc_time_t *time)
{
    if (!app_api->rtc_read(time))
        return false;
    region_local_time(time);
    return true;
}
