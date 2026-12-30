#ifndef SYTEM_SHELL_INTERNAL_H
#define SYTEM_SHELL_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "fat32.h"
#include "app.h"

#define SHELL_PATH_MAX APP_PATH_CAPACITY   /* paths up to 1023 bytes */
#define SHELL_LINE_MAX APP_COMMAND_CAPACITY /* a typed line */

extern char *shell_cwd;
extern uint32_t shell_memory_kib;
extern uint32_t shell_lower_kib;
extern bool shell_has_memory_info;

void shell_read_line(const char *prompt, char *line, size_t capacity);
/* A command that changes the directory or variables hands them to the shell that ran it. */
void shell_export_state(void);
void shell_execute(char *line);
void shell_edit(const char *path);
void shell_report_fs_error(fat32_result_t result);
bool shell_resolve(const char *input, char output[SHELL_PATH_MAX]);
bool shell_has_bin_suffix(const char *path);
void command_ls(const char *input);
void command_cat(const char *input);
/* tools.c */
void command_head_tail(unsigned count, char **args, bool tail);
void command_wc(unsigned count, char **args);
void command_find(unsigned count, char **args);
void command_grep(unsigned count, char **args);
void command_date(void);
void command_remove(const char *input, bool directory);
void command_copy_move(const char *source, const char *destination, bool move);
void command_run(const char *input);
void command_set(const char *arguments);
void command_unset(const char *arguments);
void command_atstart(const char *arguments);

bool path_resolve(const char *input, char output[SHELL_PATH_MAX]);
bool path_join(const char *directory, const char *name, char output[SHELL_PATH_MAX]);
bool path_split_pattern(const char *path, char directory[SHELL_PATH_MAX],
                        char pattern[SHELL_PATH_MAX]);
const char *path_basename(const char *path);
bool path_has_glob(const char *path);
bool path_glob_match(const char *pattern, const char *name);

#endif
