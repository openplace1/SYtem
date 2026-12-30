#include "lib/region.h"
#include "runtime.h"
#include "console.h"
#include "shell_internal.h"
#include "accounts.h"

#define STARTUP_CAPACITY 8192u

static uint8_t startup_text[STARTUP_CAPACITY];

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* A word with a slash or a dot names a file to run; the kernel tells SYB and ELF programs apart
   by their content. */
static bool file_word(const char *name, unsigned length)
{
    for (unsigned i = 0; i < length; ++i)
        if (name[i] == '/' || name[i] == '.')
            return true;
    return false;
}

static bool variable_start(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static bool variable_character(char c)
{
    return variable_start(c) || (c >= '0' && c <= '9');
}

static bool append_character(char output[SHELL_LINE_MAX], unsigned *used, char c)
{
    if (*used + 1 >= SHELL_LINE_MAX)
        return false;
    output[(*used)++] = c;
    return true;
}

static bool expand_variables(const app_api_t *api, const char *input, char output[SHELL_LINE_MAX],
                             bool literal)
{
    unsigned used = 0;
    for (unsigned i = 0; input[i];)
    {
        if (!literal && input[i] == '$')
        {
            if (input[i + 1] == '$')
            {
                if (!append_character(output, &used, '$'))
                    return false;
                i += 2;
                continue;
            }
            unsigned start = i + 1;
            bool braced = input[start] == '{';
            if (braced)
                ++start;
            if (variable_start(input[start]))
            {
                unsigned end = start;
                while (variable_character(input[end]))
                    ++end;
                if (end - start >= 24 || (braced && input[end] != '}'))
                    return false;
                char name[24];
                for (unsigned j = 0; j < end - start; ++j)
                    name[j] = input[start + j];
                name[end - start] = '\0';
                const char *value = api->env_get(name);
                if (value)
                    for (unsigned j = 0; value[j]; ++j)
                        if (!append_character(output, &used, value[j]))
                            return false;
                i = end + (braced ? 1 : 0);
                continue;
            }
        }
        if (!append_character(output, &used, input[i++]))
            return false;
    }
    output[used] = '\0';
    return true;
}

static bool command_is(const char *input, unsigned length, const char *name)
{
    for (unsigned i = 0; i < length; ++i)
        if (upper(input[i]) != name[i])
            return false;
    return !name[length];
}

/* Commands are /BIN/NAME.BIN, or /GUI/NAME.BIN when /BIN has no such program. */
static void command_path(const app_api_t *api, const char *file, char path[SHELL_PATH_MAX])
{
    fat32_entry_t entry;
    char *end = path;
    for (const char *c = "/BIN/"; *c; ++c)
        *end++ = *c;
    for (const char *c = file; *c; ++c)
        *end++ = *c;
    *end = '\0';
    if (api->stat(path, &entry) != FAT32_NOT_FOUND)
        return;
    char other[SHELL_PATH_MAX];
    end = other;
    for (const char *c = "/GUI/"; *c; ++c)
        *end++ = *c;
    for (const char *c = file; *c; ++c)
        *end++ = *c;
    *end = '\0';
    if (api->stat(other, &entry) == FAT32_OK && !entry.directory)
        for (unsigned i = 0; (path[i] = other[i]) != '\0'; ++i)
            ;
}

/* Returns false for exit, which ends a shell other than the system shell. */
static bool execute_line(const app_api_t *api, const char *input, bool system_shell)
{
    while (*input == ' ' || *input == '\t')
        ++input;
    if (!*input || *input == '#')
        return true;
    unsigned command_length = 0;
    while (input[command_length] && input[command_length] != ' ' && input[command_length] != '\t')
        ++command_length;
    if (command_is(input, command_length, "EXIT"))
    {
        if (!system_shell)
            return false;
        console_print(tr("The system shell cannot exit; use halt or reboot.\n"));
        return true;
    }
    if (command_is(input, command_length, "WHOAMI") && api->version >= 14)
    {
        account_info_t info;
        bool accounts = api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&info, 0, 0) == 1;
        console_print(info.name);
        console_print(!accounts ? " (no accounts: every program may do everything)\n"
                      : info.admin ? " (administrator)\n"
                                   : "\n");
        return true;
    }
    if (command_is(input, command_length, "LOGOUT") && api->version >= 14)
    {
        if (!system_shell)
            console_print(tr("Only the system shell logs out; close this one with exit.\n"));
        else if (api->account(ACCOUNT_LOGOUT, 0, 0, 0) != ACCOUNT_OK)
            console_print(tr("There are no accounts; add one with user add.\n"));
        return true;
    }
    bool literal = command_is(input, command_length, "ATSTART");
    char expanded[SHELL_LINE_MAX];
    if (!expand_variables(api, input, expanded, literal))
    {
        console_print(tr("Command or variable expansion is too long.\n"));
        return true;
    }
    char *name = expanded;
    unsigned length = 0;
    while (name[length] && name[length] != ' ' && name[length] != '\t')
        ++length;
    char path[SHELL_PATH_MAX];
    if (file_word(name, length))
    {
        char saved = name[length];
        name[length] = '\0';
        bool valid = path_resolve(name, path);
        name[length] = saved;
        if (!valid)
            console_print(tr("Path is too long.\n"));
        else
            (void)api->run_program(path, name, true);
        return true;
    }
    if (!length || length > 8)
    {
        console_print(tr("Unknown command. Type help.\n"));
        return true;
    }
    char file[13];
    for (unsigned i = 0; i < length; ++i)
    {
        char c = upper(name[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
        {
            console_print(tr("Unknown command. Type help.\n"));
            return true;
        }
        file[i] = c;
    }
    file[length] = '.';
    file[length + 1] = 'B';
    file[length + 2] = 'I';
    file[length + 3] = 'N';
    file[length + 4] = '\0';
    command_path(api, file, path);
    (void)api->run_program(path, name, false);
    return true;
}

static void run_startup(const app_api_t *api)
{
    uint32_t size = 0;
    fat32_result_t result = api->read_file("/ATSTART.TXT", startup_text, STARTUP_CAPACITY, &size);
    if (result == FAT32_NOT_FOUND)
        return;
    if (result != FAT32_OK)
    {
        console_print(tr("Cannot read /ATSTART.TXT.\n"));
        return;
    }
    console_print(tr("Running /ATSTART.TXT\n"));
    uint32_t position = 0;
    while (position < size)
    {
        char line[SHELL_LINE_MAX];
        unsigned used = 0;
        bool too_long = false;
        while (position < size && startup_text[position] != '\n' && startup_text[position] != '\r')
        {
            char c = (char)startup_text[position++];
            if ((c < 32 && c != '\t') || c > 126 || used + 1 >= sizeof(line))
                too_long = true;
            else if (!too_long)
                line[used++] = c;
        }
        while (position < size &&
               (startup_text[position] == '\n' || startup_text[position] == '\r'))
            ++position;
        if (too_long)
            console_print(tr("Skipped invalid or long startup line.\n"));
        else
        {
            line[used] = '\0';
            (void)execute_line(api, line, true);
        }
    }
    console_putc('\n');
}

/* Started at boot with the boot screen (BOOT=desktop), the system shell keeps the desktop
   running: DESKTOP.BIN asks for the login and leads a session; when it ends (logout) the next
   one starts. A desktop that cannot start, or stops at once three times, leaves the shell in
   text mode with its prompt (and the login, with accounts). Exit codes of DESKTOP.BIN: 0 the
   session ended, 1 it could not start, 2 the user asked for the text shell. */
#define DESKTOP_PROGRAM "/GUI/Desktop.bin"
#define QUICK_SESSION_MS 8000u

static void run_desktop(const app_api_t *api)
{
    unsigned quick = 0;
    for (;;)
    {
        uint32_t started = api->milliseconds();
        int32_t pid = api->spawn(DESKTOP_PROGRAM, DESKTOP_PROGRAM, 0);
        int32_t code = 1;
        if (pid < 0 || api->wait(pid, &code) < 0 || code == 1 || code == 2)
            break;
        quick = api->milliseconds() - started < QUICK_SESSION_MS ? quick + 1 : 0;
        if (quick >= 3)
        {
            console_print(tr("The desktop keeps stopping.\n"));
            break;
        }
    }
    (void)api->env_unset("BOOT");
    console_print(tr("Text mode. Type desktop to start the desktop again.\n"));
    if (api->version >= 14)
        (void)api->account(ACCOUNT_LOGOUT, 0, 0, 0); /* asks for a login when there are accounts */
}

/* PID 1 is the system shell and runs /ATSTART.TXT; other shells, such as the desktop
   Terminal, end with exit. */
int app_entry(const app_api_t *api)
{
    if (!api || api->version < 4)
        return -1;
    app_bind(api);
    bool system_shell = api->version < 6 || api->get_pid() == 1;
    if (system_shell)
    {
        /* the kernel names the boot loader that started it (GRUB, SYboot, SYboot-BIOS) */
        const char *loader = api->env_get("LOADER");
        console_print("SYtem 0.7 | x86-64 | ");
        console_print(loader && loader[0] ? loader : "GRUB");
        console_putc('\n');
        console_print(tr("Type help for commands. Keyboard layout: US.\n"));
        console_print(tr("FAT32 mounted. Type disks for details.\n\n"));
        run_startup(api);
        const char *boot = api->env_get("BOOT");
        if (boot && boot[0] == 'd')
            run_desktop(api);
    }
    else
        console_print(tr("SYtem 0.7 shell. Type help for commands, exit to close.\n\n"));
    char line[SHELL_LINE_MAX];
    do
    {
        /* the whole prompt, which Tab writes again under a list of names (src/proc/complete.c) */
        static char prompt[SHELL_PATH_MAX + 64];
        unsigned at = 0;
        const char *parts[3] = {tr("sytem:"), shell_cwd, "> "};
        for (unsigned p = 0; p < 3; ++p)
            for (const char *c = parts[p]; *c && at + 1 < sizeof(prompt); ++c)
                prompt[at++] = *c;
        prompt[at] = '\0';
        shell_read_line(prompt, line, sizeof(line));
    } while (execute_line(api, line, system_shell));
    return 0;
}
