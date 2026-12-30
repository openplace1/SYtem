#include "shell_internal.h"
#include "console.h"
#include "fat32.h"

#define EDIT_CAPACITY 8192u

static uint8_t contents[EDIT_CAPACITY];
static char line[EDIT_CAPACITY + 1];
static uint32_t used;

static unsigned text_length(const char *text)
{
    unsigned count = 0;
    while (text[count])
        ++count;
    return count;
}

static void show_contents(void)
{
    for (uint32_t i = 0; i < used; ++i)
        console_putc(contents[i] == '\t' ? ' ' : (char)contents[i]);
    if (used && contents[used - 1] != '\n')
        console_putc('\n');
}

static bool append_line(const char *text)
{
    unsigned count = text_length(text);
    bool separator = used && contents[used - 1] != '\n';
    if (used + count + 1 + (separator ? 1 : 0) > EDIT_CAPACITY)
    {
        console_print("Editor limit: 8192 bytes. Line was not added.\n");
        return false;
    }
    if (separator)
        contents[used++] = '\n';
    for (unsigned i = 0; i < count; ++i)
        contents[used++] = (uint8_t)text[i];
    contents[used++] = '\n';
    return true;
}

void shell_edit(const char *path)
{
    fat32_result_t result = fat32_read_file(path, contents, EDIT_CAPACITY, &used);
    if (result == FAT32_NOT_FOUND)
        used = 0;
    else if (result != FAT32_OK)
    {
        shell_report_fs_error(result);
        return;
    }
    uint32_t normalized = 0;
    for (uint32_t i = 0; i < used; ++i)
    {
        uint8_t c = contents[i];
        if (c == '\r')
            continue;
        if (c != '\n' && c != '\t' && (c < 32 || c > 126))
        {
            console_print("Editor accepts ASCII text only.\n");
            return;
        }
        contents[normalized++] = c;
    }
    used = normalized;

    console_clear();
    console_print("EDIT ");
    console_print(path);
    console_putc('\n');
    console_print("----------------------------------------\n");
    show_contents();
    console_print("----------------------------------------\n");
    console_print("Type below to append. Enter : alone on a line to save and exit.\n");

    for (;;)
    {
        shell_read_line("", line, sizeof(line));
        if (line[0] == ':' && line[1] == '\0')
        {
            result = fat32_write_file(path, contents, used);
            if (result == FAT32_OK)
            {
                console_clear();
                console_print("Saved.\n");
                return;
            }
            shell_report_fs_error(result);
            console_print("Save failed. Continue typing or try : again.\n");
        }
        else
            (void)append_line(line);
    }
}
