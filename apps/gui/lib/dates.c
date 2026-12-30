#include "gui.h"
#include "lib/region.h"

/* Names of months and days from /GUI/DATES.CFG, read once. */

#define NAMES_CAPACITY 512
/* Longer names are cut, so that the texts made of them fit where programs put them. */
#define LONG_NAME 12
#define BRIEF_NAME 5

static char names[NAMES_CAPACITY];
static unsigned names_used;
static const char *months[2][12]; /* long, brief */
static const char *days[2][7];
static bool loaded;

/* Names separated by commas into the lists; a list is kept only when it is whole. */
static void take(const char *value, const char **list, unsigned count, unsigned longest)
{
    const char *found[12];
    unsigned have = 0;
    while (have < count)
    {
        unsigned length = 0;
        while (value[length] && value[length] != ',')
            ++length;
        if (!length || names_used + length + 1 > NAMES_CAPACITY)
            return;
        found[have] = names + names_used;
        for (unsigned i = 0; i < length && i < longest; ++i)
            names[names_used++] = value[i];
        names[names_used++] = '\0';
        ++have;
        value += length;
        if (*value == ',')
            ++value;
        else
            break;
    }
    if (have == count)
        for (unsigned i = 0; i < count; ++i)
            list[i] = found[i];
}

static void dates_line(char *line)
{
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (line[0] == '#' || !*value)
        return;
    *value++ = '\0';
    if (text_same_nocase(line, "MONTHS"))
        take(value, months[0], 12, LONG_NAME);
    else if (text_same_nocase(line, "SHORTMONTHS"))
        take(value, months[1], 12, BRIEF_NAME);
    else if (text_same_nocase(line, "DAYS"))
        take(value, days[0], 7, LONG_NAME);
    else if (text_same_nocase(line, "SHORTDAYS"))
        take(value, days[1], 7, BRIEF_NAME);
}

/* The brief names when there are none: the first three letters of the long ones, or English. */
static void complete(const char **list, const char **brief, unsigned count, const char *english)
{
    for (unsigned i = 0; i < count; ++i)
    {
        if (brief[i])
            continue;
        const char *from = list[i] ? list[i] : english + i * 3;
        if (names_used + 4 > NAMES_CAPACITY)
            return;
        brief[i] = names + names_used;
        for (unsigned k = 0; k < 3 && from[k]; ++k)
            names[names_used++] = from[k];
        names[names_used++] = '\0';
    }
    for (unsigned i = 0; i < count; ++i)
        if (!list[i])
            list[i] = brief[i];
}

static void load(void)
{
    loaded = true;
    (void)gui_data_lines(GUI_DATES_FILE, dates_line);
    complete(months[0], months[1], 12, "JanFebMarAprMayJunJulAugSepOctNovDec");
    complete(days[0], days[1], 7, "SunMonTueWedThuFriSat");
}

const char *gui_month_name(unsigned month, bool brief)
{
    if (!loaded)
        load();
    const char *name = month >= 1 && month <= 12 ? months[brief][month - 1] : 0;
    return name ? tr(name) : "";
}

const char *gui_day_name(unsigned day, bool brief)
{
    if (!loaded)
        load();
    const char *name = day < 7 ? days[brief][day] : 0;
    return name ? tr(name) : "";
}

/* The time as the clocks show it (24 or 12 hours, with AM or PM in suffix) and the day, as
   "Fri 13 Nov". False without a clock. */
bool gui_clock_texts(char *time_text, char *suffix, char *date_text)
{
    static const int offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    rtc_time_t now;
    time_text[0] = suffix[0] = date_text[0] = '\0';
    if (!region_now(&now) || now.month < 1 || now.month > 12)
        return false;
    unsigned hour = now.hour;
    char *out = gui_settings.clock_12h ? text_append_number(time_text, hour % 12 ? hour % 12 : 12)
                                       : text_append_two_digits(time_text, hour);
    (void)text_append_two_digits(text_append(out, ":"), now.minute);
    if (gui_settings.clock_12h)
        (void)text_append(suffix, hour < 12 ? "AM" : "PM");
    int year = now.month < 3 ? now.year - 1 : now.year;
    int week_day = (year + year / 4 - year / 100 + year / 400 + offsets[now.month - 1] + now.day) % 7;
    out = text_append(text_append(date_text, gui_day_name((unsigned)week_day, true)), " ");
    out = text_append(text_append_number(out, now.day), " ");
    (void)text_append(out, gui_month_name(now.month, true));
    return true;
}
