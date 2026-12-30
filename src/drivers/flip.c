#include "flip.h"

uint32_t flip_buffer_bytes(uint32_t bytes)
{
    return (bytes + FLIP_ALIGN - 1u) & ~(FLIP_ALIGN - 1u);
}

static void whole(flip_state_t *state, uint32_t index)
{
    state->stale[index][0] = (flip_rect_t){0, 0, (int32_t)state->width, (int32_t)state->height};
    state->stale_count[index] = 1;
}

void flip_setup(flip_state_t *state, uint32_t width, uint32_t height, uint32_t first_offset, uint32_t bytes)
{
    uint32_t step = flip_buffer_bytes(bytes);
    state->width = width;
    state->height = height;
    state->pending = 0;
    for (uint32_t i = 0; i < FLIP_BUFFERS; ++i)
    {
        state->offset[i] = first_offset + i * step;
        state->stale_count[i] = 0;
        if (i)
            whole(state, i);
    }
}

void flip_damage(flip_state_t *state, int32_t x, int32_t y, int32_t width, int32_t height)
{
    /* in 64 bits, so large values cannot wrap */
    int64_t right = (int64_t)x + width, bottom = (int64_t)y + height;
    flip_rect_t rect = {x < 0 ? 0 : x, y < 0 ? 0 : y,
                        right > (int64_t)state->width ? (int32_t)state->width : (int32_t)right,
                        bottom > (int64_t)state->height ? (int32_t)state->height : (int32_t)bottom};
    if (rect.left >= rect.right || rect.top >= rect.bottom)
        return;
    for (uint32_t i = 0; i < FLIP_BUFFERS; ++i)
    {
        flip_rect_t *list = state->stale[i];
        uint32_t count = state->stale_count[i];
        bool inside = false;
        for (uint32_t j = 0; j < count && !inside; ++j)
            inside = rect.left >= list[j].left && rect.top >= list[j].top && rect.right <= list[j].right &&
                     rect.bottom <= list[j].bottom;
        if (inside)
            continue;
        if (count < FLIP_STALE)
        {
            list[count] = rect;
            state->stale_count[i] = count + 1;
            continue;
        }
        flip_rect_t all = rect;
        for (uint32_t j = 0; j < count; ++j)
        {
            all.left = list[j].left < all.left ? list[j].left : all.left;
            all.top = list[j].top < all.top ? list[j].top : all.top;
            all.right = list[j].right > all.right ? list[j].right : all.right;
            all.bottom = list[j].bottom > all.bottom ? list[j].bottom : all.bottom;
        }
        list[0] = all;
        state->stale_count[i] = 1;
    }
}

int flip_pick(const flip_state_t *state, uint32_t live)
{
    int shown = -1;
    for (uint32_t i = 0; i < FLIP_BUFFERS; ++i)
        if ((live & ~0xFFFu) == state->offset[i])
            shown = (int)i;
    if (shown < 0)
        return -1;
    for (uint32_t step = 1; step <= FLIP_BUFFERS; ++step)
    {
        uint32_t i = (state->pending + step) % FLIP_BUFFERS;
        if ((int)i != shown && i != state->pending)
            return (int)i;
    }
    return -1;
}

uint32_t flip_take(flip_state_t *state, uint32_t index, flip_rect_t out[FLIP_STALE])
{
    if (index >= FLIP_BUFFERS)
        return 0;
    uint32_t count = state->stale_count[index];
    for (uint32_t i = 0; i < count; ++i)
        out[i] = state->stale[index][i];
    state->stale_count[index] = 0;
    return count;
}

uint64_t flip_gtt_address(uint32_t entry)
{
    if (!(entry & 1u))
        return ~0ull;
    return (uint64_t)(entry & 0xFFFFF000u) | (uint64_t)(entry & 0xF0u) << 28;
}

bool flip_gtt_linear(const uint32_t *entries, uint32_t count, uint64_t *first)
{
    if (!count)
        return false;
    uint64_t base = flip_gtt_address(entries[0]);
    if (base == ~0ull)
        return false;
    for (uint32_t i = 1; i < count; ++i)
        if (flip_gtt_address(entries[i]) != base + (uint64_t)i * 4096u)
            return false;
    *first = base;
    return true;
}
