#ifndef SYTEM_LIB_H264_INTERNAL_H
#define SYTEM_LIB_H264_INTERNAL_H
#include "lib/h264.h"

/* The parts of the H.264 decoder: h264.c reads NAL units, parameter sets and slice headers
   and keeps the reference pictures; h264_mb.c reads macroblocks with CABAC or CAVLC and
   predicts motion vectors; h264_pred.c makes the samples and filters the edges. Numbers in
   comments are clauses of ITU-T H.264. */

#define H264_CONTEXTS 460
#define H264_SPS_LIMIT 32
#define H264_PPS_LIMIT 256
#define H264_REF_LIMIT 16 /* reference pictures */
#define H264_LIST_LIMIT 32 /* entries of a reference list */
#define H264_PICTURE_LIMIT (H264_REF_LIMIT + 3)

extern const int8_t h264_cabac_init[H264_CONTEXTS][4][2];
extern const uint8_t h264_range_lps[64][4];
extern const uint8_t h264_next_state[64][2];
extern const uint8_t h264_coeff_token[5][17][4][2];
extern const uint8_t h264_total_zeros[16][16][2];
extern const uint8_t h264_total_zeros_dc[4][4][2];
extern const uint8_t h264_run_before[8][15][2];
extern const uint8_t h264_intra_cbp[48];
extern const uint8_t h264_inter_cbp[48];

typedef struct
{
    const uint8_t *data;
    uint32_t size; /* bytes */
    uint32_t at;   /* bits read */
} h264_bits_t;

uint32_t h264_bits(h264_bits_t *b, unsigned count); /* count <= 25 */
uint32_t h264_bit(h264_bits_t *b);
uint32_t h264_ue(h264_bits_t *b);
int32_t h264_se(h264_bits_t *b);
bool h264_more_data(const h264_bits_t *b); /* more than the trailing bits */

typedef struct
{
    bool present;
    uint8_t profile, level, id;
    uint8_t chroma_format;
    uint8_t log2_max_frame_num, poc_type, log2_max_poc_lsb;
    bool delta_pic_order_always_zero;
    int32_t offset_for_non_ref_pic, offset_for_top_to_bottom_field;
    uint8_t ref_frames_in_poc_cycle;
    int32_t offset_for_ref_frame[256];
    uint8_t max_ref_frames;
    bool gaps_allowed;
    uint16_t mb_width, mb_height;
    bool direct_8x8_inference;
    uint16_t crop_left, crop_right, crop_top, crop_bottom; /* in luma samples */
    bool reorder_known;
    uint8_t reorder_frames, dpb_frames;
} h264_sps_t;

typedef struct
{
    bool present;
    uint8_t sps;
    bool cabac;
    bool bottom_field_poc;
    uint8_t ref_count[2];
    bool weighted_pred;
    uint8_t weighted_bipred;
    int8_t init_qp;
    int8_t chroma_qp_offset[2];
    bool deblocking_control, constrained_intra, redundant_pic_cnt;
} h264_pps_t;

typedef struct h264_picture h264_picture_t;
struct h264_picture
{
    uint8_t *planes[3];
    uint32_t uid; /* tells pictures apart in motion data; never 0 */
    int32_t poc, top_poc, bottom_poc;
    int32_t frame_num, frame_num_wrap, long_term_index;
    bool short_term, long_term, waiting, held, exists;
    uint32_t tag;
    /* Motion of every 4x4 block for direct prediction and deblocking */
    int16_t (*mv[2])[2];
    int8_t *ref[2];
    uint32_t *ref_uid[2];
    int32_t *ref_poc[2];
    bool *ref_long[2];
    uint8_t *intra; /* per macroblock */
};

typedef struct
{
    /* weights in 16 bits: the default 1 << 7 of a log2 denominator of 7 is 128 */
    int16_t luma_weight, chroma_weight[2];
    int8_t luma_offset, chroma_offset[2];
    bool luma, chroma; /* explicit weights given */
} h264_weight_t;

/* What the slices of a picture keep for deblocking */
typedef struct
{
    uint8_t filter; /* disable_deblocking_filter_idc */
    int8_t alpha, beta;
    int8_t chroma_qp_offset;
} h264_slice_info_t;

/* Per macroblock of the picture being decoded */
typedef struct
{
    int16_t slice; /* -1 until decoded */
    uint8_t kind;  /* MB_* */
    uint8_t cbp;   /* luma bits 0-3, chroma value in bits 4-5 */
    int8_t qp;
    uint8_t chroma_mode;
    bool skip, direct16; /* B_Skip and B_Direct_16x16 count as direct16 */
    int8_t modes[16];   /* intra 4x4 prediction modes */
    uint32_t cbf;       /* coded blocks: luma 0-15, Cb AC 16-19, Cr AC 20-23, DC 24-26 */
    uint8_t coeffs[16 + 8]; /* coefficient counts of the 4x4 blocks for CAVLC */
    int16_t mvd[2][16][2];
    bool direct8[4];
    bool qp_delta_nonzero;
} h264_mb_t;

enum
{
    MB_INTER,
    MB_I4x4,
    MB_I16x16,
    MB_PCM
};

enum
{
    SLICE_P = 0,
    SLICE_B = 1,
    SLICE_I = 2
};

typedef struct
{
    const uint8_t *data;
    uint32_t size, at; /* bit position of the next bit to read */
    uint32_t range, offset;
    uint8_t states[H264_CONTEXTS]; /* pStateIdx * 2 + valMPS */
} h264_cabac_t;

struct h264
{
    uint32_t pixel_limit;
    h264_sps_t sps_list[H264_SPS_LIMIT];
    h264_pps_t pps_list[H264_PPS_LIMIT];
    const h264_sps_t *active_sps;
    bool sps_renewed; /* its set came again, perhaps changed: checked at the next picture */
    uint8_t *rbsp;
    uint32_t rbsp_capacity;

    /* Picture size and buffers */
    uint16_t mb_width, mb_height;
    uint32_t mb_count, width, height;
    h264_picture_t pictures[H264_PICTURE_LIMIT];
    unsigned picture_count;
    uint32_t next_uid;
    h264_mb_t *mbs;
    h264_slice_info_t *slice_infos;
    uint32_t slice_info_capacity;
    unsigned dpb_frames, reorder_frames;

    /* The picture being decoded */
    h264_picture_t *current;
    bool idr, reference, mmco5, damaged;
    uint8_t nal_ref_idc;
    int32_t slice_count;
    uint32_t mbs_decoded;

    /* Order counting (8.2.1) */
    int32_t prev_poc_msb, prev_poc_lsb, prev_frame_num_offset, prev_frame_num;
    int32_t prev_ref_frame_num;
    bool have_previous;
    int32_t max_long_term_index; /* -1: none */

    /* The slice being decoded */
    const h264_pps_t *pps;
    int slice_type;
    int32_t frame_num, first_mb;
    bool direct_spatial;
    unsigned ref_count[2];
    h264_picture_t *lists[2][H264_LIST_LIMIT + 1];
    h264_weight_t weights[2][H264_LIST_LIMIT];
    uint8_t luma_log2_denom, chroma_log2_denom;
    int weight_mode; /* 0 default, 1 explicit, 2 implicit */
    int16_t implicit[H264_LIST_LIMIT][H264_LIST_LIMIT]; /* w1 of implicit bi-prediction; w0 = 64 - w1 */
    bool long_term_reference, adaptive_marking;
    uint32_t mmco_count;
    struct
    {
        uint8_t op;
        uint32_t a, b;
    } mmco[66];
    uint8_t cabac_init_idc;
    int32_t qp;
    h264_slice_info_t slice_info;
    h264_cabac_t cabac;
    h264_bits_t bits; /* for CAVLC and headers */
    int32_t prev_qp_delta;
    int32_t last_mb; /* the macroblock decoded last in the slice, -1 at its start */

    /* Output: pictures ready to show, in order */
    h264_picture_t *shown;
    h264_picture_t *ready[H264_PICTURE_LIMIT];
};

/* h264.c */
h264_picture_t *h264_list_entry(h264_t *h, int list, int index);

/* h264_mb.c */
int32_t h264_decode_slice_data(h264_t *h);

/* h264_pred.c: one macroblock from its parsed values */
typedef struct
{
    int16_t coeffs[16][16]; /* luma 4x4 blocks in decoding order, raster within the block */
    int16_t chroma[2][4][16];
    int16_t dc[16], chroma_dc[2][4];
    int16_t mv[2][16][2]; /* per 4x4 in raster order */
    uint8_t pcm[384];
} h264_mb_data_t;

void h264_predict_intra4x4(h264_t *h, int mb_x, int mb_y, int block, int mode, const int16_t *coeffs,
                           bool coded);
void h264_reconstruct(h264_t *h, int mb_index, h264_mb_data_t *data);
void h264_deblock(h264_t *h);
/* Error concealment: a part of the current picture that cannot be decoded (a lost reference
   or slice) is copied from the newest other picture, or made grey without one. */
void h264_conceal(h264_t *h, int x, int y, int w, int height);

#endif
