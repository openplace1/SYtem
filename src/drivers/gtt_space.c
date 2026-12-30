#include "gtt_space.h"

void gtt_space_init(gtt_space_t *space, uint32_t start, uint32_t end)
{
    space->start = start ? start : 1u;
    space->end = end > space->start ? end : space->start;
    space->count = 0;
    space->next = space->start;
}

/* The first free run of pages that starts at or after from */
static uint32_t search(const gtt_space_t *space, uint32_t from, uint32_t pages)
{
    uint32_t gap = space->start; /* where the current gap begins */
    for (uint32_t i = 0; i <= space->count; ++i)
    {
        uint32_t gap_end = i < space->count ? space->used[i].first : space->end;
        uint32_t at = gap > from ? gap : from;
        if (gap_end > at && gap_end - at >= pages)
            return at;
        if (i < space->count)
            gap = space->used[i].first + space->used[i].pages;
    }
    return 0;
}

uint32_t gtt_space_take(gtt_space_t *space, uint32_t pages)
{
    if (!pages || space->count >= GTT_PIECES || pages > space->end - space->start)
        return 0;
    uint32_t first = search(space, space->next, pages);
    if (!first)
        first = search(space, space->start, pages);
    if (!first)
        return 0;
    uint32_t i = space->count;
    while (i && space->used[i - 1].first > first)
    {
        space->used[i] = space->used[i - 1];
        --i;
    }
    space->used[i] = (gtt_piece_t){first, pages};
    ++space->count;
    space->next = first + pages < space->end ? first + pages : space->start;
    return first;
}

bool gtt_space_give(gtt_space_t *space, uint32_t first)
{
    for (uint32_t i = 0; i < space->count; ++i)
        if (space->used[i].first == first)
        {
            for (; i + 1 < space->count; ++i)
                space->used[i] = space->used[i + 1];
            --space->count;
            return true;
        }
    return false;
}

uint32_t gtt_space_pages(const gtt_space_t *space, uint32_t first)
{
    for (uint32_t i = 0; i < space->count; ++i)
        if (space->used[i].first == first)
            return space->used[i].pages;
    return 0;
}
