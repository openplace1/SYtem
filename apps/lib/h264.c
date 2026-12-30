#include "lib/h264_internal.h"
#include "lib/heap.h"

/* NAL units, parameter sets, slice headers, picture order (8.2.1), reference lists (8.2.4),
   reference marking (8.2.5) and the order of output (C.4.5.3). */

/* Bits */

uint32_t h264_bits(h264_bits_t *b, unsigned count)
{
    uint32_t value = 0;
    for (unsigned i = 0; i < count; ++i)
        value = value << 1 | h264_bit(b);
    return value;
}

uint32_t h264_bit(h264_bits_t *b)
{
    uint32_t byte = b->at >> 3;
    uint32_t bit = byte < b->size ? (uint32_t)(b->data[byte] >> (7 - (b->at & 7))) & 1 : 0;
    ++b->at;
    return bit;
}

uint32_t h264_ue(h264_bits_t *b)
{
    unsigned zeros = 0;
    while (!h264_bit(b))
        if (++zeros > 31 || b->at > b->size * 8)
            return 0xFFFFFFFFu;
    if (!zeros)
        return 0;
    uint32_t rest = zeros > 24 ? h264_bits(b, zeros - 24) << 24 | h264_bits(b, 24)
                               : h264_bits(b, zeros);
    return (1u << zeros) - 1 + rest;
}

int32_t h264_se(h264_bits_t *b)
{
    uint32_t code = h264_ue(b);
    if (code == 0xFFFFFFFFu)
        return 0;
    return code & 1 ? (int32_t)((code + 1) >> 1) : -(int32_t)(code >> 1);
}

bool h264_more_data(const h264_bits_t *b)
{
    uint32_t total = b->size * 8;
    if (b->at >= total)
        return false;
    /* The last 1 bit of the data is the stop bit */
    uint32_t last = total;
    while (last > 0 && !((b->data[(last - 1) >> 3] >> (7 - ((last - 1) & 7))) & 1))
        --last;
    return b->at + 1 < last;
}

static void copy(void *target, const void *source, uint32_t size)
{
    uint8_t *t = target;
    const uint8_t *s = source;
    for (uint32_t i = 0; i < size; ++i)
        t[i] = s[i];
}

static void clear(void *target, uint32_t size)
{
    uint8_t *t = target;
    for (uint32_t i = 0; i < size; ++i)
        t[i] = 0;
}

/* Parameter sets (7.3.2.1, 7.3.2.2) */

static void skip_hrd(h264_bits_t *b)
{
    uint32_t count = h264_ue(b) + 1;
    h264_bits(b, 8);
    for (uint32_t i = 0; i < count && i < 32; ++i)
    {
        h264_ue(b);
        h264_ue(b);
        h264_bit(b);
    }
    h264_bits(b, 20);
}

static unsigned level_dpb_mbs(unsigned level)
{
    static const struct
    {
        uint8_t level;
        uint32_t mbs;
    } table[] = {{9, 396}, {10, 396}, {11, 900}, {12, 2376}, {13, 2376}, {20, 2376},
                 {21, 4752}, {22, 8100}, {30, 8100}, {31, 18000}, {32, 20480},
                 {40, 32768}, {41, 32768}, {42, 34816}, {50, 110400}, {51, 184320},
                 {52, 184320}};
    for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); ++i)
        if (table[i].level == level)
            return table[i].mbs;
    return 184320;
}

static void finish_picture(h264_t *h);

static int32_t read_sps(h264_t *h, h264_bits_t *b)
{
    h264_sps_t s;
    clear(&s, sizeof(s));
    s.profile = (uint8_t)h264_bits(b, 8);
    unsigned constraints = h264_bits(b, 8);
    s.level = (uint8_t)h264_bits(b, 8);
    if (s.level == 11 && (constraints & 0x10) && s.profile != 100)
        s.level = 9; /* level 1b */
    uint32_t id = h264_ue(b);
    if (id >= H264_SPS_LIMIT)
        return H264_DAMAGED;
    s.id = (uint8_t)id;
    s.chroma_format = 1;
    unsigned p = s.profile;
    if (p == 100 || p == 110 || p == 122 || p == 244 || p == 44 || p == 83 || p == 86 ||
        p == 118 || p == 128 || p == 138 || p == 139 || p == 134 || p == 135)
    {
        s.chroma_format = (uint8_t)h264_ue(b);
        if (s.chroma_format == 3)
            h264_bit(b);
        uint32_t depth_luma = h264_ue(b), depth_chroma = h264_ue(b);
        bool bypass = h264_bit(b); /* qpprime_y_zero_transform_bypass_flag: lossless at QP 0 */
        if (depth_luma || depth_chroma || bypass)
            return H264_UNSUPPORTED;
        if (h264_bit(b))
        {
            /* Scaling matrices: only flat ones would decode right */
            for (unsigned i = 0; i < (s.chroma_format != 3 ? 8u : 12u); ++i)
                if (h264_bit(b))
                    return H264_UNSUPPORTED;
        }
    }
    if (s.chroma_format != 1)
        return H264_UNSUPPORTED;
    uint32_t log2_frame = h264_ue(b) + 4;
    s.poc_type = (uint8_t)h264_ue(b);
    if (log2_frame > 16 || s.poc_type > 2)
        return H264_DAMAGED;
    s.log2_max_frame_num = (uint8_t)log2_frame;
    if (s.poc_type == 0)
    {
        uint32_t log2_poc = h264_ue(b) + 4;
        if (log2_poc > 16)
            return H264_DAMAGED;
        s.log2_max_poc_lsb = (uint8_t)log2_poc;
    }
    else if (s.poc_type == 1)
    {
        s.delta_pic_order_always_zero = h264_bit(b);
        s.offset_for_non_ref_pic = h264_se(b);
        s.offset_for_top_to_bottom_field = h264_se(b);
        uint32_t cycle = h264_ue(b);
        if (cycle > 255)
            return H264_DAMAGED;
        s.ref_frames_in_poc_cycle = (uint8_t)cycle;
        for (uint32_t i = 0; i < cycle; ++i)
            s.offset_for_ref_frame[i] = h264_se(b);
    }
    uint32_t refs = h264_ue(b);
    if (refs > H264_REF_LIMIT)
        return H264_DAMAGED;
    s.max_ref_frames = (uint8_t)refs;
    s.gaps_allowed = h264_bit(b);
    uint32_t mb_width = h264_ue(b) + 1, mb_height = h264_ue(b) + 1;
    if (!h264_bit(b))
        return H264_UNSUPPORTED; /* interlaced */
    if (mb_width > 1024 || mb_height > 1024)
        return H264_TOO_BIG;
    s.mb_width = (uint16_t)mb_width;
    s.mb_height = (uint16_t)mb_height;
    s.direct_8x8_inference = h264_bit(b);
    if (h264_bit(b))
    {
        uint32_t left = h264_ue(b), right = h264_ue(b), top = h264_ue(b), bottom = h264_ue(b);
        if ((left + right) * 2 >= mb_width * 16 || (top + bottom) * 2 >= mb_height * 16)
            return H264_DAMAGED;
        s.crop_left = (uint16_t)(left * 2);
        s.crop_right = (uint16_t)(right * 2);
        s.crop_top = (uint16_t)(top * 2);
        s.crop_bottom = (uint16_t)(bottom * 2);
    }
    unsigned frames = level_dpb_mbs(s.level) / (mb_width * mb_height);
    frames = frames > 16 ? 16 : frames;
    if (frames < s.max_ref_frames)
        frames = s.max_ref_frames;
    s.dpb_frames = (uint8_t)(frames ? frames : 1);
    if (h264_bit(b))
    {
        /* VUI (E.1.1): only the reordering matters here */
        if (h264_bit(b) && h264_bits(b, 8) == 255)
            h264_bits(b, 32);
        if (h264_bit(b))
            h264_bit(b);
        if (h264_bit(b))
        {
            h264_bits(b, 4);
            if (h264_bit(b))
                h264_bits(b, 24);
        }
        if (h264_bit(b))
        {
            h264_ue(b);
            h264_ue(b);
        }
        if (h264_bit(b))
        {
            h264_bits(b, 16);
            h264_bits(b, 16);
            h264_bits(b, 16);
            h264_bits(b, 16);
            h264_bit(b);
        }
        bool nal_hrd = h264_bit(b);
        if (nal_hrd)
            skip_hrd(b);
        bool vcl_hrd = h264_bit(b);
        if (vcl_hrd)
            skip_hrd(b);
        if (nal_hrd || vcl_hrd)
            h264_bit(b);
        h264_bit(b);
        if (h264_bit(b))
        {
            h264_bit(b);
            h264_ue(b);
            h264_ue(b);
            h264_ue(b);
            h264_ue(b);
            uint32_t reorder = h264_ue(b), buffering = h264_ue(b);
            if (reorder <= 16 && buffering <= 16 && b->at <= b->size * 8)
            {
                s.reorder_known = true;
                s.reorder_frames = (uint8_t)reorder;
                if (buffering >= s.max_ref_frames && buffering)
                    s.dpb_frames = (uint8_t)buffering;
                if (s.reorder_frames > s.dpb_frames)
                    s.dpb_frames = s.reorder_frames;
            }
        }
    }
    s.present = true;
    /* A set comes only between pictures: the picture before it ends with the set it was
       decoded with (streams repeat their sets, as MP4 fragments and quality changes do). */
    if (h->current && h->active_sps == &h->sps_list[id])
        finish_picture(h);
    /* byte by byte: a structure copy would call memcpy */
    const uint8_t *from = (const uint8_t *)&s;
    uint8_t *to = (uint8_t *)&h->sps_list[id];
    for (uint32_t i = 0; i < sizeof(s); ++i)
        to[i] = from[i];
    /* A new set under the id in use, as when the size changes: the next picture takes it up
       (the pointer stays, so the pictures still waiting keep a set) */
    if (h->active_sps == &h->sps_list[id])
        h->sps_renewed = true;
    return H264_OK;
}

static int32_t read_pps(h264_t *h, h264_bits_t *b)
{
    h264_pps_t p;
    clear(&p, sizeof(p));
    uint32_t id = h264_ue(b), sps = h264_ue(b);
    if (id >= H264_PPS_LIMIT || sps >= H264_SPS_LIMIT)
        return H264_DAMAGED;
    p.sps = (uint8_t)sps;
    p.cabac = h264_bit(b);
    p.bottom_field_poc = h264_bit(b);
    if (h264_ue(b) != 0)
        return H264_UNSUPPORTED; /* slice groups */
    uint32_t l0 = h264_ue(b) + 1, l1 = h264_ue(b) + 1;
    if (l0 > 32 || l1 > 32)
        return H264_DAMAGED;
    p.ref_count[0] = (uint8_t)l0;
    p.ref_count[1] = (uint8_t)l1;
    p.weighted_pred = h264_bit(b);
    p.weighted_bipred = (uint8_t)h264_bits(b, 2);
    int32_t qp = 26 + h264_se(b);
    h264_se(b);
    int32_t offset = h264_se(b);
    if (qp < 0 || qp > 51 || offset < -12 || offset > 12 || p.weighted_bipred > 2)
        return H264_DAMAGED;
    p.init_qp = (int8_t)qp;
    p.chroma_qp_offset[0] = p.chroma_qp_offset[1] = (int8_t)offset;
    p.deblocking_control = h264_bit(b);
    p.constrained_intra = h264_bit(b);
    p.redundant_pic_cnt = h264_bit(b);
    if (h264_more_data(b))
    {
        if (h264_bit(b))
            return H264_UNSUPPORTED; /* 8x8 transforms */
        if (h264_bit(b))
            for (unsigned i = 0; i < 6; ++i)
                if (h264_bit(b))
                    return H264_UNSUPPORTED;
        int32_t second = h264_se(b);
        if (second < -12 || second > 12)
            return H264_DAMAGED;
        p.chroma_qp_offset[1] = (int8_t)second;
    }
    p.present = true;
    h->pps_list[id] = p;
    return H264_OK;
}

/* Pictures */

static void free_pictures(h264_t *h)
{
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        heap_free(p->planes[0]);
        for (int l = 0; l < 2; ++l)
        {
            heap_free(p->mv[l]);
            heap_free(p->ref[l]);
            heap_free(p->ref_uid[l]);
            heap_free(p->ref_poc[l]);
            heap_free(p->ref_long[l]);
        }
        heap_free(p->intra);
    }
    clear(h->pictures, sizeof(h->pictures));
    h->picture_count = 0;
    heap_free(h->mbs);
    h->mbs = 0;
    h->current = h->shown = 0;
}

/* Buffers for pictures of the active SPS's size */
static int32_t size_pictures(h264_t *h, const h264_sps_t *s)
{
    unsigned wanted = s->dpb_frames + 2u;
    if (h->mbs && h->mb_width == s->mb_width && h->mb_height == s->mb_height &&
        h->picture_count >= wanted)
    {
        h->dpb_frames = s->dpb_frames;
        h->reorder_frames = s->reorder_known ? s->reorder_frames : s->dpb_frames;
        return H264_OK;
    }
    free_pictures(h);
    uint32_t width = s->mb_width * 16u, height = s->mb_height * 16u;
    if (width * height > h->pixel_limit)
        return H264_TOO_BIG;
    h->mb_width = s->mb_width;
    h->mb_height = s->mb_height;
    h->mb_count = (uint32_t)s->mb_width * s->mb_height;
    h->width = width;
    h->height = height;
    h->dpb_frames = s->dpb_frames;
    h->reorder_frames = s->reorder_known ? s->reorder_frames : s->dpb_frames;
    h->mbs = heap_alloc(h->mb_count * (uint32_t)sizeof(h264_mb_t));
    if (!h->mbs)
        return H264_NO_MEMORY;
    uint32_t blocks = h->mb_count * 16;
    for (unsigned i = 0; i < wanted && i < H264_PICTURE_LIMIT; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        p->planes[0] = heap_alloc(width * height * 3 / 2);
        bool ok = p->planes[0] != 0;
        for (int l = 0; l < 2 && ok; ++l)
        {
            p->mv[l] = heap_alloc(blocks * 4);
            p->ref[l] = heap_alloc(blocks);
            p->ref_uid[l] = heap_alloc(blocks * 4);
            p->ref_poc[l] = heap_alloc(blocks * 4);
            p->ref_long[l] = heap_alloc(blocks);
            ok = p->mv[l] && p->ref[l] && p->ref_uid[l] && p->ref_poc[l] && p->ref_long[l];
        }
        p->intra = ok ? heap_alloc(h->mb_count) : 0;
        h->picture_count = i + 1;
        if (!p->intra)
        {
            free_pictures(h);
            return H264_NO_MEMORY;
        }
        p->planes[1] = p->planes[0] + width * height;
        p->planes[2] = p->planes[1] + width * height / 4;
    }
    return H264_OK;
}

static bool in_use(const h264_picture_t *p)
{
    return p->short_term || p->long_term || p->waiting || p->held;
}

/* Output in order of POC (C.4.5.3): the waiting picture with the lowest count */
static h264_picture_t *first_waiting(h264_t *h)
{
    h264_picture_t *best = 0;
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p->waiting && (!best || p->poc < best->poc))
            best = p;
    }
    return best;
}

static unsigned waiting_count(h264_t *h)
{
    unsigned count = 0;
    for (unsigned i = 0; i < h->picture_count; ++i)
        count += h->pictures[i].waiting;
    return count;
}

#define READY_LIMIT H264_PICTURE_LIMIT

/* A picture leaves the waiting set for the queue of h264_next */
static void bump(h264_t *h)
{
    h264_picture_t *p = first_waiting(h);
    if (!p)
        return;
    p->waiting = false;
    p->held = true; /* until h264_next gives it out and the next call comes */
    for (unsigned i = 0; i < READY_LIMIT; ++i)
        if (!h->ready[i])
        {
            h->ready[i] = p;
            return;
        }
}

static h264_picture_t *free_picture(h264_t *h)
{
    for (;;)
    {
        for (unsigned i = 0; i < h->picture_count; ++i)
            if (!in_use(&h->pictures[i]) && &h->pictures[i] != h->current)
                return &h->pictures[i];
        if (!first_waiting(h))
            return 0;
        bump(h);
    }
}

/* Reference marking (8.2.5) */

static int32_t max_frame_num(const h264_t *h)
{
    return 1 << h->active_sps->log2_max_frame_num;
}

static void update_wraps(h264_t *h)
{
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p->short_term)
            p->frame_num_wrap = p->frame_num > h->frame_num ? p->frame_num - max_frame_num(h)
                                                            : p->frame_num;
    }
}

static unsigned reference_count(h264_t *h)
{
    unsigned count = 0;
    for (unsigned i = 0; i < h->picture_count; ++i)
        count += h->pictures[i].short_term || h->pictures[i].long_term;
    return count;
}

static void sliding_window(h264_t *h)
{
    unsigned limit = h->active_sps->max_ref_frames ? h->active_sps->max_ref_frames : 1;
    while (reference_count(h) >= limit)
    {
        h264_picture_t *oldest = 0;
        for (unsigned i = 0; i < h->picture_count; ++i)
        {
            h264_picture_t *p = &h->pictures[i];
            if (p->short_term && p != h->current &&
                (!oldest || p->frame_num_wrap < oldest->frame_num_wrap))
                oldest = p;
        }
        if (!oldest)
            break;
        oldest->short_term = false;
    }
}

static h264_picture_t *short_by_pic_num(h264_t *h, int32_t pic_num)
{
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p->short_term && p != h->current && p->frame_num_wrap == pic_num)
            return p;
    }
    return 0;
}

static h264_picture_t *long_by_index(h264_t *h, int32_t index)
{
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p->long_term && p != h->current && p->long_term_index == index)
            return p;
    }
    return 0;
}

static void mark_current(h264_t *h)
{
    h264_picture_t *c = h->current;
    if (h->idr)
    {
        for (unsigned i = 0; i < h->picture_count; ++i)
            if (&h->pictures[i] != c)
                h->pictures[i].short_term = h->pictures[i].long_term = false;
        if (h->long_term_reference)
        {
            c->long_term = true;
            c->long_term_index = 0;
            h->max_long_term_index = 0;
        }
        else
        {
            c->short_term = true;
            h->max_long_term_index = -1;
        }
        return;
    }
    bool current_long = false;
    if (h->adaptive_marking)
    {
        int32_t current_pic_num = h->frame_num;
        for (uint32_t i = 0; i < h->mmco_count; ++i)
        {
            uint32_t a = h->mmco[i].a, b = h->mmco[i].b;
            h264_picture_t *p;
            switch (h->mmco[i].op)
            {
            case 1:
                if ((p = short_by_pic_num(h, current_pic_num - (int32_t)(a + 1))) != 0)
                    p->short_term = false;
                break;
            case 2:
                if ((p = long_by_index(h, (int32_t)a)) != 0)
                    p->long_term = false;
                break;
            case 3:
                if ((p = short_by_pic_num(h, current_pic_num - (int32_t)(a + 1))) != 0)
                {
                    h264_picture_t *old = long_by_index(h, (int32_t)b);
                    if (old && old != p)
                        old->long_term = false;
                    p->short_term = false;
                    p->long_term = true;
                    p->long_term_index = (int32_t)b;
                }
                break;
            case 4:
                h->max_long_term_index = (int32_t)a - 1;
                for (unsigned k = 0; k < h->picture_count; ++k)
                    if (h->pictures[k].long_term &&
                        h->pictures[k].long_term_index > h->max_long_term_index)
                        h->pictures[k].long_term = false;
                break;
            case 5:
                for (unsigned k = 0; k < h->picture_count; ++k)
                    if (&h->pictures[k] != c)
                        h->pictures[k].short_term = h->pictures[k].long_term = false;
                h->max_long_term_index = -1;
                h->mmco5 = true;
                break;
            case 6:
            {
                h264_picture_t *old = long_by_index(h, (int32_t)a);
                if (old)
                    old->long_term = false;
                c->long_term = true;
                c->long_term_index = (int32_t)a;
                current_long = true;
                break;
            }
            default:
                break;
            }
        }
    }
    else
        sliding_window(h);
    if (!current_long)
    {
        c->short_term = true;
        /* Too many references after the operations: the oldest short-term one goes */
        unsigned limit = h->active_sps->max_ref_frames ? h->active_sps->max_ref_frames : 1;
        if (reference_count(h) > limit)
        {
            c->short_term = false;
            sliding_window(h);
            c->short_term = true;
        }
    }
}

/* Picture order count (8.2.1) */

static void picture_order(h264_t *h, h264_bits_t *b, const h264_sps_t *s, int32_t *top,
                          int32_t *bottom, int32_t *frame_num_offset, uint32_t lsb,
                          int32_t delta_bottom, const int32_t delta[2])
{
    (void)b;
    int32_t max = max_frame_num(h);
    if (s->poc_type == 0)
    {
        if (h->idr)
            h->prev_poc_msb = h->prev_poc_lsb = 0;
        int32_t max_lsb = 1 << s->log2_max_poc_lsb, l = (int32_t)lsb, msb;
        if (l < h->prev_poc_lsb && h->prev_poc_lsb - l >= max_lsb / 2)
            msb = h->prev_poc_msb + max_lsb;
        else if (l > h->prev_poc_lsb && l - h->prev_poc_lsb > max_lsb / 2)
            msb = h->prev_poc_msb - max_lsb;
        else
            msb = h->prev_poc_msb;
        *top = msb + l;
        *bottom = *top + delta_bottom;
        if (h->nal_ref_idc)
        {
            h->prev_poc_msb = msb;
            h->prev_poc_lsb = l;
        }
        *frame_num_offset = 0;
        return;
    }
    int32_t offset;
    if (h->idr)
        offset = 0;
    else if (h->prev_frame_num > h->frame_num)
        offset = h->prev_frame_num_offset + max;
    else
        offset = h->prev_frame_num_offset;
    *frame_num_offset = offset;
    if (s->poc_type == 1)
    {
        int32_t absolute = s->ref_frames_in_poc_cycle ? offset + h->frame_num : 0;
        if (!h->nal_ref_idc && absolute > 0)
            --absolute;
        int32_t expected = 0;
        if (absolute > 0)
        {
            int32_t per_cycle = 0;
            for (unsigned i = 0; i < s->ref_frames_in_poc_cycle; ++i)
                per_cycle += s->offset_for_ref_frame[i];
            int32_t cycle = (absolute - 1) / s->ref_frames_in_poc_cycle;
            int32_t in_cycle = (absolute - 1) % s->ref_frames_in_poc_cycle;
            expected = cycle * per_cycle;
            for (int32_t i = 0; i <= in_cycle; ++i)
                expected += s->offset_for_ref_frame[i];
        }
        if (!h->nal_ref_idc)
            expected += s->offset_for_non_ref_pic;
        *top = expected + delta[0];
        *bottom = *top + s->offset_for_top_to_bottom_field + delta[1];
        return;
    }
    int32_t value = h->idr ? 0 : 2 * (offset + h->frame_num) - (h->nal_ref_idc ? 0 : 1);
    *top = *bottom = value;
}

/* Reference lists (8.2.4) */

h264_picture_t *h264_list_entry(h264_t *h, int list, int index)
{
    return index >= 0 && (unsigned)index < h->ref_count[list] ? h->lists[list][index] : 0;
}

static unsigned initial_lists(h264_t *h, unsigned *count1)
{
    h264_picture_t *shorts[H264_PICTURE_LIMIT], *longs[H264_PICTURE_LIMIT];
    unsigned short_count = 0, long_count = 0;
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p == h->current)
            continue;
        if (p->short_term)
            shorts[short_count++] = p;
        else if (p->long_term)
            longs[long_count++] = p;
    }
    /* Long-term ones by their index, ascending */
    for (unsigned i = 1; i < long_count; ++i)
        for (unsigned j = i; j > 0 && longs[j]->long_term_index < longs[j - 1]->long_term_index; --j)
        {
            h264_picture_t *t = longs[j];
            longs[j] = longs[j - 1];
            longs[j - 1] = t;
        }
    unsigned n = 0;
    if (h->slice_type == SLICE_P)
    {
        /* Short-term by PicNum, descending */
        for (unsigned i = 1; i < short_count; ++i)
            for (unsigned j = i; j > 0 && shorts[j]->frame_num_wrap > shorts[j - 1]->frame_num_wrap; --j)
            {
                h264_picture_t *t = shorts[j];
                shorts[j] = shorts[j - 1];
                shorts[j - 1] = t;
            }
        for (unsigned i = 0; i < short_count; ++i)
            h->lists[0][n++] = shorts[i];
        for (unsigned i = 0; i < long_count; ++i)
            h->lists[0][n++] = longs[i];
        *count1 = 0;
        return n;
    }
    /* B: by POC, before the current one descending, then after it ascending */
    for (unsigned i = 1; i < short_count; ++i)
        for (unsigned j = i; j > 0 && shorts[j]->poc < shorts[j - 1]->poc; --j)
        {
            h264_picture_t *t = shorts[j];
            shorts[j] = shorts[j - 1];
            shorts[j - 1] = t;
        }
    int32_t poc = h->current->poc;
    unsigned n1 = 0;
    for (unsigned i = short_count; i-- > 0;)
        if (shorts[i]->poc <= poc)
            h->lists[0][n++] = shorts[i];
    for (unsigned i = 0; i < short_count; ++i)
        if (shorts[i]->poc > poc)
            h->lists[0][n++] = shorts[i];
    for (unsigned i = 0; i < short_count; ++i)
        if (shorts[i]->poc > poc)
            h->lists[1][n1++] = shorts[i];
    for (unsigned i = short_count; i-- > 0;)
        if (shorts[i]->poc <= poc)
            h->lists[1][n1++] = shorts[i];
    for (unsigned i = 0; i < long_count; ++i)
    {
        h->lists[0][n++] = longs[i];
        h->lists[1][n1++] = longs[i];
    }
    if (n1 > 1 && n1 == n)
    {
        bool same = true;
        for (unsigned i = 0; i < n && same; ++i)
            same = h->lists[0][i] == h->lists[1][i];
        if (same)
        {
            h264_picture_t *t = h->lists[1][0];
            h->lists[1][0] = h->lists[1][1];
            h->lists[1][1] = t;
        }
    }
    *count1 = n1;
    return n;
}

static int32_t modify_list(h264_t *h, h264_bits_t *b, int list, unsigned initial)
{
    unsigned count = h->ref_count[list];
    /* Entries past the initial ones repeat the last, as the lists are filled in 8.2.4.2 */
    for (unsigned i = initial; i < count; ++i)
        h->lists[list][i] = initial ? h->lists[list][initial - 1] : 0;
    if (!h264_bit(b))
        return H264_OK;
    int32_t max = max_frame_num(h), pred = h->frame_num;
    for (unsigned index = 0;; ++index)
    {
        uint32_t idc = h264_ue(b);
        if (idc == 3)
            break;
        if (idc > 3 || index >= count)
            return H264_DAMAGED;
        h264_picture_t *p = 0;
        if (idc < 2)
        {
            uint32_t diff = h264_ue(b) + 1;
            if (diff > (uint32_t)max)
                return H264_DAMAGED;
            pred = idc == 0 ? pred - (int32_t)diff : pred + (int32_t)diff;
            if (pred < 0)
                pred += max;
            if (pred >= max)
                pred -= max;
            int32_t pic_num = pred > h->frame_num ? pred - max : pred;
            p = short_by_pic_num(h, pic_num);
        }
        else
            p = long_by_index(h, (int32_t)h264_ue(b));
        if (!p)
        {
            h->damaged = true;
            continue;
        }
        /* p goes to index; later copies of it move up */
        for (unsigned i = count; i > index; --i)
            h->lists[list][i] = h->lists[list][i - 1];
        h->lists[list][index] = p;
        unsigned to = index + 1;
        for (unsigned from = index + 1; from <= count; ++from)
            if (h->lists[list][from] != p)
                h->lists[list][to++] = h->lists[list][from];
    }
    return H264_OK;
}

static int32_t read_weights(h264_t *h, h264_bits_t *b)
{
    h->luma_log2_denom = (uint8_t)h264_ue(b);
    h->chroma_log2_denom = (uint8_t)h264_ue(b);
    if (h->luma_log2_denom > 7 || h->chroma_log2_denom > 7)
        return H264_DAMAGED;
    for (int list = 0; list < (h->slice_type == SLICE_B ? 2 : 1); ++list)
        for (unsigned i = 0; i < h->ref_count[list]; ++i)
        {
            h264_weight_t *w = &h->weights[list][i];
            w->luma = h264_bit(b);
            w->luma_weight = (int16_t)(1 << h->luma_log2_denom);
            w->luma_offset = 0;
            if (w->luma)
            {
                w->luma_weight = (int16_t)(int8_t)h264_se(b); /* -128..127 (7.4.3.2) */
                w->luma_offset = (int8_t)h264_se(b);
            }
            w->chroma = h264_bit(b);
            for (int c = 0; c < 2; ++c)
            {
                w->chroma_weight[c] = (int16_t)(1 << h->chroma_log2_denom);
                w->chroma_offset[c] = 0;
                if (w->chroma)
                {
                    w->chroma_weight[c] = (int16_t)(int8_t)h264_se(b);
                    w->chroma_offset[c] = (int8_t)h264_se(b);
                }
            }
        }
    return H264_OK;
}

static int32_t clip(int32_t low, int32_t high, int32_t value)
{
    return value < low ? low : value > high ? high : value;
}

/* Implicit weights of bi-prediction (8.4.2.3.1) */
static void implicit_weights(h264_t *h)
{
    for (unsigned i = 0; i < h->ref_count[0]; ++i)
        for (unsigned j = 0; j < h->ref_count[1]; ++j)
        {
            h264_picture_t *p0 = h->lists[0][i], *p1 = h->lists[1][j];
            int32_t w = 32;
            if (p0 && p1 && !p0->long_term && !p1->long_term)
            {
                int32_t td = clip(-128, 127, p1->poc - p0->poc);
                if (td)
                {
                    int32_t tb = clip(-128, 127, h->current->poc - p0->poc);
                    int32_t tx = (16384 + (td < 0 ? -td : td) / 2) / td;
                    int32_t scale = clip(-1024, 1023, (tb * tx + 32) >> 6);
                    if ((scale >> 2) >= -64 && (scale >> 2) <= 128)
                        w = scale >> 2;
                }
            }
            h->implicit[i][j] = (int16_t)w;
        }
}

/* Gaps in frame_num (8.2.5.2): pictures that do not exist fill the window */
static void fill_gap(h264_t *h, int32_t frame_num)
{
    int32_t max = max_frame_num(h);
    int32_t missing = (h->prev_ref_frame_num + 1) % max;
    unsigned guard = 0;
    while (missing != frame_num && guard++ < 64)
    {
        h264_picture_t *p = free_picture(h);
        if (!p)
            return;
        h264_picture_t *saved = h->current;
        h->current = p;
        h->frame_num = missing;
        update_wraps(h);
        sliding_window(h);
        p->short_term = true;
        p->long_term = false;
        p->exists = false;
        p->frame_num = p->frame_num_wrap = missing;
        p->poc = p->top_poc = p->bottom_poc = 0;
        p->uid = ++h->next_uid ? h->next_uid : ++h->next_uid;
        /* what was lost looks like the picture before it, not black */
        h264_conceal(h, 0, 0, (int)h->width, (int)h->height);
        clear(p->intra, h->mb_count);
        for (int l = 0; l < 2; ++l)
            for (uint32_t i = 0; i < h->mb_count * 16; ++i)
            {
                p->ref[l][i] = -1;
                p->mv[l][i][0] = p->mv[l][i][1] = 0;
            }
        h->current = saved;
        h->prev_ref_frame_num = missing;
        h->prev_frame_num = missing;
        missing = (missing + 1) % max;
    }
}

/* The newest picture other than the current one that holds a decoded picture */
static h264_picture_t *conceal_source(h264_t *h)
{
    h264_picture_t *best = 0;
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        if (p != h->current && p->exists && p->uid && in_use(p) && (!best || p->uid > best->uid))
            best = p;
    }
    return best;
}

void h264_conceal(h264_t *h, int x, int y, int w, int height)
{
    h264_picture_t *c = h->current, *from = conceal_source(h);
    if (!c)
        return;
    for (int plane = 0; plane < 3; ++plane)
    {
        int shift = plane ? 1 : 0;
        int stride = (int)h->width >> shift;
        int px = x >> shift, py = y >> shift, pw = w >> shift, ph = height >> shift;
        for (int row = 0; row < ph; ++row)
        {
            uint8_t *to = c->planes[plane] + (py + row) * stride + px;
            if (from)
                copy(to, from->planes[plane] + (py + row) * stride + px, (uint32_t)pw);
            else
                for (int i = 0; i < pw; ++i)
                    to[i] = 128;
        }
    }
}

/* Macroblocks no slice decoded (a slice was lost or damaged): concealed, and without motion
   for the pictures that use this one */
static void conceal_missing(h264_t *h)
{
    h264_picture_t *c = h->current;
    uint32_t row = h->mb_width * 4u;
    for (uint32_t index = 0; index < h->mb_count; ++index)
    {
        if (h->mbs[index].slice >= 0)
            continue;
        int mb_x = (int)(index % h->mb_width), mb_y = (int)(index / h->mb_width);
        h264_conceal(h, mb_x * 16, mb_y * 16, 16, 16);
        c->intra[index] = 1;
        for (int l = 0; l < 2; ++l)
            for (int by = 0; by < 4; ++by)
                for (int bx = 0; bx < 4; ++bx)
                {
                    uint32_t at = (uint32_t)(mb_y * 4 + by) * row + (uint32_t)(mb_x * 4 + bx);
                    c->ref[l][at] = -1;
                    c->mv[l][at][0] = c->mv[l][at][1] = 0;
                }
    }
}

/* The end of a picture: deblocking, marking and the queue for output */
static void finish_picture(h264_t *h)
{
    h264_picture_t *c = h->current;
    if (!c)
        return;
    if (h->mbs_decoded < h->mb_count)
        conceal_missing(h);
    h264_deblock(h);
    if (h->reference)
        mark_current(h);
    if (h->mmco5)
    {
        int32_t least = c->top_poc < c->bottom_poc ? c->top_poc : c->bottom_poc;
        c->top_poc -= least;
        c->bottom_poc -= least;
        c->poc = 0;
        h->prev_poc_msb = 0;
        h->prev_poc_lsb = c->top_poc;
        h->prev_frame_num_offset = 0;
        h->prev_frame_num = 0;
    }
    if (h->reference)
        h->prev_ref_frame_num = h->mmco5 ? 0 : h->frame_num;
    if (h->mmco5)
        c->frame_num = c->frame_num_wrap = 0;
    c->waiting = true;
    while (waiting_count(h) > h->reorder_frames)
        bump(h);
    h->current = 0;
}

static void release_shown(h264_t *h)
{
    if (h->shown)
    {
        h->shown->held = false;
        h->shown = 0;
    }
}

/* Slices (7.3.3) */

static int32_t read_slice(h264_t *h, h264_bits_t *b, unsigned nal_type, unsigned ref_idc,
                          uint32_t tag)
{
    uint32_t first_mb = h264_ue(b), type = h264_ue(b), pps_id = h264_ue(b);
    if (type > 9 || pps_id >= H264_PPS_LIMIT || !h->pps_list[pps_id].present ||
        !h->sps_list[h->pps_list[pps_id].sps].present)
        return H264_DAMAGED;
    type %= 5;
    if (type > 2)
        return H264_UNSUPPORTED; /* SP and SI */
    const h264_pps_t *pps = &h->pps_list[pps_id];
    const h264_sps_t *sps = &h->sps_list[pps->sps];
    int32_t frame_num = (int32_t)h264_bits(b, sps->log2_max_frame_num);
    bool idr = nal_type == 5;
    /* A new picture starts with macroblock 0 */
    if (first_mb == 0 && h->current)
        finish_picture(h);
    if (!h->current)
    {
        if (first_mb != 0)
            return H264_DAMAGED; /* the start of this picture was lost */
        if (h->active_sps != sps || h->sps_renewed || !h->mbs)
        {
            int32_t error = size_pictures(h, sps);
            if (error)
                return error;
            h->active_sps = sps;
            h->sps_renewed = false;
        }
        if (!idr && !h->have_previous)
            return H264_DAMAGED; /* no IDR picture yet */
        h->idr = idr;
        h->nal_ref_idc = (uint8_t)ref_idc;
        h->reference = ref_idc != 0;
        h->frame_num = frame_num;
        if (!idr && frame_num != h->prev_ref_frame_num &&
            frame_num != (h->prev_ref_frame_num + 1) % max_frame_num(h))
            fill_gap(h, frame_num);
        h->frame_num = frame_num;
        h264_picture_t *p = free_picture(h);
        if (!p)
            return H264_DAMAGED;
        h->current = p;
        p->short_term = p->long_term = p->waiting = p->held = false;
        p->exists = true;
        p->frame_num = p->frame_num_wrap = frame_num;
        p->tag = tag;
        p->uid = ++h->next_uid ? h->next_uid : ++h->next_uid;
        h->mmco5 = false;
        h->damaged = false;
        h->slice_count = 0;
        h->mbs_decoded = 0;
        for (uint32_t i = 0; i < h->mb_count; ++i)
            h->mbs[i].slice = -1;
    }
    else if (frame_num != h->frame_num || idr != h->idr)
        return H264_DAMAGED;
    h->pps = pps;
    h->slice_type = type == 0 ? SLICE_P : type == 1 ? SLICE_B : SLICE_I;
    h->first_mb = (int32_t)first_mb;
    if (first_mb >= h->mb_count)
        return H264_DAMAGED;
    uint32_t idr_id = idr ? h264_ue(b) : 0;
    (void)idr_id;
    uint32_t lsb = 0;
    int32_t delta_bottom = 0, delta[2] = {0, 0};
    if (sps->poc_type == 0)
    {
        lsb = h264_bits(b, sps->log2_max_poc_lsb);
        if (pps->bottom_field_poc)
            delta_bottom = h264_se(b);
    }
    if (sps->poc_type == 1 && !sps->delta_pic_order_always_zero)
    {
        delta[0] = h264_se(b);
        if (pps->bottom_field_poc)
            delta[1] = h264_se(b);
    }
    if (pps->redundant_pic_cnt && h264_ue(b) != 0)
        return H264_OK; /* redundant pictures are skipped */
    if (h->slice_count == 0)
    {
        int32_t top, bottom, offset;
        picture_order(h, b, sps, &top, &bottom, &offset, lsb, delta_bottom, delta);
        h->current->top_poc = top;
        h->current->bottom_poc = bottom;
        h->current->poc = top < bottom ? top : bottom;
        h->prev_frame_num_offset = offset;
        h->prev_frame_num = frame_num;
        h->have_previous = true;
        /* Before an IDR picture every earlier one is shown */
        if (idr)
            while (first_waiting(h))
                bump(h);
        update_wraps(h);
    }
    h->direct_spatial = h->slice_type == SLICE_B ? h264_bit(b) : false;
    h->ref_count[0] = h->ref_count[1] = 0;
    if (h->slice_type != SLICE_I)
    {
        h->ref_count[0] = pps->ref_count[0];
        h->ref_count[1] = h->slice_type == SLICE_B ? pps->ref_count[1] : 0;
        if (h264_bit(b))
        {
            uint32_t l0 = h264_ue(b) + 1, l1 = h->slice_type == SLICE_B ? h264_ue(b) + 1 : 0;
            if (l0 > 32 || l1 > 32)
                return H264_DAMAGED;
            h->ref_count[0] = l0;
            h->ref_count[1] = l1;
        }
        unsigned count1 = 0;
        unsigned count0 = initial_lists(h, &count1);
        int32_t error = modify_list(h, b, 0, count0 < h->ref_count[0] ? count0 : h->ref_count[0]);
        if (!error && h->slice_type == SLICE_B)
            error = modify_list(h, b, 1, count1 < h->ref_count[1] ? count1 : h->ref_count[1]);
        if (error)
            return error;
        for (int l = 0; l < 2; ++l)
            for (unsigned i = 0; i < h->ref_count[l]; ++i)
                if (!h->lists[l][i])
                {
                    /* Missing references: take any picture so that decoding goes on */
                    h->damaged = true;
                    h->lists[l][i] = count0 ? h->lists[0][0] : 0;
                    if (!h->lists[l][i])
                        return H264_DAMAGED;
                }
    }
    h->weight_mode = 0;
    if ((pps->weighted_pred && h->slice_type == SLICE_P) ||
        (pps->weighted_bipred == 1 && h->slice_type == SLICE_B))
    {
        int32_t error = read_weights(h, b);
        if (error)
            return error;
        h->weight_mode = 1;
    }
    else if (pps->weighted_bipred == 2 && h->slice_type == SLICE_B)
    {
        h->weight_mode = 2;
        implicit_weights(h);
    }
    if (ref_idc)
    {
        if (idr)
        {
            h264_bit(b); /* no_output_of_prior_pics_flag */
            h->long_term_reference = h264_bit(b);
            h->adaptive_marking = false;
        }
        else if ((h->adaptive_marking = h264_bit(b)) != 0)
        {
            h->mmco_count = 0;
            for (;;)
            {
                uint32_t op = h264_ue(b);
                if (op == 0)
                    break;
                if (op > 6 || h->mmco_count >= 66)
                    return H264_DAMAGED;
                uint32_t a = 0, c = 0;
                if (op == 1 || op == 3)
                    a = h264_ue(b);
                if (op == 2)
                    a = h264_ue(b);
                if (op == 3 || op == 6)
                    c = h264_ue(b);
                if (op == 6)
                    a = c;
                if (op == 4)
                    a = h264_ue(b);
                h->mmco[h->mmco_count].op = (uint8_t)op;
                h->mmco[h->mmco_count].a = a;
                h->mmco[h->mmco_count].b = c;
                ++h->mmco_count;
            }
        }
    }
    h->cabac_init_idc = 0;
    if (pps->cabac && h->slice_type != SLICE_I)
    {
        uint32_t idc = h264_ue(b);
        if (idc > 2)
            return H264_DAMAGED;
        h->cabac_init_idc = (uint8_t)idc;
    }
    int32_t qp = pps->init_qp + h264_se(b);
    if (qp < 0 || qp > 51)
        return H264_DAMAGED;
    h->qp = qp;
    h->slice_info.filter = 0;
    h->slice_info.alpha = h->slice_info.beta = 0;
    h->slice_info.chroma_qp_offset = pps->chroma_qp_offset[0];
    if (pps->deblocking_control)
    {
        uint32_t filter = h264_ue(b);
        if (filter > 2)
            return H264_DAMAGED;
        h->slice_info.filter = (uint8_t)filter;
        if (filter != 1)
        {
            int32_t alpha = h264_se(b) * 2, beta = h264_se(b) * 2;
            if (alpha < -12 || alpha > 12 || beta < -12 || beta > 12)
                return H264_DAMAGED;
            h->slice_info.alpha = (int8_t)alpha;
            h->slice_info.beta = (int8_t)beta;
        }
    }
    if (b->at > b->size * 8)
        return H264_DAMAGED;
    /* The slice's deblocking values, by its number */
    if ((uint32_t)h->slice_count >= h->slice_info_capacity)
    {
        uint32_t more = h->slice_info_capacity * 2 + 16;
        h264_slice_info_t *grown = heap_resize(h->slice_infos, more * (uint32_t)sizeof(*grown));
        if (!grown)
            return H264_NO_MEMORY;
        h->slice_infos = grown;
        h->slice_info_capacity = more;
    }
    h->slice_infos[h->slice_count] = h->slice_info;
    h->bits = *b;
    int32_t result = h264_decode_slice_data(h);
    ++h->slice_count;
    return result;
}

/* NAL units (7.3.1) */

int32_t h264_nal(h264_t *h, const uint8_t *nal, uint32_t size, uint32_t tag)
{
    release_shown(h);
    if (size < 1 || (nal[0] & 0x80))
        return H264_DAMAGED;
    unsigned type = nal[0] & 31, ref_idc = nal[0] >> 5 & 3;
    if (type != 1 && type != 5 && type != 7 && type != 8)
    {
        if (type == 11 && h->current)
            finish_picture(h); /* end of stream */
        return H264_OK;
    }
    /* Without the emulation prevention bytes */
    if (size > h->rbsp_capacity)
    {
        uint8_t *grown = heap_resize(h->rbsp, size + 64);
        if (!grown)
            return H264_NO_MEMORY;
        h->rbsp = grown;
        h->rbsp_capacity = size + 64;
    }
    uint32_t length = 0, zeros = 0;
    for (uint32_t i = 1; i < size; ++i)
    {
        if (zeros >= 2 && nal[i] == 3)
        {
            zeros = 0;
            continue;
        }
        zeros = nal[i] ? 0 : zeros + 1;
        h->rbsp[length++] = nal[i];
    }
    for (uint32_t i = length; i < length + 8 && i < h->rbsp_capacity; ++i)
        h->rbsp[i] = 0;
    h264_bits_t b = {h->rbsp, length, 0};
    if (type == 7)
        return read_sps(h, &b);
    if (type == 8)
        return read_pps(h, &b);
    return read_slice(h, &b, type, ref_idc, tag);
}

int32_t h264_sample(h264_t *h, const uint8_t *data, uint32_t size, uint32_t length_size,
                    uint32_t tag)
{
    int32_t result = H264_OK;
    if (length_size < 1 || length_size > 4)
        return H264_DAMAGED;
    uint32_t at = 0;
    while (at + length_size <= size)
    {
        uint32_t length = 0;
        for (uint32_t i = 0; i < length_size; ++i)
            length = length << 8 | data[at + i];
        at += length_size;
        if (length > size - at)
            return H264_DAMAGED;
        int32_t error = h264_nal(h, data + at, length, tag);
        if (error && (!result || error < result))
            result = error;
        at += length;
    }
    /* A sample holds one whole picture */
    if (h->current && h->mbs_decoded >= h->mb_count)
        finish_picture(h);
    return result;
}

int32_t h264_avcc(h264_t *h, const uint8_t *record, uint32_t size, uint32_t *length_size)
{
    if (size < 7 || record[0] != 1)
        return H264_DAMAGED;
    *length_size = (record[4] & 3) + 1u;
    uint32_t at = 5;
    for (int kind = 0; kind < 2; ++kind)
    {
        if (at >= size)
            return H264_DAMAGED;
        unsigned count = kind == 0 ? record[at] & 31 : record[at];
        ++at;
        for (unsigned i = 0; i < count; ++i)
        {
            if (at + 2 > size)
                return H264_DAMAGED;
            uint32_t length = (uint32_t)record[at] << 8 | record[at + 1];
            at += 2;
            if (length > size - at)
                return H264_DAMAGED;
            int32_t error = h264_nal(h, record + at, length, 0);
            if (error)
                return error;
            at += length;
        }
    }
    return H264_OK;
}

h264_t *h264_open(uint32_t pixel_limit)
{
    h264_t *h = heap_alloc(sizeof(h264_t));
    if (!h)
        return 0;
    clear(h, sizeof(*h));
    h->pixel_limit = pixel_limit;
    h->max_long_term_index = -1;
    return h;
}

void h264_close(h264_t *h)
{
    if (!h)
        return;
    free_pictures(h);
    heap_free(h->rbsp);
    heap_free(h->slice_infos);
    heap_free(h);
}

bool h264_next(h264_t *h, h264_frame_t *frame)
{
    release_shown(h);
    h264_picture_t *p = h->ready[0];
    if (!p)
        return false;
    for (unsigned i = 0; i + 1 < READY_LIMIT; ++i)
        h->ready[i] = h->ready[i + 1];
    h->ready[READY_LIMIT - 1] = 0;
    h->shown = p;
    const h264_sps_t *s = h->active_sps;
    frame->width = h->width - s->crop_left - s->crop_right;
    frame->height = h->height - s->crop_top - s->crop_bottom;
    frame->stride_y = h->width;
    frame->stride_c = h->width / 2;
    frame->y = p->planes[0] + s->crop_top * h->width + s->crop_left;
    frame->u = p->planes[1] + (s->crop_top / 2) * (h->width / 2) + s->crop_left / 2;
    frame->v = p->planes[2] + (s->crop_top / 2) * (h->width / 2) + s->crop_left / 2;
    frame->tag = p->tag;
    return true;
}

void h264_flush(h264_t *h)
{
    release_shown(h);
    if (h->current)
        finish_picture(h);
    while (first_waiting(h))
        bump(h);
}

void h264_reset(h264_t *h)
{
    release_shown(h);
    for (unsigned i = 0; i < h->picture_count; ++i)
    {
        h264_picture_t *p = &h->pictures[i];
        p->short_term = p->long_term = p->waiting = p->held = false;
    }
    for (unsigned i = 0; i < READY_LIMIT; ++i)
        h->ready[i] = 0;
    h->current = 0;
    h->have_previous = false;
    h->max_long_term_index = -1;
}

/* For the other parts */
void h264_copy(void *target, const void *source, uint32_t size);
void h264_copy(void *target, const void *source, uint32_t size)
{
    copy(target, source, size);
}
