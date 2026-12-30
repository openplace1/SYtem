/* Host test of apps/lib/region.c: every line of each language file (lang/XX.TXT) is found by
   tr() with its own value, also the ones past the first 64 KiB of the file and keys with an
   equals sign ("\=" in the file); a key given twice with another value fails as well. Usage:
   test_region lang */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib/region.h"
#include "runtime.h"

static app_api_t fake_api;
const app_api_t *app_api = &fake_api;

static const char *folder;
static char language[8];

static fat32_result_t load(const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity, uint32_t *count)
{
    char file[512];
    *count = 0;
    if (!strcmp(path, REGION_FILE))
        snprintf(file, sizeof(file), "%s", "");
    else if (!strncmp(path, "/System/Languages/", 18))
        snprintf(file, sizeof(file), "%s/%s", folder, path + 18);
    else
        return FAT32_NOT_FOUND;
    if (!file[0])
    {
        /* the region file names the language */
        int size = snprintf((char *)buffer, capacity, "LANGUAGE=%s\n", language);
        *count = offset ? 0 : (uint32_t)size;
        return FAT32_OK;
    }
    FILE *input = fopen(file, "rb");
    if (!input)
        return FAT32_NOT_FOUND;
    fseek(input, (long)offset, SEEK_SET);
    *count = (uint32_t)fread(buffer, 1, capacity, input);
    fclose(input);
    return FAT32_OK;
}

static fat32_result_t read_file(const char *path, uint8_t *buffer, uint32_t capacity, uint32_t *count)
{
    return load(path, 0, buffer, capacity, count);
}

static fat32_result_t read_at(const char *path, uint32_t offset, uint8_t *buffer, uint32_t capacity, uint32_t *count)
{
    return load(path, offset, buffer, capacity, count);
}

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

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: test_region lang\n");
        return 2;
    }
    folder = argv[1];
    fake_api.read_file = read_file;
    fake_api.read_at = read_at;
    static const char *const codes[] = {"pl", "de", "fr", "es", "it"};
    unsigned failed = 0, checked = 0;
    for (unsigned c = 0; c < sizeof(codes) / sizeof(codes[0]); ++c)
    {
        snprintf(language, sizeof(language), "%s", codes[c]);
        region_reload();
        char path[512];
        snprintf(path, sizeof(path), "%s/%c%c.TXT", folder, codes[c][0] - 32, codes[c][1] - 32);
        FILE *input = fopen(path, "rb");
        if (!input)
        {
            fprintf(stderr, "test_region: cannot open %s\n", path);
            return 1;
        }
        static char line[8192];
        long offset = 0;
        unsigned language_failed = 0;
        while (fgets(line, sizeof(line), input))
        {
            long at = offset;
            offset += (long)strlen(line);
            line[strcspn(line, "\r\n")] = '\0';
            char *equals = line;
            while (*equals && (*equals != '=' || (equals > line && equals[-1] == '\\')))
                ++equals;
            equals = *equals ? equals : 0;
            if (line[0] == '#' || !equals || equals == line || !equals[1])
                continue;
            *equals = '\0';
            unescape(line);
            unescape(equals + 1);
            const char *got = tr(line);
            ++checked;
            if (strcmp(got, equals + 1) && language_failed++ < 3)
                printf("FAIL %s at byte %ld: \"%.40s\" gives \"%.40s\"\n", path, at, line, got);
        }
        fclose(input);
        failed += language_failed;
    }
    printf("test_region: %u translations, %u wrong\n", checked, failed);
    return failed ? 1 : 0;
}
