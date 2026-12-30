#include "runtime.h"
#include "shell_internal.h"

extern const char app_command_name[];

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 4)
        return -1;
    app_bind(api);
    char line[SHELL_LINE_MAX];
    const char *source = api->command_line ? api->command_line : "";
    while (*source == ' ' || *source == '\t')
        ++source;
    while (*source && *source != ' ' && *source != '\t')
        ++source;
    while (*source == ' ' || *source == '\t')
        ++source;
    unsigned i = 0;
    while (app_command_name[i] && i < sizeof(line) - 1)
    {
        line[i] = app_command_name[i];
        ++i;
    }
    if (*source && i < sizeof(line) - 1)
        line[i++] = ' ';
    unsigned j = 0;
    while (source[j] && i < sizeof(line) - 1)
        line[i++] = source[j++];
    line[i] = '\0';
    shell_execute(line);
    return 0;
}
