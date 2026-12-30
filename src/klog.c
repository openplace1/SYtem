#include "klog.h"
#include "fat32.h"
#include "process.h"
#include "rtc.h"

/* The system log: lines "YYYY-MM-DD HH:MM:SS WHO: TEXT" in memory, written whole to
   /SYSTEM/LOG.TXT after each new line while a volume is mounted. The oldest lines go when the
   log is full. A text already logged since the start is not logged again, so every program
   that finds the same broken file adds one line together. */

#define LOG_FILE "/SYSTEM/LOG.TXT"

static char text[LOG_CAPACITY];
static uint32_t used;
static uint32_t started = 0xFFFFFFFFu; /* where this start's lines begin; none yet */

static void put(char *out, uint32_t *at, uint32_t capacity, const char *part)
{
    while (*part && *at + 1 < capacity)
        out[(*at)++] = *part++;
}

static void two(char *out, uint32_t *at, uint32_t capacity, unsigned value)
{
    char digits[3] = {(char)('0' + value / 10 % 10), (char)('0' + value % 10), 0};
    put(out, at, capacity, digits);
}

/* Drops whole lines from the start until room bytes fit */
static void make_room(uint32_t room)
{
    if (room > LOG_CAPACITY)
        return;
    uint32_t drop = 0;
    while (used - drop + room > LOG_CAPACITY && drop < used)
    {
        while (drop < used && text[drop] != '\n')
            ++drop;
        if (drop < used)
            ++drop;
    }
    for (uint32_t i = drop; i < used; ++i)
        text[i - drop] = text[i];
    used -= drop;
    started = started == 0xFFFFFFFFu ? started : (started > drop ? started - drop : 0);
}

static void append(const char *line, uint32_t length)
{
    make_room(length);
    for (uint32_t i = 0; i < length && used < LOG_CAPACITY; ++i)
        text[used++] = line[i];
}

static bool logged(const char *tail, uint32_t length)
{
    if (started == 0xFFFFFFFFu || !length)
        return false;
    for (uint32_t i = started; i + length <= used; ++i)
    {
        uint32_t k = 0;
        while (k < length && text[i + k] == tail[k])
            ++k;
        if (k == length)
            return true;
    }
    return false;
}

static void save(void)
{
    if (!fat32_is_mounted())
        return;
    (void)fat32_create_file(LOG_FILE);
    (void)fat32_write_file(LOG_FILE, (const uint8_t *)text, used);
}

/* The first line of a start: the lines of earlier starts come back from the file first */
static void begin(void)
{
    if (started != 0xFFFFFFFFu)
        return;
    if (fat32_is_mounted())
    {
        static char earlier[LOG_CAPACITY];
        uint32_t size = 0;
        if (fat32_read_file(LOG_FILE, (uint8_t *)earlier, sizeof(earlier), &size) == FAT32_OK)
        {
            /* the last half, from a line's start */
            uint32_t from = size > LOG_CAPACITY / 2 ? size - LOG_CAPACITY / 2 : 0;
            while (from && from < size && earlier[from - 1] != '\n')
                ++from;
            for (uint32_t i = from; i < size && used < LOG_CAPACITY / 2; ++i)
                text[used++] = earlier[i];
            if (used && text[used - 1] != '\n')
                text[used++] = '\n';
        }
    }
    started = used;
}

void klog_add(const char *who, const char *message)
{
    fat32_lock();
    begin();
    bool first = started == used;
    char line[LOG_LINE_LIMIT + 64];
    uint32_t at = 0;
    /* the part that must be new: ": TEXT\n" */
    char tail[LOG_LINE_LIMIT + 4];
    uint32_t tail_length = 0;
    put(tail, &tail_length, sizeof(tail), ": ");
    for (const char *c = message; *c && tail_length + 2 < sizeof(tail) && tail_length < LOG_LINE_LIMIT; ++c)
        tail[tail_length++] = (*c < ' ' || *c == 127) ? ' ' : *c;
    tail[tail_length++] = '\n';
    tail[tail_length] = '\0';
    if (logged(tail, tail_length))
    {
        fat32_unlock();
        return;
    }
    rtc_time_t now = {0};
    (void)rtc_read(&now);
    char year[5] = {(char)('0' + now.year / 1000 % 10), (char)('0' + now.year / 100 % 10),
                    (char)('0' + now.year / 10 % 10), (char)('0' + now.year % 10), 0};
    if (first)
    {
        /* a line that marks the start */
        put(line, &at, sizeof(line), year);
        put(line, &at, sizeof(line), "-");
        two(line, &at, sizeof(line), now.month);
        put(line, &at, sizeof(line), "-");
        two(line, &at, sizeof(line), now.day);
        put(line, &at, sizeof(line), " ");
        two(line, &at, sizeof(line), now.hour);
        put(line, &at, sizeof(line), ":");
        two(line, &at, sizeof(line), now.minute);
        put(line, &at, sizeof(line), ":");
        two(line, &at, sizeof(line), now.second);
        put(line, &at, sizeof(line), " system: SYtem started\n");
        append(line, at);
        at = 0;
    }
    put(line, &at, sizeof(line), year);
    put(line, &at, sizeof(line), "-");
    two(line, &at, sizeof(line), now.month);
    put(line, &at, sizeof(line), "-");
    two(line, &at, sizeof(line), now.day);
    put(line, &at, sizeof(line), " ");
    two(line, &at, sizeof(line), now.hour);
    put(line, &at, sizeof(line), ":");
    two(line, &at, sizeof(line), now.minute);
    put(line, &at, sizeof(line), ":");
    two(line, &at, sizeof(line), now.second);
    put(line, &at, sizeof(line), " ");
    put(line, &at, sizeof(line), who && who[0] ? who : "kernel");
    for (uint32_t i = 0; i < tail_length && at + 1 < sizeof(line); ++i)
        line[at++] = tail[i];
    if (line[at - 1] != '\n')
        line[at - 1] = '\n';
    append(line, at);
    save();
    fat32_unlock();
}

uint32_t klog_read(char *out, uint32_t capacity)
{
    fat32_lock();
    begin();
    /* the newest lines when not all fit */
    uint32_t from = used > capacity ? used - capacity : 0;
    while (from && from < used && text[from - 1] != '\n')
        ++from;
    uint32_t count = used - from;
    for (uint32_t i = 0; i < count; ++i)
        out[i] = text[from + i];
    fat32_unlock();
    return count;
}

/* The name of a program for its lines: the file name without .BIN, such as SETUP */
void klog_program(const struct process *process, char name[KLOG_NAME_CAPACITY])
{
    const char *path = process ? process->path : "";
    const char *last = path;
    for (const char *c = path; *c; ++c)
        if (*c == '/')
            last = c + 1;
    unsigned i = 0;
    while (last[i] && last[i] != '.' && i + 1 < KLOG_NAME_CAPACITY)
    {
        char c = last[i];
        name[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
        ++i;
    }
    name[i] = '\0';
    if (!i)
    {
        static const char kernel[] = "kernel";
        for (i = 0; i < sizeof(kernel); ++i)
            name[i] = kernel[i];
    }
}
