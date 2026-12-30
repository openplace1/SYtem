#ifndef SYTEM_ELF_INFO_H
#define SYTEM_ELF_INFO_H
#include "app_info.h"
#include "elf.h"
#include <stdbool.h>

/* What the loader would say about an ELF file: ELF_FINE when it runs (elf.h). */
int elf_file_problem(const char *path);
/* The program's name and icon from the .app_info section of an ELF file. */
bool elf_read_app_info(const char *path, app_info_t *info);

#endif
