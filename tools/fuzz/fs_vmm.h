/* Included before every file of the file system fuzz target (-include): the kernel's vmm.h
   with its phys_to_virt, which adds the kernel's address of all memory, replaced by the one
   of tools/fuzz/fs_host.c: "physical" pages there are numbers of pages of the C library. */
#define phys_to_virt kernel_phys_to_virt
#include "vmm.h"
#undef phys_to_virt
void *phys_to_virt(uint32_t physical);
