/* Tab completion (src/proc/complete.c) over a made-up tree: commands of /BIN, names from the
   program's folder and from paths, quotes for spaces, "..", the case of the names, the list
   when nothing can be added, and UTF-8 names that share half a character. */
#include "complete.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct
{
    const char *folder;
    const char *name;
    bool directory;
} node_t;

static const node_t tree[] = {
    {"/", "BIN", true},          {"/", "Docs", true},        {"/", "Pictures", true},
    {"/", "My Files", true},     {"/", "readme.txt", false}, {"/", "U", true},
    {"/", "Big", true},          {"/BIN", "LS.BIN", false},  {"/BIN", "LOG.BIN", false},
    {"/BIN", "CAT.BIN", false},  {"/BIN", "CD.BIN", false},  {"/BIN", "mkdir.bin", false},
    {"/BIN", "HELP.TXT", false}, {"/Docs", ".", true},       {"/Docs", "..", true},
    {"/Docs", "ReadMe.txt", false}, {"/Docs", "Guide.txt", false}, {"/Docs", "Notes", true},
    {"/Docs", "Gallery.txt", false}, {"/My Files", "a b.txt", false}, {"/My Files", "zeta.txt", false},
    {"/U", "Zaćx.txt", false},   {"/U", "Zaęy.txt", false},
};

static char big_names[300][24];

static fat32_result_t fake_list(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit, uint32_t *count)
{
    uint32_t seen = 0, got = 0;
    bool found = false;
    if (!strcasecmp(path, "/Big"))
    {
        found = true;
        for (uint32_t i = 0; i < 300; ++i)
            if (seen++ >= skip && got < limit)
            {
                memset(&entries[got], 0, sizeof(entries[got]));
                snprintf(entries[got].name, sizeof(entries[got].name), "%s", big_names[i]);
                ++got;
            }
    }
    for (size_t i = 0; i < sizeof(tree) / sizeof(tree[0]); ++i)
    {
        if (!strcasecmp(tree[i].name, path + 1) && !strcmp(tree[i].folder, "/"))
            found = true;
        if (strcasecmp(tree[i].folder, path))
            continue;
        found = true;
        if (seen++ < skip || got >= limit)
            continue;
        memset(&entries[got], 0, sizeof(entries[got]));
        snprintf(entries[got].name, sizeof(entries[got].name), "%s", tree[i].name);
        entries[got].flags = tree[i].directory ? FS_ENTRY_DIRECTORY : 0;
        ++got;
    }
    *count = got;
    return found || !strcmp(path, "/") ? FAT32_OK : FAT32_NOT_FOUND;
}

static int failures, checks;

static void check(const char *cwd, const char *line, bool fits, const char *word, const char *shown)
{
    static completion_t c;
    memset(&c, 0, sizeof(c));
    c.cwd = cwd;
    c.list = fake_list;
    ++checks;
    bool result = line_complete(&c, line, (uint32_t)strlen(line));
    char whole[COMPLETE_WORD * 2];
    snprintf(whole, sizeof(whole), "%.*s%s", (int)c.start, line, c.word);
    bool ok = result == fits && (!fits || (!strcmp(whole, word) && !strcmp(c.shown, shown)));
    if (!ok)
    {
        ++failures;
        printf("FAIL [%s] %s: got %d \"%s\" shown \"%s\", want %d \"%s\" shown \"%s\"\n", cwd, line, result, whole,
               c.shown, fits, word ? word : "", shown ? shown : "");
    }
}

int main(void)
{
    for (int i = 0; i < 300; ++i)
        snprintf(big_names[i], sizeof(big_names[i]), "file%03d.txt", i);
    /* commands: the first word without '/', from /BIN, without .BIN and in small letters */
    check("/", "ca", true, "cat ", "");
    check("/", "   ca", true, "   cat ", "");
    check("/", "l", true, "l", "ls  log");
    check("/", "lo", true, "log ", "");
    check("/", "mk", true, "mkdir ", "");
    check("/", "help", false, 0, 0); /* HELP.TXT is no command */
    /* names */
    check("/", "cat /Docs/Rea", true, "cat /Docs/ReadMe.txt ", "");
    check("/", "cat /docs/rea", true, "cat /docs/ReadMe.txt ", "");
    check("/", "cat Docs/G", true, "cat Docs/G", "Guide.txt  Gallery.txt");
    check("/", "cat Docs/Gu", true, "cat Docs/Guide.txt ", "");
    check("/", "cd /Doc", true, "cd /Docs/", "");
    check("/Docs", "cd N", true, "cd Notes/", "");
    check("/Docs", "cat ./R", true, "cat ./ReadMe.txt ", "");
    check("/Pictures", "cat ../Docs/Gu", true, "cat ../Docs/Guide.txt ", "");
    check("/Pictures", "cat ../../../Docs/Gu", true, "cat ../../../Docs/Guide.txt ", "");
    check("/", "cat /Docs/.", false, 0, 0); /* "." and ".." are not offered */
    /* spaces: quotes as the shell takes them */
    check("/", "cd My", true, "cd \"My Files/", "");
    check("/", "cat \"My Files/a", true, "cat \"My Files/a b.txt\" ", "");
    check("/", "cat \"My Files/z", true, "cat \"My Files/zeta.txt\" ", "");
    check("/", "cat \"My Files\" /Docs/Gu", true, "cat \"My Files\" /Docs/Guide.txt ", "");
    /* the case of what was typed gives way to the names' when several share more */
    check("/", "cat /docs/g", true, "cat /docs/g", "Guide.txt  Gallery.txt");
    /* nothing fits */
    check("/", "cat /Nothing/x", false, 0, 0);
    check("/", "cat zz", false, 0, 0);
    check("/", "", true, "", "ls  log  cat  cd  mkdir");
    /* UTF-8: Zać and Zaę share the first byte of their third character, which stays out */
    check("/", "cat /U/Z", true, "cat /U/Za", "");
    check("/", "cat /U/Zaę", true, "cat /U/Zaęy.txt ", "");
    /* a long list ends with "..." */
    {
        static completion_t c;
        memset(&c, 0, sizeof(c));
        c.cwd = "/";
        c.list = fake_list;
        ++checks;
        const char *line = "cat /Big/f";
        if (!line_complete(&c, line, (uint32_t)strlen(line)) || strcmp(c.word, "/Big/file") ||
            c.shown[0])
        {
            ++failures;
            printf("FAIL /Big/f: word \"%s\" shown \"%.40s\"\n", c.word, c.shown);
        }
        memset(&c, 0, sizeof(c));
        c.cwd = "/";
        c.list = fake_list;
        ++checks;
        line = "cat /Big/file";
        size_t shown = 0;
        if (!line_complete(&c, line, (uint32_t)strlen(line)) || strcmp(c.word, "/Big/file") ||
            (shown = strlen(c.shown)) < 900 || shown >= COMPLETE_SHOWN || strcmp(c.shown + shown - 5, "  ..."))
        {
            ++failures;
            printf("FAIL /Big/file: word \"%s\" shown %zu bytes\n", c.word, shown);
        }
    }
    printf("test_complete: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
