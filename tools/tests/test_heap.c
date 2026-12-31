/* apps/lib/heap.c on the host: random allocations, resizes and frees keep every byte, and
   heap_give_back returns a free end with brk and the pages of big free blocks with discard,
   which here fills them with a pattern (the kernel gives zeros), so the heap must not need what
   was there. The heap keeps 32-bit addresses, so its memory is mapped below 4 GiB. */
#define _GNU_SOURCE
#include "lib/heap.h"
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#define SIZE (128u << 20)
#define BLOCKS 4000

const app_api_t *app_api;
static uint8_t *arena;
static uintptr_t top;

static uintptr_t fake_brk(uintptr_t end)
{
    if (!top)
        top = (uintptr_t)arena;
    if (end && end >= (uintptr_t)arena && end <= (uintptr_t)arena + SIZE)
        top = end;
    return top;
}

static uint32_t discarded_kib;

static int32_t fake_discard(uintptr_t address, uint32_t size)
{
    uintptr_t first = (address + 4095u) & ~(uintptr_t)4095u, last = (address + size) & ~(uintptr_t)4095u;
    if (first < (uintptr_t)arena || last > top)
        return -4;
    if (first < last)
    {
        memset((void *)first, 0xA5, last - first);
        discarded_kib += (uint32_t)((last - first) >> 10);
    }
    return 0;
}

static void fake_memory_info(memory_info_t *info)
{
    info->total_kib = 1u << 20;
    info->free_kib = 1u << 20;
    info->processes = 1;
}

static uint8_t *blocks[BLOCKS];
static uint32_t sizes[BLOCKS];

static uint32_t some_size(void)
{
    return (uint32_t)(rand() % (rand() % 8 ? 2000 : 60000)) + 1u;
}

static void fill(int i, uint32_t from)
{
    for (uint32_t b = (from + 60u) / 61u * 61u; b < sizes[i]; b += 61)
        blocks[i][b] = (uint8_t)(i + b);
}

static int intact(int i)
{
    for (uint32_t b = 0; b < sizes[i]; b += 61)
        if (blocks[i][b] != (uint8_t)(i + b))
            return 0;
    return 1;
}

int main(void)
{
    arena = mmap((void *)0x30000000, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT,
                 -1, 0);
    if (arena == MAP_FAILED || (uintptr_t)arena + SIZE > 0xFFFFFFFFu)
    {
        printf("test_heap: no memory below 4 GiB\n");
        return 1;
    }
    static app_api_t api;
    api.brk = fake_brk;
    api.memory_info = fake_memory_info;
    api.discard = fake_discard;
    api.version = 21;
    app_api = &api;
    srand(7);
    uintptr_t peak = 0;
    for (int round = 0; round < 4; ++round)
    {
        for (int k = 0; k < 100000; ++k)
        {
            if (k % 20000 == 19999)
            {
                /* as the browser does between pages, with blocks still in use */
                uint32_t before = discarded_kib;
                heap_give_back();
                if (round == 3 && k == 99999 && discarded_kib == before)
                {
                    printf("test_heap: no page went back\n");
                    return 1;
                }
            }
            int i = rand() % BLOCKS;
            if (!blocks[i])
            {
                sizes[i] = some_size();
                if (!(blocks[i] = heap_alloc(sizes[i])))
                {
                    printf("test_heap: allocation failed\n");
                    return 1;
                }
                fill(i, 0);
                continue;
            }
            if (!intact(i))
            {
                printf("test_heap: a block changed\n");
                return 1;
            }
            if (rand() % 3)
            {
                heap_free(blocks[i]);
                blocks[i] = 0;
                continue;
            }
            uint32_t size = some_size(), kept = sizes[i] < size ? sizes[i] : size;
            if (!(blocks[i] = heap_resize(blocks[i], size)))
            {
                printf("test_heap: resize failed\n");
                return 1;
            }
            sizes[i] = size;
            fill(i, kept);
            for (uint32_t b = 0; b < kept; b += 61)
                if (blocks[i][b] != (uint8_t)(i + b))
                {
                    printf("test_heap: resize lost data\n");
                    return 1;
                }
        }
        if (top - (uintptr_t)arena > peak)
            peak = top - (uintptr_t)arena;
        for (int i = 0; i < BLOCKS; ++i)
        {
            heap_free(blocks[i]);
            blocks[i] = 0;
        }
        heap_give_back();
        if (top - (uintptr_t)arena > (1u << 20))
        {
            printf("test_heap: %lu KiB of %lu stayed after everything was freed\n",
                   (unsigned long)((top - (uintptr_t)arena) >> 10), (unsigned long)(peak >> 10));
            return 1;
        }
    }
    printf("test_heap: ok (peak %lu KiB given back, %u KiB of pages discarded)\n", (unsigned long)(peak >> 10),
           discarded_kib);
    return 0;
}
