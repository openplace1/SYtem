#include "runtime.h"
#include "console.h"
#include "shell_internal.h"

#define STARTUP_PATH "/ATSTART.TXT"
#define STARTUP_CAPACITY 8192u

static uint8_t document[STARTUP_CAPACITY];
static uint8_t rewritten[STARTUP_CAPACITY];
static uint32_t used;

static const char *skip_spaces(const char *text)
{
    while (*text == ' ' || *text == '\t')
        ++text;
    return text;
}

static unsigned length(const char *text)
{
    unsigned count = 0;
    while (text[count])
        ++count;
    return count;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static bool valid_name(const char *name)
{
    unsigned count = 0;
    while (name[count])
    {
        char c = name[count];
        if (count >= 23 || !((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
                             (count && c >= '0' && c <= '9')))
            return false;
        ++count;
    }
    return count != 0;
}

static bool valid_value(const char *value)
{
    unsigned count = 0;
    while (value[count])
    {
        if (count >= 127 || value[count] < 32 || value[count] > 126)
            return false;
        ++count;
    }
    return true;
}

static bool load_document(void)
{
    fat32_result_t result = fat32_read_file(STARTUP_PATH, document, STARTUP_CAPACITY, &used);
    if (result == FAT32_NOT_FOUND)
    {
        used = 0;
        return true;
    }
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return false;
    }
    uint32_t normalized = 0;
    for (uint32_t i = 0; i < used; ++i)
    {
        uint8_t c = document[i];
        if (c == '\r')
            continue;
        if (c != '\n' && c != '\t' && (c < 32 || c > 126))
        {
            console_print("ATSTART.TXT must contain ASCII text.\n");
            return false;
        }
        document[normalized++] = c;
    }
    used = normalized;
    return true;
}

static bool save_document(void)
{
    fat32_result_t result = fat32_write_file(STARTUP_PATH, document, used);
    if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return false;
    }
    console_print("Saved /ATSTART.TXT.\n");
    return true;
}

static void list_document(void)
{
    if (!used)
    {
        console_print("/ATSTART.TXT is empty.\n");
        return;
    }
    unsigned number = 1;
    uint32_t position = 0;
    while (position < used)
    {
        console_print_u32(number++);
        console_print(": ");
        while (position < used && document[position] != '\n')
            console_putc((char)document[position++]);
        if (position < used)
            ++position;
        console_putc('\n');
    }
}

static bool append_bytes(uint8_t *target, uint32_t *size, const uint8_t *source, uint32_t count)
{
    if (*size + count > STARTUP_CAPACITY)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        target[(*size)++] = source[i];
    return true;
}

static void add_line(const char *text)
{
    text = skip_spaces(text);
    unsigned count = length(text);
    if (!count)
    {
        console_print("Usage: atstart add <command>\n");
        return;
    }
    uint32_t extra = count + 1 + (used && document[used - 1] != '\n' ? 1 : 0);
    if (used + extra > STARTUP_CAPACITY)
    {
        console_print("ATSTART.TXT limit: 8192 bytes.\n");
        return;
    }
    if (used && document[used - 1] != '\n')
        document[used++] = '\n';
    for (unsigned i = 0; i < count; ++i)
        document[used++] = (uint8_t)text[i];
    document[used++] = '\n';
    (void)save_document();
}

static bool parse_number(const char *text, unsigned *number)
{
    unsigned value = 0;
    if (*text < '0' || *text > '9')
        return false;
    while (*text >= '0' && *text <= '9')
    {
        unsigned digit = (unsigned)(*text++ - '0');
        if (value > (UINT32_MAX - digit) / 10)
            return false;
        value = value * 10 + digit;
    }
    if (*skip_spaces(text) || !value)
        return false;
    *number = value;
    return true;
}

static void delete_line(const char *text)
{
    unsigned target;
    if (!parse_number(skip_spaces(text), &target))
    {
        console_print("Usage: atstart del <line-number>\n");
        return;
    }
    uint32_t position = 0;
    unsigned number = 1;
    while (position < used)
    {
        uint32_t begin = position;
        while (position < used && document[position] != '\n')
            ++position;
        if (position < used)
            ++position;
        if (number++ == target)
        {
            for (uint32_t i = position; i < used; ++i)
                document[begin + i - position] = document[i];
            used -= position - begin;
            (void)save_document();
            return;
        }
    }
    console_print("Startup line not found.\n");
}

static void replace_line(const char *text)
{
    text = skip_spaces(text);
    unsigned number = 0;
    if (*text < '0' || *text > '9')
    {
        console_print("Usage: atstart replace N <command>\n");
        return;
    }
    while (*text >= '0' && *text <= '9')
    {
        unsigned digit = (unsigned)(*text++ - '0');
        if (number > (UINT32_MAX - digit) / 10)
        {
            console_print("Invalid startup line number.\n");
            return;
        }
        number = number * 10 + digit;
    }
    if ((*text != ' ' && *text != '\t') || !number || !*skip_spaces(text))
    {
        console_print("Usage: atstart replace N <command>\n");
        return;
    }
    const char *replacement = skip_spaces(text);
    uint32_t position = 0;
    uint32_t output_size = 0;
    unsigned current = 1;
    bool found = false;
    while (position < used)
    {
        uint32_t begin = position;
        while (position < used && document[position] != '\n')
            ++position;
        if (position < used)
            ++position;
        if (current++ == number)
        {
            unsigned count = length(replacement);
            if (!append_bytes(rewritten, &output_size, (const uint8_t *)replacement, count) ||
                !append_bytes(rewritten, &output_size, (const uint8_t *)"\n", 1))
            {
                console_print("ATSTART.TXT limit: 8192 bytes.\n");
                return;
            }
            found = true;
        }
        else if (!append_bytes(rewritten, &output_size, document + begin, position - begin))
        {
            console_print("ATSTART.TXT limit: 8192 bytes.\n");
            return;
        }
    }
    if (!found)
    {
        console_print("Startup line not found.\n");
        return;
    }
    for (uint32_t i = 0; i < output_size; ++i)
        document[i] = rewritten[i];
    used = output_size;
    (void)save_document();
}

static bool set_line_matches(uint32_t begin, uint32_t end, const char *name)
{
    while (begin < end && (document[begin] == ' ' || document[begin] == '\t'))
        ++begin;
    if (end - begin < 5 || lower((char)document[begin]) != 's' ||
        lower((char)document[begin + 1]) != 'e' || lower((char)document[begin + 2]) != 't' ||
        (document[begin + 3] != ' ' && document[begin + 3] != '\t'))
        return false;
    begin += 4;
    while (begin < end && (document[begin] == ' ' || document[begin] == '\t'))
        ++begin;
    unsigned i = 0;
    while (name[i])
    {
        if (begin + i >= end || document[begin + i] != (uint8_t)name[i])
            return false;
        ++i;
    }
    return begin + i < end && document[begin + i] == '=';
}

static bool rewrite_variable(const char *name, const char *replacement)
{
    uint32_t position = 0;
    uint32_t output_size = 0;
    bool found = false;
    while (position < used)
    {
        uint32_t begin = position;
        while (position < used && document[position] != '\n')
            ++position;
        uint32_t end = position;
        if (position < used)
            ++position;
        if (set_line_matches(begin, end, name))
        {
            if (!found && replacement)
            {
                unsigned count = length(replacement);
                if (!append_bytes(rewritten, &output_size, (const uint8_t *)replacement, count) ||
                    !append_bytes(rewritten, &output_size, (const uint8_t *)"\n", 1))
                    return false;
            }
            found = true;
        }
        else if (!append_bytes(rewritten, &output_size, document + begin, position - begin))
            return false;
    }
    if (!found && replacement)
    {
        if (output_size && rewritten[output_size - 1] != '\n' &&
            !append_bytes(rewritten, &output_size, (const uint8_t *)"\n", 1))
            return false;
        unsigned count = length(replacement);
        if (!append_bytes(rewritten, &output_size, (const uint8_t *)replacement, count) ||
            !append_bytes(rewritten, &output_size, (const uint8_t *)"\n", 1))
            return false;
    }
    if (!found && !replacement)
        return false;
    for (uint32_t i = 0; i < output_size; ++i)
        document[i] = rewritten[i];
    used = output_size;
    return true;
}

static void show_variable(const char *name, const char *value)
{
    console_print(name);
    console_putc('=');
    console_print(value);
    console_putc('\n');
}

void command_set(const char *arguments)
{
    arguments = skip_spaces(arguments);
    if (!*arguments)
    {
        app_api->env_list(show_variable);
        return;
    }
    char name[24];
    unsigned count = 0;
    while (arguments[count] && arguments[count] != '=')
    {
        if (count + 1 >= sizeof(name))
        {
            console_print("Invalid variable name.\n");
            return;
        }
        name[count] = arguments[count];
        ++count;
    }
    if (arguments[count] != '=')
    {
        console_print("Usage: set NAME=value\n");
        return;
    }
    name[count] = '\0';
    const char *value = arguments + count + 1;
    if (!app_api->env_set(name, value))
        console_print("Invalid variable or variable table is full.\n");
    else
        shell_export_state();
}

void command_unset(const char *arguments)
{
    arguments = skip_spaces(arguments);
    if (!valid_name(arguments))
        console_print("Usage: unset NAME\n");
    else if (!app_api->env_unset(arguments))
        console_print("Variable not found.\n");
    else
        shell_export_state();
}

static void atstart_set(const char *assignment)
{
    assignment = skip_spaces(assignment);
    char name[24];
    unsigned count = 0;
    while (assignment[count] && assignment[count] != '=')
    {
        if (count + 1 >= sizeof(name))
        {
            console_print("Invalid variable name.\n");
            return;
        }
        name[count] = assignment[count];
        ++count;
    }
    name[count] = '\0';
    const char *value = assignment + count + 1;
    if (assignment[count] != '=' || !valid_name(name) || !valid_value(value))
    {
        console_print("Usage: atstart set NAME=value\n");
        return;
    }
    char replacement[160] = "set ";
    unsigned i = 4;
    for (unsigned j = 0; assignment[j] && i < sizeof(replacement) - 1; ++j)
        replacement[i++] = assignment[j];
    replacement[i] = '\0';
    if (!rewrite_variable(name, replacement))
    {
        console_print("ATSTART.TXT limit: 8192 bytes.\n");
        return;
    }
    if (save_document() && app_api->env_set(name, value))
        shell_export_state();
}

static void atstart_unset(const char *name)
{
    name = skip_spaces(name);
    if (!valid_name(name))
    {
        console_print("Usage: atstart unset NAME\n");
        return;
    }
    if (!rewrite_variable(name, 0))
    {
        console_print("Startup variable not found.\n");
        return;
    }
    if (save_document())
    {
        (void)app_api->env_unset(name);
        shell_export_state();
    }
}

static bool action(const char *text, const char *word, const char **rest)
{
    unsigned i = 0;
    while (word[i])
    {
        if (text[i] != word[i])
            return false;
        ++i;
    }
    if (text[i] && text[i] != ' ' && text[i] != '\t')
        return false;
    *rest = skip_spaces(text + i);
    return true;
}

void command_atstart(const char *arguments)
{
    if (!load_document())
        return;
    arguments = skip_spaces(arguments);
    const char *rest;
    if (!*arguments || action(arguments, "list", &rest))
        list_document();
    else if (action(arguments, "add", &rest))
        add_line(rest);
    else if (action(arguments, "del", &rest))
        delete_line(rest);
    else if (action(arguments, "replace", &rest))
        replace_line(rest);
    else if (action(arguments, "set", &rest))
        atstart_set(rest);
    else if (action(arguments, "unset", &rest))
        atstart_unset(rest);
    else if (action(arguments, "edit", &rest) && !*rest)
        (void)app_api->run_program("/BIN/EDIT.BIN", "edit /ATSTART.TXT", false);
    else if (action(arguments, "clear", &rest) && !*rest)
    {
        used = 0;
        (void)save_document();
    }
    else
        console_print("Usage: atstart [list|add <command>|replace N <command>|del N|\n"
                      "                set NAME=value|unset NAME|edit|clear]\n");
}
