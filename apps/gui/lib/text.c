#include "gui.h"
#include "log_api.h"

unsigned text_length(const char *text)
{
    unsigned length = 0;
    while (text[length])
        ++length;
    return length;
}

void text_copy(char *target, const char *source, unsigned capacity)
{
    unsigned i = 0;
    while (source[i] && i + 1 < capacity)
    {
        target[i] = source[i];
        ++i;
    }
    target[i] = '\0';
}

void text_copy_whole(char *target, const char *source, unsigned capacity)
{
    unsigned i = 0;
    while (source[i] && capacity)
    {
        text_char_t c;
        unsigned size = text_char(source + i, ~0u - i, &c);
        if (i + size + 1 > capacity)
            break;
        i += size;
    }
    for (unsigned k = 0; k < i; ++k)
        target[k] = source[k];
    if (capacity)
        target[i] = '\0';
}

bool text_same(const char *a, const char *b)
{
    return text_compare(a, b) == 0;
}

int text_compare(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

char *text_append(char *target, const char *source)
{
    while (*source)
        *target++ = *source++;
    *target = '\0';
    return target;
}

char *text_append_number(char *target, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
    {
        digits[count++] = (char)('0' + value % 10);
        value /= 10;
    } while (value);
    while (count)
        *target++ = digits[--count];
    *target = '\0';
    return target;
}

char *text_append_two_digits(char *target, unsigned value)
{
    *target++ = (char)('0' + value / 10 % 10);
    *target++ = (char)('0' + value % 10);
    *target = '\0';
    return target;
}

char text_upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

int text_compare_nocase(const char *a, const char *b)
{
    while (*a && text_upper(*a) == text_upper(*b))
    {
        ++a;
        ++b;
    }
    return (unsigned char)text_upper(*a) - (unsigned char)text_upper(*b);
}

bool text_same_nocase(const char *a, const char *b)
{
    return text_compare_nocase(a, b) == 0;
}

bool text_starts_with(const char *text, const char *prefix)
{
    while (*prefix)
        if (text_upper(*text++) != text_upper(*prefix++))
            return false;
    return true;
}

bool text_parse_number(const char *text, uint32_t *value)
{
    uint32_t result = 0;
    if (*text < '0' || *text > '9')
        return false;
    while (*text >= '0' && *text <= '9')
    {
        if (result > 100000000u)
            return false;
        result = result * 10 + (uint32_t)(*text++ - '0');
    }
    *value = result;
    return *text == '\0';
}

/* Six hexadecimal digits, as colors are written in the settings files. */
char *text_append_hex(char *target, uint32_t value, unsigned digits)
{
    for (unsigned i = digits; i > 0; --i)
        *target++ = "0123456789ABCDEF"[value >> (4 * (i - 1)) & 15u];
    *target = '\0';
    return target;
}

bool text_parse_hex(const char *text, uint32_t *value)
{
    uint32_t result = 0;
    unsigned count = 0;
    for (; *text; ++text, ++count)
    {
        char c = text_upper(*text);
        unsigned digit = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 16;
        if (digit > 15 || count >= 8)
            return false;
        result = result << 4 | digit;
    }
    *value = result;
    return count > 0;
}

/* Bytes below 10 KiB, then KB or MB with one decimal below 100. */
char *text_append_size(char *target, uint32_t bytes)
{
    if (bytes < 10240)
        return text_append(text_append_number(target, bytes), bytes == 1 ? " byte" : " bytes");
    bool mega = bytes >= 1024u * 1024u;
    uint32_t tenths = mega ? bytes / 1024u * 10u / 1024u : bytes * 10u / 1024u;
    target = text_append_number(target, tenths / 10);
    if (tenths < 1000)
        target = text_append_number(text_append(target, "."), tenths % 10);
    return text_append(target, mega ? " MB" : " KB");
}

const char *text_fs_error(fat32_result_t result)
{
    switch (result)
    {
    case FAT32_NOT_MOUNTED:
        return "No FAT32 volume mounted.";
    case FAT32_NOT_FOUND:
        return "Path not found.";
    case FAT32_NOT_DIRECTORY:
        return "Not a directory.";
    case FAT32_IS_DIRECTORY:
        return "Is a directory.";
    case FAT32_IO_ERROR:
        return "Disk I/O error.";
    case FAT32_BAD_VOLUME:
        return "Invalid FAT32 data or cluster chain.";
    case FAT32_TOO_LARGE:
        return "File or directory is too large.";
    case FAT32_EXISTS:
        return "The name is already used.";
    case FAT32_NO_SPACE:
        return "The disk is full.";
    case FAT32_INVALID_NAME:
        return "Invalid name: a name cannot contain / \\ : * ? \" < > |.";
    case FAT32_NOT_EMPTY:
        return "The folder is not empty.";
    case FAT32_UNSUPPORTED:
        return "This operation is not supported here.";
    case FAT32_PERMISSION:
        return "Permission denied: protected system file.";
    case FAT32_READ_ONLY:
        return "The disk is read-only.";
    default:
        return "Cannot read from the disk.";
    }
}

unsigned text_line_number;

bool text_file_lines(const char *path, void (*line)(char *text))
{
    text_line_number = 0;
    static char chunk[4096]; /* few calls for the usual files; line must not read another */
    char text[256];
    unsigned used = 0;
    bool after_return = false;
    for (uint32_t offset = 0;;)
    {
        uint32_t count = 0;
        if (app_api->read_at(path, offset, (uint8_t *)chunk, sizeof(chunk), &count) != FAT32_OK)
            return false;
        for (uint32_t i = 0; i < count; ++i)
        {
            char c = chunk[i];
            bool second = c == '\n' && after_return; /* of \r\n */
            after_return = c == '\r';
            if (second)
                continue;
            if (c == '\r' || c == '\n')
            {
                text[used] = '\0';
                ++text_line_number;
                line(text);
                used = 0;
            }
            else if (used + 1 < sizeof(text))
                text[used++] = c;
        }
        offset += count;
        if (count < sizeof(chunk))
            break;
    }
    if (used)
    {
        text[used] = '\0';
        ++text_line_number;
        line(text);
    }
    return true;
}

bool gui_data_lines(const char *path, void (*line)(char *text))
{
    if (text_file_lines(path, line))
        return true;
    gui_log(path, " is missing or cannot be read; the defaults are used", "");
    return false;
}

void gui_data_problem(const char *path, const char *problem)
{
    char where[24];
    text_append(text_append_number(text_append(where, " line "), text_line_number), ": ");
    gui_log(path, where, problem);
}

char *text_word(char **cursor)
{
    char *p = *cursor;
    while (*p == ' ' || *p == '\t')
        ++p;
    char *word = p;
    while (*p && *p != ' ' && *p != '\t')
        ++p;
    if (*p)
        *p++ = '\0';
    *cursor = p;
    return word;
}

void gui_log(const char *first, const char *second, const char *third)
{
    if (app_api->version < 18)
        return;
    char line[200];
    char *end = line;
    const char *parts[] = {first, second, third};
    for (unsigned p = 0; p < 3; ++p)
        for (const char *c = parts[p]; c && *c && end + 1 < line + sizeof(line); ++c)
            *end++ = *c;
    *end = '\0';
    (void)app_api->log(LOG_ADD, (uintptr_t)line, 0);
}
