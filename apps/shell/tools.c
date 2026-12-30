#include "shell_internal.h"
#include "runtime.h"
#include "app.h"
#include "console.h"
#include "lib/region.h"
#include "vfs.h"

/* find, grep, wc, head, tail and date. Files are read in pieces with read_at and cut into
   lines; a line longer than LINE_CAPACITY goes on as the next line. A folder given to grep is
   searched with everything below it. */

#define LINE_CAPACITY 1024u
#define PIECE 4096u
#define FOLDER_LIMIT 256u
#define FIND_LIMIT 2000u

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool same_text(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static void print_number(uint32_t value, unsigned width)
{
    char digits[12];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value && count < sizeof(digits));
    for (unsigned i = count; i < width; ++i)
        console_putc(' ');
    while (count)
        console_putc(digits[--count]);
}

/* ------------------------------------------------------------------ lines of a file */

typedef bool (*line_visit_t)(const char *line, uint32_t length, uint32_t number, void *context);

static uint8_t piece[PIECE];
static char line[LINE_CAPACITY + 1];

/* Calls visit for each line (without its \r\n) until it returns false; the number of lines */
static fat32_result_t each_line(const char *path, line_visit_t visit, void *context, uint32_t *lines,
                                uint32_t *bytes)
{
    uint32_t offset = 0, length = 0, number = 0, count = 0;
    bool going = true;
    for (;;)
    {
        fat32_result_t result = app_api->read_at(path, offset, piece, PIECE, &count);
        if (result != FAT32_OK)
            return result;
        for (uint32_t i = 0; i < count && going; ++i)
        {
            char c = (char)piece[i];
            if (c == '\n' || length == LINE_CAPACITY)
            {
                if (length && line[length - 1] == '\r')
                    --length;
                line[length] = '\0';
                going = visit(line, length, ++number, context);
                length = 0;
                if (c == '\n')
                    continue;
            }
            line[length++] = c;
        }
        offset += count;
        if (count < PIECE || !going)
            break;
    }
    if (going && length)
    {
        if (line[length - 1] == '\r')
            --length;
        line[length] = '\0';
        (void)visit(line, length, ++number, context);
    }
    if (lines)
        *lines = number;
    if (bytes)
        *bytes = offset;
    return FAT32_OK;
}

static void print_line(const char *text)
{
    for (; *text; ++text)
        console_putc(*text == '\t' ? ' ' : ((uint8_t)*text >= 32 && *text != 127) ? *text : '.');
    console_putc('\n');
}

/* A path of the input, checked to be a file; false after telling why not */
static bool file_path(const char *input, char path[SHELL_PATH_MAX])
{
    fat32_entry_t entry;
    if (!shell_resolve(input, path))
        return false;
    fat32_result_t result = fat32_stat(path, &entry);
    if (result != FAT32_OK)
    {
        console_print(path);
        console_print(": ");
        shell_report_fs_error(result);
        return false;
    }
    if (entry.directory)
    {
        console_print(path);
        console_print(tr(": a folder, not a file.\n"));
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ head and tail */

typedef struct
{
    uint32_t from, to; /* line numbers shown, from 1 */
} span_t;

static bool show_span(const char *text, uint32_t length, uint32_t number, void *context)
{
    (void)length;
    const span_t *span = context;
    if (number >= span->from && number <= span->to)
        print_line(text);
    return number < span->to;
}

static bool count_only(const char *text, uint32_t length, uint32_t number, void *context)
{
    (void)text;
    (void)length;
    (void)number;
    (void)context;
    return true;
}

/* head [-n N] <file> and tail [-n N] <file>: the first or last N lines (10 without -n) */
void command_head_tail(unsigned count, char **args, bool tail)
{
    unsigned wanted = 10, at = 0;
    if (count >= 2 && same_text(args[0], "-n"))
    {
        wanted = 0;
        for (const char *c = args[1]; *c; ++c)
            if (*c < '0' || *c > '9' || wanted > 100000000u)
            {
                wanted = 0xFFFFFFFFu;
                break;
            }
            else
                wanted = wanted * 10u + (unsigned)(*c - '0');
        at = 2;
    }
    if (wanted == 0xFFFFFFFFu || count != at + 1)
    {
        console_print(tail ? tr("Usage: tail [-n lines] <file>\n") : tr("Usage: head [-n lines] <file>\n"));
        return;
    }
    char path[SHELL_PATH_MAX];
    if (!file_path(args[at], path) || !wanted)
        return;
    span_t span = {1, wanted};
    if (tail)
    {
        uint32_t lines = 0;
        fat32_result_t result = each_line(path, count_only, 0, &lines, 0);
        if (result != FAT32_OK)
        {
            shell_report_fs_error(result);
            return;
        }
        span.from = lines > wanted ? lines - wanted + 1 : 1;
        span.to = lines;
    }
    fat32_result_t result = each_line(path, show_span, &span, 0, 0);
    if (result != FAT32_OK)
        shell_report_fs_error(result);
}

/* ------------------------------------------------------------------ wc */

typedef struct
{
    uint32_t words;
} words_t;

static bool count_words(const char *text, uint32_t length, uint32_t number, void *context)
{
    (void)number;
    words_t *counted = context;
    bool inside = false;
    for (uint32_t i = 0; i < length; ++i)
    {
        bool blank = text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\f' || text[i] == '\v';
        if (!blank && !inside)
            ++counted->words;
        inside = !blank;
    }
    return true;
}

/* wc <file> ...: lines, words and bytes of each, and the sum of several */
void command_wc(unsigned count, char **args)
{
    if (!count)
    {
        console_print(tr("Usage: wc <file> ...\n"));
        return;
    }
    uint32_t all_lines = 0, all_words = 0, all_bytes = 0, files = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        char path[SHELL_PATH_MAX];
        if (!file_path(args[i], path))
            continue;
        words_t counted = {0};
        uint32_t lines = 0, bytes = 0;
        fat32_result_t result = each_line(path, count_words, &counted, &lines, &bytes);
        if (result != FAT32_OK)
        {
            shell_report_fs_error(result);
            continue;
        }
        print_number(lines, 8);
        print_number(counted.words, 8);
        print_number(bytes, 10);
        console_putc(' ');
        console_print(path);
        console_putc('\n');
        all_lines += lines;
        all_words += counted.words;
        all_bytes += bytes;
        ++files;
    }
    if (files > 1)
    {
        print_number(all_lines, 8);
        print_number(all_words, 8);
        print_number(all_bytes, 10);
        console_print(tr(" together\n"));
    }
}

/* ------------------------------------------------------------------ the folders below one */

static char folders[FOLDER_LIMIT][SHELL_PATH_MAX];
static fs_entry_t batch[16];

typedef void (*entry_visit_t)(const char *path, const fs_entry_t *entry, void *context);

/* Every entry below folder, folder by folder; false when there were too many folders */
static bool walk(const char *folder, entry_visit_t visit, void *context)
{
    unsigned first = 0, last = 0;
    bool complete = true;
    unsigned i = 0;
    for (; folder[i] && i < SHELL_PATH_MAX - 1; ++i)
        folders[0][i] = folder[i];
    folders[0][i] = '\0';
    last = 1;
    while (first < last)
    {
        const char *current = folders[first++ % FOLDER_LIMIT];
        char here[SHELL_PATH_MAX];
        for (i = 0; current[i] && i < SHELL_PATH_MAX - 1; ++i)
            here[i] = current[i];
        here[i] = '\0';
        uint32_t skip = 0, count = 0;
        do
        {
            if (vfs_list(here, skip, batch, 16, &count) != FAT32_OK)
                break;
            for (uint32_t k = 0; k < count; ++k)
            {
                const char *name = batch[k].name;
                if (name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2])))
                    continue;
                char path[SHELL_PATH_MAX];
                if (!path_join(here, name, path))
                    continue;
                visit(path, &batch[k], context);
                if (batch[k].flags & FS_ENTRY_DIRECTORY)
                {
                    if (last - first >= FOLDER_LIMIT)
                        complete = false;
                    else
                    {
                        char *slot = folders[last++ % FOLDER_LIMIT];
                        for (i = 0; path[i]; ++i)
                            slot[i] = path[i];
                        slot[i] = '\0';
                    }
                }
            }
            skip += count;
        } while (count == 16);
    }
    return complete;
}

/* ------------------------------------------------------------------ find */

typedef struct
{
    const char *pattern;
    uint32_t found;
} find_t;

static void find_visit(const char *path, const fs_entry_t *entry, void *context)
{
    find_t *find = context;
    if (find->found >= FIND_LIMIT || !path_glob_match(find->pattern, entry->name))
        return;
    console_print(path);
    if (entry->flags & FS_ENTRY_DIRECTORY)
        console_putc('/');
    console_putc('\n');
    if (++find->found == FIND_LIMIT)
        console_print(tr("(more are not shown)\n"));
}

/* find [folder] [pattern]: the names below the folder (pwd without one) that fit the pattern,
   such as *.TXT; case does not matter */
void command_find(unsigned count, char **args)
{
    const char *where = count ? args[0] : ".";
    const char *pattern = count > 1 ? args[1] : "*";
    if (count > 2)
    {
        console_print(tr("Usage: find [folder] [pattern]\n"));
        return;
    }
    char folder[SHELL_PATH_MAX];
    fat32_entry_t entry;
    if (count == 1 && path_has_glob(args[0]))
    {
        where = ".";
        pattern = args[0];
    }
    if (!shell_resolve(where, folder))
        return;
    fat32_result_t result = fat32_stat(folder, &entry);
    if (result != FAT32_OK || !entry.directory)
    {
        console_print(folder);
        console_print(": ");
        shell_report_fs_error(result != FAT32_OK ? result : FAT32_NOT_DIRECTORY);
        return;
    }
    find_t find = {pattern, 0};
    if (!walk(folder, find_visit, &find))
        console_print(tr("(too many folders; some were left out)\n"));
    if (!find.found)
        console_print(tr("Nothing found.\n"));
}

/* ------------------------------------------------------------------ grep */

typedef struct
{
    const char *pattern;
    uint32_t pattern_length;
    bool ignore_case, numbers, names, quiet_binary;
    const char *path;
    uint32_t found, files_with;
    bool binary;
} grep_t;

static bool contains(const grep_t *grep, const char *text, uint32_t length)
{
    if (grep->pattern_length > length)
        return false;
    for (uint32_t i = 0; i + grep->pattern_length <= length; ++i)
    {
        uint32_t k = 0;
        if (grep->ignore_case)
            while (k < grep->pattern_length && upper(text[i + k]) == upper(grep->pattern[k]))
                ++k;
        else
            while (k < grep->pattern_length && text[i + k] == grep->pattern[k])
                ++k;
        if (k == grep->pattern_length)
            return true;
    }
    return false;
}

static bool grep_line(const char *text, uint32_t length, uint32_t number, void *context)
{
    grep_t *grep = context;
    for (uint32_t i = 0; i < length && !grep->binary; ++i)
        grep->binary = text[i] == '\0';
    if (!contains(grep, text, length))
        return true;
    if (grep->binary)
    {
        /* a program or picture: only that it matches */
        console_print(grep->path);
        console_print(tr(": a binary file matches\n"));
        ++grep->found;
        return false;
    }
    if (grep->names)
    {
        console_print(grep->path);
        console_putc(':');
    }
    if (grep->numbers)
    {
        print_number(number, 0);
        console_putc(':');
    }
    print_line(text);
    ++grep->found;
    return true;
}

static void grep_file(const char *path, grep_t *grep)
{
    grep->path = path;
    grep->binary = false;
    uint32_t before = grep->found;
    fat32_result_t result = each_line(path, grep_line, grep, 0, 0);
    if (result != FAT32_OK)
    {
        console_print(path);
        console_print(": ");
        shell_report_fs_error(result);
    }
    if (grep->found != before)
        ++grep->files_with;
}

static void grep_visit(const char *path, const fs_entry_t *entry, void *context)
{
    if (!(entry->flags & FS_ENTRY_DIRECTORY))
        grep_file(path, context);
}

/* grep [-i] [-n] <text> <file|folder>: the lines that hold the text; -i ignores case, -n
   numbers the lines, and a folder is searched with all below it */
void command_grep(unsigned count, char **args)
{
    grep_t grep = {0};
    unsigned at = 0;
    while (at < count && args[at][0] == '-' && args[at][1] && !args[at][2] &&
           (args[at][1] == 'i' || args[at][1] == 'n'))
    {
        if (args[at][1] == 'i')
            grep.ignore_case = true;
        else
            grep.numbers = true;
        ++at;
    }
    if (count != at + 2 || !args[at][0])
    {
        console_print(tr("Usage: grep [-i] [-n] <text> <file|folder>\n"));
        return;
    }
    grep.pattern = args[at];
    while (grep.pattern[grep.pattern_length])
        ++grep.pattern_length;
    char path[SHELL_PATH_MAX];
    fat32_entry_t entry;
    if (!shell_resolve(args[at + 1], path))
        return;
    fat32_result_t result = fat32_stat(path, &entry);
    if (result != FAT32_OK)
    {
        console_print(path);
        console_print(": ");
        shell_report_fs_error(result);
        return;
    }
    if (entry.directory)
    {
        grep.names = true;
        if (!walk(path, grep_visit, &grep))
            console_print(tr("(too many folders; some were left out)\n"));
    }
    else
        grep_file(path, &grep);
    if (!grep.found)
        console_print(tr("Nothing found.\n"));
}

/* ------------------------------------------------------------------ date */

static void two_digits(uint32_t value)
{
    console_putc((char)('0' + value / 10u % 10u));
    console_putc((char)('0' + value % 10u));
}

/* date: the date and time of the time zone in /System/REGION.CFG */
void command_date(void)
{
    rtc_time_t now;
    if (!region_now(&now))
    {
        console_print(tr("The clock cannot be read.\n"));
        return;
    }
    print_number(now.year, 4);
    console_putc('-');
    two_digits(now.month);
    console_putc('-');
    two_digits(now.day);
    console_putc(' ');
    two_digits(now.hour);
    console_putc(':');
    two_digits(now.minute);
    console_putc(':');
    two_digits(now.second);
    console_putc(' ');
    console_print(region()->zone[0] ? region()->zone : "UTC");
    console_putc('\n');
}
