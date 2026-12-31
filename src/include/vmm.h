#ifndef SYTEM_VMM_H
#define SYTEM_VMM_H
#include <stdbool.h>
#include <stdint.h>

/*
 * Long mode, four levels of page tables. Every address space shares the kernel parts, all in
 * the first 4 GiB (kernel addresses still fit 32 bits; docs/PORT64.TXT):
 *   0x00000000-0x003FFFFF  identity map of low memory and the kernel image (supervisor)
 *   0x00400000-0xBFFFFFFF  program memory, private to each process
 *   0xC0000000-0xF7FFFFFF  all RAM below PHYSMAP_LIMIT (supervisor)
 *   0xF8000000-0xFBFFFFFF  device memory (supervisor): the framebuffer in the first 48 MiB,
 *                          registers of devices after it (DEVICE_REGISTERS)
 */
#define USER_BASE 0x00400000u
#define USER_LIMIT 0xC0000000u
#define PHYSMAP_BASE 0xC0000000u
#define PHYSMAP_LIMIT (896u * 1024u * 1024u)
#define DEVICE_BASE 0xF8000000u
#define DEVICE_SIZE (64u * 1024u * 1024u)
#define DEVICE_FRAMEBUFFER_SIZE (48u * 1024u * 1024u)
/* The GPU's ring, status page, scratch squares and 3D state (igd.c, gpu_ring.h) in their own
   window at the end of the framebuffer's: the display's mappings (the firmware's framebuffer,
   the flipping buffers, the extended desktop's buffer) change size below it, the ring stays */
#define DEVICE_GPU_AREA_SIZE (4u * 1024u * 1024u)
#define DEVICE_GPU_AREA (DEVICE_FRAMEBUFFER_SIZE - DEVICE_GPU_AREA_SIZE)
#define DEVICE_REGISTERS DEVICE_FRAMEBUFFER_SIZE /* e1000 here, AHCI +256 KiB, NVMe +512 KiB (64 KiB each),
                                                    xHCI +1 MiB (128 KiB each) */
/* Two 4 MiB places at the end for registers above 4 GiB (vmm_map_device_high) */
#define DEVICE_HIGH (DEVICE_SIZE - 8u * 1024u * 1024u)
#define DEVICE_HIGH_SIZE (4u * 1024u * 1024u)

#define PAGE_PRESENT 0x001u
#define PAGE_WRITE 0x002u
#define PAGE_USER 0x004u
/* Software bit: the frame belongs to a device or another owner and is never freed here. */
#define PAGE_SHARED 0x200u
/* Software bit: the page holds no code. vmm_map sets the processor's NX bit (63) for it when
   the processor has one (EFER.NXE); the bit stays in the entry, so vmm_lookup shows it. */
#define PAGE_NOEXEC 0x400u
/* Software bit: copy-on-write. The page is read-only in two or more address spaces since
   process_fork; the first write copies it (or takes it back when no one else maps it). */
#define PAGE_COW 0x800u
/* The NX bit of a page table entry */
#define PAGE_NX (1ull << 63)
/* PWT alone: entry 1 of the page attribute table, which vmm_pat_init makes write-combining.
   Writes to such pages gather into lines before they go out, so a framebuffer that the
   firmware's MTRRs leave uncached takes whole lines instead of one bus write a pixel. Used
   only when vmm_write_combining() is true (without PAT the bit would mean write-through). */
#define PAGE_WRITE_COMBINE 0x008u

static inline void *phys_to_virt(uint32_t physical)
{
    return (void *)(uintptr_t)(physical + PHYSMAP_BASE);
}

/* Builds the kernel's page tables and switches to them: kernel code read-only and executable,
   everything else of the kernel not executable; turns on write protection in Ring 0 and SMEP
   and SMAP when the processor has them. */
bool vmm_init(uint32_t memory_top);
/* The end of the physical memory phys_to_virt reaches: everything below it is mapped; firmware
   tables above it (ACPI behind a framebuffer the firmware took from the top of RAM) need
   vmm_map_device. */
uint64_t vmm_physmap_top(void);
bool vmm_ready(void);
/* What the processor protects: NX pages, SMEP (Ring 0 never runs program pages) and SMAP
   (Ring 0 reaches program pages only inside a system call that checked its buffers) */
bool vmm_nx(void);
bool vmm_smep(void);
extern volatile uint8_t vmm_smap; /* read by the interrupt entry in arch.asm */

/* SMAP: program pages are open to the kernel between these two. A system call opens them
   when it has checked a buffer (process_user_range) and every return from the kernel and
   every interrupt entry closes them again. */
static inline void user_access_open(void)
{
    if (vmm_smap)
        __asm__ volatile("stac" : : : "memory", "cc");
}

static inline void user_access_close(void)
{
    if (vmm_smap)
        __asm__ volatile("clac" : : : "memory", "cc");
}

uint32_t vmm_kernel_directory(void);
/* Directories and page tables come from the kernel reserve; 0 when memory runs out. */
uint32_t vmm_create(void);
void vmm_destroy(uint32_t directory);
void vmm_activate(uint32_t directory);
/* Frames of an address space's own page tables (not the shared kernel parts) */
uint32_t vmm_table_frames(uint32_t directory);
bool vmm_map(uint32_t directory, uint32_t virtual_address, uint32_t physical, uint32_t flags);
/* Gives to the program pages of to every page of from (an empty address space): writable
   pages become read-only copy-on-write in both, every frame gets one more owner (pmm_share).
   False when a page is shared memory or a device (PAGE_SHARED) or memory runs out; to may
   then hold part of the pages and is destroyed by the caller. */
bool vmm_fork(uint32_t from, uint32_t to);
uint32_t vmm_lookup(uint32_t directory, uint32_t virtual_address);
void vmm_unmap(uint32_t directory, uint32_t virtual_address);
/* Frees the page tables of program memory between start and end (below 1 GiB) that no longer
   map anything, as munmap leaves them */
void vmm_prune(uint32_t directory, uint32_t start, uint32_t end);
/* Device memory appears at DEVICE_BASE + offset in every address space. */
bool vmm_map_device(uint32_t offset, uint64_t physical, uint32_t size);
void vmm_unmap_device(uint32_t offset, uint32_t size);
/* The same, uncached: registers anywhere in the physical address space */
bool vmm_map_registers(uint32_t offset, uint64_t physical, uint32_t size);
/* The 4 MiB of physical memory from physical (4 MiB aligned, above 4 GiB, e.g. a 64-bit BAR)
   appear uncached at DEVICE_BASE + offset (DEVICE_HIGH or DEVICE_HIGH + DEVICE_HIGH_SIZE);
   false when the processor cannot address physical. */
bool vmm_map_device_high(uint32_t offset, uint64_t physical);

/* Page attribute table (each processor, also after S3): entry 1 becomes write-combining when
   the processor has PAT. True once it is. */
void vmm_pat_init(void);
bool vmm_write_combining(void);
/* Marks device pages mapped with vmm_map_device write-combining (a framebuffer); false
   without PAT, when they stay as they are. */
bool vmm_device_write_combine(uint32_t offset, uint32_t size);

#endif
