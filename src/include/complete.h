#ifndef SYTEM_COMPLETE_H
#define SYTEM_COMPLETE_H
#include "vfs.h"
#include <stdbool.h>
#include <stdint.h>

/*
 * Tab in a line being typed (the console and the terminals, input.c and pty.c): the last word
 * is completed as a file or folder name, relative to the program's folder unless it starts
 * with '/'; the first word without '/' as a command of /BIN. A folder gets '/', anything else
 * a space; a name with spaces is put in quotes, as the shell takes it. When several names
 * fit, the part they share is added, and when nothing can be added they are listed.
 */

#define COMPLETE_WORD 512u
#define COMPLETE_SHOWN 1024u
#define COMPLETE_BATCH 16u
#define COMPLETE_SCAN 4096u /* names looked at in one folder */

/* vfs_list in the kernel; a made-up tree in tools/tests/test_complete.c */
typedef fat32_result_t (*complete_list_t)(const char *path, uint32_t skip, fs_entry_t *entries, uint32_t limit,
                                          uint32_t *count);

typedef struct
{
    const char *cwd;
    complete_list_t list;
    uint32_t start;             /* where the last word begins in the line */
    char word[COMPLETE_WORD];   /* what goes there instead */
    char shown[COMPLETE_SHOWN]; /* the names that fit, when several do and nothing was added */
    /* scratch */
    fs_entry_t entries[COMPLETE_BATCH];
    char folder[COMPLETE_WORD + 256];
    char match[FS_NAME_CAPACITY];
} completion_t;

/* False when no name fits; otherwise word (and maybe shown) say what to do. */
bool line_complete(completion_t *c, const char *line, uint32_t length);

#endif
