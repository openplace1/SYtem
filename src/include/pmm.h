#ifndef SYTEM_PMM_H
#define SYTEM_PMM_H
#include <stdbool.h>
#include <stdint.h>

#define PAGE_SIZE 4096u
/* Frames kept back from programs so the kernel can still create its own structures. */
#define PMM_RESERVE_FRAMES 64u
/* Further frames that background programs leave free, so a shell can still run ps and kill
   after they have filled memory. */
#define PMM_FOREGROUND_FRAMES 64u

void pmm_init(uint32_t first, uint32_t limit);
/* Before any allocation: frames of [start, end) become free (whole frames inside) or used. */
void pmm_mark(uint32_t start, uint32_t end, bool free);
/* Kernel allocations may use the reserves. All return 0 when memory runs out. */
uint32_t pmm_alloc(void);
/* Program memory: fails rather than leave fewer than keep frames free. */
uint32_t pmm_alloc_user(uint32_t keep);
uint32_t pmm_alloc_run(unsigned count);
void pmm_free(uint32_t frame);
void pmm_free_run(uint32_t frame, unsigned count);
uint32_t pmm_free_frames(void);
/* Free frames and those the reclaim hook would give back (the disk cache): what programs see
   as free memory */
uint32_t pmm_available_frames(void);
void pmm_set_reclaimable(uint32_t (*reclaimable)(void));
uint32_t pmm_total_frames(void);
bool pmm_user_available(uint32_t frames, uint32_t keep);

/* Frames mapped in more than one address space (copy-on-write after process_fork): each
   pmm_share adds an owner, and pmm_free only drops an owner until the last one frees the
   frame. At most PMM_SHARE_LIMIT owners besides the first. */
#define PMM_SHARE_LIMIT 255u
bool pmm_share(uint32_t frame);
/* Owners besides the first: 0 for a frame one address space has to itself */
uint32_t pmm_sharers(uint32_t frame);

/* Memory that can be given back on demand (the disk cache). Before an allocation fails, or
   before a program is refused, pmm calls reclaim(frames) and tries again; it returns the
   frames it freed. low_memory(free frames) is called when a program's allocation failed even
   so; it should be cheap and may tell the user. */
void pmm_set_reclaim(uint32_t (*reclaim)(uint32_t frames));
void pmm_set_low_memory(void (*low_memory)(uint32_t free_frames));

/* The RAM of the memory map (all available regions, also those above what the kernel uses),
   noted at boot; pmm_is_ram tells whether [start, end) touches any of it, so a device is never
   told to write there (graphics memory the firmware mapped, igd.c). Without a memory map
   everything below the end given first counts as RAM. */
#define PMM_RAM_RANGES 32u
void pmm_note_ram(uint64_t start, uint64_t end);
bool pmm_is_ram(uint64_t start, uint64_t end);

#endif
