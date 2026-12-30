#include "ui.h"

/* Liquid glass's lens with the GPU (README: Grafika na GPU, G4c): the kernel draws a lens from
   the blurred backdrop and a texture of its map (glass_lens_texture), which this file keeps
   for the shapes used lately in shared memory of its own. Whether the GPU or the processor
   draws lenses is measured on this computer, apart for small and large ones: a call to the
   kernel costs about as much as the processor's small lens. */

#define TEXTURE_BYTES (4u * 1024u * 1024u)
#define TEXTURES 16
#define LARGE_LENS 16384 /* pixels */

typedef struct
{
    bool taken, usable;
    int width, height, radius;
    glass_lens_t lens;
    uint32_t at; /* texels from the start of the memory */
} texture_t;

static texture_t textures[TEXTURES];
static uint32_t *memory, memory_used;
static bool memory_failed;
static gfx_gpu_choice_t choose_small = {.name = "small glass lenses"};
static gfx_gpu_choice_t choose_large = {.name = "large glass lenses"};

static bool same_lens(const glass_lens_t *a, const glass_lens_t *b)
{
    return a->bevel == b->bevel && a->height == b->height && a->falloff == b->falloff && a->no_fold == b->no_fold &&
           a->outward == b->outward;
}

/* The texture of a map, from those kept or made now; 0 when it cannot be (no memory, too
   large, a move too far) */
static const uint32_t *texture_of(const glass_map_t *map)
{
    if (!memory && !memory_failed)
    {
        uintptr_t address = 0;
        int32_t shm = app_api->shm_create(TEXTURE_BYTES, 0, &address);
        if (shm < 0)
        {
            memory_failed = true;
            return 0;
        }
        memory = (uint32_t *)address;
        gfx_gpu_surface(memory, TEXTURE_BYTES, (uint32_t)shm);
    }
    if (!memory)
        return 0;
    for (int i = 0; i < TEXTURES; ++i)
    {
        const texture_t *t = &textures[i];
        if (t->taken && t->width == map->width && t->height == map->height && t->radius == map->radius &&
            same_lens(&t->lens, &map->lens))
            return t->usable ? memory + t->at : 0;
    }
    uint32_t need = (uint32_t)map->width * (uint32_t)map->height;
    if (need > TEXTURE_BYTES / 4u)
        return 0;
    int slot = -1;
    for (int i = 0; i < TEXTURES && slot < 0; ++i)
        if (!textures[i].taken)
            slot = i;
    if (slot < 0 || memory_used + need > TEXTURE_BYTES / 4u)
    {
        /* full: start again (shapes change seldom, so this is rare) */
        for (int i = 0; i < TEXTURES; ++i)
            textures[i].taken = false;
        memory_used = 0;
        slot = 0;
    }
    texture_t *t = &textures[slot];
    *t = (texture_t){.taken = true, .width = map->width, .height = map->height, .radius = map->radius,
                     .lens = map->lens, .at = memory_used};
    t->usable = glass_lens_texture(map, memory + t->at, map->width);
    memory_used += need;
    return t->usable ? memory + t->at : 0;
}

/* The lens by the GPU; began is set again once its texture is ready, so making it is not
   counted against the GPU */
static bool gpu_lens(const glass_map_t *map, int x, int y, const glass_source_t *source, const glass_target_t *target,
                     const glass_look_t *look, uint64_t *began)
{
    if (!(gfx_gpu_caps() & GPU_HAS_LENS) || look->quality == GLASS_SIMPLE || (look->bulge && look->bulge_radius > 0) ||
        source->shift < 0 || source->shift > 4)
        return false;
    const uint32_t *texture = texture_of(map);
    if (!texture)
        return false;
    *began = gfx_cycles();
    gpu_lens_t lens = {.x = x, .y = y, .w = map->width, .h = map->height};
    if (!gfx_gpu_source(texture, map->width, map->height, map->width, &lens.map) ||
        !gfx_gpu_source(source->pixels, source->width, source->height, source->stride, &lens.source) ||
        !gfx_gpu_source(target->pixels, target->width, target->height, target->stride, &lens.target))
        return false;
    /* the source's pixel (sx, sy) covers the screen from (x + sx << shift, y + sy << shift): in
       1/16 texels the lens's place there is exact */
    lens.sx = (x - source->x) * 16 >> source->shift;
    lens.sy = (y - source->y) * 16 >> source->shift;
    lens.sw = map->width * 16 >> source->shift;
    lens.sh = map->height * 16 >> source->shift;
    if (lens.sx < 0 || lens.sy < 0 || lens.sx + lens.sw > source->width * 16 || lens.sy + lens.sh > source->height * 16)
        return false; /* the processor's glass repeats the source's edge there */
    lens.cx = target->clip_x, lens.cy = target->clip_y, lens.cw = target->clip_w, lens.ch = target->clip_h;
    lens.tint = look->tint & 0xFFFFFFu;
    lens.tint_amount = (uint16_t)(look->tint_amount > 256u ? 256u : look->tint_amount);
    lens.saturation = (uint16_t)(look->saturation > GPU_LENS_SATURATION_MAX ? GPU_LENS_SATURATION_MAX : look->saturation);
    lens.dispersion = (uint16_t)(look->quality == GLASS_FULL ? (look->dispersion > 256u ? 256u : look->dispersion) : 0u);
    return gfx_gpu_lens(&lens);
}

unsigned gfx_glass_draw(const glass_map_t *map, int x, int y, const glass_source_t *source,
                        const glass_target_t *target, const glass_look_t *look)
{
    if (!map || !source || !target || !look || !source->pixels || !target->pixels)
        return glass_draw(map, x, y, source, target, look);
    /* the pixels drawn: the lens inside the clip and the target */
    int left = x > target->clip_x ? x : target->clip_x, top = y > target->clip_y ? y : target->clip_y;
    int right = x + map->width < target->clip_x + target->clip_w ? x + map->width : target->clip_x + target->clip_w;
    int bottom = y + map->height < target->clip_y + target->clip_h ? y + map->height : target->clip_y + target->clip_h;
    left = left > 0 ? left : 0, top = top > 0 ? top : 0;
    right = right < target->width ? right : target->width;
    bottom = bottom < target->height ? bottom : target->height;
    if (right <= left || bottom <= top)
        return glass_backdrop(source, x, y, map->width, map->height);
    uint64_t pixels = (uint64_t)(right - left) * (uint64_t)(bottom - top);
    gfx_gpu_choice_t *choice = map->width * map->height >= LARGE_LENS ? &choose_large : &choose_small;
    bool measure = (gfx_gpu_caps() & GPU_HAS_LENS) != 0;
    uint64_t began = gfx_cycles();
    if (measure && gfx_gpu_choose(choice) && gpu_lens(map, x, y, source, target, look, &began))
    {
        unsigned brightness = glass_backdrop(source, x, y, map->width, map->height);
        gfx_gpu_measured(choice, true, gfx_cycles() - began, pixels);
        return brightness;
    }
    began = gfx_cycles();
    unsigned brightness = glass_draw(map, x, y, source, target, look);
    if (measure)
        gfx_gpu_measured(choice, false, gfx_cycles() - began, pixels);
    return brightness;
}
