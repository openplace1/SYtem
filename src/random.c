#include "random.h"
#include "crypto.h"
#include "rtc.h"
#include "timer.h"

static sha256_t pool;
static uint32_t fresh[16]; /* moments not yet in the pool */
static uint32_t events;
static uint8_t key[32];
static uint64_t requests;

/* Without a time stamp counter only the timer's ticks remain, which tell little. */
static uint64_t moment(void)
{
    return timer_cycles() ^ (uint64_t)timer_ticks() << 40;
}

static uint64_t interrupts_off(void)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");
    return flags;
}

static void interrupts_restore(uint64_t flags)
{
    if (flags & 0x200u)
        __asm__ volatile("sti" ::: "memory");
}

void random_initialize(void)
{
    sha256_start(&pool);
    rtc_time_t time;
    if (rtc_read(&time))
        sha256_add(&pool, &time, sizeof(time));
    uint64_t now = moment();
    sha256_add(&pool, &now, sizeof(now));
}

/* Runs with interrupts disabled. */
void random_interrupt(uint32_t irq)
{
    uint64_t now = moment();
    uint32_t slot = events % 16;
    fresh[slot] =
        (fresh[slot] << 7 | fresh[slot] >> 25) ^ (uint32_t)now ^ (uint32_t)(now >> 32) ^ irq << 24;
    if (++events % 16 == 0)
        sha256_add(&pool, fresh, sizeof(fresh));
}

void random_fill(void *buffer, uint32_t size)
{
    uint64_t flags = interrupts_off();
    uint8_t stream_key[32], block[64];
    static const uint8_t nonce[12];
    sha256_t mix = pool;
    uint64_t now = moment();
    ++requests;
    sha256_add(&mix, fresh, sizeof(fresh));
    sha256_add(&mix, &now, sizeof(now));
    sha256_add(&mix, &requests, sizeof(requests));
    sha256_add(&mix, key, sizeof(key));
    sha256_finish(&mix, stream_key);
    /* The first half of block 0 is the next key, so these bytes cannot be found from it. */
    chacha20_block(stream_key, 0, nonce, block);
    for (unsigned i = 0; i < 32; ++i)
        key[i] = block[i];
    uint8_t *out = buffer;
    uint32_t done = 0;
    for (unsigned i = 32; i < 64 && done < size; ++i)
        out[done++] = block[i];
    for (uint32_t counter = 1; done < size; ++counter)
    {
        chacha20_block(stream_key, counter, nonce, block);
        for (unsigned i = 0; i < 64 && done < size; ++i)
            out[done++] = block[i];
    }
    crypto_wipe(block, sizeof(block));
    crypto_wipe(stream_key, sizeof(stream_key));
    crypto_wipe(&mix, sizeof(mix));
    interrupts_restore(flags);
}
