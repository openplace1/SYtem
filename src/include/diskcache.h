#ifndef SYTEM_DISKCACHE_H
#define SYTEM_DISKCACHE_H
#include <stdbool.h>
#include <stdint.h>

/* The disk cache (src/storage/diskcache.c): whole 4 KiB blocks (8 sectors on an 8-sector
   boundary) that were read from a disk, each in a frame of its own, kept while memory is
   plentiful. Reads that find every block of their range here skip the disk; writes go to
   the disk at once (write-through) and change the cached copies too. The frames come only
   from memory above DISKCACHE_SPARE_PERCENT of RAM and go back first when anything else needs
   memory (pmm's reclaim hook), so the cache never makes a program fail. The RAM disk is not
   cached. */
#define DISKCACHE_BLOCKS 4096u        /* at most 16 MiB */
#define DISKCACHE_SPARE_PERCENT 25u   /* this much of RAM stays free of the cache */

void diskcache_init(void);
/* true when the whole range came from the cache into buffer */
bool diskcache_read(unsigned disk, uint32_t lba, uint32_t count, uint8_t *buffer);
/* Counts writes; taken before a read from the disk and given to diskcache_fill */
uint32_t diskcache_generation(void);
/* After a successful read from the disk: keeps the whole blocks inside the range, unless a
   write came between (generation) */
void diskcache_fill(uint32_t generation, unsigned disk, uint32_t lba, uint32_t count, const uint8_t *buffer);
/* After a write (step bytes between sectors; 0: the same sector every time): updates the cached
   blocks the range touches, or forgets them when the write failed */
void diskcache_wrote(unsigned disk, uint32_t lba, uint32_t count, const uint8_t *buffer, uint32_t step, bool ok);
/* A disk went away or got another medium */
void diskcache_forget(unsigned disk);
/* Gives back up to frames frames, chosen by the clock algorithm; returns how many. */
uint32_t diskcache_shrink(uint32_t frames);
/* Blocks held, reads served and reads that went to the disk */
void diskcache_statistics(uint32_t *blocks, uint32_t *hits, uint32_t *misses);
#endif
