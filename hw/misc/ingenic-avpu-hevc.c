/*
 * Ingenic AVPU and RADIX: H.265 slice data
 *
 * For H.265 libimp writes the parameter sets and the slice segment header
 * itself, after the encode, and the encoder writes only the slice data:
 * CABAC, from the byte after the header, ended by the stop bit, emulation
 * prevented by the AVPU and raw from the T30's RADIX. libimp's streams are
 * Main profile with coding blocks down to 8 and transform blocks of 4 to
 * 32; what else they fix, IngenicAvpuHevcSyntax, differs by encoder. The
 * AVPU's have CTBs of 32, the default scaling lists (flat ones if entry word
 * 9 says), transform skip where the entry says (libimp's eEncTools bit 7:
 * on for the T31's and T40's channels, off for their YUV encoder and for
 * the T41's) and cabac_init_flag in P slices, which take the contexts of
 * initType 2; the RADIX's have CTBs of 64, flat lists, quantization groups
 * of 16x16 and SAO for luma.
 *
 * This codes every coding block at the QP the caller picks for its CTB
 * (ingenic-avpu.c): 32x32, or 16x16 and 8x8 where the picture's edge cuts a
 * CTB (and in an I picture where the levels of a block are many), each one
 * transform block; a CTB of 64 splits once. An intra block is
 * predicted vertically, horizontally or DC, the chroma as the luma; 8x8
 * blocks are DC only, which keeps every scan the diagonal one. In a P
 * picture a block is either that, skipped (a copy of the channel's last
 * picture) or merged with it, no vector, with the residual transformed and
 * quantized: libimp's P slices refer to the picture before, alone. That
 * picture is kept deblocked, as the decoder has it; where SAO is on, every
 * CTB leaves it off.
 *
 * Mode decisions and reconstruction read only the picture, so rows of CTBs
 * make them on helper threads, a row behind the row above. What alone knows
 * the contexts the skip decisions are made with is the entropy coder: it
 * takes each block's candidate in order on the calling thread, and makes it
 * again where a thread's guess of the neighbours was wrong. The stream is
 * what one thread writes, byte for byte, at any thread count. A P picture
 * that searches for motion (h265_search) decides every block by the bits
 * the coder's contexts make of it, so the calling thread decides it all in
 * order; the other threads code the rows ahead of it by a guess of those,
 * and leave it what they found out on the way: see hevc_spec_row().
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/misc/ingenic-gcc-o3.h"
#include <math.h>
#include "qemu/atomic.h"
#include "qemu/host-utils.h"
#include "qemu/thread.h"
#include "qemu/processor.h"
#include "hw/misc/ingenic-avpu.h"
#include "migration/qemu-file-types.h"
#ifdef CONFIG_AVX2_OPT
#include <immintrin.h>
#include "host/cpuinfo.h"
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#define LOG2_MIN_CB     3
#define LOG2_MAX_CB     5       /* the largest transform block */

enum { MODE_PLANAR = 0, MODE_DC = 1, MODE_HOR = 10, MODE_VER = 26 };

/* Context variables, in the order of ctx_init's rows */
enum {
    CTX_SPLIT_CU = 0,       /* 3 */
    CTX_SKIP = 3,           /* 3 */
    CTX_PRED_MODE = 6,
    CTX_PART_MODE = 7,      /* bin 0 */
    CTX_PREV_INTRA = 8,
    CTX_CHROMA_MODE = 9,
    CTX_SPLIT_TU = 10,      /* 3 */
    CTX_CBF_LUMA = 13,      /* 2 */
    CTX_CBF_CHROMA = 15,    /* 4, cb and cr */
    CTX_QP_DELTA = 19,      /* 2 */
    CTX_LAST_X = 21,        /* 18 */
    CTX_LAST_Y = 39,        /* 18 */
    CTX_CSBF = 57,          /* 4 */
    CTX_SIG = 61,           /* 42 */
    CTX_GT1 = 103,          /* 24 */
    CTX_GT2 = 127,          /* 6 */
    CTX_TRANSFORM_SKIP = 133,   /* luma, chroma */
    CTX_MERGE_IDX = 135,
    CTX_SAO_MERGE = 136,    /* left and up */
    CTX_SAO_TYPE = 137,     /* luma and chroma */
    CTX_MERGE_FLAG = 138,   /* the motion search's: P pictures only */
    CTX_MVP = 139,
    CTX_RQT_ROOT = 140,
    CTX_MVD_GT0 = 141,
    CTX_MVD_GT1 = 142,
    CTX_COUNT = 143,
};

/* initValue by initType: I slices, P slices, P with cabac_init_flag */
static const uint8_t ctx_init[3][CTX_COUNT] = {
    {
        139, 141, 157,
        154, 154, 154,
        154,
        184,
        184,
        63,
        153, 138, 138,
        111, 141,
        94, 138, 182, 154,
        154, 154,
        110, 110, 124, 125, 140, 153, 125, 127, 140,
        109, 111, 143, 127, 111, 79, 108, 123, 63,
        110, 110, 124, 125, 140, 153, 125, 127, 140,
        109, 111, 143, 127, 111, 79, 108, 123, 63,
        91, 171, 134, 141,
        111, 111, 125, 110, 110, 94, 124, 108, 124, 107, 125, 141, 179, 153,
        125, 107, 125, 141, 179, 153, 125, 107, 125, 141, 179, 153, 125, 140,
        139, 182, 182, 152, 136, 152, 136, 153, 136, 139, 111, 136, 139, 111,
        140, 92, 137, 138, 140, 152, 138, 139, 153, 74, 149, 92,
        139, 107, 122, 152, 140, 179, 166, 182, 140, 227, 122, 197,
        138, 153, 136, 167, 152, 152,
        139, 139,
        154,
        153,
        200,
        154, 168, 79, 140, 198,
    }, {
        107, 139, 126,
        197, 185, 201,
        149,
        154,
        154,
        152,
        124, 138, 94,
        153, 111,
        149, 107, 167, 154,
        154, 154,
        125, 110, 94, 110, 95, 79, 125, 111, 110,
        78, 110, 111, 111, 95, 94, 108, 123, 108,
        125, 110, 94, 110, 95, 79, 125, 111, 110,
        78, 110, 111, 111, 95, 94, 108, 123, 108,
        121, 140, 61, 154,
        155, 154, 139, 153, 139, 123, 123, 63, 153, 166, 183, 140, 136, 153,
        154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 170,
        153, 123, 123, 107, 121, 107, 121, 167, 151, 183, 140, 151, 183, 140,
        154, 196, 196, 167, 154, 152, 167, 182, 182, 134, 149, 136,
        153, 121, 136, 137, 169, 194, 166, 167, 154, 167, 137, 182,
        107, 167, 91, 122, 107, 167,
        139, 139,
        122,
        153,
        185,
        110, 168, 79, 140, 198,
    }, {
        107, 139, 126,
        197, 185, 201,
        134,
        154,
        183,
        152,
        224, 167, 122,
        153, 111,
        149, 92, 167, 154,
        154, 154,
        125, 110, 124, 110, 95, 94, 125, 111, 111,
        79, 125, 126, 111, 111, 79, 108, 123, 93,
        125, 110, 124, 110, 95, 94, 125, 111, 111,
        79, 125, 126, 111, 111, 79, 108, 123, 93,
        121, 140, 61, 154,
        170, 154, 139, 153, 139, 123, 123, 63, 124, 166, 183, 140, 136, 153,
        154, 166, 183, 140, 136, 153, 154, 166, 183, 140, 136, 153, 154, 170,
        153, 138, 138, 122, 121, 122, 121, 167, 151, 183, 140, 151, 183, 140,
        154, 196, 167, 167, 154, 152, 167, 182, 182, 134, 149, 136,
        153, 121, 136, 122, 169, 208, 166, 167, 154, 152, 167, 182,
        107, 167, 91, 107, 107, 167,
        139, 139,
        137,
        153,
        160,
        154, 168, 79, 169, 198,
    },
};

static const IngenicAvpuHevcSyntax avpu_syntax = {
    .log2_ctb = 5,
    .tu_depth = 1,
    .qp_delta_depth = 0,
    .strong_smoothing = true,
    .merge_cands = 5,
};

static const uint8_t lps_table[64][4] = {
    { 128, 176, 208, 240 }, { 128, 167, 197, 227 }, { 128, 158, 187, 216 },
    { 123, 150, 178, 205 }, { 116, 142, 169, 195 }, { 111, 135, 160, 185 },
    { 105, 128, 152, 175 }, { 100, 122, 144, 166 }, { 95, 116, 137, 158 },
    { 90, 110, 130, 150 }, { 85, 104, 123, 142 }, { 81, 99, 117, 135 },
    { 77, 94, 111, 128 }, { 73, 89, 105, 122 }, { 69, 85, 100, 116 },
    { 66, 80, 95, 110 }, { 62, 76, 90, 104 }, { 59, 72, 86, 99 },
    { 56, 69, 81, 94 }, { 53, 65, 77, 89 }, { 51, 62, 73, 85 },
    { 48, 59, 69, 80 }, { 46, 56, 66, 76 }, { 43, 53, 63, 72 },
    { 41, 50, 59, 69 }, { 39, 48, 56, 65 }, { 37, 45, 54, 62 },
    { 35, 43, 51, 59 }, { 33, 41, 48, 56 }, { 32, 39, 46, 53 },
    { 30, 37, 43, 50 }, { 29, 35, 41, 48 }, { 27, 33, 39, 45 },
    { 26, 31, 37, 43 }, { 24, 30, 35, 41 }, { 23, 28, 33, 39 },
    { 22, 27, 32, 37 }, { 21, 26, 30, 35 }, { 20, 24, 29, 33 },
    { 19, 23, 27, 31 }, { 18, 22, 26, 30 }, { 17, 21, 25, 28 },
    { 16, 20, 23, 27 }, { 15, 19, 22, 25 }, { 14, 18, 21, 24 },
    { 14, 17, 20, 23 }, { 13, 16, 19, 22 }, { 12, 15, 18, 21 },
    { 12, 14, 17, 20 }, { 11, 14, 16, 19 }, { 11, 13, 15, 18 },
    { 10, 12, 15, 17 }, { 10, 12, 14, 16 }, { 9, 11, 13, 15 },
    { 9, 11, 12, 14 }, { 8, 10, 12, 14 }, { 8, 9, 11, 13 },
    { 7, 9, 11, 12 }, { 7, 9, 10, 12 }, { 7, 8, 10, 11 },
    { 6, 8, 9, 11 }, { 6, 7, 9, 10 }, { 6, 7, 8, 9 },
    { 2, 2, 2, 2 },
};

static const uint8_t lps_next[64] = {
    0, 0, 1, 2, 2, 4, 4, 5, 6, 7, 8, 9, 9, 11, 11, 12,
    13, 13, 15, 15, 16, 16, 18, 18, 19, 19, 21, 21, 22, 22, 23, 24,
    24, 25, 26, 26, 27, 27, 28, 29, 29, 30, 30, 30, 31, 32, 32, 33,
    33, 33, 34, 34, 35, 35, 35, 36, 36, 36, 37, 37, 37, 38, 38, 63,
};

/* The default inter scaling list of 8x8 and larger blocks, by row */
static const uint8_t scaling_inter[64] = {
    16, 16, 16, 16, 17, 18, 20, 24,
    16, 16, 16, 17, 18, 20, 24, 25,
    16, 16, 17, 18, 20, 24, 25, 28,
    16, 17, 18, 20, 24, 25, 28, 33,
    17, 18, 20, 24, 25, 28, 33, 41,
    18, 20, 24, 25, 28, 33, 41, 54,
    20, 24, 25, 28, 33, 41, 54, 71,
    24, 25, 28, 33, 41, 54, 71, 91,
};

/* The default intra scaling list of 8x8 and larger blocks, in diagonal order */
static const uint8_t scaling_intra[64] = {
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 17, 16, 17, 16, 17, 18,
    17, 18, 18, 17, 18, 21, 19, 20, 21, 20, 19, 21, 24, 22, 22, 24,
    24, 22, 22, 24, 25, 25, 27, 30, 27, 25, 25, 29, 31, 35, 35, 31,
    29, 36, 41, 44, 41, 36, 47, 54, 54, 47, 65, 70, 65, 88, 88, 115,
};

/* Of a 32-point DCT row, cos(m * pi / 64) scaled; the smaller DCTs subsample */
static const uint8_t dct_cos[33] = {
    64, 90, 90, 90, 89, 88, 87, 85, 83, 82, 80, 78, 75, 73, 70, 67,
    64, 61, 57, 54, 50, 46, 43, 38, 36, 31, 25, 22, 18, 13, 9, 4, 0,
};

static const uint8_t last_group[32] = {
    0, 1, 2, 3, 4, 4, 5, 5, 6, 6, 6, 6, 7, 7, 7, 7,
    8, 8, 8, 8, 8, 8, 8, 8, 9, 9, 9, 9, 9, 9, 9, 9,
};

static const uint8_t last_group_min[10] = { 0, 1, 2, 3, 4, 6, 8, 12, 16, 24 };

static const uint8_t sig_ctx_4x4[16] = {
    0, 1, 4, 5, 2, 3, 4, 5, 6, 6, 8, 8, 7, 7, 8, 8,
};

static const uint8_t level_scale[6] = { 40, 45, 51, 57, 64, 72 };
static const uint16_t quant_scale[6] = {
    26214, 23302, 20560, 18396, 16384, 14564,
};

typedef struct HevcTables {
    int8_t dct[32][32];             /* row k: basis k of the 32-point DCT */
    uint16_t bitcost[64][2];        /* -log2 p of the MPS, the LPS, in 1/256 */
    /* diagonal, horizontal and vertical scans of 1x1 to 8x8: x, y */
    uint8_t scan[3][4][64][2];
    uint8_t scale[2][4][32 * 32];   /* ScalingFactor, default and flat */
    uint16_t quant[2][6][4][32 * 32];   /* the encoder's, by QP % 6 */
    uint8_t scale_inter[4][32 * 32];    /* the default inter lists */
    uint16_t quant_inter[6][4][32 * 32];
    /*
     * The transforms' factors in twos, for the kernels: basis k's at 2i and
     * 2i + 1, and at i those of the 4 << lv points' 4j + 1 and 4j + 3
     */
    int32_t fwd[32][8], inv[4][16][8];
    int64_t lambda[52];
    uint32_t norm2[6];          /* the largest square norm of 1 << i points */
    /* by pStateIdx << 2 | valMps << 1 | bin: the next state, and the bits */
    uint8_t next[256];
    uint16_t cost[256];
    /* four neighbours of a 4x4 mask, a bit a raster place, in scan order */
    uint16_t scan_mask[3][2][256];
    /*
     * sigCtx of a group's places from the last to the first, times 2, by
     * scan and by which of the groups beside it have levels, 4 for a 4x4 block
     */
    uint16_t sig[3][5][16];
} HevcTables;

static HevcTables tables;

typedef struct Cabac {
    uint64_t low;               /* 10 bits and the @pend shifted in since */
    uint32_t range;
    int pend;
    int buffered;               /* words of 32 bits held back for a carry */
    uint32_t buffered_word;
    uint32_t bits, nbits;       /* the bit writer's partial byte */
    uint8_t state[CTX_COUNT];   /* pStateIdx << 1 | valMps */
    uint32_t bins;
    GByteArray *rbsp;
    /* count: only adapt the contexts and add up what the bins would cost */
    bool count;
    uint64_t cost;              /* 1/256 bit */
    uint64_t limit;             /* over which nobody asks how much, if not 0 */
} Cabac;

/*
 * A block's residual_coding() as bins: which they are, and of which contexts,
 * is the levels' alone, so a thread can find them out before the coder knows
 * its contexts, and the coder counts them or writes them as often as it needs
 */
typedef struct HevcBinsHead {
    uint32_t bypass;            /* bypass bins, all in all */
    uint16_t groups;            /* 4x4 groups with levels */
    uint16_t nctx, nraw, nrun;
} HevcBinsHead;

typedef struct HevcBins {
    HevcBinsHead h;
    uint32_t data[];            /* raw[nraw], then ctx[nctx], run[nrun] */
} HevcBins;

/* The most a 32x32 block has */
#define HEVC_BINS_CTX   (1024 + 64 + 64 * 9 + 24)
#define HEVC_BINS_RAW   (64 + 2 * 1024 + 2)
#define HEVC_BINS_RUN   (2 * 65)

typedef struct HevcBinBuf {
    HevcBinsHead b;
    uint32_t raw[HEVC_BINS_RAW];    /* bypass bins: how many << 24, them */
    uint16_t ctx[HEVC_BINS_CTX];    /* context << 1 | bin */
    /* how many of ctx, then of raw, take turns */
    uint16_t run[HEVC_BINS_RUN];
} HevcBinBuf;

/* Where a thread keeps the bins it finds, until they are all done with */
typedef struct HevcChunk {
    struct HevcChunk *next;
    size_t used;
    uint32_t data[16 * 1024 - 8];
} HevcChunk;

typedef struct HevcArena {
    HevcChunk *top;
} HevcArena;

/* A motion vector in quarter samples */
typedef struct HevcMv {
    int16_t x, y;
} HevcMv;

/* What a picture left of its motion at 16x16 (8.5.3.2.8 compresses to it) */
typedef struct HevcMvf {
    HevcMv mv;
    bool inter;
} HevcMvf;

/* A channel's last picture, deblocked: what its next P picture refers to */
struct IngenicAvpuHevc {
    uint32_t w, h;
    uint8_t *ref;               /* Y, then Cb and Cr */
    uint8_t *spare;             /* the next picture's, to swap with ref */
    HevcMvf *mvf;               /* ref's motion, by 16x16: not migrated */
    uint32_t *mvrec;            /* the last search's records for the guest */
    size_t mvrec_n;
    uint8_t *cu_map;            /* the last picture's coding block sizes */
    uint8_t *work;              /* planes and maps of the picture at hand */
    size_t work_n;
    /*
     * The contexts each row of CTBs of the last searched P picture began
     * with: what the next one's rows, coded ahead, begin with as a guess. It
     * does not show in the stream, so it does not migrate
     */
    uint8_t (*row_ctx)[CTX_COUNT];
    uint32_t rows;              /* of row_ctx */
};

/*
 * What the mode decisions and the reconstruction make of a coding block
 * before any bit is written: they read only the picture, never the coder's
 * state, so rows of CTBs can make them on several threads. Each carries
 * the reference samples it was made from, which the entropy coder checks
 * against the final neighbours where a thread had to guess them.
 */
typedef struct HevcCand {
    uint16_t x, y;
    uint8_t log2;
    uint8_t mode;
    uint8_t cmode;              /* intra_chroma_pred_mode: 4 is the luma's */
    uint8_t cpred;              /* the chroma mode that gives */
    uint8_t cbf;                /* bit i: luma, Cb, Cr */
    bool nxn;                   /* four 4x4 luma blocks: level[0] holds them */
    uint8_t nmode[4];           /* their modes, and the cbf of each */
    uint8_t ncbf;
    uint8_t nts;                /* bit q: block q skips the transform */
    bool ready;                 /* the rest is made: else only ssd_skip is */
    bool in_rec;                /* its reconstruction is in the picture's */
    /*
     * What a thread guessed the block is coded as, whose samples it left in
     * the picture's: 0 skipped, 1 intra, 2 inter with a residual, or -1
     */
    int8_t guess;
    /*
     * The sign bins of the intra and the inter coding, at least, and what
     * the thread did not make the bins of (bit 0, bit 1), as it was far
     * from the best: the levels are to be made again if they are asked for
     */
    uint16_t signs, isigns;
    uint8_t lacks;
    /*
     * The levels of each block with a cbf, in a buffer of whoever makes the
     * candidate: what the entropy coder has of them later is @bins
     */
    int16_t *level[3];
    uint8_t *refs;              /* reference samples: luma, Cb, Cr */
    uint64_t ssd_intra, ssd_skip;   /* P pictures: against the source */
    /*
     * P pictures: the last picture's samples with a residual (merge, zero
     * vector), made from the source and the reference alone; icbf is 0 where
     * there is no residual, which makes the block a skipped one
     */
    bool iready;
    uint8_t icbf;
    int16_t *ilevel[3];
    uint64_t ssd_inter;
    /*
     * The bins of the levels: luma (four of an NxN block), Cb, Cr, then the
     * inter coding's; NULL where nobody made them
     */
    HevcBins *bins[6], *ibins[3];
} HevcCand;

typedef struct HevcInter HevcInter;
struct HevcSnap;

/*
 * What the search of whole samples makes of a 32x32 block of a P picture: it
 * reads the source, the reference and the previous motion alone, so a helper
 * thread can make it ahead of the coder, which makes it itself where none
 * has started it. Either way the results are the same.
 */
typedef struct HevcImeEnt {
    HevcMv v[5];                /* the 32x32's best, then the four 16x16's */
    int64_t c32, c16;           /* its cost, and the four's summed */
    uint32_t lo, hi;            /* SADs of the quarters at the 32x32's */
    int state;                  /* 0 not started, 1 being made, 2 made */
} HevcImeEnt;

/*
 * Buffers of the search's inner functions: the build zeroes a local array at
 * each call, and these run thousands of times a picture
 */
typedef struct HevcScratch {
    uint8_t blk[(32 + 9) * (32 + 7)];
    int16_t tmp[(32 + 7) * 32];
    /*
     * The reference's rows filtered along, for the vectors a search tries
     * round one place: those of the block's columns moved by mx, from row y
     */
    struct {
        int x0, y0, n, mx, y;   /* n is 0 for none */
        int16_t sum[(32 + 9) * 32];
    } along[8];
    uint8_t pred[32 * 32];
    int16_t res[32 * 32];
    int16_t dct[3][32 * 32];
} HevcScratch;

typedef struct HevcAn HevcAn;

/*
 * What a helper found out about a block ahead of the coder: an inter coding
 * of it, or its search's vector, with all that went into it but the pictures.
 * The coder takes it instead of finding it out again
 */
enum { MEMO_RES = 1, MEMO_MERGE = 2, MEMO_SEARCH = 4, MEMO_STATIC = 8 };

typedef struct HevcMemo {
    struct HevcMemo *next;
    int16_t x0, y0;
    uint8_t log2, kind, cbf, nseeds;
    HevcMv mv, pred, found;     /* found: the search's */
    HevcMv seeds[8];
    uint64_t ssd;
    int16_t data[];             /* the planes' levels, then their samples */
} HevcMemo;

typedef struct HevcEnc {
    const IngenicAvpuPic *pic;
    const IngenicAvpuHevcSyntax *syn;
    int log2_qg;                /* Log2MinCuQpDeltaSize */
    uint32_t w, h, w4, h4;
    uint32_t ctbs_w, ctbs_h;
    int qp, qp_c[2];
    const uint8_t *src[3];      /* Y, Cb, Cr */
    const uint8_t *src_uv;      /* what Cb and Cr come from, row by row */
    uint32_t src_stride[3];
    uint8_t *rec[3];            /* the picture as the decoder has it */
    uint8_t *cand[3];           /* reconstruction of the intra candidates */
    const uint8_t *ref[3];      /* NULL in an I picture */
    uint32_t *order;            /* coding order of the block, by 4x4 luma */
    HevcCand *cands;            /* every coding block, in coding order */
    uint8_t *refs_arena;        /* what cands' refs point into */
    size_t refs_used;
    uint32_t *ctb_first;        /* the first of each CTB's, then the end */
    uint32_t cu_next;           /* the entropy coder's cursor in cands */
    HevcCand scratch;           /* one thread: the block being coded */
    int16_t scratch_level[32 * 32 * 3];     /* HEVC_CAND_LEVELS */
    uint8_t scratch_refs[8 * 32 + 3];
    bool exact;                 /* threads' reconstruction is the final one */
    bool shadow;                /* a thread's count of the entropy coder */
    uint8_t *spec_mode, *spec_skip;     /* what a thread guesses of those */
    uint8_t *spec_inter;        /* and of the blocks coded with a residual */
    uint8_t *wrong;             /* where the guess was not what came out */
    uint8_t *inter;             /* a thread's: coded inter with a residual */
    uint8_t *bsmap;             /* deblocking: 1 intra, 2 luma levels, by 4x4 */
    uint8_t *irec[3];           /* the inter candidates' reconstruction */
    uint8_t *mode;              /* luma intra mode, by 4x4 luma block */
    uint8_t *amode;             /* the same as the analysis has chosen it */
    bool vsplit;                /* I picture: the quadtree is chosen */
    uint8_t *csize;             /* log2 of the coding block, by 4x4 luma */
    HevcAn *san;                /* vsplit without threads: its analysis */
    uint8_t *depth;             /* coding quadtree depth, by 4x4 luma block */
    uint8_t *skip;              /* cu_skip_flag, by 4x4 luma block */
    uint8_t *qpy;               /* the decoder's QpY, by 4x4 luma block */
    uint8_t *vedge;             /* a coding block's left edge, by 4 rows x 8 */
    uint8_t *hedge;             /* its top edge, by 8 rows x 4 columns */
    int64_t lambda;             /* the CTB's, skip against intra, 1/256 */
    int qp_pred;                /* qPY_PREV: the last coding block's QpY */
    int qp_grp;                 /* qPY_PRED of this quantization group */
    bool qp_delta_coded;
    /*
     * The slice being coded: whole rows of CTBs. Nothing above its first row
     * is available to it, and its last row ends it
     */
    IngenicAvpuSlice *sl;
    int nsl;
    uint32_t slice_y, last_row;
    GByteArray *rbsp;
    /* P pictures that search for motion */
    bool search;
    const uint8_t *pad;         /* the reference's luma with a border */
    uint32_t pad_stride;
    uint8_t *dsrc, *dpad;       /* the source and reference at half size */
    uint32_t dsrc_stride, dpad_stride;
    uint32_t seq;               /* coding blocks coded so far */
    HevcMv *mvmap;              /* by 4x4 luma block */
    uint8_t *imap;              /* inter: coded, not intra */
    uint8_t *cmap;              /* the block's transform block has levels */
    uint8_t *done;              /* coded already */
    const HevcMvf *col;         /* the reference's motion, or NULL */
    uint32_t w16;
    int lam_me;                 /* a vector's bit against a sample of SAD */
    bool p_intra_only;          /* a split intra block's quarters */
    uint8_t *maps;              /* imap, cmap and done */
    /* the CTB's best whole samples: 32x32, then the four 16x16 */
    HevcMv ime[5];
    HevcImeEnt *ime_tab;        /* by 32x32 block of the picture */
    uint32_t w32;
    bool ime_ok;
    int ime_x, ime_y;
    HevcInter *ic;              /* a coding block's inter options */
    bool first_ok;              /* ic[0] is the CTB's first candidate made */
    HevcMemo **memo;            /* by CTB, newest first; or NULL */
    bool memo_put;              /* a helper: what is found out goes in */
    uint8_t (*row_ctx)[CTX_COUNT];      /* the last picture's, or NULL */
    uint8_t (*row_ctx_new)[CTX_COUNT];  /* this one's, or NULL */
    HevcScratch *sc;
    HevcArena *arena;           /* for the bins of the block at hand */
    struct HevcSnap *snap;
    Cabac c;
    IngenicAvpuStats *st;
} HevcEnc;

/* One thread's view for a coding block's candidate */
struct HevcAn {
    const HevcEnc *e;
    const uint8_t *nb[3];       /* neighbouring samples are read from here */
    const uint8_t *skipmap;     /* where it marks a block, from refp instead */
    const uint8_t *refp[3];
    const uint8_t *intermap;    /* likewise, from irecp */
    const uint8_t *irecp[3];
    uint8_t *out[3];            /* the candidate's reconstruction */
    uint32_t cur;               /* the block's place in coding order */
    int qp, qp_c[2];
    int64_t lambda;             /* the CTB's, for a guess at skipping */
    int hint;                   /* fast: a mode to try besides the usual */
    bool fast;                  /* I picture: only a few modes are tried */
    bool luma_only;             /* and only the luma is made */
    bool pick_fast;             /* only the 2Nx2N mode takes a few */
    bool no_rec;                /* only the inter coding's levels are asked */
    int16_t *level;             /* HEVC_CAND_LEVELS for the candidates */
    HevcArena *arena;           /* and what they leave: the row's */
    struct HevcDiff *diff;
};

static void hevc_tables_init(void)
{
    static gsize done;

    if (!g_once_init_enter(&done)) {
        return;
    }
    for (int k = 0; k < 32; k++) {
        for (int n = 0; n < 32; n++) {
            int m = ((2 * n + 1) * k) % 128, sign = 1;

            if (m > 64) {
                m -= 64;
                sign = -sign;
            }
            if (m > 32) {
                m = 64 - m;
                sign = -sign;
            }
            tables.dct[k][n] = sign * dct_cos[m];
        }
    }
    for (int qp = 0; qp < 52; qp++) {
        tables.lambda[qp] = lround(256 * 0.57 * pow(2, (qp - 12) / 3.0));
    }
    for (int k = 0; k < 32 * 4; k++) {
        int log2 = 2 + k / 32, n = 1 << log2;
        uint32_t sum = 0;

        for (int i = 0; i < n && !(k % (32 / n)); i++) {
            sum += tables.dct[k % 32][i] * tables.dct[k % 32][i];
        }
        tables.norm2[log2] = MAX(tables.norm2[log2], sum);
    }
    for (int i = 0; i < 16; i++) {
        for (int k = 0; k < 32 && i < 8; k++) {
            tables.fwd[k][i] = (tables.dct[k][2 * i] & 0xffff) |
                               tables.dct[k][2 * i + 1] * 65536;
        }
        for (int lv = 0; lv < 4; lv++) {
            for (int j = 0; j < 1 << lv; j++) {
                int step = 8 >> lv;

                tables.inv[lv][i][j] =
                    (tables.dct[(4 * j + 1) * step][i] & 0xffff) |
                    tables.dct[(4 * j + 3) * step][i] * 65536;
            }
        }
    }
    for (int log2 = 0; log2 < 4; log2++) {
        int size = 1 << log2, i = 0, x = 0, y = 0;

        while (i < size * size) {
            while (y >= 0) {
                if (x < size && y < size) {
                    tables.scan[0][log2][i][0] = x;
                    tables.scan[0][log2][i][1] = y;
                    i++;
                }
                y--;
                x++;
            }
            y = x;
            x = 0;
        }
        for (int j = 0; j < size * size; j++) {
            tables.scan[1][log2][j][0] = tables.scan[2][log2][j][1] = j % size;
            tables.scan[1][log2][j][1] = tables.scan[2][log2][j][0] = j / size;
        }
    }
    for (int st = 0; st < 64; st++) {
        double lps = 0.5 * pow(0.01875 / 0.5, st / 63.0);

        tables.bitcost[st][0] = lround(-log2(1 - lps) * 256);
        tables.bitcost[st][1] = lround(-log2(lps) * 256);
        for (int i = 0; i < 4; i++) {
            int mps = i >> 1, bin = i & 1;

            tables.cost[st << 2 | i] = tables.bitcost[st][bin != mps];
            tables.next[st << 2 | i] =
                bin == mps ? (st < 62 ? st + 1 : st) << 1 | mps :
                st ? lps_next[st] << 1 | mps : !mps;
        }
    }
    for (int i = 0; i < 3 * 5 * 16; i++) {
        /* 9.3.4.2.5's by place in the group */
        static const uint8_t beside[4][16] = {
            { 2, 1, 1, 0, 1, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0 },
            { 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0 },
            { 2, 1, 0, 0, 2, 1, 0, 0, 2, 1, 0, 0, 2, 1, 0, 0 },
            { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 },
        };
        int scan = i / 80, kind = i / 16 % 5;
        const uint8_t *p = tables.scan[scan][2][15 - i % 16];

        tables.sig[scan][kind][i % 16] =
            (kind == 4 ? sig_ctx_4x4 : beside[kind])[p[1] * 4 + p[0]] * 2;
    }
    for (int i = 0; i < 3 * 2 * 256; i++) {
        int scan = i >> 9, hi = i >> 8 & 1;

        for (int p = 0; p < 16; p++) {
            int r = tables.scan[scan][2][p][1] * 4 + tables.scan[scan][2][p][0];

            if (r >> 3 == hi && i >> (r & 7) & 1) {
                tables.scan_mask[scan][hi][i & 255] |= 1 << p;
            }
        }
    }
    memset(tables.scale, 16, sizeof(tables.scale));
    for (int log2 = 3; log2 <= 5; log2++) {
        int n = 1 << log2, rep = n / 8;

        for (int i = 0; i < 64; i++) {
            int x = tables.scan[0][3][i][0], y = tables.scan[0][3][i][1];

            for (int j = 0; j < rep; j++) {
                for (int k = 0; k < rep; k++) {
                    tables.scale[0][log2 - 2][(y * rep + j) * n + x * rep + k] =
                        scaling_intra[i];
                }
            }
        }
        tables.scale[0][log2 - 2][0] = 16;  /* scaling_list_dc_coef */
    }
    memset(tables.scale_inter, 16, sizeof(tables.scale_inter));
    for (int log2 = 3; log2 <= 5; log2++) {
        int n = 1 << log2, rep = n / 8;

        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                for (int j = 0; j < rep; j++) {
                    for (int k = 0; k < rep; k++) {
                        tables.scale_inter[log2 - 2][(y * rep + j) * n +
                                                     x * rep + k] =
                            scaling_inter[y * 8 + x];
                    }
                }
            }
        }
        tables.scale_inter[log2 - 2][0] = 16;
    }
    for (int f = 0; f < 2; f++) {
        for (int q = 0; q < 6; q++) {
            for (int s = 0; s < 4; s++) {
                for (int i = 0; i < (16 << 2 * s); i++) {
                    tables.quant[f][q][s][i] = (quant_scale[q] << 4) /
                                               tables.scale[f][s][i];
                }
            }
        }
    }
    for (int q = 0; q < 6; q++) {
        for (int s = 0; s < 4; s++) {
            for (int i = 0; i < (16 << 2 * s); i++) {
                tables.quant_inter[q][s][i] = (quant_scale[q] << 4) /
                                              tables.scale_inter[s][i];
            }
        }
    }
    g_once_init_leave(&done, 1);
}

/* CABAC, as the HM reference encoder writes it */

static void cabac_put_byte(Cabac *c, uint8_t b)
{
    g_byte_array_append(c->rbsp, &b, 1);
}

static void cabac_put_bits(Cabac *c, uint64_t v, int n)
{
    while (n--) {
        c->bits = c->bits << 1 | (v >> n & 1);
        if (++c->nbits == 8) {
            cabac_put_byte(c, c->bits);
            c->bits = c->nbits = 0;
        }
    }
}

static void cabac_put_word(Cabac *c, uint32_t w)
{
    uint8_t b[4] = { w >> 24, w >> 16, w >> 8, w };

    g_byte_array_append(c->rbsp, b, 4);
}

/* 32 bits out of the register, all but the ones a carry can still reach */
static void cabac_out(Cabac *c)
{
    uint64_t lead = c->low >> (c->pend - 23);

    c->pend -= 32;
    c->low &= (1ull << (c->pend + 9)) - 1;
    if (lead == 0xffffffff) {
        c->buffered++;
    } else if (c->buffered) {
        uint32_t carry = lead >> 32;

        cabac_put_word(c, c->buffered_word + carry);
        c->buffered_word = lead;
        while (c->buffered > 1) {
            cabac_put_word(c, 0xffffffff + carry);
            c->buffered--;
        }
    } else {
        c->buffered = 1;
        c->buffered_word = lead;
    }
}

static void cabac_init(Cabac *c, int init_type, int qp, GByteArray *rbsp)
{
    memset(c, 0, sizeof(*c));
    c->range = 510;
    c->buffered_word = 0xffffffff;
    c->rbsp = rbsp;
    for (int i = 0; i < CTX_COUNT; i++) {
        int v = ctx_init[init_type][i];
        int m = (v >> 4) * 5 - 45, n = ((v & 15) << 3) - 16;
        int pre = MIN(MAX(((m * qp) >> 4) + n, 1), 126);

        c->state[i] = pre <= 63 ? (63 - pre) << 1 : (pre - 64) << 1 | 1;
    }
}

/* A bin of the context @st; the register may be due a cabac_out() after */
static inline QEMU_ALWAYS_INLINE void cabac_code(uint64_t *low,
                                                 uint32_t *range, int *pend,
                                                 uint8_t *st, uint32_t bin)
{
    uint32_t s = *st, lps = lps_table[s >> 1][(*range >> 6) & 3];
    uint32_t mps = *range - lps, less = -((s ^ bin) & 1);
    int n;

    *st = tables.next[s << 1 | bin];
    *low += mps & less;
    mps ^= (mps ^ lps) & less;
    n = clz32(mps) - 23;
    *range = mps << n;
    *low <<= n;
    *pend += n;
}

static void cabac_bin(Cabac *c, int ctx, int bin)
{
    if (c->count) {
        uint32_t i = c->state[ctx] << 1 | bin;

        c->cost += tables.cost[i];
        c->state[ctx] = tables.next[i];
        return;
    }
    c->bins++;
    cabac_code(&c->low, &c->range, &c->pend, &c->state[ctx], bin);
    if (c->pend >= 32) {
        cabac_out(c);
    }
}

/* Up to 22 bins at once: the register has room for them */
static void cabac_bypass(Cabac *c, uint32_t bins, int n)
{
    if (c->count) {
        c->cost += 256 * n;
        return;
    }
    c->bins += n;
    c->low = (c->low << n) +
             (uint64_t)c->range * (bins & ((1u << n) - 1));
    c->pend += n;
    if (c->pend >= 32) {
        cabac_out(c);
    }
}

static void cabac_terminate(Cabac *c, int bin)
{
    c->bins++;
    c->range -= 2;
    if (bin) {
        c->low += c->range;
        c->low <<= 7;
        c->range = 2 << 7;
        c->pend += 7;
    } else if (c->range < 256) {
        c->low <<= 1;
        c->range <<= 1;
        c->pend++;
    }
    if (c->pend >= 32) {
        cabac_out(c);
    }
}

/* All the bins of a block */
static void cabac_play(Cabac *c, const HevcBins *b)
{
    const uint32_t *raw = b->data;
    const uint16_t *ctx = (const uint16_t *)(raw + b->h.nraw);
    const uint16_t *run = ctx + b->h.nctx, *end = run + b->h.nrun;
    uint64_t low;
    uint32_t range;
    int pend;

    if (c->count) {
        uint64_t cost = 0;

        c->cost += 256ull * b->h.bypass;
        if (c->limit && c->cost > c->limit) {
            return;
        }
        for (int i = 0; i < b->h.nctx; i++) {
            uint8_t *s = &c->state[ctx[i] >> 1];
            uint32_t k = *s << 1 | (ctx[i] & 1);

            cost += tables.cost[k];
            *s = tables.next[k];
        }
        c->cost += cost;
        return;
    }
    /* out of c, whose contexts the compiler takes for any of it */
    low = c->low;
    range = c->range;
    pend = c->pend;
    for (; run < end; run += 2) {
        for (int i = 0; i < run[0]; i++, ctx++) {
            cabac_code(&low, &range, &pend, &c->state[*ctx >> 1], *ctx & 1);
            if (pend >= 32) {
                c->low = low;
                c->pend = pend;
                cabac_out(c);
                low = c->low;
                pend = c->pend;
            }
        }
        for (int i = 0; i < run[1]; i++, raw++) {
            low = (low << (*raw >> 24)) + (uint64_t)range * (*raw & 0xffffff);
            pend += *raw >> 24;
            if (pend >= 32) {
                c->low = low;
                c->pend = pend;
                cabac_out(c);
                low = c->low;
                pend = c->pend;
            }
        }
    }
    c->low = low;
    c->range = range;
    c->pend = pend;
    c->bins += b->h.nctx + b->h.bypass;
}

/* Bits written so far: the words held back and the register's count */
static uint64_t cabac_tell(const Cabac *c)
{
    if (c->count) {
        return c->cost >> 8;
    }
    return 8 * (uint64_t)c->rbsp->len + 32 * (uint64_t)c->buffered + c->pend;
}

/* What coding @bin with context @ctx would cost now, in 1/256 bits */
static int cabac_cost(const Cabac *c, int ctx, int bin)
{
    uint8_t s = c->state[ctx];

    return tables.bitcost[s >> 1][bin != (s & 1)];
}

/* How many bits the register shifts by coding @bin with context @ctx now */
static int cabac_shifts(const Cabac *c, int ctx, int bin)
{
    uint8_t s = c->state[ctx];
    uint32_t lps = lps_table[s >> 1][(c->range >> 6) & 3];
    int n = 0;

    if (bin != (s & 1)) {
        while ((lps << n) < 256) {
            n++;
        }
        return n;
    }
    return c->range - lps >= 256 ? 0 : 1;
}

/* Flush, then rbsp_slice_segment_trailing_bits */
static void cabac_finish(Cabac *c)
{
    if (c->low >> (c->pend + 9)) {
        cabac_put_word(c, c->buffered_word + 1);
        while (c->buffered > 1) {
            cabac_put_word(c, 0);
            c->buffered--;
        }
        c->low -= 1ull << (c->pend + 9);
    } else {
        if (c->buffered) {
            cabac_put_word(c, c->buffered_word);
        }
        while (c->buffered > 1) {
            cabac_put_word(c, 0xffffffff);
            c->buffered--;
        }
    }
    cabac_put_bits(c, c->low >> 8, c->pend + 1);
    cabac_put_bits(c, 1, 1);
    if (c->nbits) {
        cabac_put_bits(c, 0, 8 - c->nbits);
    }
}

/* An n x n block, each row of a length the compiler knows */
static inline void hevc_copy(uint8_t *dst, int ds, const uint8_t *src, int ss,
                             int n)
{
#define HEVC_COPY(N)                                                        \
    for (int y = 0; y < n; y++) {                                           \
        memcpy(dst + y * ds, src + y * ss, N);                              \
    }

    if (n == 32) {
        HEVC_COPY(32)
    } else if (n == 16) {
        HEVC_COPY(16)
    } else if (n == 8) {
        HEVC_COPY(8)
    } else {
        HEVC_COPY(4)
    }
#undef HEVC_COPY
}

/* Prediction */


/*
 * The reference samples of an n x n block at (x0, y0) of component cidx,
 * substituted as 8.4.4.2.2 has it: ref[2n] is the corner, ref[2n - 1 - k]
 * the left column's k-th, ref[2n + 1 + k] the top row's k-th.
 */
static void hevc_ref(const HevcAn *a, int cidx, int x0, int y0, int n,
                     uint8_t *ref)
{
    const HevcEnc *e = a->e;
    int sub = cidx ? 2 : 1, stride = e->w / sub, count = 4 * n + 1;
    int w = e->w / sub, h = e->h / sub, top = e->slice_y / sub;
    int u = 8 / sub, len;       /* what the least coding block has of a side */
    bool any = false;

    for (int i = 0; i < count; i += len) {
        int x = i < 2 * n ? x0 - 1 : x0 + i - 2 * n - 1;
        int y = i < 2 * n ? y0 + 2 * n - 1 - i : y0 - 1;
        bool avail = false;

        len = i == 2 * n ? 1 : u;
        /* available: coded before the block, which is by coding order */
        if (x >= 0 && y >= top && x < w && y < h) {
            uint32_t blk = ((y * sub) >> 2) * e->w4 + ((x * sub) >> 2);

            if (e->order[blk] < a->cur) {
                const uint8_t *r = a->skipmap && a->skipmap[blk] ?
                                   a->refp[cidx] :
                                   a->intermap && a->intermap[blk] ?
                                   a->irecp[cidx] : a->nb[cidx];

                r += y * stride + x;
                for (int k = 0; k < len; k++) {
                    ref[i + k] = i < 2 * n ? r[-k * stride] : r[k];
                }
                if (!any) {
                    memset(ref, ref[i], i);
                }
                any = avail = true;
            }
        }
        if (!avail && any) {
            memset(ref + i, ref[i - 1], len);
        }
    }
    if (!any) {
        memset(ref, 128, count);
    }
}

typedef int16_t hevc_v8h __attribute__((vector_size(16)));
typedef int16_t hevc_v8m __attribute__((vector_size(16), aligned(2),
                                        may_alias));
typedef uint8_t hevc_v8b __attribute__((vector_size(8)));

static inline hevc_v8h hevc_load8(const uint8_t *p)
{
    hevc_v8b b;

    memcpy(&b, p, 8);
    return __builtin_convertvector(b, hevc_v8h);
}

static inline uint32_t hevc_sad(const uint8_t *a, int as, const uint8_t *b,
                                int bs, int n, int rows)
{
#ifdef CONFIG_AVX2_OPT
    __m128i acc = _mm_setzero_si128();

    for (int y = 0; y < rows; y++) {
        if (n >= 16) {
            for (int x = 0; x < n; x += 16) {
                acc = _mm_add_epi64(acc, _mm_sad_epu8(
                          _mm_loadu_si128((const __m128i *)(a + x)),
                          _mm_loadu_si128((const __m128i *)(b + x))));
            }
        } else {
            acc = _mm_add_epi64(acc, _mm_sad_epu8(
                      _mm_loadl_epi64((const __m128i *)a),
                      _mm_loadl_epi64((const __m128i *)b)));
        }
        a += as;
        b += bs;
    }
    return _mm_cvtsi128_si32(acc) +
           _mm_cvtsi128_si32(_mm_srli_si128(acc, 8));
#elif defined(__ARM_NEON)
    uint32_t sad = 0;

    for (int y = 0; y < rows; y++) {
        if (n >= 16) {
            for (int x = 0; x < n; x += 16) {
                sad += vaddlvq_u8(vabdq_u8(vld1q_u8(a + x), vld1q_u8(b + x)));
            }
        } else {
            sad += vaddlv_u8(vabd_u8(vld1_u8(a), vld1_u8(b)));
        }
        a += as;
        b += bs;
    }
    return sad;
#else
    uint32_t sad = 0;

    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < n; x++) {
            sad += abs(a[x] - b[x]);
        }
        a += as;
        b += bs;
    }
    return sad;
#endif
}

/*
 * 8.4.4.2.3: the [1 2 1] filter along the reference array, which runs from
 * the bottom of the left column through the corner to the end of the top
 * row, or at 32 with strong smoothing, the bilinear run between the ends
 * where the samples are flat enough
 */
static void hevc_ref_filter(int n, bool strong, const uint8_t *ref,
                            uint8_t *out)
{
    int count = 4 * n + 1, corner = ref[2 * n];

    if (strong && n == 32 &&
        abs(corner + ref[4 * n] - 2 * ref[3 * n]) < 8 &&
        abs(corner + ref[0] - 2 * ref[n]) < 8) {
        out[2 * n] = corner;
        out[0] = ref[0];
        out[4 * n] = ref[4 * n];
        for (int k = 0; k < 63; k++) {
            out[2 * n - 1 - k] = ((63 - k) * corner + (k + 1) * ref[0] + 32)
                                 >> 6;
            out[2 * n + 1 + k] = ((63 - k) * corner +
                                  (k + 1) * ref[4 * n] + 32) >> 6;
        }
        return;
    }
    out[0] = ref[0];
    out[count - 1] = ref[count - 1];
    for (int i = 1; i < count - 1; i++) {
        out[i] = (ref[i - 1] + 2 * ref[i] + ref[i + 1] + 2) >> 2;
    }
}

/* Whether 8.4.4.2.3 filters the references of @mode in a luma block of n */
static bool hevc_mode_filtered(int mode, int n)
{
    int dist = MIN(abs(mode - MODE_VER), abs(mode - MODE_HOR));

    if (mode == MODE_DC || n == 4) {
        return false;
    }
    return dist > (n == 8 ? 7 : n == 16 ? 1 : 0);
}

static const int8_t intra_angle[35] = {
    0, 0, 32, 26, 21, 17, 13, 9, 5, 2, 0, -2, -5, -9, -13, -17, -21, -26,
    -32, -26, -21, -17, -13, -9, -5, -2, 0, 2, 5, 9, 13, 17, 21, 26, 32,
};

static const int16_t intra_inv_angle[15] = {
    -4096, -1638, -910, -630, -482, -390, -315, -256, -315, -390, -482,
    -630, -910, -1638, -4096,
};

/*
 * 8.4.4.2.6 for the angular modes: row a of @rows is what runs across the
 * direction of prediction, so the prediction itself for a vertical mode (18
 * and up) and its transpose for a horizontal one. @corner is the reference
 * array's corner.
 */
static void hevc_angular(int mode, int n, const uint8_t *corner,
                         uint8_t *rows)
{
    bool vert = mode >= 18;
    int ang = intra_angle[mode], sgn = vert ? 1 : -1;
    uint8_t buf[3 * 32 + 16];
    uint8_t *r = buf + n;       /* r[x], x from -n */

    /* the main reference r[x] = p[-1 + x][-1], the side's s[x] */
    for (int x = 0; x <= 2 * n; x++) {
        r[x] = corner[sgn * x];
    }
    if (ang < 0 && ((n * ang) >> 5) < -1) {
        int inv = intra_inv_angle[mode - 11];

        for (int x = (n * ang) >> 5; x < 0; x++) {
            r[x] = corner[-sgn * ((x * inv + 128) >> 8)];
        }
    }
    for (int a = 0; a < n; a++) {
        int idx = ((a + 1) * ang) >> 5, fact = ((a + 1) * ang) & 31;

        if (n == 4) {
            for (int b = 0; b < 4; b++) {
                rows[a * 4 + b] = fact ? ((32 - fact) * r[b + idx + 1] +
                                          fact * r[b + idx + 2] + 16) >> 5 :
                                         r[b + idx + 1];
            }
            continue;
        }
        for (int b = 0; b < n; b += 8) {
            hevc_v8h v = hevc_load8(r + b + idx + 1);

            if (fact) {
                v = (v * (int16_t)(32 - fact) +
                     hevc_load8(r + b + idx + 2) * (int16_t)fact + 16) >> 5;
            }
            hevc_v8b o = __builtin_convertvector(v, hevc_v8b);

            memcpy(rows + a * n + b, &o, 8);
        }
    }
}

/*
 * The prediction of mode @mode (8.4.4.2.4 to 8.4.4.2.6) of an n x n block
 * from the substituted reference samples @ref, or from @filt where the
 * filter applies (luma only)
 */
static void hevc_predict(int mode, int cidx, int n, const uint8_t *ref,
                         const uint8_t *filt, uint8_t *pred)
{
    bool edge = !cidx && n < 32;
    int log2 = ctz32(n);

    if (!cidx && filt && hevc_mode_filtered(mode, n)) {
        ref = filt;
    }

#define LEFT(k)     (corner[-1 - (k)])
#define TOP(k)      (corner[1 + (k)])
    const uint8_t *corner = ref + 2 * n;

    if (mode == MODE_PLANAR) {
        for (int y = 0; y < n; y++) {
            for (int x = 0; x < n; x++) {
                pred[y * n + x] = ((n - 1 - x) * LEFT(y) +
                                   (x + 1) * TOP(n) +
                                   (n - 1 - y) * TOP(x) +
                                   (y + 1) * LEFT(n) + n) >> (log2 + 1);
            }
        }
    } else if (mode == MODE_DC) {
        int sum = n, dc;

        for (int k = 0; k < n; k++) {
            sum += LEFT(k) + TOP(k);
        }
        dc = sum >> (log2 + 1);
        memset(pred, dc, n * n);
        if (edge) {
            pred[0] = (LEFT(0) + 2 * dc + TOP(0) + 2) >> 2;
            for (int k = 1; k < n; k++) {
                pred[k] = (TOP(k) + 3 * dc + 2) >> 2;
                pred[k * n] = (LEFT(k) + 3 * dc + 2) >> 2;
            }
        }
    } else {
        QEMU_UNINITIALIZED uint8_t rows[32 * 32];

        if (mode == MODE_VER) {
            hevc_copy(pred, n, corner + 1, 0, n);
        } else if (mode == MODE_HOR) {
            for (int y = 0; y < n; y++) {
                memset(pred + y * n, LEFT(y), n);
            }
        } else if (mode >= 18) {
            hevc_angular(mode, n, corner, pred);
        } else {
            hevc_angular(mode, n, corner, rows);
            for (int a = 0; a < n; a++) {
                for (int b = 0; b < n; b++) {
                    pred[b * n + a] = rows[a * n + b];
                }
            }
        }
        if (edge && mode == MODE_VER) {
            for (int y = 0; y < n; y++) {
                pred[y * n] = MIN(MAX(TOP(0) + ((LEFT(y) - *corner) >> 1),
                                      0), 255);
            }
        } else if (edge && mode == MODE_HOR) {
            for (int x = 0; x < n; x++) {
                pred[x] = MIN(MAX(LEFT(0) + ((TOP(x) - *corner) >> 1), 0),
                              255);
            }
        }
    }
#undef LEFT
#undef TOP
}

/* Transform and quantization */

#if defined(__clang__)
#define HEVC_SHUF2(v, w, a, b, c, d, e, f, g, h) \
    __builtin_shufflevector(v, w, a, b, c, d, e, f, g, h)
#else
#define HEVC_SHUF2(v, w, a, b, c, d, e, f, g, h) \
    __builtin_shuffle(v, w, ((hevc_v8h) { a, b, c, d, e, f, g, h }))
#endif

/* What of a block's arithmetic a host may have faster instructions for */
typedef struct HevcKern {
    bool (*fdct)(const int16_t *res, int log2, int16_t *coef, int top);
    void (*idct)(const int16_t *d, int log2, int nx, int ny, int16_t *res);
    bool (*quant)(const int16_t *coef, const uint16_t *qc, int size,
                  uint32_t offset, int qbits, int16_t *level, int32_t *q);
    void (*dequant)(const int16_t *level, const uint8_t *m, int size,
                    int scale, int per, int shift, int16_t *d);
    void (*diff)(int n, const uint8_t *src, int ss, const uint8_t *pred,
                 int ps, int16_t *r, uint32_t *sad, uint32_t *ssd);
    void (*recon)(int n, const uint8_t *src, int ss, const uint8_t *pred,
                  int ps, const int16_t *r, uint8_t *dst, int ds,
                  uint32_t *ssd);
    void (*ssd)(int n, const uint8_t *a, int as, const uint8_t *b, int bs,
                uint32_t *ssd);
    uint32_t (*satd)(const uint8_t *src, int ss, const uint8_t *pred, int ps,
                     int n);
    void (*mc_h)(const uint8_t *src, int ss, int n, int rows, int taps,
                 const int8_t *t, int16_t *out);
    void (*mc_v)(const int16_t *in, int n, int rows, int taps, const int8_t *t,
                 uint8_t *dst, int ds);
} HevcKern;

/*
 * @f for blocks of a size the compiler knows; those under the variant's lanes
 * are @base's
 */
#define HK_SIZES(n, f, base, ...)                                           \
    do {                                                                    \
        if (n == 32) {                                                      \
            f(32, __VA_ARGS__);                                             \
        } else if (n == 16) {                                               \
            f(16, __VA_ARGS__);                                             \
        } else if (HK_LANES == 16) {                                        \
            base(n, __VA_ARGS__);                                           \
        } else if (n == 8) {                                                \
            f(8, __VA_ARGS__);                                              \
        } else {                                                            \
            f(4, __VA_ARGS__);                                              \
        }                                                                   \
    } while (0)

#define HK_UNROLL   _Pragma("GCC unroll 32")

#define HK(name)    hevc_##name##_base
#define HK_ATTR
#define HK_AI       QEMU_ALWAYS_INLINE
#define HK_LO(v, w) HEVC_SHUF2(v, w, 0, 8, 1, 9, 2, 10, 3, 11)
#define HK_HI(v, w) HEVC_SHUF2(v, w, 4, 12, 5, 13, 6, 14, 7, 15)
#include "ingenic-avpu-hevc-kern.c.inc"
#undef HK
#undef HK_ATTR
#undef HK_AI
#undef HK_LO
#undef HK_HI

#ifdef CONFIG_AVX2_OPT
#define HK(name)    hevc_##name##_avx2
#define HK_AVX2
#define HK_ATTR     __attribute__((target("avx2")))
#define HK_AI       QEMU_ALWAYS_INLINE HK_ATTR
#define HK_LO(v, w) \
    ((hevc_v_avx2)_mm256_unpacklo_epi16((__m256i)(v), (__m256i)(w)))
#define HK_HI(v, w) \
    ((hevc_v_avx2)_mm256_unpackhi_epi16((__m256i)(v), (__m256i)(w)))
#include "ingenic-avpu-hevc-kern.c.inc"
#undef HK
#undef HK_AVX2
#undef HK_ATTR
#undef HK_AI
#undef HK_LO
#undef HK_HI
#endif

static const HevcKern *hevc_kern = &hevc_kern_base;

#ifdef CONFIG_AVX2_OPT
/* Once: pictures of several channels are coded at the same time */
static void __attribute__((constructor)) hevc_kern_init(void)
{
    if (cpuinfo_init() & CPUINFO_AVX2) {
        hevc_kern = &hevc_kern_avx2;
    }
}
#endif

/* 7.4.9.11: the scan of an intra block's coefficients, by its mode */
static int hevc_scan_idx(int mode, int log2, int cidx)
{
    if (log2 == 2 || (log2 == 3 && !cidx)) {
        if (mode >= 6 && mode <= 14) {
            return 2;
        }
        if (mode >= 22 && mode <= 30) {
            return 1;
        }
    }
    return 0;
}

#ifndef CONFIG_AVX2_OPT
/* The levels of a row of four that are not 0, from bit 0 */
static inline uint32_t hevc_row_mask(const int16_t *lv)
{
    return (lv[0] != 0) | (lv[1] != 0) << 1 | (lv[2] != 0) << 2 |
           (lv[3] != 0) << 3;
}
#endif

/* Those of the 4x4 group at @g, rows @n apart, a bit each, row by row */
static inline uint32_t hevc_group_mask(const int16_t *g, int n)
{
#ifdef CONFIG_AVX2_OPT
    __m128i a = _mm_unpacklo_epi64(
        _mm_loadl_epi64((const __m128i *)g),
        _mm_loadl_epi64((const __m128i *)(g + n)));
    __m128i b = _mm_unpacklo_epi64(
        _mm_loadl_epi64((const __m128i *)(g + 2 * n)),
        _mm_loadl_epi64((const __m128i *)(g + 3 * n)));

    return 0xffff ^ _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_packs_epi16(a, b),
                                                     _mm_setzero_si128()));
#else
    uint64_t r[4];

    for (int y = 0; y < 4; y++) {
        memcpy(&r[y], g + y * n, sizeof(r[y]));
    }
    if (!(r[0] | r[1] | r[2] | r[3])) {
        return 0;
    }
    return hevc_row_mask(g) | hevc_row_mask(g + n) << 4 |
           hevc_row_mask(g + 2 * n) << 8 | hevc_row_mask(g + 3 * n) << 12;
#endif
}

/* The same by their place in the scan */
static inline uint32_t hevc_scan_mask(const int16_t *g, int n, int scan_idx)
{
    uint32_t m = hevc_group_mask(g, n);

    return tables.scan_mask[scan_idx][0][m & 255] |
           tables.scan_mask[scan_idx][1][m >> 8];
}

/*
 * Sign data hiding: where a 4x4 group's significant levels span more than
 * four scan positions, the decoder takes the sign of the first from the
 * parity of their sum. Where that parity is wrong, step by one the level,
 * from the first to the last, that moves least from its unrounded value
 * (@q, << qbits, signed). @g and @q are the group's, rows @n apart, @mask its
 * levels in scan order.
 */
static void hevc_hide_sign(int16_t *g, const int32_t *q, int n, uint32_t mask,
                           int qbits, const uint8_t (*scan)[2])
{
    int first = ctz32(mask), last = 31 - clz32(mask), best = 0, step = 0;
    int32_t best_cost = INT32_MAX, one = 1 << qbits;
    uint32_t sum = 0;

    if (last - first <= 3) {
        return;
    }
    /* a level's parity is its magnitude's */
    for (int y = 0; y < 4; y++) {
        sum ^= g[y * n] ^ g[y * n + 1] ^ g[y * n + 2] ^ g[y * n + 3];
    }
    if ((sum & 1) == (g[scan[first][1] * n + scan[first][0]] < 0)) {
        return;
    }
    for (int p = first; p <= last; p++) {
        int i = scan[p][1] * n + scan[p][0];
        int32_t l = abs(g[i]), d = abs(q[i]) - (l << qbits);
        int32_t up = abs(d - one) - abs(d), down = abs(d + one) - abs(d);

        /* the first and last stay significant */
        if (l > (p == first || p == last) && down < best_cost) {
            best_cost = down;
            best = i;
            step = -1;
        }
        if (up < best_cost) {
            best_cost = up;
            best = i;
            step = 1;
        }
    }
    if (g[best] ? g[best] < 0 : q[best] < 0) {
        step = -step;
    }
    g[best] += step;
}

/*
 * Hide the signs of a block's levels where it has @q, and find how many of
 * its first columns and rows hold all of its levels. Returns how many sign
 * bins they take at least
 */
static int hevc_tidy(int16_t *level, const int32_t *q, int log2, int qbits,
                     int scan_idx, int *nx, int *ny)
{
    int n = 1 << log2, signs = 0;

    *nx = *ny = 0;
    for (int y = 0; y < n; y += 4) {
        for (int x = 0; x < n; x += 4) {
            int16_t *g = level + y * n + x;
            uint32_t m = hevc_group_mask(g, n);
            int k;

            if (!m) {
                continue;
            }
            if (q && (m & (m - 1))) {
                hevc_hide_sign(g, q + y * n + x, n,
                               tables.scan_mask[scan_idx][0][m & 255] |
                               tables.scan_mask[scan_idx][1][m >> 8],
                               qbits, tables.scan[scan_idx][2]);
                m = hevc_group_mask(g, n);
            }
            /* the bits of 16, in place of what may be a library's */
            k = m - (m >> 1 & 0x5555);
            k = (k & 0x3333) + (k >> 2 & 0x3333);
            k = ((k + (k >> 4)) & 0x0f0f) * 0x0101 >> 8 & 31;
            signs += k - (k > 1);
            *ny = MAX(*ny, y + 4 - (clz32(m << 16) >> 2));
            m |= m >> 8;
            m |= m >> 4;
            *nx = MAX(*nx, x + 32 - clz32(m & 15));
        }
    }
    return signs;
}

static const int8_t dst4[4][4] = {
    { 29, 55, 74, 84 }, { 74, 74, 0, -74 }, { 84, -29, -74, 55 },
    { 55, -84, 74, -29 },
};

/* The 4x4 DST-VII of an intra luma block, 8.6.4.2's matrix both ways */
static void hevc_fdst4(const int16_t *res, int16_t *coef)
{
    int32_t tmp[16];

    for (int y = 0; y < 4; y++) {
        for (int k = 0; k < 4; k++) {
            int sum = 0;

            for (int x = 0; x < 4; x++) {
                sum += dst4[k][x] * res[y * 4 + x];
            }
            tmp[y * 4 + k] = (sum + 1) >> 1;
        }
    }
    for (int k = 0; k < 4; k++) {
        for (int x = 0; x < 4; x++) {
            int sum = 0;

            for (int y = 0; y < 4; y++) {
                sum += dst4[k][y] * tmp[y * 4 + x];
            }
            coef[k * 4 + x] = (sum + 128) >> 8;
        }
    }
}

static void hevc_idst4(const int16_t *d, int16_t *res)
{
    int32_t g[16];

    for (int x = 0; x < 4; x++) {
        for (int y = 0; y < 4; y++) {
            int sum = 0;

            for (int k = 0; k < 4; k++) {
                sum += dst4[k][y] * d[k * 4 + x];
            }
            g[y * 4 + x] = MIN(MAX((sum + 64) >> 7, -32768), 32767);
        }
    }
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            int sum = 0;

            for (int k = 0; k < 4; k++) {
                sum += dst4[k][x] * g[y * 4 + k];
            }
            res[y * 4 + x] = (sum + 2048) >> 12;
        }
    }
}

/*
 * The transform of a 4x4 luma block's residual: the intra DST, a skipped
 * transform, or (HEVC_TX_AUTO) whichever leaves the levels nearer the
 * coefficients (MEASURED, T31 EL150: 95.5% of 46k blocks)
 */
enum { HEVC_TX_DCT, HEVC_TX_DST, HEVC_TX_SKIP, HEVC_TX_AUTO };

/* A skipped transform's coefficients scale as the DCT's and DST's do */
#define HEVC_TS_SHIFT 5

/*
 * A coefficient that has no level whatever its place, or 0: one is zero
 * below (2^qbits - rounding) over the scale of the smallest weight of any
 * list (16), less 3 for the rounding of the transform's two stages
 */
static int hevc_top_coef(int log2, int qp, int round)
{
    int qbits = 21 + qp / 6 - log2;
    int top = ((1u << qbits) - ((uint32_t)round << (qbits - 9)) - 1) /
              quant_scale[qp % 6];

    return MAX(top - 3, 0);
}

/*
 * Quantize the residual of an n x n block, or its transform @dct; returns
 * whether any level is left (as hevc_tidy() counts them), and then the
 * decoder's residual from them in res. @tx: how the block is transformed;
 * @ts, for HEVC_TX_AUTO, says if it was skipped.
 */
static int hevc_quant_of(int16_t *res, const int16_t *dct, int log2, int qp,
                         bool flat, bool sdh, bool inter, int round,
                         int scan_idx, int16_t *level, int tx, bool *ts)
{
    int n = 1 << log2, size = n * n;
    const uint8_t *m = inter && !flat ? tables.scale_inter[log2 - 2] :
                                        tables.scale[flat][log2 - 2];
    const uint16_t *qc = inter && !flat ?
                         tables.quant_inter[qp % 6][log2 - 2] :
                         tables.quant[flat][qp % 6][log2 - 2];
    int qbits = 21 + qp / 6 - log2, nx, ny, signs;
    uint32_t offset = (uint32_t)round << (qbits - 9);
    QEMU_UNINITIALIZED int32_t q[32 * 32];
    QEMU_UNINITIALIZED int16_t coef[32 * 32], d[32 * 32];
    bool any = false;

    for (int i = 0; i < size && !any; i++) {
        any = dct || res[i] != 0;
    }
    if (!any) {
        memset(level, 0, size * sizeof(*level));
        return false;
    }
    if (tx == HEVC_TX_AUTO) {
        QEMU_UNINITIALIZED int16_t coef_s[16], level_s[16];
        QEMU_UNINITIALIZED int32_t q_s[16];
        double dd = 0, dt = 0;
        bool any_s;

        hevc_fdst4(res, coef);
        for (int i = 0; i < 16; i++) {
            coef_s[i] = res[i] * (1 << HEVC_TS_SHIFT);
        }
        any = hevc_kern->quant(coef, qc, 16, offset, qbits, level, q);
        any_s = hevc_kern->quant(coef_s, qc, 16, offset, qbits, level_s, q_s);
        for (int i = 0; i < 16; i++) {
            double ex = (double)abs(q[i]) -
                        (double)abs(level[i]) * (1 << qbits);
            double et = (double)abs(q_s[i]) -
                        (double)abs(level_s[i]) * (1 << qbits);

            dd += ex * ex;
            dt += et * et;
        }
        tx = dt < dd ? HEVC_TX_SKIP : HEVC_TX_DST;
        if (tx == HEVC_TX_SKIP) {
            any = any_s;
            memcpy(level, level_s, sizeof(level_s));
            memcpy(q, q_s, sizeof(q_s));
        }
        *ts = tx == HEVC_TX_SKIP;
    } else {
        if (tx == HEVC_TX_DST) {
            hevc_fdst4(res, coef);
        } else if (tx == HEVC_TX_SKIP) {
            for (int i = 0; i < 16; i++) {
                coef[i] = res[i] * (1 << HEVC_TS_SHIFT);
            }
        } else if (!dct &&
                   !hevc_kern->fdct(res, log2, coef,
                                    hevc_top_coef(log2, qp, round))) {
            return 0;
        }
        any = hevc_kern->quant(dct ?: coef, qc, size, offset, qbits, level,
                               sdh ? q : NULL);
    }
    if (!any) {
        return false;
    }
    signs = hevc_tidy(level, sdh ? q : NULL, log2, qbits, scan_idx, &nx, &ny);
    hevc_kern->dequant(level, m, tx == HEVC_TX_DCT ? ny * n : size,
                       level_scale[qp % 6], qp / 6, 3 + log2, d);
    if (tx == HEVC_TX_DST) {
        hevc_idst4(d, res);
        return signs;
    }
    if (tx == HEVC_TX_SKIP) {
        for (int i = 0; i < 16; i++) {
            res[i] = (d[i] + (1 << (HEVC_TS_SHIFT - 1))) >> HEVC_TS_SHIFT;
        }
        return signs;
    }
    if (nx == 1 && ny == 1) {
        /* a flat block: the two stages of the inverse transform on one term */
        int t = MIN(MAX((64 * d[0] + 64) >> 7, -32768), 32767);

        for (int i = 0; i < size; i++) {
            res[i] = (64 * t + 2048) >> 12;
        }
        return signs;
    }
    hevc_kern->idct(d, log2, nx, ny, res);
    return signs;
}

static int hevc_quant(int16_t *res, int log2, int qp, bool flat, bool sdh,
                      bool inter, int round, int scan_idx, int16_t *level,
                      int tx, bool *ts)
{
    return hevc_quant_of(res, NULL, log2, qp, flat, sdh, inter, round,
                         scan_idx, level, tx, ts);
}

/* Whether an inter block of these coefficients has a level at @round */
static bool hevc_has_level(const int16_t *dct, int log2, int qp, bool flat,
                           int round)
{
    const uint16_t *qc = flat ? tables.quant[1][qp % 6][log2 - 2] :
                                tables.quant_inter[qp % 6][log2 - 2];
    int qbits = 21 + qp / 6 - log2;

    return hevc_kern->quant(dct, qc, 1 << (2 * log2),
                            (uint32_t)round << (qbits - 9), qbits, NULL, NULL);
}

/*
 * Whether a residual of @sad (the sum of its absolute values) and @ssd (of
 * their squares) quantizes to nothing whatever its shape. The transform's
 * gain is 128 / n, and a coefficient is at most a basis function's 2 / n of
 * @sad or, by Parseval, the root of @ssd.
 */
static bool hevc_levels_vanish(uint32_t sad, uint32_t ssd, int log2, int qp,
                               int round)
{
    uint64_t top = hevc_top_coef(log2, qp, round);

    return ((uint64_t)sad * 256 >> (2 * log2)) <= top ||
           (uint64_t)ssd * 128 * 128 <= (top << log2) * (top << log2);
}

/*
 * The rounding of an intra block's levels, /512: a third, but for a picture
 * with its own rounding for the intra blocks of its P pictures, and one
 * that takes it down with the QP above 24 (the T32's I pictures code fewer
 * coefficients the coarser the QP: MEASURED, a camera scene's at slice QPs
 * 24 to 36 against the model's with the same block QPs, 205 / 112 / 60 /
 * 37 KB against 205 / 109 / 56 / 33 with 8 a QP)
 */
static int hevc_intra_round(const IngenicAvpuPic *pic, int qp)
{
    int r = pic->intra || !pic->p_intra_round ? 171 : pic->p_intra_round;

    if (pic->intra && pic->round_slope) {
        r = MAX(r - pic->round_slope * MAX(qp - 24, 0), 40);
    }
    return r;
}

/*
 * The EL200's P blocks keep a level only where the residual reaches nearly a
 * whole step (MEASURED, T41NQ: static content's chroma residual of 1 or 2
 * levels is coded and a luma block of a pan's quantization error is not)
 */
#define HEVC_EL200_P_ROUND 5

static int hevc_inter_round(const IngenicAvpuPic *pic)
{
    return pic->el200_p ? HEVC_EL200_P_ROUND : hevc_intra_round(pic, 0);
}

/*
 * Predict from the reference samples @ref, quantize and reconstruct one
 * block; returns its cbf, as hevc_tidy() counts its levels
 */
static int hevc_block(const HevcAn *a, int cidx, int x0, int y0, int log2,
                      int mode, const uint8_t *ref, const uint8_t *filt,
                      int16_t *level, bool *ts)
{
    const HevcEnc *e = a->e;
    int n = 1 << log2, sub = cidx ? 2 : 1, stride = e->w / sub;
    int ss = e->src_stride[cidx], qp = cidx ? a->qp_c[cidx - 1] : a->qp;
    QEMU_UNINITIALIZED uint8_t pred[32 * 32];
    QEMU_UNINITIALIZED int16_t res[32 * 32];
    const uint8_t *src = e->src[cidx] + y0 * ss + x0;
    uint8_t *rec = a->out[cidx] + y0 * stride + x0;
    int round = hevc_intra_round(e->pic, qp);
    int tx = cidx || log2 != 2 ? HEVC_TX_DCT :
             ts && e->syn->transform_skip && e->pic->ts_pick ? HEVC_TX_AUTO :
             HEVC_TX_DST;
    uint32_t sad, ssd;
    int signs = 0;

    hevc_predict(mode, cidx, n, ref, filt, pred);
    hevc_kern->diff(n, src, ss, pred, n, res, &sad, &ssd);
    if (tx != HEVC_TX_DCT ||
        !hevc_levels_vanish(sad, ssd, log2, qp, round)) {
        signs = hevc_quant(res, log2, qp, !e->pic->scaling_list,
                           e->syn->sign_hiding, false, round,
                           hevc_scan_idx(mode, log2, cidx), level, tx, ts);
    }
    if (signs) {
        hevc_kern->recon(n, src, ss, pred, n, res, rec, stride, &ssd);
    } else {
        hevc_copy(rec, stride, pred, n, n);
    }
    return signs;
}

static void hevc_set_map(const HevcEnc *e, uint8_t *map, int x0, int y0, int n,
                         int v)
{
    uint8_t *m = map + (y0 >> 2) * e->w4 + (x0 >> 2);

    /* lengths the compiler knows */
    if (n == 32) {
        for (int y = 0; y < 8; y++) {
            memset(m + y * e->w4, v, 8);
        }
    } else if (n == 16) {
        for (int y = 0; y < 4; y++) {
            memset(m + y * e->w4, v, 4);
        }
    } else {
        for (int y = 0; y < n >> 2; y++) {
            memset(m + y * e->w4, v, n >> 2);
        }
    }
}

static void hevc_mpm(const HevcEnc *e, const uint8_t *map, int x0, int y0,
                     int *cand)
{
    int a = MODE_DC, b = MODE_DC;

    if (x0 > 0) {
        a = map[(y0 >> 2) * e->w4 + ((x0 - 1) >> 2)];
    }
    if (y0 > 0 && (y0 & ((1 << e->syn->log2_ctb) - 1))) {
        b = map[((y0 - 1) >> 2) * e->w4 + (x0 >> 2)];
    }
    if (a == b) {
        if (a < 2) {
            cand[0] = MODE_PLANAR;
            cand[1] = MODE_DC;
            cand[2] = MODE_VER;
        } else {
            cand[0] = a;
            cand[1] = 2 + ((a + 29) % 32);
            cand[2] = 2 + ((a - 2 + 1) % 32);
        }
    } else {
        cand[0] = a;
        cand[1] = b;
        cand[2] = a != MODE_PLANAR && b != MODE_PLANAR ? MODE_PLANAR :
                  a != MODE_DC && b != MODE_DC ? MODE_DC : MODE_VER;
    }
}

static uint32_t hevc_satd4(const int16_t *r)
{
    int t[16];
    uint32_t sum = 0;

    for (int y = 0; y < 4; y++) {
        int a = r[y * 4] + r[y * 4 + 3], b = r[y * 4 + 1] + r[y * 4 + 2];
        int c = r[y * 4] - r[y * 4 + 3], d = r[y * 4 + 1] - r[y * 4 + 2];

        t[y * 4] = a + b;
        t[y * 4 + 1] = c + d;
        t[y * 4 + 2] = a - b;
        t[y * 4 + 3] = c - d;
    }
    for (int x = 0; x < 4; x++) {
        int a = t[x] + t[12 + x], b = t[4 + x] + t[8 + x];
        int c = t[x] - t[12 + x], d = t[4 + x] - t[8 + x];

        sum += abs(a + b) + abs(c + d) + abs(a - b) + abs(c - d);
    }
    return sum;
}

/*
 * SATD of an n x n block of @src against @pred, in 8x8 transforms (4x4 for
 * a 4x4 block), a quarter of their sum
 */
static uint32_t hevc_satd(const uint8_t *src, int stride, const uint8_t *pred,
                          int n)
{
    if (n == 4) {
        int16_t res[16];

        for (int y = 0; y < 4; y++) {
            for (int x = 0; x < 4; x++) {
                res[y * 4 + x] = src[y * stride + x] - pred[y * 4 + x];
            }
        }
        return (hevc_satd4(res) + 2) >> 2;
    }
    return hevc_kern->satd(src, stride, pred, n, n);
}

/*
 * The bits a mode weighs against its SATD, 1/16 of a sample's difference
 * each: MEASURED on a T32's I pictures, where the mode that is least by
 * SATD + this x the bits of its signalling is the camera's for 80% of the
 * luma blocks, against 70% for the SATD alone. It grows as 2 ^ (QP / 14),
 * and with the size of the block (x1, 2, 8 for 8, 16, 32)
 */
static const uint16_t intra_lambda[52] = {
    54, 57, 59, 62, 66, 69, 72, 76, 80, 84, 88, 93, 98, 102, 108, 113, 119,
    125, 131, 138, 145, 152, 160, 168, 177, 186, 195, 205, 215, 226, 238,
    250, 263, 276, 290, 305, 320, 336, 353, 371, 390, 410, 431, 453, 476,
    500, 525, 552, 580, 609, 640, 672,
};

static int64_t hevc_mode_lambda(int qp, int log2)
{
    return (int64_t)intra_lambda[MIN(MAX(qp, 0), 51)] *
           (log2 == 3 ? 1 : log2 == 4 ? 2 : 8);
}

/* The bits of mode @m with the MPM candidates @cand, as MEASURED */
static int hevc_mode_bits(const int *cand, int m)
{
    return m == cand[0] ? 2 : m == cand[1] || m == cand[2] ? 3 : 7;
}

static const uint8_t chroma_modes[4] = { MODE_PLANAR, MODE_VER, MODE_HOR,
                                         MODE_DC };

/*
 * The chroma mode of an I picture's block: of planar, vertical, horizontal,
 * DC and the luma's, the least SATD of Cb and Cr and of the mode's bits, as
 * the luma's (MEASURED on a T32's: the camera's is this for 91 to 96% of
 * its blocks, and the luma's mode for 65 to 88%)
 */
static int hevc_pick_chroma(const HevcAn *a, int x0, int y0, int log2,
                            int luma, uint8_t *const ref[3])
{
    const HevcEnc *e = a->e;
    int n = 1 << (log2 - 1), best = 4;
    int64_t lam = hevc_mode_lambda(a->qp, MIN(log2, 4)) * 9 / 20;
    int64_t best_cost = INT64_MAX;
    QEMU_UNINITIALIZED uint8_t pred[16 * 16];

    for (int k = 4; k >= 0; k--) {
        int mode = k == 4 ? luma : chroma_modes[k];
        int64_t cost = lam * (k == 4 ? 1 : 3);

        if (k < 4 && mode == luma) {
            continue;
        }
        for (int i = 1; i < 3; i++) {
            hevc_predict(mode, i, n, ref[i], NULL, pred);
            cost += (int64_t)hevc_satd(e->src[i] + (y0 / 2) * e->src_stride[i] +
                                       x0 / 2, e->src_stride[i], pred, n) * 16;
        }
        if (cost < best_cost) {
            best_cost = cost;
            best = k;
        }
    }
    return best;
}

/*
 * The intra mode that predicts a luma block best: P pictures take the least
 * SAD of vertical, horizontal and DC, and DC for 8x8 blocks; I pictures
 * the least SATD with the cost of the mode's bits of any but 34, which
 * the T32 never codes
 */
static int hevc_pick_mode(const HevcAn *a, int x0, int y0, int log2,
                          const uint8_t *ref, const uint8_t *filt,
                          uint32_t *min_satd)
{
    static const uint8_t modes[] = { MODE_VER, MODE_HOR, MODE_DC };
    const HevcEnc *e = a->e;
    int n = 1 << log2, best = MODE_DC;
    int64_t best_cost = INT64_MAX;
    QEMU_UNINITIALIZED uint8_t pred[32 * 32];

    if (!e->ref[0]) {
        int cand[3];
        int64_t lam = hevc_mode_lambda(a->qp, log2);
        const uint8_t *src = e->src[0] + y0 * e->src_stride[0] + x0;
        QEMU_UNINITIALIZED uint8_t srct[32 * 32];

        for (int y = 0; y < n; y++) {
            for (int x = 0; x < n; x++) {
                srct[x * n + y] = src[y * e->src_stride[0] + x];
            }
        }
        hevc_mpm(e, e->amode, x0, y0, cand);
        if (min_satd) {
            *min_satd = UINT32_MAX;
        }
        /*
         * The EL200's: a rough pass over every fourth angle and the MPMs,
         * then the angles two and one either side of the best (the 35
         * of the others, and the HERA's 34)
         */
        uint64_t todo, tried = 0;
        int pass = 0;

        if (a->fast || a->pick_fast) {
            todo = 3ull << 0 | 1ull << MODE_VER | 1ull << MODE_HOR |
                   1ull << a->hint;
        } else if (e->pic->intra_nxn) {
            todo = 3ull | 1ull << cand[0] | 1ull << cand[1] | 1ull << cand[2];
            for (int m = 2; m < 35; m += 4) {
                todo |= 1ull << m;
            }
        } else {
            todo = (1ull << 34) - 1;
        }
        while (todo) {
            for (int m = 0; m < 35; m++) {
                const uint8_t *r = hevc_mode_filtered(m, n) ? filt : ref;
                uint32_t satd;
                int64_t cost;

                if (!(todo >> m & 1)) {
                    continue;
                }
                tried |= 1ull << m;

                /*
                 * An angular mode's rows are the prediction or its
                 * transpose, and the transpose of both changes no SATD
                 */
                if (m == MODE_VER || m == MODE_HOR || m < 2) {
                    hevc_predict(m, 0, n, ref, filt, pred);
                    satd = hevc_satd(src, e->src_stride[0], pred, n);
                } else {
                    hevc_angular(m, n, r + 2 * n, pred);
                    satd = m >= 18 ?
                           hevc_satd(src, e->src_stride[0], pred, n) :
                           hevc_satd(srct, n, pred, n);
                }
                if (min_satd && satd < *min_satd) {
                    *min_satd = satd;
                }
                cost = (int64_t)satd * 16 + lam * hevc_mode_bits(cand, m);
                if (cost < best_cost) {
                    best_cost = cost;
                    best = m;
                }
            }
            todo = 0;
            if (!a->fast && !a->pick_fast && e->pic->intra_nxn && best > 1 &&
                pass < 2) {
                int d = 2 >> pass;

                for (int m = best - d; m <= best + d; m += 2 * d) {
                    if (m >= 2 && m <= 34 && !(tried >> m & 1)) {
                        todo |= 1ull << m;
                    }
                }
            }
            pass++;
        }
        hevc_set_map(e, e->amode, x0, y0, n, best);
        return best;
    }
    if (log2 == LOG2_MIN_CB) {
        return MODE_DC;
    }
    for (int i = 0; i < ARRAY_SIZE(modes); i++) {
        uint32_t sad;

        hevc_predict(modes[i], 0, n, ref, NULL, pred);
        sad = hevc_sad(e->src[0] + y0 * e->src_stride[0] + x0,
                       e->src_stride[0], pred, n, n, n);
        if (sad < best_cost) {
            best_cost = sad;
            best = modes[i];
        }
        if (!sad) {
            break;
        }
    }
    return best;
}

/* Syntax */

static inline void bins_ctx(HevcBinBuf *o, int ctx, int bin)
{
    o->ctx[o->b.nctx++] = ctx << 1 | bin;
}

static inline void bins_raw(HevcBinBuf *o, uint32_t v, int n)
{
    o->raw[o->b.nraw++] = (uint32_t)n << 24 | v;
    o->b.bypass += n;
}

static void hevc_last(HevcBinBuf *o, int x, int y, int log2, int cidx)
{
    int offset = cidx ? 15 : 3 * (log2 - 2) + ((log2 - 1) >> 2);
    int shift = cidx ? log2 - 2 : (log2 + 1) >> 2;
    int max = (log2 << 1) - 1;
    int gx = last_group[x], gy = last_group[y];

    for (int i = 0; i < gx; i++) {
        bins_ctx(o, CTX_LAST_X + offset + (i >> shift), 1);
    }
    if (gx < max) {
        bins_ctx(o, CTX_LAST_X + offset + (gx >> shift), 0);
    }
    for (int i = 0; i < gy; i++) {
        bins_ctx(o, CTX_LAST_Y + offset + (i >> shift), 1);
    }
    if (gy < max) {
        bins_ctx(o, CTX_LAST_Y + offset + (gy >> shift), 0);
    }
    if (gx > 3) {
        bins_raw(o, x - last_group_min[gx], (gx >> 1) - 1);
    }
    if (gy > 3) {
        bins_raw(o, y - last_group_min[gy], (gy >> 1) - 1);
    }
}

static void hevc_remaining(HevcBinBuf *o, uint32_t v, int rice)
{
    if (v < (4u << rice)) {
        int q = v >> rice;

        bins_raw(o, ((1 << (q + 1)) - 2) << rice | (v & ((1 << rice) - 1)),
                 q + 1 + rice);
    } else {
        int k = rice + 1, ones = 4;

        v -= 4 << rice;
        while (v >= (1u << k)) {
            v -= 1 << k;
            k++;
            ones++;
        }
        bins_raw(o, (1u << (ones + 1)) - 2, ones + 1);
        bins_raw(o, v, k);
    }
}

/*
 * residual_coding() of a block with a level, as bins; @ts is
 * transform_skip_flag, -1 where there is none
 */
static void hevc_binarize(HevcBinBuf *o, const int16_t *level, int log2,
                          int cidx, int scan_idx, int ts, bool sign_hiding)
{
    static const uint16_t place[16] = {
        0x8000, 0x4000, 0x2000, 0x1000, 0x800, 0x400, 0x200, 0x100,
        0x80, 0x40, 0x20, 0x10, 8, 4, 2, 1,
    };
    int n = 1 << log2, log2sb = log2 - 2, nsb = 1 << log2sb;
    const uint8_t (*sb_scan)[2] = tables.scan[scan_idx][log2sb];
    const uint8_t (*scan)[2] = tables.scan[scan_idx][2];
    uint8_t csbf[9][9] = { { 0 } };
    int last_sb = nsb * nsb, last_pos, c1 = 1, nrun = 0;
    int ctx_at = 0, raw_at = 0;
    uint32_t mask = 0;

    o->b.bypass = 0;
    o->b.groups = o->b.nctx = o->b.nraw = 0;
    while (!mask) {
        const int16_t *g;

        last_sb--;
        g = level + (sb_scan[last_sb][1] * n + sb_scan[last_sb][0]) * 4;
        mask = hevc_scan_mask(g, n, scan_idx);
    }
    last_pos = 31 - clz32(mask);
    if (ts >= 0) {
        bins_ctx(o, CTX_TRANSFORM_SKIP + !!cidx, ts);
    }
    {
        int lx = sb_scan[last_sb][0] * 4 + scan[last_pos][0];
        int ly = sb_scan[last_sb][1] * 4 + scan[last_pos][1];

        /* a vertical scan codes the position transposed */
        hevc_last(o, scan_idx == 2 ? ly : lx, scan_idx == 2 ? lx : ly,
                  log2, cidx);
    }
    if (o->b.nraw) {
        ctx_at = o->run[nrun++] = o->b.nctx;
        raw_at = o->run[nrun++] = o->b.nraw;
    }

    for (int i = last_sb; i >= 0; i--) {
        int xs = sb_scan[i][0], ys = sb_scan[i][1];
        const int16_t *g = level + (ys * n + xs) * 4;
        int abs_level[16], nsig, first_g1 = -1, ctx_set, base;
        int from = i == last_sb ? 16 - last_pos : 0;
        const uint16_t *sig;
        uint16_t *out;
        uint32_t signs = 0, todo;
        bool infer_dc = false, escape = false, hidden;

        if (i < last_sb) {
            mask = hevc_scan_mask(g, n, scan_idx);
        }
        if (i < last_sb && i > 0) {
            bins_ctx(o, CTX_CSBF + (csbf[xs + 1][ys] | csbf[xs][ys + 1]) +
                        (cidx ? 2 : 0), mask != 0);
            if (!mask) {
                continue;
            }
            infer_dc = true;
        }
        csbf[xs][ys] = 1;

        base = CTX_SIG + (cidx ? 27 : 0);
        if (log2 == 2) {
            sig = tables.sig[scan_idx][4];
        } else {
            sig = tables.sig[scan_idx][csbf[xs + 1][ys] |
                                       csbf[xs][ys + 1] << 1];
            if (!cidx) {
                base += (i ? 3 : 0) +
                        (log2 == 3 ? (scan_idx ? 15 : 9) : 21);
            } else {
                base += log2 == 3 ? 9 : 12;
            }
        }
        /* from the place before the last level's, or all, to the first */
        out = o->ctx + o->b.nctx;
        if (!from) {
            for (int k = 0; k < 16; k++) {
                out[k] = 2 * base + sig[k] + ((mask & place[k]) != 0);
            }
        } else {
            for (int k = from; k < 16; k++) {
                *out++ = 2 * base + sig[k] + ((mask & place[k]) != 0);
            }
            out -= 16;
        }
        if (from < 16) {
            if (!i) {
                /* the block's first place has a context to itself */
                out[15] = 2 * (CTX_SIG + (cidx ? 27 : 0)) + (mask & 1);
            }
            /* a group's first is not coded where it must hold a level */
            o->b.nctx += 16 - from - (infer_dc && mask == 1);
        }
        if (!mask) {
            continue;
        }
        nsig = 0;
        for (todo = mask; todo; nsig++) {
            int k = 31 - clz32(todo);
            int v = g[scan[k][1] * n + scan[k][0]];

            abs_level[nsig] = abs(v);
            signs = signs << 1 | (v < 0);
            todo ^= 1u << k;
        }
        /* the first one's sign in the parity, hevc_hide_signs() */
        hidden = sign_hiding && 31 - clz32(mask) - ctz32(mask) > 3;

        o->b.groups++;
        ctx_set = (i > 0 && !cidx) ? 2 : 0;
        if (c1 == 0) {
            ctx_set++;
        }
        c1 = 1;
        for (int k = 0; k < MIN(nsig, 8); k++) {
            int g1 = abs_level[k] > 1;

            bins_ctx(o, CTX_GT1 + (cidx ? 16 : 0) + ctx_set * 4 + c1, g1);
            if (g1) {
                c1 = 0;
                if (first_g1 < 0) {
                    first_g1 = k;
                } else {
                    escape = true;
                }
            } else if (c1 > 0 && c1 < 3) {
                c1++;
            }
        }
        if (first_g1 >= 0) {
            int g2 = abs_level[first_g1] > 2;

            bins_ctx(o, CTX_GT2 + (cidx ? 4 : 0) + ctx_set, g2);
            escape |= g2;
        }
        bins_raw(o, signs >> hidden, nsig - hidden);
        if (escape || nsig > 8) {
            int rice = 0, first2 = 1;

            for (int k = 0; k < nsig; k++) {
                int least = k < 8 ? 2 + first2 : 1;

                if (abs_level[k] >= least) {
                    hevc_remaining(o, abs_level[k] - least, rice);
                    if (abs_level[k] > 3 * (1 << rice)) {
                        rice = MIN(rice + 1, 4);
                    }
                }
                if (abs_level[k] >= 2) {
                    first2 = 0;
                }
            }
        }
        o->run[nrun++] = o->b.nctx - ctx_at;
        o->run[nrun++] = o->b.nraw - raw_at;
        ctx_at = o->b.nctx;
        raw_at = o->b.nraw;
    }
    if (o->b.nctx > ctx_at) {
        o->run[nrun++] = o->b.nctx - ctx_at;
        o->run[nrun++] = 0;
    }
    o->b.nrun = nrun;
}

static void *hevc_arena_get(HevcArena *a, size_t n)
{
    HevcChunk *c = a->top;
    void *p;

    n = DIV_ROUND_UP(n, 4);
    if (!c || c->used + n > ARRAY_SIZE(c->data)) {
        c = g_malloc(sizeof(*c));
        c->next = a->top;
        c->used = 0;
        a->top = c;
    }
    p = c->data + c->used;
    c->used += n;
    return p;
}

/* Everything in the arena is done with; it keeps one chunk if @keep */
static void hevc_arena_reset(HevcArena *a, bool keep)
{
    while (a->top && (!keep || a->top->next)) {
        HevcChunk *c = a->top;

        a->top = c->next;
        g_free(c);
    }
    if (a->top) {
        a->top->used = 0;
    }
}

/* The bins of a block's levels, in @a */
static HevcBins *hevc_bins_new(const HevcEnc *e, HevcArena *a,
                               const int16_t *level, int log2, int cidx,
                               int scan_idx, bool ts)
{
    QEMU_UNINITIALIZED HevcBinBuf o;
    HevcBins *b;
    uint16_t *p;

    hevc_binarize(&o, level, log2, cidx, scan_idx,
                  log2 == 2 && e->syn->transform_skip ? ts : -1,
                  e->syn->sign_hiding);
    b = hevc_arena_get(a, sizeof(*b) + o.b.nraw * 4 +
                          (o.b.nctx + o.b.nrun) * 2);
    b->h = o.b;
    memcpy(b->data, o.raw, o.b.nraw * 4);
    p = (uint16_t *)(b->data + o.b.nraw);
    memcpy(p, o.ctx, o.b.nctx * 2);
    memcpy(p + o.b.nctx, o.run, o.b.nrun * 2);
    return b;
}

/* residual_coding() */
static void hevc_residual(HevcEnc *e, const HevcBins *bins)
{
    cabac_play(&e->c, bins);
    e->st->coded_4x4 += bins->h.groups;
}

/*
 * cu_qp_delta_abs, a truncated unary prefix of up to 5 then EG0, and sign;
 * the decoder takes the QP modulo 52, so a step of over 26 wraps
 */
static void hevc_qp_delta(Cabac *c, int delta)
{
    int v, k = 0;

    delta += delta < -26 ? 52 : delta > 25 ? -52 : 0;
    v = abs(delta);

    for (int i = 0; i < MIN(v, 5); i++) {
        cabac_bin(c, CTX_QP_DELTA + !!i, 1);
    }
    if (v < 5) {
        cabac_bin(c, CTX_QP_DELTA + !!v, 0);
    } else {
        for (v -= 5; v >= 1 << k; k++) {
            cabac_bypass(c, 1, 1);
            v -= 1 << k;
        }
        cabac_bypass(c, 0, 1);
        cabac_bypass(c, v, k);
    }
    if (delta) {
        cabac_bypass(c, delta < 0, 1);
    }
}

static int hevc_qp_c(int qpi)
{
    static const uint8_t table[14] = {
        29, 30, 31, 32, 33, 33, 34, 34, 35, 35, 36, 36, 37, 37,
    };

    qpi = MIN(MAX(qpi, 0), 57);
    return qpi < 30 ? qpi : qpi > 43 ? qpi - 6 : table[qpi - 30];
}

static uint64_t hevc_ssd_luma(const HevcEnc *e, int x0, int y0, int n,
                              const uint8_t *p)
{
    uint32_t ssd;

    hevc_kern->ssd(n, e->src[0] + y0 * e->src_stride[0] + x0,
                   e->src_stride[0], p + y0 * e->w + x0, e->w, &ssd);
    return ssd;
}

/* The squared error of a coding block's samples in @p, all components */
static uint64_t hevc_ssd(const HevcEnc *e, int x0, int y0, int n,
                         const uint8_t *const p[3])
{
    uint64_t ssd = 0;

    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, m = n / sub, stride = e->w / sub;
        int xs = x0 / sub, ys = y0 / sub;

        uint32_t s;

        hevc_kern->ssd(m, e->src[i] + ys * e->src_stride[i] + xs,
                       e->src_stride[i], p[i] + ys * stride + xs, stride, &s);
        ssd += s;
    }
    return ssd;
}

static int64_t hevc_lambda(int qp)
{
    return tables.lambda[qp];
}

/*
 * Rounding of the levels of an inter block's residual, /512: 171 unless the
 * picture says otherwise (the HERA's P pictures), which the T31's records
 * agree with; this
 * and the lambda below are what the T32's pictures of a still scene with
 * sensor noise fit (the curve of size by QP)
 */
#define HEVC_ROUND_ZERO 85

/*
 * What a P picture's blocks are chosen by: the lambda above scaled to the
 * point where the size of a picture of a still scene with sensor noise
 * falls with the QP as a T32's does (MEASURED: its pictures at QP 27 to 29,
 * against this coder's with Gaussian noise added to a decoded camera scene)
 */
static int64_t hevc_p_lambda(int qp)
{
    return hevc_lambda(qp) * 19 / 10;
}

/*
 * The lambda of a picture whose blocks have QPs of their own: the P lambda's
 * factor fitted again, 2.4 for a block's QP as the T32's P pictures of
 * noise (MEASURED: sizes at slice QPs 28 and 32) are better by than 1.9
 * is by the slice's
 */
static int64_t hevc_qg_lambda(int qp)
{
    return hevc_lambda(qp) * 24 / 10;
}

static int hevc_ctb_qp(const HevcEnc *e, uint32_t i, uint32_t j)
{
    return e->pic->block_qp ? e->pic->block_qp[j * e->ctbs_w + i] : e->pic->qp;
}

/*
 * The QP a coding block of 1 << @log2 at (@x0, @y0) is quantized with: that
 * of its quantization group (the block itself where it is larger), the mean
 * of the 16x16 units of luma it covers
 */
static int hevc_cu_qp(const HevcEnc *e, int x0, int y0, int log2)
{
    const IngenicAvpuPic *p = e->pic;
    int n = 1 << MAX(log2, e->log2_qg), sum = 0, cnt = 0;

    if (!p->qg_qp) {
        return hevc_ctb_qp(e, x0 >> e->syn->log2_ctb, y0 >> e->syn->log2_ctb);
    }
    x0 &= ~(n - 1);
    y0 &= ~(n - 1);
    for (int y = y0 >> 4; y < (y0 + n + 15) >> 4 && y * 16 < e->h; y++) {
        for (int x = x0 >> 4; x < (x0 + n + 15) >> 4 && x * 16 < e->w; x++) {
            sum += p->qg_qp[y * p->qg_stride + x];
            cnt++;
        }
    }
    return (sum + cnt / 2) / cnt;
}

/*
 * A quantization group begins: no QP delta coded in it yet, its predicted QP
 * (8.6.1: the mean of the groups to the left and above within the CTB, the
 * last block's where one is outside it), and its own QP where the picture
 * has one for each
 */
static void hevc_qg_begin(HevcEnc *e, int x0, int y0, int log2)
{
    int m = (1 << e->syn->log2_ctb) - 1, a = e->qp_pred, b = e->qp_pred;

    e->qp_delta_coded = false;
    if (x0 & m) {
        a = e->qpy[(y0 >> 2) * e->w4 + ((x0 - 1) >> 2)];
    }
    if (y0 & m) {
        b = e->qpy[((y0 - 1) >> 2) * e->w4 + (x0 >> 2)];
    }
    e->qp_grp = (a + b + 1) >> 1;
    if (e->pic->qg_qp) {
        e->qp = hevc_cu_qp(e, x0, y0, log2);
        e->qp_c[0] = hevc_qp_c(e->qp + e->pic->chroma_qp_offset);
        e->qp_c[1] = hevc_qp_c(e->qp + e->pic->cr_qp_offset);
        e->lambda = hevc_qg_lambda(e->qp);
    }
}

static void hevc_an_qp(HevcAn *a, int qp)
{
    a->qp = qp;
    a->qp_c[0] = hevc_qp_c(qp + a->e->pic->chroma_qp_offset);
    a->qp_c[1] = hevc_qp_c(qp + a->e->pic->cr_qp_offset);
    a->lambda = a->e->pic->qg_qp ? hevc_qg_lambda(qp) : hevc_p_lambda(qp);
}

static void hevc_an_init(HevcAn *a, const HevcEnc *e, const uint8_t *nb[3],
                         uint8_t *out[3], int qp)
{
    a->e = e;
    a->skipmap = a->intermap = NULL;
    a->fast = false;
    a->luma_only = false;
    a->pick_fast = false;
    a->no_rec = false;
    a->hint = MODE_DC;
    for (int i = 0; i < 3; i++) {
        a->nb[i] = nb[i];
        a->out[i] = out[i];
        a->refp[i] = a->irecp[i] = NULL;
    }
    hevc_an_qp(a, qp);
}


/*
 * The reference samples of the 4x4 luma block @q (raster order) of the 8x8
 * coding block at (@x0, @y0): the coding block's own neighbours, and the
 * blocks of it before @q, reconstructed in a->out
 */
static void hevc_ref4(const HevcAn *a, int x0, int y0, int q, uint8_t *ref)
{
    const HevcEnc *e = a->e;
    int qx = x0 + (q & 1) * 4, qy = y0 + (q >> 1) * 4;
    bool avail[17], any = false;
    int first = -1;

    for (int i = 0; i < 17; i++) {
        int x, y;

        if (i < 8) {
            x = qx - 1;
            y = qy + 7 - i;
        } else {
            x = qx + i - 9;
            y = qy - 1;
        }
        avail[i] = false;
        if (x >= 0 && y >= 0 && x < (int)e->w && y < (int)e->h &&
            y >= (int)e->slice_y) {
            if (x >= x0 && x < x0 + 8 && y >= y0 && y < y0 + 8) {
                avail[i] = ((y - y0) >> 2) * 2 + ((x - x0) >> 2) < q;
                if (avail[i]) {
                    ref[i] = a->out[0][y * e->w + x];
                }
            } else if (e->order[(y >> 2) * e->w4 + (x >> 2)] < a->cur) {
                avail[i] = true;
                ref[i] = a->nb[0][y * e->w + x];
            }
        }
        if (avail[i]) {
            any = true;
            first = first < 0 ? i : first;
        }
    }
    if (!any) {
        memset(ref, 128, 17);
        return;
    }
    if (!avail[0]) {
        ref[0] = ref[first];
    }
    for (int i = 1; i < 17; i++) {
        if (!avail[i]) {
            ref[i] = ref[i - 1];
        }
    }
}

/*
 * What the four 4x4 blocks of an 8x8 coding block cost, against the 8x8's
 * @satd8 (a quarter of its 8x8 transform's sum): each 8x8 block the camera
 * codes as four 4x4s (against one) is the one where the sum of the 4x4
 * transforms' halves, each at its best mode, and this penalty is under the
 * 8x8's. MEASURED on a T41NQ's I pictures of bars, squares, discs, textures
 * and noise at fixed QPs 24 to 40 (30k blocks): the penalty follows the
 * quantizer's step, 80 * 2 ^ ((QP - 24) / 6) - 120, and classifies 91% of
 * the 8x8 blocks as the camera does where one that grows with the square of
 * the step does 83% (the textures of QP 36 and 40, where the camera keeps its
 * 4x4 blocks). The T31's and T40's EL150 follows it as well: with its 4x4
 * modes, 85.9% of the 8x8 areas of the held-out clips agree, against 81.6%
 */
static const int16_t nxn_penalty_step[52] = {
    -115, -114, -114, -113, -112, -111, -110, -109, -107, -106, -104, -102,
    -100, -98, -95, -92, -88, -84, -80, -75, -70, -63, -57, -49, -40, -30,
    -19, -7, 7, 23, 40, 60, 82, 106, 134, 165, 200, 239, 283, 333, 388, 450,
    520, 598, 686, 785, 896, 1020, 1160, 1317, 1493, 1690,
};

/*
 * The weight of a mode's bits against the SATD of its 4x4 block (64ths),
 * 1.3 * 2 ^ ((slice QP - 24) / 3.5) a bit, bits as hevc_mode_bits counts
 * them. MEASURED on a T31's 65 I pictures (73k NxN blocks, QP 24 to 40): the
 * least of that cost over the 11 modes the camera codes, from the samples
 * before the block, is its mode for 96% of the blocks (the SATD alone 48%,
 * the SAD with the bits 69%, the SSD 79%); the weight is fitted
 */
static const uint16_t nxn_mode_lambda[52] = {
    1, 1, 1, 1, 2, 2, 2, 3, 3, 4, 5, 6, 8, 9, 11, 14, 17, 21, 25, 31, 38, 46,
    56, 68, 83, 101, 124, 151, 184, 224, 273, 333, 406, 495, 603, 735, 896,
    1092, 1331, 1623, 1978, 2411, 2940, 3583, 4368, 5325, 6491, 7913, 9646,
    11758, 14333, 17472,
};

/*
 * Make the four 4x4 blocks of the coding block, each with its mode from
 * the samples before it; whether that is the better coding, then the levels
 * are in cd and the luma is reconstructed
 */
static bool hevc_try_nxn(HevcAn *a, HevcCand *cd, uint32_t satd8)
{
    const HevcEnc *e = a->e;
    int x0 = cd->x, y0 = cd->y;
    int64_t lam = e->pic->intra4_coarse ?
                  nxn_mode_lambda[MIN(MAX(e->pic->qp, 0), 51)] :
                  hevc_mode_lambda(a->qp, 3);
    int cscale = e->pic->intra4_coarse ? 64 : 8;
    int pen = nxn_penalty_step[MIN(MAX(e->pic->qp, 0), 51)];
    uint64_t sum = 0;
    int cbf = 0, nts = 0;
    uint8_t save[8][8], amode[2][2];

    /* the four 4x4s cost 0 at least: an 8x8 at the penalty or under wins */
    if ((int64_t)satd8 <= pen) {
        return false;
    }

    /* the 8x8's reconstruction and modes come back where it stays one */
    for (int y = 0; y < 8; y++) {
        memcpy(save[y], a->out[0] + (y0 + y) * e->w + x0, 8);
    }
    for (int q = 0; q < 4; q++) {
        amode[q >> 1][q & 1] = e->amode[((y0 >> 2) + (q >> 1)) * e->w4 +
                                        (x0 >> 2) + (q & 1)];
    }
    for (int q = 0; q < 4; q++) {
        int qx = x0 + (q & 1) * 4, qy = y0 + (q >> 1) * 4, best = MODE_DC;
        int cand[3];
        int64_t best_cost = INT64_MAX;
        uint32_t best_satd = 0;
        uint8_t ref[17], pred[16];
        bool ts = false;

        hevc_ref4(a, x0, y0, q, ref);
        hevc_mpm(e, e->amode, qx, qy, cand);
        for (int m = 0; m < 35; m++) {
            int16_t res[16];
            uint32_t satd;
            int64_t cost;

            if (e->pic->intra4_coarse) {
                if (m > 1 && (m - 2) % 4) {
                    continue;
                }
            } else if (m > 1 && m != MODE_VER && m != MODE_HOR &&
                       m != (q ? cd->nmode[q - 1] : MODE_DC) &&
                       /*
                        * Fewer modes: the neighbours' (cand), the 8x8's, the
                        * previous block's, the four of the usual and the ends
                        * of the angles
                        */
                       (a->fast || (m != 2 && m != 34 && m != cand[0] &&
                                    m != cand[1] && m != cand[2] &&
                                    m != cd->mode))) {
                continue;
            }
            hevc_predict(m, 0, 4, ref, ref, pred);
            for (int y = 0; y < 4; y++) {
                for (int x = 0; x < 4; x++) {
                    res[y * 4 + x] = e->src[0][(qy + y) * e->src_stride[0] +
                                               qx + x] - pred[y * 4 + x];
                }
            }
            satd = hevc_satd4(res);
            cost = (int64_t)satd * cscale + lam * hevc_mode_bits(cand, m);
            if (cost < best_cost) {
                best_cost = cost;
                best = m;
                best_satd = satd;
            }
        }
        sum += best_satd;
        cd->nmode[q] = best;
        hevc_set_map(e, e->amode, qx, qy, 4, best);
        if (hevc_block(a, 0, qx, qy, 2, best, ref, ref,
                       cd->level[0] + q * 16, &ts)) {
            cbf |= 1 << q;
            nts |= ts << q;
        }
    }
    cd->ncbf = cbf;
    cd->nts = nts;
    if ((int64_t)sum + 2 * pen < 2 * (int64_t)satd8) {
        return true;
    }
    cd->ncbf = 0;
    cd->nts = 0;
    for (int y = 0; y < 8; y++) {
        memcpy(a->out[0] + (y0 + y) * e->w + x0, save[y], 8);
    }
    for (int q = 0; q < 4; q++) {
        hevc_set_map(e, e->amode, x0 + (q & 1) * 4, y0 + (q >> 1) * 4, 4,
                     amode[q >> 1][q & 1]);
    }
    return false;
}

/*
 * Mode, levels and reconstruction of an intra coding block, from the
 * samples around it in a->nb
 */
static void hevc_analyze(HevcAn *a, HevcCand *cd)
{
    const HevcEnc *e = a->e;
    int x0 = cd->x, y0 = cd->y, log2 = cd->log2, n = 1 << log2;
    uint8_t *ref[3] = { cd->refs, cd->refs + 4 * n + 1, cd->refs + 6 * n + 2 };
    QEMU_UNINITIALIZED uint8_t filt[4 * 32 + 1];
    uint32_t min_satd = 0;

    a->cur = e->order[(y0 >> 2) * e->w4 + (x0 >> 2)];
    hevc_ref(a, 0, x0, y0, n, ref[0]);
    hevc_ref_filter(n, e->syn->strong_smoothing, ref[0], filt);
    for (int i = 1; i < 3 && !a->luma_only; i++) {
        hevc_ref(a, i, x0 / 2, y0 / 2, n / 2, ref[i]);
    }
    cd->mode = hevc_pick_mode(a, x0, y0, log2, ref[0], filt, &min_satd);
    cd->nxn = false;
    cd->ncbf = 0;
    cd->nts = 0;
    if (e->pic->intra_nxn && !e->ref[0] && log2 == LOG2_MIN_CB) {
        cd->nxn = hevc_try_nxn(a, cd, min_satd);
        if (cd->nxn) {
            cd->mode = cd->nmode[0];
        }
    }
    cd->cmode = e->ref[0] || a->luma_only ? 4 :
                hevc_pick_chroma(a, x0, y0, log2, cd->mode, ref);
    cd->cpred = cd->cmode == 4 ? cd->mode : chroma_modes[cd->cmode];
    cd->cbf = cd->ncbf != 0;
    cd->signs = 0;
    for (int i = cd->nxn ? 1 : 0; i < (a->luma_only ? 1 : 3); i++) {
        int signs = hevc_block(a, i, i ? x0 / 2 : x0, i ? y0 / 2 : y0,
                               i ? log2 - 1 : log2,
                               i ? cd->cpred : cd->mode, ref[i],
                               i ? NULL : filt, cd->level[i], NULL);

        cd->cbf |= !!signs << i;
        cd->signs += signs;
    }
    if (e->ref[0]) {
        cd->ssd_intra = hevc_ssd(e, x0, y0, n, (const uint8_t *const *)a->out);
    }
    cd->ready = true;
    cd->in_rec = a->out[0] == e->rec[0];
}

/* prev_intra_luma_pred_flag's bins are coded first; then the mode itself */
static void hevc_emit_mode(Cabac *c, const int *cand, int idx, int mode)
{
    if (idx >= 0) {
        cabac_bypass(c, idx ? 2 | (idx - 1) : 0, idx ? 2 : 1);
    } else {
        int rem = mode;

        for (int i = 0; i < 3; i++) {
            rem -= cand[i] < mode;
        }
        cabac_bypass(c, rem, 5);
    }
}

static int hevc_mpm_idx(const int *cand, int mode)
{
    for (int i = 0; i < 3; i++) {
        if (cand[i] == mode) {
            return i;
        }
    }
    return -1;
}

/* Have the candidate's levels go to @buf, of HEVC_CAND_LEVELS */
#define HEVC_CAND_LEVELS (32 * 32 * 3)

static void hevc_cand_levels(HevcCand *cd, int16_t *buf)
{
    cd->level[0] = buf;
    cd->level[1] = cd->level[0] + 32 * 32;
    cd->level[2] = cd->level[1] + 16 * 16;
    cd->ilevel[0] = cd->level[2] + 16 * 16;
    cd->ilevel[1] = cd->ilevel[0] + 32 * 32;
    cd->ilevel[2] = cd->ilevel[1] + 16 * 16;
}

/* The bins of a candidate's levels, if it has not got them */
static const HevcBins *hevc_cand_bins(const HevcEnc *e, HevcArena *a,
                                      HevcCand *cd, int k)
{
    if (!cd->bins[k]) {
        int log2 = cd->nxn ? 2 : k < 4 ? cd->log2 : cd->log2 - 1;
        int cidx = MAX(k - 3, 0);
        int mode = cidx ? cd->cpred : cd->nxn ? cd->nmode[k] : cd->mode;

        cd->bins[k] = hevc_bins_new(e, a,
                                    cd->level[cidx] + (cidx ? 0 : k * 16),
                                    log2, cidx, hevc_scan_idx(mode, log2, cidx),
                                    cd->nxn && !cidx && (cd->nts >> k & 1));
    }
    return cd->bins[k];
}

static void hevc_intra_emit(HevcEnc *e, HevcCand *cd)
{
    Cabac *c = &e->c;
    int x0 = cd->x, y0 = cd->y, log2 = cd->log2, n = 1 << log2;
    int cand[4][3], idx[4], mode = cd->mode;
    bool cbf[3] = { cd->cbf & 1, cd->cbf >> 1 & 1, cd->cbf >> 2 };

    if (log2 == LOG2_MIN_CB) {
        cabac_bin(c, CTX_PART_MODE, !cd->nxn);  /* PART_2Nx2N or NxN */
    }

    if (cd->nxn) {
        for (int q = 0; q < 4; q++) {
            int qx = x0 + (q & 1) * 4, qy = y0 + (q >> 1) * 4;

            hevc_mpm(e, e->mode, qx, qy, cand[q]);
            idx[q] = hevc_mpm_idx(cand[q], cd->nmode[q]);
            hevc_set_map(e, e->mode, qx, qy, 4, cd->nmode[q]);
            cabac_bin(c, CTX_PREV_INTRA, idx[q] >= 0);
        }
        for (int q = 0; q < 4; q++) {
            hevc_emit_mode(c, cand[q], idx[q], cd->nmode[q]);
        }
    } else {
        hevc_mpm(e, e->mode, x0, y0, cand[0]);
        idx[0] = hevc_mpm_idx(cand[0], mode);
        cabac_bin(c, CTX_PREV_INTRA, idx[0] >= 0);
        hevc_emit_mode(c, cand[0], idx[0], mode);
    }
    cabac_bin(c, CTX_CHROMA_MODE, cd->cmode != 4);
    if (cd->cmode != 4) {
        cabac_bypass(c, cd->cmode, 2);
    }
    if (!cd->nxn) {
        hevc_set_map(e, e->mode, x0, y0, n, mode);
    }

    if (cd->nxn) {
        /* the transform tree splits to 4x4 by itself, the chroma in the last */
        cabac_bin(c, CTX_CBF_CHROMA, cbf[1]);
        cabac_bin(c, CTX_CBF_CHROMA, cbf[2]);
        for (int q = 0; q < 4; q++) {
            bool lc = cd->ncbf >> q & 1;

            cabac_bin(c, CTX_CBF_LUMA, lc);
            if ((lc || cbf[1] || cbf[2]) && e->syn->qp_delta_depth >= 0 &&
                !e->qp_delta_coded) {
                hevc_qp_delta(c, e->qp - e->qp_grp);
                e->qp_delta_coded = true;
            }
            if (lc) {
                hevc_residual(e, hevc_cand_bins(e, e->arena, cd, q));
            }
            if (q == 3) {
                for (int i = 1; i < 3; i++) {
                    if (cbf[i]) {
                        hevc_residual(e, hevc_cand_bins(e, e->arena, cd,
                                                        3 + i));
                    }
                }
            }
        }
        e->st->cus[0]++;
        e->st->intra_modes[cd->nmode[0]]++;
        e->st->chroma_modes[cd->cmode]++;
        return;
    }
    if (e->syn->tu_depth) {
        cabac_bin(c, CTX_SPLIT_TU + 5 - log2, 0);
    }
    cabac_bin(c, CTX_CBF_CHROMA, cbf[1]);
    cabac_bin(c, CTX_CBF_CHROMA, cbf[2]);
    cabac_bin(c, CTX_CBF_LUMA + 1, cbf[0]);
    if ((cbf[0] || cbf[1] || cbf[2]) && e->syn->qp_delta_depth >= 0 &&
        !e->qp_delta_coded) {
        hevc_qp_delta(c, e->qp - e->qp_grp);
        e->qp_delta_coded = true;
    }
    for (int i = 0; i < 3; i++) {
        if (cbf[i]) {
            hevc_residual(e, hevc_cand_bins(e, e->arena, cd, i ? 3 + i : 0));
        }
    }
    e->st->cus[log2 - LOG2_MIN_CB]++;
    e->st->intra_modes[mode]++;
    e->st->chroma_modes[cd->cmode]++;
}

/*
 * What a coding block leaves for deblocking and for a thread's guess of the
 * samples: 0 skipped, 1 intra, 2 inter with a residual but no luma levels, 3
 * inter with luma levels
 */
static void hevc_kind(HevcEnc *e, int x0, int y0, int n, int kind)
{
    if (e->bsmap) {
        hevc_set_map(e, e->bsmap, x0, y0, n, kind == 1 ? 1 : kind == 3 ? 2 : 0);
    }
    if (e->inter) {
        hevc_set_map(e, e->inter, x0, y0, n, kind >= 2);
    }
}

/*
 * The transform tree of an inter block with a residual: one transform block,
 * inter with the intra's depth as nothing else is known of it. @bins are its
 * levels' where they have been made, and keep them
 */
static void hevc_inter_tu(HevcEnc *e, int log2, int cbf_bits,
                          const int16_t *const level[3], HevcBins **bins)
{
    Cabac *c = &e->c;
    bool cbf[3] = { cbf_bits & 1, cbf_bits >> 1 & 1, cbf_bits >> 2 };

    if (e->syn->tu_depth) {
        cabac_bin(c, CTX_SPLIT_TU + 5 - log2, 0);
    }
    cabac_bin(c, CTX_CBF_CHROMA, cbf[1]);
    cabac_bin(c, CTX_CBF_CHROMA, cbf[2]);
    if (cbf[1] || cbf[2]) {
        cabac_bin(c, CTX_CBF_LUMA + 1, cbf[0]);
    }
    if (e->syn->qp_delta_depth >= 0 && !e->qp_delta_coded) {
        hevc_qp_delta(c, e->qp - e->qp_grp);
        e->qp_delta_coded = true;
    }
    for (int i = 0; i < 3; i++) {
        if (cbf[i]) {
            if (!bins[i]) {
                bins[i] = hevc_bins_new(e, e->arena, level[i],
                                        i ? log2 - 1 : log2, i, 0, false);
            }
            hevc_residual(e, bins[i]);
        }
    }
}

/* The QpY the decoder gives a coding block coded now (8.6.1) */
static int hevc_cu_qpy(HevcEnc *e)
{
    return e->qp_delta_coded ? e->qp : e->qp_grp;
}

/* The coding block's samples in @dst: @src's, in all three */
static void hevc_copy_cu(const HevcEnc *e, uint8_t *const dst[3],
                         const uint8_t *const src[3], int x0, int y0, int n)
{
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, m = n / sub, stride = e->w / sub;

        if (src[i] == dst[i]) {
            continue;
        }
        hevc_copy(dst[i] + y0 / sub * stride + x0 / sub, stride,
                  src[i] + y0 / sub * stride + x0 / sub, stride, m);
    }
}

static int hevc_skip_ctx(const HevcEnc *e, int x0, int y0)
{
    int ctx = 0;

    if (x0 > 0) {
        ctx += e->skip[(y0 >> 2) * e->w4 + ((x0 - 1) >> 2)];
    }
    if (y0 > e->slice_y) {
        ctx += e->skip[((y0 - 1) >> 2) * e->w4 + (x0 >> 2)];
    }
    return ctx;
}

/*
 * The samples of the block, coded as @kind (HevcCand's guess), are the
 * picture's: @e's thread has them, or guesses it, of them all
 */
static void hevc_settle(HevcEnc *e, HevcCand *cd, int kind)
{
    const uint8_t *const *from = kind == 0 ? e->ref : (const uint8_t *const *)
                                 (kind == 1 ? e->cand : e->irec);

    if (e->shadow) {
        cd->guess = kind;
    } else if (kind != cd->guess || cd->in_rec) {
        if (e->wrong) {
            hevc_set_map(e, e->wrong, cd->x, cd->y, 1 << cd->log2, 1);
        }
        if (kind == 1 && cd->in_rec) {
            return;
        }
    } else {
        return;
    }
    hevc_copy_cu(e, e->rec, from, cd->x, cd->y, 1 << cd->log2);
}

/* Code the coding block as skipped, @ctx being its cu_skip_flag's */
static void hevc_skip_cu(HevcEnc *e, HevcCand *cd, int ctx)
{
    int x0 = cd->x, y0 = cd->y, n = 1 << cd->log2;

    cabac_bin(&e->c, CTX_SKIP + ctx, 1);
    if (e->syn->merge_cands > 1) {
        cabac_bin(&e->c, CTX_MERGE_IDX, 0);     /* merge_idx 0 */
    }
    hevc_settle(e, cd, 0);
    hevc_set_map(e, e->mode, x0, y0, n, MODE_DC);
    hevc_set_map(e, e->skip, x0, y0, n, 1);
    hevc_kind(e, x0, y0, n, 0);
    e->st->cus[cd->log2 - LOG2_MIN_CB]++;
    e->st->skip_8x8 += (n / 8) * (n / 8);
}

static void hevc_ensure_cand(HevcEnc *e, HevcCand *cd);

/* A block's difference from the last picture's at its own place, by plane */
typedef struct HevcDiff {
    int16_t res[3][32 * 32];
    uint32_t sad[3], ssd[3];
} HevcDiff;

static uint64_t hevc_diff_ref(const HevcEnc *e, int x0, int y0, int n,
                              HevcDiff *d)
{
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, stride = e->w / sub;
        int bx = x0 / sub, by = y0 / sub, ss = e->src_stride[i];

        hevc_kern->diff(n / sub, e->src[i] + by * ss + bx, ss,
                        e->ref[i] + by * stride + bx, stride, d->res[i],
                        &d->sad[i], &d->ssd[i]);
    }
    return (uint64_t)d->ssd[0] + d->ssd[1] + d->ssd[2];
}

/*
 * The block predicted from the last picture's samples at its own place (the
 * zero vector) with the residual of the source against them: levels,
 * reconstruction (in the inter plane) and error. Only the source, the
 * reference and the QP go in, so a thread's candidate is the final one. @d
 * is the difference, which it does not keep
 */
static void hevc_analyze_inter(const HevcAn *a, HevcCand *cd, HevcDiff *d)
{
    const HevcEnc *e = a->e;
    int x0 = cd->x, y0 = cd->y, log2 = cd->log2;

    cd->icbf = 0;
    cd->isigns = 0;
    cd->ssd_inter = 0;
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, sz = log2 - !!i, m = 1 << sz, stride = e->w / sub;
        int bx = x0 / sub, by = y0 / sub, ss = e->src_stride[i];
        const uint8_t *src = e->src[i] + by * ss + bx;
        const uint8_t *rf = e->ref[i] + by * stride + bx;
        QEMU_UNINITIALIZED uint8_t none[32 * 32];
        uint8_t *rec = a->no_rec ? none : e->irec[i] + by * stride + bx;
        int16_t *res = d->res[i];
        int signs = 0;
        int qpi = i ? a->qp_c[i - 1] : a->qp;
        uint32_t ssd = d->ssd[i];

        if (!hevc_levels_vanish(d->sad[i], ssd, sz, qpi, HEVC_ROUND_ZERO)) {
            signs = hevc_quant(res, sz, qpi, !e->pic->scaling_list,
                               e->syn->sign_hiding, true, HEVC_ROUND_ZERO, 0,
                               cd->ilevel[i], HEVC_TX_DCT, NULL);
        }
        if (signs) {
            cd->icbf |= 1 << i;
            cd->isigns += signs;
            hevc_kern->recon(m, src, ss, rf, stride, res, rec,
                             a->no_rec ? m : stride, &ssd);
        }
        cd->ssd_inter += ssd;
    }
    for (int i = 0; i < 3 && cd->icbf && !a->no_rec; i++) {
        int sub = i ? 2 : 1, stride = e->w / sub;
        size_t at = y0 / sub * stride + x0 / sub;

        if (!(cd->icbf >> i & 1)) {
            hevc_copy(e->irec[i] + at, stride, e->ref[i] + at, stride,
                      (1 << log2) / sub);
        }
    }
    cd->iready = true;
}

/* A block of a P picture merged with candidate 0, with a residual */
static void hevc_zinter_emit(HevcEnc *e, HevcCand *cd, int ctx)
{
    Cabac *c = &e->c;
    int n = 1 << cd->log2;
    const int16_t *const level[3] = { cd->ilevel[0], cd->ilevel[1],
                                      cd->ilevel[2] };

    cabac_bin(c, CTX_SKIP + ctx, 0);
    cabac_bin(c, CTX_PRED_MODE, 0);         /* MODE_INTER */
    cabac_bin(c, CTX_PART_MODE, 1);         /* PART_2Nx2N */
    cabac_bin(c, CTX_MERGE_FLAG, 1);
    if (e->syn->merge_cands > 1) {
        cabac_bin(c, CTX_MERGE_IDX, 0);
    }
    hevc_inter_tu(e, cd->log2, cd->icbf, level, cd->ibins);
    hevc_set_map(e, e->mode, cd->x, cd->y, n, MODE_DC);
    hevc_kind(e, cd->x, cd->y, n, cd->icbf & 1 ? 3 : 2);
    e->st->cus[cd->log2 - LOG2_MIN_CB]++;
}

/* Make the levels of a coding (1 intra, 2 inter) its thread left out */
static void hevc_cand_again(HevcEnc *e, HevcCand *cd, int kind)
{
    if (!(cd->lacks & kind) || e->shadow) {
        return;
    }
    if (kind == 1) {
        cd->ready = false;
        hevc_ensure_cand(e, cd);
    } else {
        QEMU_UNINITIALIZED HevcDiff d;

        hevc_cand_levels(cd, e->scratch_level);
        hevc_diff_ref(e, cd->x, cd->y, 1 << cd->log2, &d);
        hevc_analyze_inter(&(HevcAn){ .e = e, .qp = e->qp, .no_rec = true,
                                      .qp_c = { e->qp_c[0], e->qp_c[1] } },
                           cd, &d);
        cd->lacks &= ~2;
    }
}

/*
 * A coding block of a P picture: skipped, with merge candidate 0; that
 * candidate with a residual; or intra. Every motion vector is zero, so every
 * merge candidate is the zero vector on the one reference, the temporal one
 * too; skip copies that picture. The choice is by SSD + lambda * bits, the
 * bits of each option counted without writing them. An option that is not
 * skipping takes at least its skip flag and one bypass bin, and that is
 * enough to see skipping win without making any.
 */
static bool hevc_inter_cu(HevcEnc *e, HevcCand *cd)
{
    Cabac *c = &e->c, saved;
    int x0 = cd->x, y0 = cd->y, n = 1 << cd->log2;
    int ctx = hevc_skip_ctx(e, x0, y0);
    IngenicAvpuStats st;
    int64_t j_best, j;
    uint64_t start;
    bool coded, real = !e->shadow;
    int best = 0, last = 0;     /* 0 skip, 1 intra, 2 inter with a residual */
    int first;
    int64_t lb[3];

    if (!e->ref[0]) {
        hevc_ensure_cand(e, cd);
        cabac_bin(c, CTX_SKIP + ctx, 0);
        cabac_bin(c, CTX_PRED_MODE, 1);     /* MODE_INTRA */
        hevc_intra_emit(e, cd);
        hevc_kind(e, x0, y0, n, 1);
        return false;
    }
    j_best = (int64_t)cd->ssd_skip * 256 +
             e->lambda * (cabac_cost(c, CTX_SKIP + ctx, 1) +
                          (e->syn->merge_cands > 1 ?
                           cabac_cost(c, CTX_MERGE_IDX, 0) : 0)) / 256;
    if (real &&
        j_best < e->lambda * (cabac_shifts(c, CTX_SKIP + ctx, 0) + 1)) {
        hevc_skip_cu(e, cd, ctx);
        return true;
    }
    if (e->shadow) {
        if (!cd->ready) {
            hevc_skip_cu(e, cd, ctx);
            return true;
        }
    } else {
        hevc_ensure_cand(e, cd);
        if (!cd->iready) {
            QEMU_UNINITIALIZED HevcDiff d;

            hevc_cand_levels(cd, e->scratch_level);
            hevc_diff_ref(e, x0, y0, n, &d);
            hevc_analyze_inter(&(HevcAn){ .e = e, .qp = e->qp,
                                          .qp_c = { e->qp_c[0], e->qp_c[1] } },
                               cd, &d);
        }
    }
    /*
     * An option costs at least the bins it begins with, which no other bin
     * of it changes the context of, and its levels' signs: one that cannot
     * win with those alone is not coded to count its bits
     */
    lb[1] = (int64_t)cd->ssd_intra * 256 +
            e->lambda * (cabac_cost(c, CTX_SKIP + ctx, 0) +
                         cabac_cost(c, CTX_PRED_MODE, 1) +
                         256 * cd->signs) / 256;
    lb[2] = (int64_t)cd->ssd_inter * 256 +
            e->lambda * (cabac_cost(c, CTX_SKIP + ctx, 0) +
                         cabac_cost(c, CTX_PRED_MODE, 0) +
                         cabac_cost(c, CTX_PART_MODE, 1) +
                         cabac_cost(c, CTX_MERGE_FLAG, 1) +
                         (e->syn->merge_cands > 1 ?
                          cabac_cost(c, CTX_MERGE_IDX, 0) : 0) +
                         256 * cd->isigns) / 256;
    if (e->shadow) {
        cd->lacks = (lb[1] > j_best + j_best / 4) |
                    (lb[2] > j_best + j_best / 4) << 1;
    }
    saved = *c;
    st = *e->st;
    coded = e->qp_delta_coded;
    /* the likelier first: the other then has less to stay under */
    first = lb[2] < lb[1] ? 2 : 1;
    for (int k = first; k; k = k == first ? 3 - first : 0) {
        uint64_t ssd = k == 1 ? cd->ssd_intra : cd->ssd_inter;

        /* the inter coding must be better, the intra one as good */
        if (k == 1 ? lb[1] > j_best : !cd->icbf || lb[2] >= j_best) {
            continue;
        }
        if (last) {
            *c = saved;
            *e->st = st;
            e->qp_delta_coded = coded;
        }
        hevc_cand_again(e, cd, k);
        c->count = true;
        start = c->cost;
        c->limit = start + ((j_best - (int64_t)ssd * 256 + 1) * 256 +
                            e->lambda - 1) / e->lambda;
        if (k == 1) {
            cabac_bin(c, CTX_SKIP + ctx, 0);
            cabac_bin(c, CTX_PRED_MODE, 1);     /* MODE_INTRA */
            hevc_intra_emit(e, cd);
        } else {
            hevc_zinter_emit(e, cd, ctx);
        }
        c->limit = 0;
        j = (int64_t)ssd * 256 + e->lambda * (int64_t)(c->cost - start) / 256;
        if (k == 1 ? j <= j_best : j < j_best) {
            j_best = j;
            best = k;
        }
        last = k;
    }
    /* a thread's count is the winner's already, when it was the last */
    if (e->shadow && best && best == last) {
        if (best == 1) {
            hevc_kind(e, x0, y0, n, 1);
        }
        hevc_settle(e, cd, best);
        return false;
    }
    if (last) {
        *c = saved;
        *e->st = st;
        e->qp_delta_coded = coded;
    }

    switch (best) {
    case 0:
        hevc_skip_cu(e, cd, ctx);
        return true;
    case 1:
        cabac_bin(c, CTX_SKIP + ctx, 0);
        cabac_bin(c, CTX_PRED_MODE, 1);     /* MODE_INTRA */
        hevc_intra_emit(e, cd);
        hevc_kind(e, x0, y0, n, 1);
        hevc_settle(e, cd, 1);
        return false;
    default:
        hevc_zinter_emit(e, cd, ctx);
        hevc_settle(e, cd, 2);
        return false;
    }
}

/* Whether a block with samples a candidate is made from was guessed wrong */
static bool hevc_near_wrong(const HevcEnc *e, const HevcCand *cd)
{
    int x4 = cd->x >> 2, y4 = cd->y >> 2, n4 = 2 << cd->log2 >> 2;

    if (y4) {
        const uint8_t *m = e->wrong + (y4 - 1) * e->w4;

        for (int x = MAX(x4 - 1, 0); x < MIN(x4 + n4, e->w4); x++) {
            if (m[x]) {
                return true;
            }
        }
    }
    for (int y = y4; x4 && y < MIN(y4 + n4, e->h4); y++) {
        if (e->wrong[y * e->w4 + x4 - 1]) {
            return true;
        }
    }
    return false;
}

/* Whether a thread's candidate was made from the samples that are final */
static bool hevc_cand_valid(const HevcEnc *e, const HevcCand *cd)
{
    HevcAn a = { .e = e, .nb = { e->rec[0], e->rec[1], e->rec[2] } };
    int x0 = cd->x, y0 = cd->y, n = 1 << cd->log2;
    uint8_t ref[8 * 32 + 3];

    if (e->wrong && !hevc_near_wrong(e, cd)) {
        return true;
    }
    a.cur = e->order[(y0 >> 2) * e->w4 + (x0 >> 2)];
    hevc_ref(&a, 0, x0, y0, n, ref);
    hevc_ref(&a, 1, x0 / 2, y0 / 2, n / 2, ref + 4 * n + 1);
    hevc_ref(&a, 2, x0 / 2, y0 / 2, n / 2, ref + 6 * n + 2);
    return !memcmp(ref, cd->refs, 8 * n + 3);
}

/* Make a candidate from the final neighbours */
static void hevc_ensure_cand(HevcEnc *e, HevcCand *cd)
{
    const uint8_t *nb[3] = { e->rec[0], e->rec[1], e->rec[2] };
    HevcAn a;

    if (cd->ready && (e->exact || hevc_cand_valid(e, cd))) {
        return;
    }
    hevc_an_init(&a, e, nb, e->rec, e->qp);
    memset(cd->bins, 0, sizeof(cd->bins));
    cd->lacks &= ~1;
    hevc_cand_levels(cd, e->scratch_level);
    hevc_analyze(&a, cd);
}

/*
 * An I picture's coding quadtree, chosen with the reconstruction: a node is
 * made as one coding block, and split into its four children where that
 * has more than a few levels. MEASURED on a T32LQ's I pictures of noise,
 * bars, squares and gradients with the source known, at QP 28 and 36, with
 * the camera's own coding blocks as the quadtree: it splits a 32x32 node
 * where the candidate (luma and chroma) has more than 3 levels in 77% of
 * them, a 16x16 node where it has more than 2 in 84%, whatever the QP. Rate
 * and distortion against the children's (the lambda of a 32x32 block, 0.3
 * to 40 times it) agree for 70 and 74%; SATD or SAD of the prediction, and
 * the levels at other roundings, for less. Run free, this coder's blocks
 * are the camera's over 69 and 73% of the area at QP 28 and 36, where
 * all of them 32x32 are over 50 and 54%
 */
#define HEVC_SPLIT_LEVELS_32    3
#define HEVC_SPLIT_LEVELS_16    2

static int hevc_slots(const HevcEnc *e)
{
    return 1 << (2 * (e->syn->log2_ctb - LOG2_MIN_CB));
}

/* The place of an 8x8 in its CTB in Z order */
static int hevc_z8(const HevcEnc *e, int x0, int y0)
{
    int m = (1 << e->syn->log2_ctb) - 1, z = 0;
    int x = (x0 & m) >> 3, y = (y0 & m) >> 3;

    for (int b = 0; b < e->syn->log2_ctb - LOG2_MIN_CB; b++) {
        z |= ((x >> b) & 1) << (2 * b) | ((y >> b) & 1) << (2 * b + 1);
    }
    return z;
}

/*
 * The bins of all the levels of a block whose turn will come, in memory that
 * is another's by then
 */
static void hevc_cand_all_bins(const HevcEnc *e, HevcArena *a, HevcCand *cd)
{
    for (int k = 0; k < 4 && !(cd->lacks & 1); k++) {
        if (cd->nxn ? cd->ncbf >> k & 1 : !k && (cd->cbf & 1)) {
            hevc_cand_bins(e, a, cd, k);
        }
    }
    for (int i = 1; i < 3 && !(cd->lacks & 1); i++) {
        if (cd->cbf >> i & 1) {
            hevc_cand_bins(e, a, cd, 3 + i);
        }
    }
    for (int i = 0; i < 3 && cd->iready && !(cd->lacks & 2); i++) {
        if ((cd->icbf >> i & 1) && !cd->ibins[i]) {
            cd->ibins[i] = hevc_bins_new(e, a, cd->ilevel[i],
                                         i ? cd->log2 - 1 : cd->log2, i, 0,
                                         false);
        }
    }
}

/* The next coding block: a thread's, or this one's to make */
static HevcCand *hevc_cand_slot(HevcEnc *e, int x0, int y0, int log2)
{
    HevcCand *cd;

    if (e->cands) {
        if (e->vsplit) {
            return &e->cands[((y0 >> e->syn->log2_ctb) * e->ctbs_w +
                              (x0 >> e->syn->log2_ctb)) * hevc_slots(e) +
                             hevc_z8(e, x0, y0)];
        }
        return &e->cands[e->cu_next++];
    }
    cd = &e->scratch;
    cd->x = x0;
    cd->y = y0;
    cd->log2 = log2;
    cd->ready = false;
    cd->iready = false;
    cd->in_rec = false;
    cd->guess = -1;
    cd->lacks = 0;
    memset(cd->bins, 0, sizeof(cd->bins));
    memset(cd->ibins, 0, sizeof(cd->ibins));
    if (e->ref[0]) {
        cd->ssd_skip = hevc_ssd(e, x0, y0, 1 << log2, e->ref);
    }
    return cd;
}

static void hevc_coding_unit(HevcEnc *e, int x0, int y0, int log2)
{
    int n = 1 << log2;
    HevcCand *cd = hevc_cand_slot(e, x0, y0, log2);

    hevc_arena_reset(e->arena, true);
    if (x0 > 0) {
        for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
            e->vedge[y * (e->w / 8) + (x0 >> 3)] = 1;
        }
    }
    if (y0 > 0) {
        memset(e->hedge + (y0 >> 3) * e->w4 + (x0 >> 2), 1, n >> 2);
    }
    if (e->pic->intra) {
        hevc_ensure_cand(e, cd);
        hevc_intra_emit(e, cd);
    } else {
        hevc_inter_cu(e, cd);
    }
    hevc_set_map(e, e->qpy, x0, y0, n, hevc_cu_qpy(e));
}

typedef struct HevcSplit {
    HevcAn *a;
    const HevcEnc *e;
    uint32_t ctb;
    uint16_t nxnw;              /* the 8x8s the decisions made four 4x4s */
    struct {
        HevcCand cd;
        int16_t level[32 * 32 * 3 / 2];
        uint8_t refs[8 * 32 + 3];
    } n[3];
} HevcSplit;

static int hevc_split_levels(const HevcCand *cd)
{
    int nz = 0, n = 1 << cd->log2;

    for (int i = 0; i < 3; i++) {
        int m = i ? n * n / 4 : n * n;

        for (int q = 0; q < m && (cd->cbf >> i & 1); q++) {
            nz += cd->level[i][q] != 0;
        }
    }
    return nz;
}

/*
 * The luma levels of the block with the few modes that tell whether it is
 * one to split, and the mode they chose in @hint
 */
static int hevc_split_probe(HevcAn *a, const HevcCand *cd, int *hint)
{
    const HevcEnc *e = a->e;
    int n = 1 << cd->log2, nz = 0;
    QEMU_UNINITIALIZED uint8_t ref[4 * 32 + 1], filt[4 * 32 + 1];
    QEMU_UNINITIALIZED int16_t level[32 * 32];
    int mode;

    a->cur = e->order[(cd->y >> 2) * e->w4 + (cd->x >> 2)];
    hevc_ref(a, 0, cd->x, cd->y, n, ref);
    hevc_ref_filter(n, e->syn->strong_smoothing, ref, filt);
    a->fast = true;
    a->hint = *hint;
    mode = hevc_pick_mode(a, cd->x, cd->y, cd->log2, ref, filt, NULL);
    a->fast = false;
    *hint = mode;
    if (hevc_block(a, 0, cd->x, cd->y, cd->log2, mode, ref, filt, level,
                    NULL)) {
        for (int q = 0; q < n * n; q++) {
            nz += level[q] != 0;
        }
    }
    return nz;
}

/* Make the block at (@x0, @y0), or its four children where it is to split */
static void hevc_split_node(HevcSplit *s, int x0, int y0, int log2, int hint)
{
    const HevcEnc *e = s->e;
    int n = 1 << log2, k = log2 - LOG2_MIN_CB;
    HevcCand *cd = &s->n[k].cd;
    bool inside = x0 + n <= e->w && y0 + n <= e->h;
    int nz, limit;

    if (log2 > LOG2_MAX_CB || (!inside && log2 > LOG2_MIN_CB)) {
        goto split;
    }
    hevc_an_qp(s->a, hevc_cu_qp(e, x0, y0, log2));
    memset(cd, 0, sizeof(*cd));
    cd->x = x0;
    cd->y = y0;
    cd->log2 = log2;
    cd->level[0] = s->n[k].level;
    cd->level[1] = cd->level[0] + n * n;
    cd->level[2] = cd->level[1] + n * n / 4;
    cd->refs = s->n[k].refs;
    limit = log2 == LOG2_MAX_CB ? HEVC_SPLIT_LEVELS_32 : HEVC_SPLIT_LEVELS_16;
    if (log2 > LOG2_MIN_CB) {
        /* a few modes tell whether it is a block to split: many levels */
        nz = hevc_split_probe(s->a, cd, &hint);
        if (nz > limit) {
            goto split;
        }
    }
    hevc_analyze(s->a, cd);
    nz = hevc_split_levels(cd);
    if (log2 == LOG2_MIN_CB || nz <= limit) {
        hevc_set_map(e, e->csize, x0, y0, n, log2);
        if (e->cands) {
            HevcCand *f = &e->cands[s->ctb * hevc_slots(e) +
                                    hevc_z8(e, x0, y0)];
            uint8_t *rf = f->refs;

            hevc_cand_all_bins(e, s->a->arena, cd);
            *f = *cd;
            f->refs = rf;
            memcpy(rf, cd->refs, 8 * n + 3);
        }
        return;
    }
split:
    for (int i = 0; i < 4; i++) {
        int x = x0 + (i & 1) * n / 2, y = y0 + (i >> 1) * n / 2;

        if (x < e->w && y < e->h) {
            hevc_split_node(s, x, y, log2 - 1, hint);
        }
    }
}


/*
 * An I picture's quadtree by rate and distortion (the T41's EL200 and the
 * T31's EL150): a node is split where its four children, each their own
 * best, cost less than it does, J = SSD + lambda x bits, the bits as the
 * levels and modes would code. MEASURED on a T41NQ's I pictures of squares,
 * bars, discs, textures and noise at QP 24 to 40, with the camera's blocks
 * (HM's logs) as the quadtree: the 8x8 map is the camera's over 73% (QP 28)
 * to 94% (QP 40) of the area, with a lambda of 0.2 x 2 ^ ((QP - 12) / 3) a
 * bit; textured and noisy pictures, which a count of levels cannot tell
 * apart, are the camera's over 98 to 100%. A T31's, the same pictures: the
 * map is the camera's over 87% of the area and a lambda a quarter of that
 * moves it no nearer. The candidates are made with a few modes, then the
 * blocks that stay are made with all.
 */
static const uint32_t rd_lambda[52] = {
    3, 4, 5, 6, 8, 10, 13, 16, 20, 26, 32, 41, 51, 65, 81, 102, 129, 163, 205,
    258, 325, 410, 516, 650, 819, 1032, 1300, 1638, 2064, 2601, 3277, 4129,
    5202, 6554, 8257, 10403, 13107, 16514, 20806, 26214, 33028, 41613, 52429,
    66056, 83226, 104858, 132112, 166451, 209715, 264225, 332902, 419430,
};

/*
 * The EL200 weighs the bits of a node 60% of that: MEASURED at fixed QPs 24
 * to 40, the camera's 8x8 map of a texture of smoothed noise is matched over
 * 78% of the area with it and 66% without; over all 63 pictures 89.3%
 * against 88.9%
 */
#define HEVC_EL200_I_LAMBDA 60

/*
 * The bits, /16, of a block's levels: 3.2 for each, 2.2 for each bit of its
 * size past the first, 5 for the block, as the camera's sizes fit
 */
static int rd_res_bits(const int16_t *lv, int cnt)
{
    int bits = 0;

    for (int i = 0; i < cnt; i++) {
        if (lv[i]) {
            int a = abs(lv[i]);

            bits += 51;
            if (a > 1) {
                bits += 35 * (1 + 31 - clz32(a));
            }
        }
    }
    return bits ? bits + 80 : 0;
}

static int rd_bits(const HevcCand *cd)
{
    int n = 1 << cd->log2;
    int bits = 16 * (3 + (cd->log2 == LOG2_MIN_CB) + 2 + (cd->nxn ? 13 : 4));

    if (cd->nxn) {
        for (int q = 0; q < 4; q++) {
            if (cd->ncbf >> q & 1) {
                bits += rd_res_bits(cd->level[0] + q * 16, 16);
            }
        }
    } else if (cd->cbf & 1) {
        bits += rd_res_bits(cd->level[0], n * n);
    }
    for (int i = 1; i < 3; i++) {
        if (cd->cbf >> i & 1) {
            bits += rd_res_bits(cd->level[i], n * n / 4);
        }
    }
    return bits;
}

/* The node's candidate, in @cd, made as one coding block */
static void hevc_rd_cand(HevcSplit *s, HevcCand *cd, int k, int x0, int y0,
                         int log2)
{
    int n = 1 << log2;

    hevc_an_qp(s->a, hevc_cu_qp(s->e, x0, y0, log2));
    memset(cd, 0, sizeof(*cd));
    cd->x = x0;
    cd->y = y0;
    cd->log2 = log2;
    cd->level[0] = s->n[k].level;
    cd->level[1] = cd->level[0] + n * n;
    cd->level[2] = cd->level[1] + n * n / 4;
    cd->refs = s->n[k].refs;
    hevc_analyze(s->a, cd);
}

/* The cost of the node, or of what it is best split to; @sp: that it is */
static int64_t hevc_rd_decide(HevcSplit *s, int x0, int y0, int log2,
                              uint8_t *sp)
{
    const HevcEnc *e = s->e;
    int n = 1 << log2, k = log2 - LOG2_MIN_CB;
    HevcCand *cd = &s->n[k].cd;
    bool inside = x0 + n <= e->w && y0 + n <= e->h;
    int64_t j_leaf = INT64_MAX, j_split = 0;
    int st = e->w;
    uint8_t *out = s->a->out[0] + (size_t)y0 * st + x0;
    uint8_t save[32 * 32];

    if (inside) {
        int qp = hevc_cu_qp(e, x0, y0, log2);

        hevc_rd_cand(s, cd, k, x0, y0, log2);
        j_leaf = ((int64_t)hevc_ssd_luma(e, x0, y0, n, s->a->out[0]) << 8) +
                 ((int64_t)rd_lambda[MIN(MAX(qp, 0), 51)] * rd_bits(cd) *
                  (e->pic->el200_i ? HEVC_EL200_I_LAMBDA : 100) / 100 >> 4);
    }
    if (log2 == LOG2_MIN_CB) {
        if (inside && cd->nxn) {
            s->nxnw |= 1 << (((y0 >> 3) & 3) * 4 + ((x0 >> 3) & 3));
        }
        return j_leaf;
    }
    if (inside && !cd->cbf) {
        /* nothing coded: a block as flat as this is whole */
        *sp = 0;
        return j_leaf;
    }
    for (int y = 0; inside && y < n; y++) {
        memcpy(save + y * n, out + y * st, n);
    }
    for (int i = 0; i < 4; i++) {
        int x = x0 + (i & 1) * n / 2, y = y0 + (i >> 1) * n / 2;

        if (x < e->w && y < e->h) {
            j_split += hevc_rd_decide(s, x, y, log2 - 1,
                                      sp + (log2 == 5 ? 1 + i : 0));
        }
        /*
         * No more children where the split is dearer already, or, from the
         * second, where the children's mean makes it 60% dearer: MEASURED
         * on the camera's pictures, the maps are the same as with them all
         * and the I picture takes 2/3 of the time
         */
        if (inside && i < 3 && (j_split >= j_leaf || (i > 0 &&
            j_split * 4 / (i + 1) > j_leaf * 8 / 5))) {
            j_split = INT64_MAX;
            break;
        }
    }
    *sp = !inside || j_split < j_leaf;
    for (int y = 0; !*sp && y < n; y++) {
        memcpy(out + y * st, save + y * n, n);
    }
    return *sp ? j_split : j_leaf;
}

/* Make the blocks the decisions leave, each with all the modes */
static void hevc_rd_commit(HevcSplit *s, int x0, int y0, int log2,
                           const uint8_t *sp)
{
    const HevcEnc *e = s->e;
    int n = 1 << log2, k = log2 - LOG2_MIN_CB;
    HevcCand *cd = &s->n[k].cd;

    if (log2 > LOG2_MIN_CB && *sp) {
        for (int i = 0; i < 4; i++) {
            int x = x0 + (i & 1) * n / 2, y = y0 + (i >> 1) * n / 2;

            if (x < e->w && y < e->h) {
                hevc_rd_commit(s, x, y, log2 - 1, sp + (log2 == 5 ? 1 + i : 0));
            }
        }
        return;
    }
    s->a->fast = false;
    s->a->luma_only = false;
    /* four 4x4s it was: the 8x8 as one needs no search of all the modes */
    s->a->pick_fast = log2 == LOG2_MIN_CB &&
                      (s->nxnw >> (((y0 >> 3) & 3) * 4 + ((x0 >> 3) & 3)) & 1);
    hevc_rd_cand(s, cd, k, x0, y0, log2);
    s->a->pick_fast = false;
    hevc_set_map(e, e->csize, x0, y0, n, log2);
    if (e->cands) {
        HevcCand *f = &e->cands[s->ctb * hevc_slots(e) + hevc_z8(e, x0, y0)];
        uint8_t *rf = f->refs;

        hevc_cand_all_bins(e, s->a->arena, cd);
        *f = *cd;
        f->refs = rf;
        memcpy(rf, cd->refs, 8 * n + 3);
    }
}

static void hevc_split_ctb(HevcAn *a, const HevcEnc *e, uint32_t i, uint32_t j)
{
    HevcSplit *s = g_new(HevcSplit, 1);

    s->a = a;
    s->e = e;
    s->ctb = j * e->ctbs_w + i;
    s->nxnw = 0;
    if (e->pic->intra_rd && e->syn->log2_ctb == 5) {
        uint8_t sp[5] = { 0 };
        int x0 = i << 5, y0 = j << 5;

        a->fast = true;
        a->luma_only = true;
        hevc_rd_decide(s, x0, y0, 5, sp);
        hevc_rd_commit(s, x0, y0, 5, sp);
    } else {
        hevc_split_node(s, i << e->syn->log2_ctb, j << e->syn->log2_ctb,
                        e->syn->log2_ctb, MODE_DC);
    }
    g_free(s);
}

/* Deblocking (8.7.2), for the picture the next one refers to */

static const uint8_t beta_table[52] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 22, 24,
    26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 46, 48, 50, 52, 54, 56,
    58, 60, 62, 64,
};

static const uint8_t tc_table[54] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4,
    4, 4, 5, 5, 6, 6, 7, 8, 9, 10, 11, 13, 14, 16, 18, 20, 22, 24,
};

/* p_i and q_i of line k of an edge segment whose q0 is at @q */
#define DB_P(i, k)  q[(k) * ys - ((i) + 1) * xs]
#define DB_Q(i, k)  q[(k) * ys + (i) * xs]

static bool deblock_strong(const uint8_t *q, int xs, int ys, int k, int dpq,
                           int beta, int tc)
{
    return dpq < (beta >> 2) &&
           abs(DB_P(3, k) - DB_P(0, k)) + abs(DB_Q(0, k) - DB_Q(3, k)) <
               (beta >> 3) &&
           abs(DB_P(0, k) - DB_Q(0, k)) < ((5 * tc + 1) >> 1);
}

/*
 * One four-line segment of a luma edge (8.7.2.5.3, 8.7.2.5.7): @xs steps
 * across the edge, @ys along it
 */
static void deblock_luma(uint8_t *q, int xs, int ys, int bs, int qp,
                         int beta_off, int tc_off)
{
    int beta = beta_table[MIN(MAX(qp + 2 * beta_off, 0), 51)];
    int tc = tc_table[MIN(MAX(qp + 2 * (bs - 1) + 2 * tc_off, 0), 53)];
    int dp0 = abs(DB_P(2, 0) - 2 * DB_P(1, 0) + DB_P(0, 0));
    int dp3 = abs(DB_P(2, 3) - 2 * DB_P(1, 3) + DB_P(0, 3));
    int dq0 = abs(DB_Q(2, 0) - 2 * DB_Q(1, 0) + DB_Q(0, 0));
    int dq3 = abs(DB_Q(2, 3) - 2 * DB_Q(1, 3) + DB_Q(0, 3));
    bool strong, dep, deq;

    if (dp0 + dq0 + dp3 + dq3 >= beta) {
        return;
    }
    strong = deblock_strong(q, xs, ys, 0, 2 * (dp0 + dq0), beta, tc) &&
             deblock_strong(q, xs, ys, 3, 2 * (dp3 + dq3), beta, tc);
    dep = dp0 + dp3 < ((beta + (beta >> 1)) >> 3);
    deq = dq0 + dq3 < ((beta + (beta >> 1)) >> 3);
    for (int k = 0; k < 4; k++) {
        int p0 = DB_P(0, k), p1 = DB_P(1, k), p2 = DB_P(2, k), p3 = DB_P(3, k);
        int q0 = DB_Q(0, k), q1 = DB_Q(1, k), q2 = DB_Q(2, k), q3 = DB_Q(3, k);

        if (strong) {
            int t = 2 * tc;

            DB_P(0, k) = MIN(MAX((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3,
                                 p0 - t), p0 + t);
            DB_P(1, k) = MIN(MAX((p2 + p1 + p0 + q0 + 2) >> 2, p1 - t), p1 + t);
            DB_P(2, k) = MIN(MAX((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3,
                                 p2 - t), p2 + t);
            DB_Q(0, k) = MIN(MAX((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3,
                                 q0 - t), q0 + t);
            DB_Q(1, k) = MIN(MAX((p0 + q0 + q1 + q2 + 2) >> 2, q1 - t), q1 + t);
            DB_Q(2, k) = MIN(MAX((p0 + q0 + q1 + 3 * q2 + 2 * q3 + 4) >> 3,
                                 q2 - t), q2 + t);
        } else {
            int delta = (9 * (q0 - p0) - 3 * (q1 - p1) + 8) >> 4;

            if (abs(delta) >= tc * 10) {
                continue;
            }
            delta = MIN(MAX(delta, -tc), tc);
            DB_P(0, k) = MIN(MAX(p0 + delta, 0), 255);
            DB_Q(0, k) = MIN(MAX(q0 - delta, 0), 255);
            if (dep) {
                int dp = MIN(MAX((((p2 + p0 + 1) >> 1) - p1 + delta) >> 1,
                                 -(tc >> 1)), tc >> 1);

                DB_P(1, k) = MIN(MAX(p1 + dp, 0), 255);
            }
            if (deq) {
                int dq = MIN(MAX((((q2 + q0 + 1) >> 1) - q1 - delta) >> 1,
                                 -(tc >> 1)), tc >> 1);

                DB_Q(1, k) = MIN(MAX(q1 + dq, 0), 255);
            }
        }
    }
}

/* One four-line segment of a chroma edge of bS 2 (8.7.2.5.5, 8.7.2.5.8) */
static void deblock_chroma(uint8_t *q, int xs, int ys, int qpc, int tc_off)
{
    int tc = tc_table[MIN(MAX(qpc + 2 + 2 * tc_off, 0), 53)];

    for (int k = 0; k < 4; k++) {
        int p0 = DB_P(0, k), p1 = DB_P(1, k), q0 = DB_Q(0, k), q1 = DB_Q(1, k);
        int delta = MIN(MAX((((q0 - p0) * 4) + p1 - q1 + 4) >> 3, -tc), tc);

        DB_P(0, k) = MIN(MAX(p0 + delta, 0), 255);
        DB_Q(0, k) = MIN(MAX(q0 - delta, 0), 255);
    }
}

#undef DB_P
#undef DB_Q

/*
 * The vertical edges of the whole picture, then its horizontal ones. Every
 * coding block is one transform block, so the edges are the coding blocks';
 * bS is 2 where a side is intra, else 0, both sides being skipped with the
 * zero vector.
 */
static int hevc_bs(const HevcEnc *e, uint32_t pb, uint32_t qb);

/* The upright edges of rows @y0 to @y1 (@dir 0), or the level ones there */
static void hevc_deblock_rows(HevcEnc *e, int dir, uint32_t y0, uint32_t y1)
{
    int beta_off = e->pic->beta_div2, tc_off = e->pic->alpha_c0_div2;
    uint32_t w8 = e->w / 8, cw = e->w / 2;

    for (uint32_t y = dir ? MAX(y0, 8) : y0; y < y1; y += dir ? 8 : 4) {
        for (uint32_t x = dir ? 0 : 8; x < e->w; x += dir ? 4 : 8) {
            uint32_t pb, qb = (y >> 2) * e->w4 + (x >> 2);
            int bs, qp;

            if (!(dir ? e->hedge[(y >> 3) * e->w4 + (x >> 2)]
                      : e->vedge[(y >> 2) * w8 + (x >> 3)])) {
                continue;
            }
            pb = dir ? qb - e->w4 : qb - 1;
            if (e->search) {
                bs = hevc_bs(e, pb, qb);
            } else if (e->pic->intra) {
                bs = 2;
            } else {
                uint8_t m = e->bsmap[pb] | e->bsmap[qb];

                bs = m & 1 ? 2 : m >> 1;
            }
            if (!bs) {
                continue;
            }
            qp = (e->qpy[pb] + e->qpy[qb] + 1) >> 1;
            deblock_luma(e->rec[0] + y * e->w + x, dir ? e->w : 1,
                         dir ? 1 : e->w, bs, qp, beta_off, tc_off);
            /*
             * chroma edges lie on its own 8x8 grid, a segment of four
             * lines takes the bS of the first luma one it spans
             */
            if ((dir ? y : x) % 16 || (dir ? x : y) % 8 || bs != 2) {
                continue;
            }
            for (int i = 1; i < 3; i++) {
                int off = i == 1 ? e->pic->chroma_qp_offset
                                 : e->pic->cr_qp_offset;

                deblock_chroma(e->rec[i] + (y / 2) * cw + x / 2,
                               dir ? cw : 1, dir ? 1 : cw,
                               hevc_qp_c(qp + off), tc_off);
            }
        }
    }
}

/*
 * A quantization group's QP goes with its first coded residual; without one
 * the decoder keeps the group before's
 */
static void hevc_quadtree(HevcEnc *e, int x0, int y0, int log2, int depth)
{
    int n = 1 << log2;
    bool split;

    if (log2 >= e->log2_qg) {
        hevc_qg_begin(e, x0, y0, log2);
    }
    if (x0 + n <= e->w && y0 + n <= e->h && log2 > LOG2_MIN_CB) {
        int ctx = 0;

        if (x0 > 0) {
            ctx += e->depth[(y0 >> 2) * e->w4 + ((x0 - 1) >> 2)] > depth;
        }
        if (y0 > e->slice_y) {
            ctx += e->depth[((y0 - 1) >> 2) * e->w4 + (x0 >> 2)] > depth;
        }
        split = e->vsplit ? log2 > e->csize[(y0 >> 2) * e->w4 + (x0 >> 2)] :
                            log2 > LOG2_MAX_CB;
        cabac_bin(&e->c, CTX_SPLIT_CU + ctx, split);
    } else {
        split = log2 > LOG2_MIN_CB;
    }
    if (split) {
        int h = n / 2;

        for (int i = 0; i < 4; i++) {
            int x = x0 + (i & 1) * h, y = y0 + (i >> 1) * h;

            if (x < e->w && y < e->h) {
                hevc_quadtree(e, x, y, log2 - 1, depth + 1);
            }
        }
    } else {
        hevc_set_map(e, e->depth, x0, y0, n, depth);
        hevc_coding_unit(e, x0, y0, log2);
    }
    if (log2 >= e->log2_qg) {
        e->qp_pred = hevc_cu_qpy(e);
    }
}

/* sao() of a CTB, the parameters of the CTB before, or none at the first */
static void hevc_sao(HevcEnc *e, uint32_t rx, uint32_t ry)
{
    if (rx || ry) {
        cabac_bin(&e->c, CTX_SAO_MERGE, 1);     /* sao_merge_left/up_flag */
        return;
    }
    if (e->syn->sao_luma) {
        cabac_bin(&e->c, CTX_SAO_TYPE, 0);      /* sao_type_idx_luma */
    }
    if (e->syn->sao_chroma) {
        cabac_bin(&e->c, CTX_SAO_TYPE, 0);      /* sao_type_idx_chroma */
    }
}

/* Deinterleave the chroma of the source's luma rows from @y0 to @y1 */
static void hevc_chroma_rows(const HevcEnc *e, uint32_t y0, uint32_t y1)
{
    uint32_t cw = e->w / 2;

    for (uint32_t y = y0 / 2; y < y1 / 2; y++) {
        const uint8_t *restrict uv = e->src_uv +
                                     (size_t)y * e->src_stride[0];
        uint8_t *restrict cb = (uint8_t *)e->src[1] + (size_t)y * cw;
        uint8_t *restrict cr = (uint8_t *)e->src[2] + (size_t)y * cw;

        for (uint32_t x = 0; x < cw; x++) {
            cb[x] = uv[2 * x];
            cr[x] = uv[2 * x + 1];
        }
    }
}

static int hevc_threads(int threads)
{
    if (threads > 0) {
        return MIN(threads, 64);
    }
    return MIN(g_get_num_processors(), 8);
}

/*
 * The coding order of the blocks, and the coding blocks themselves where
 * threads are to make their candidates. The quadtree's shape is the
 * picture's alone (but in an I picture that chooses it, see below): only an
 * edge cuts a block, the CTB of 64 splits once.
 */
static void hevc_layout(HevcEnc *e, int x0, int y0, int log2, uint32_t *seq)
{
    int n = 1 << log2;
    bool split;

    if (x0 + n <= e->w && y0 + n <= e->h && log2 > LOG2_MIN_CB) {
        split = log2 > LOG2_MAX_CB;
    } else {
        split = log2 > LOG2_MIN_CB;
    }
    if (split) {
        for (int i = 0; i < 4; i++) {
            int x = x0 + (i & 1) * n / 2, y = y0 + (i >> 1) * n / 2;

            if (x < e->w && y < e->h) {
                hevc_layout(e, x, y, log2 - 1, seq);
            }
        }
        return;
    }
    for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
        for (int x = x0 >> 2; x < (x0 + n) >> 2; x++) {
            e->order[y * e->w4 + x] = *seq;
        }
    }
    if (e->cands) {
        HevcCand *cd = &e->cands[*seq];

        cd->x = x0;
        cd->y = y0;
        cd->log2 = log2;
        cd->refs = e->refs_arena + e->refs_used;
    }
    e->refs_used += 8 * n + 3;
    (*seq)++;
}

/* The entropy coder's turn at a CTB */
/*
 * A slice starts the entropy coder afresh, at the slice QP, and with no
 * block of an earlier one to predict from
 */
/* Where the one block made at a time keeps its levels and samples */
static void hevc_scratch_init(HevcEnc *e)
{
    hevc_cand_levels(&e->scratch, e->scratch_level);
    e->scratch.refs = e->scratch_refs;
}

static void hevc_slice_open(HevcEnc *e, int s)
{
    IngenicAvpuSlice *sl = &e->sl[s];
    uint32_t first = MIN(sl->first, e->ctbs_h);

    e->slice_y = first << e->syn->log2_ctb;
    e->last_row = (sl->rows >= e->ctbs_h - first ? e->ctbs_h : first + sl->rows)
                  - 1;
    e->rbsp = g_byte_array_new();
    e->st = &sl->st;
    memset(e->st, 0, sizeof(*e->st));
    cabac_init(&e->c, e->pic->intra ? 0 : e->pic->cabac_init_idc ? 2 : 1,
               e->pic->qp, e->rbsp);
    e->qp_pred = e->qp_grp = e->pic->qp;
    e->qp_delta_coded = false;
}

static void hevc_slice_close(HevcEnc *e, int s)
{
    IngenicAvpuSlice *sl = &e->sl[s];

    cabac_finish(&e->c);
    sl->st.bins = e->c.bins;
    if (e->pic->raw) {
        g_byte_array_append(sl->out, e->rbsp->data, e->rbsp->len);
    } else {
        ingenic_avpu_escape(sl->out, e->rbsp->data, e->rbsp->len);
    }
    g_byte_array_free(e->rbsp, true);
    e->rbsp = NULL;
}

static void hevc_code_ctb(HevcEnc *e, uint32_t i, uint32_t j)
{
    uint32_t ctb = 1 << e->syn->log2_ctb;

    e->qp = hevc_ctb_qp(e, i, j);
    e->qp_c[0] = hevc_qp_c(e->qp + e->pic->chroma_qp_offset);
    e->qp_c[1] = hevc_qp_c(e->qp + e->pic->cr_qp_offset);
    e->lambda = hevc_p_lambda(e->qp);
    if (e->syn->sao_luma || e->syn->sao_chroma) {
        hevc_sao(e, i, j);
    }
    if (e->vsplit && !e->cands) {
        hevc_split_ctb(e->san, e, i, j);
    }
    hevc_quadtree(e, i * ctb, j * ctb, e->syn->log2_ctb, 0);
    cabac_terminate(&e->c, i == e->ctbs_w - 1 && j == e->last_row);
}

/*
 * Rows of CTBs wavefront: a thread makes the candidates of a row's CTB once
 * the row above has made those up to the CTB right of it, which holds
 * every sample a block can predict from. The entropy coder, on the thread
 * that called, takes CTBs in order as their candidates are ready.
 */
/* a row's count, a cache line to itself: its thread writes it as others read */
typedef struct HevcProgress {
    int made;
    int want;                   /* what the first sleeper waits for, or 0 */
    char pad[56];
} HevcProgress;

/* CTBs a row goes on for between looks at the row above */
#define HEVC_WAVE_BATCH 2

/* Sleepers wake with those of other rows a multiple of this apart */
#define HEVC_WAVE_CONDS 8

typedef struct HevcWave {
    HevcEnc *e;
    uint32_t items;             /* what helpers take by next_row: rows or ... */
    void (*run)(struct HevcWave *w, uint32_t item, bool lead);
    HevcProgress *progress;     /* CTBs of each row made */
    uint8_t (*state)[CTX_COUNT];    /* each row's contexts after its 2nd CTB */
    HevcArena *arena;           /* what each row's candidates leave */
    int next_row;               /* the next row for a thread to take */
    QemuMutex lock;
    QemuCond cond[HEVC_WAVE_CONDS];
    int max_helpers, helpers;   /* helpers in, under hevc_pool.lock */
    uint32_t next_ctb;          /* the entropy coder's, by its thread alone */
    /* how the entropy coder takes a CTB */
    void (*code)(HevcEnc *e, uint32_t i, uint32_t j);
    const HevcEnc *spec;        /* the search: what a row's guess begins as */
} HevcWave;

static struct {
    QemuMutex lock;
    QemuCond cond;
    GList *waves;
    int threads;
} hevc_pool;

static void hevc_wave_wait(HevcWave *w, uint32_t row, int need)
{
    HevcProgress *p = &w->progress[row];

    /* most waits are over before a sleep */
    for (int spin = 0; spin < 2000; spin++) {
        if (qatomic_load_acquire(&p->made) >= need) {
            return;
        }
        cpu_relax();
    }
    qemu_mutex_lock(&w->lock);
    for (;;) {
        int want = p->want;

        if (!want || want > need) {
            qatomic_set(&p->want, need);
        }
        /* pairs with hevc_wave_publish()'s: no wakeup is lost */
        smp_mb();
        if (qatomic_load_acquire(&p->made) >= need) {
            break;
        }
        qemu_cond_wait(&w->cond[row % HEVC_WAVE_CONDS], &w->lock);
    }
    qemu_mutex_unlock(&w->lock);
}

static void hevc_wave_publish(HevcWave *w, uint32_t row, int made)
{
    HevcProgress *p = &w->progress[row];
    int want;

    qatomic_store_release(&p->made, made);
    smp_mb();
    want = qatomic_read(&p->want);
    if (want && want <= made) {
        qemu_mutex_lock(&w->lock);
        qatomic_set(&p->want, 0);
        qemu_cond_broadcast(&w->cond[row % HEVC_WAVE_CONDS]);
        qemu_mutex_unlock(&w->lock);
    }
}

/*
 * Whether the entropy coder will see skipping win without the block made,
 * going by the shadow's contexts, the bits of a skip flag of 0 being what
 * an intra block must code first and then at least one bypass bin more
 */
static bool hevc_skip_likely(const HevcEnc *sh, const HevcCand *cd)
{
    int ctx = hevc_skip_ctx(sh, cd->x, cd->y);
    int64_t j_skip = (int64_t)cd->ssd_skip * 256 +
                     sh->lambda * (cabac_cost(&sh->c, CTX_SKIP + ctx, 1) +
                                   (sh->syn->merge_cands > 1 ?
                                    cabac_cost(&sh->c, CTX_MERGE_IDX, 0) : 0))
                     / 256;
    int bits = MAX((cabac_cost(&sh->c, CTX_SKIP + ctx, 0) >> 8) - 1, 0);

    return j_skip < sh->lambda * (bits + 1);
}

/*
 * Have the next CTB's source and reference on their way: its rows are pages
 * apart, which no host's own prefetching follows
 */
static void hevc_fetch_ctb(const HevcEnc *e, uint32_t i, uint32_t j)
{
    int ctb = 1 << e->syn->log2_ctb;

    if (i >= e->ctbs_w) {
        return;
    }
    for (int c = 0; c < 3; c++) {
        int n = c ? ctb / 2 : ctb, st = e->w >> !!c;
        int rows = MIN(n, (int)(e->h >> !!c) - (int)j * n);

        for (int y = 0; y < rows; y++) {
            __builtin_prefetch(e->src[c] + (j * n + y) * e->src_stride[c] +
                               i * n);
            if (e->ref[0]) {
                __builtin_prefetch(e->ref[c] + (size_t)(j * n + y) * st +
                                   i * n);
            }
        }
    }
}

/*
 * The candidates of one CTB. Where the neighbours are a guess, so is each
 * block's final form: @sh codes the blocks as the entropy coder will, but
 * its contexts only have the CTBs of this row behind them, and counted
 * rather than written, so a block's reconstruction may still go the
 * other way and be made again. A block that skipping all but reproduces
 * is not made: the entropy coder makes it if it cannot show skipping wins.
 */
static void hevc_analyze_ctb(HevcAn *a, HevcEnc *sh, const HevcEnc *e,
                             uint32_t i, uint32_t j)
{
    uint32_t ctb = j * e->ctbs_w + i;
    int qp = hevc_ctb_qp(e, i, j);

    if (e->vsplit) {
        hevc_split_ctb(a, e, i, j);
        return;
    }
    hevc_fetch_ctb(e, i + 1, j);
    hevc_an_qp(a, qp);
    sh->qp = qp;
    sh->qp_c[0] = a->qp_c[0];
    sh->qp_c[1] = a->qp_c[1];
    sh->lambda = a->lambda;
    for (uint32_t k = e->ctb_first[ctb]; k < e->ctb_first[ctb + 1]; k++) {
        HevcCand *cd = &e->cands[k];

        if (e->pic->qg_qp) {
            qp = hevc_cu_qp(e, cd->x, cd->y, cd->log2);
            hevc_an_qp(a, qp);
            sh->qp = qp;
            sh->qp_c[0] = a->qp_c[0];
            sh->qp_c[1] = a->qp_c[1];
            sh->lambda = a->lambda;
        }
        cd->ready = false;
        cd->iready = false;
        cd->in_rec = false;
        cd->lacks = 0;
        hevc_cand_levels(cd, a->level);
        if (e->exact) {
            hevc_analyze(a, cd);
            hevc_cand_all_bins(e, a->arena, cd);
            continue;
        }
        cd->ssd_skip = hevc_diff_ref(e, cd->x, cd->y, 1 << cd->log2, a->diff);
        if (!hevc_skip_likely(sh, cd)) {
            hevc_analyze(a, cd);
            hevc_analyze_inter(a, cd, a->diff);
        }
        sh->qp_pred = sh->qp_grp = qp;
        sh->qp_delta_coded = false;
        hevc_inter_cu(sh, cd);
        if (cd->ready) {
            hevc_cand_all_bins(e, a->arena, cd);
        }
    }
}

static void hevc_wave_code(HevcWave *w)
{
    HevcEnc *e = w->e;

    for (;;) {
        uint32_t row = w->next_ctb / e->ctbs_w, col = w->next_ctb % e->ctbs_w;

        if (w->next_ctb == e->ctbs_w * e->ctbs_h ||
            qatomic_load_acquire(&w->progress[row].made) <= col) {
            return;
        }
        w->code(e, col, row);
        w->next_ctb++;
        if (col == e->ctbs_w - 1) {
            hevc_arena_reset(&w->arena[row], false);
            /* rows coded: hevc_spec_row() keeps near to it */
            hevc_wave_publish(w, e->ctbs_h, row + 1);
        }
    }
}

static void hevc_wave_row(HevcWave *w, uint32_t row, bool lead)
{
    HevcEnc *e = w->e;
    const uint8_t *nb[3] = { e->cand[0], e->cand[1], e->cand[2] };
    g_autoptr(GByteArray) none = g_byte_array_new();
    IngenicAvpuStats st;
    HevcEnc sh = {
        .pic = e->pic, .syn = e->syn, .log2_qg = e->log2_qg, .w = e->w,
        .h = e->h, .w4 = e->w4, .h4 = e->h4, .ctbs_w = e->ctbs_w,
        .ctbs_h = e->ctbs_h, .src = { e->src[0], e->src[1], e->src[2] },
        .src_stride = { e->src_stride[0], e->src_stride[1], e->src_stride[2] },
        .cand = { e->cand[0], e->cand[1], e->cand[2] },
        .ref = { e->ref[0], e->ref[1], e->ref[2] }, .order = e->order,
        .rec = { e->rec[0], e->rec[1], e->rec[2] },
        .irec = { e->irec[0], e->irec[1], e->irec[2] },
        .mode = e->spec_mode, .skip = e->spec_skip, .inter = e->spec_inter,
        .st = &st,
        .shadow = true,
    };
    HevcAn a;
    g_autofree int16_t *level = g_new(int16_t, HEVC_CAND_LEVELS);
    g_autofree HevcDiff *diff = g_new(HevcDiff, 1);

    hevc_an_init(&a, e, nb, e->cand, 0);
    a.level = level;
    a.arena = sh.arena = &w->arena[row];
    a.diff = diff;
    if (!e->exact) {
        a.skipmap = e->spec_skip;
        a.intermap = e->spec_inter;
        for (int i = 0; i < 3; i++) {
            a.refp[i] = e->ref[i];
            a.irecp[i] = e->irec[i];
        }
    }
    cabac_init(&sh.c, e->pic->cabac_init_idc ? 2 : 1, e->pic->qp, none);
    sh.c.count = true;
    /* no block takes the source's chroma of another row */
    hevc_chroma_rows(e, row << e->syn->log2_ctb,
                     MIN((row + 1) << e->syn->log2_ctb, e->h));
    for (uint32_t i = 0; i < e->ctbs_w; i++) {
        if (row && !(i % HEVC_WAVE_BATCH)) {
            hevc_wave_wait(w, row - 1, MIN(i + HEVC_WAVE_BATCH + 1, e->ctbs_w));
            if (!i) {
                memcpy(sh.c.state, w->state[row - 1], CTX_COUNT);
            }
        }
        hevc_analyze_ctb(&a, &sh, e, i, row);
        if (i == MIN(1, e->ctbs_w - 1)) {
            memcpy(w->state[row], sh.c.state, CTX_COUNT);
        }
        hevc_wave_publish(w, row, i + 1);
        if (lead) {
            hevc_wave_code(w);
        }
    }
}

static void *hevc_helper(void *opaque)
{
    for (;;) {
        HevcWave *w = NULL;
        uint32_t row;

        qemu_mutex_lock(&hevc_pool.lock);
        while (!w) {
            for (GList *l = hevc_pool.waves; l && !w; l = l->next) {
                HevcWave *c = l->data;

                if (c->helpers < c->max_helpers &&
                    qatomic_read(&c->next_row) < c->items) {
                    w = c;
                }
            }
            if (!w) {
                qemu_cond_wait(&hevc_pool.cond, &hevc_pool.lock);
            }
        }
        w->helpers++;
        qemu_mutex_unlock(&hevc_pool.lock);

        while ((row = qatomic_fetch_inc(&w->next_row)) < w->items) {
            w->run(w, row, false);
        }

        qemu_mutex_lock(&hevc_pool.lock);
        w->helpers--;
        qemu_cond_broadcast(&hevc_pool.cond);
        qemu_mutex_unlock(&hevc_pool.lock);
    }
    return NULL;
}

/* Offer @w's items to the helpers, up to @w->max_helpers of them */
static void hevc_pool_join(HevcWave *w)
{
    static gsize once;

    if (g_once_init_enter(&once)) {
        qemu_mutex_init(&hevc_pool.lock);
        qemu_cond_init(&hevc_pool.cond);
        g_once_init_leave(&once, 1);
    }
    qemu_mutex_init(&w->lock);
    for (int i = 0; i < HEVC_WAVE_CONDS; i++) {
        qemu_cond_init(&w->cond[i]);
    }

    qemu_mutex_lock(&hevc_pool.lock);
    while (hevc_pool.threads < w->max_helpers) {
        QemuThread th;

        qemu_thread_create(&th, "hevc", hevc_helper, NULL,
                           QEMU_THREAD_DETACHED);
        hevc_pool.threads++;
    }
    hevc_pool.waves = g_list_prepend(hevc_pool.waves, w);
    qemu_cond_broadcast(&hevc_pool.cond);
    qemu_mutex_unlock(&hevc_pool.lock);
}

/* Take back what the helpers have not started, and wait for those that have */
static void hevc_pool_leave(HevcWave *w)
{
    qatomic_set(&w->next_row, w->items);
    qemu_mutex_lock(&hevc_pool.lock);
    hevc_pool.waves = g_list_remove(hevc_pool.waves, w);
    while (w->helpers) {
        qemu_cond_wait(&hevc_pool.cond, &hevc_pool.lock);
    }
    qemu_mutex_unlock(&hevc_pool.lock);
    for (int i = 0; i < HEVC_WAVE_CONDS; i++) {
        qemu_cond_destroy(&w->cond[i]);
    }
    qemu_mutex_destroy(&w->lock);
}

typedef struct HevcPar {
    HevcWave w;
    void (*fn)(void *opaque, uint32_t item);
    void *opaque;
} HevcPar;

static void hevc_par_run(HevcWave *w, uint32_t item, bool lead)
{
    HevcPar *p = container_of(w, HevcPar, w);

    p->fn(p->opaque, item);
}

void ingenic_avpu_hevc_par(int threads, uint32_t items,
                           void (*fn)(void *opaque, uint32_t item),
                           void *opaque)
{
    HevcPar p = {
        .w = { .items = items, .run = hevc_par_run }, .fn = fn,
        .opaque = opaque,
    };
    uint32_t item;

    p.w.max_helpers = MIN(hevc_threads(threads), items) - 1;
    if (p.w.max_helpers < 1) {
        for (item = 0; item < items; item++) {
            fn(opaque, item);
        }
        return;
    }
    hevc_pool_join(&p.w);
    while ((item = qatomic_fetch_inc(&p.w.next_row)) < items) {
        fn(opaque, item);
    }
    hevc_pool_leave(&p.w);
}

/*
 * Code the picture's CTBs by @code with what up to @threads threads made of
 * its rows by @run
 */
static void hevc_run_wave(HevcEnc *e, int threads, const HevcEnc *spec,
                          void (*run)(HevcWave *w, uint32_t row, bool lead),
                          void (*code)(HevcEnc *e, uint32_t i, uint32_t j))
{
    HevcWave w = { .e = e, .max_helpers = threads - 1, .items = e->ctbs_h,
                   .run = run, .code = code, .spec = spec };
    uint32_t total = e->ctbs_w * e->ctbs_h;

    w.progress = g_new0(HevcProgress, e->ctbs_h + 1);
    w.state = g_malloc(e->ctbs_h * CTX_COUNT);
    w.arena = g_new0(HevcArena, e->ctbs_h);
    hevc_pool_join(&w);

    while (w.next_ctb < total) {
        uint32_t row;

        hevc_wave_code(&w);
        if (w.next_ctb == total) {
            break;
        }
        row = qatomic_fetch_inc(&w.next_row);
        if (row < e->ctbs_h) {
            run(&w, row, true);
        } else {
            hevc_wave_wait(&w, w.next_ctb / e->ctbs_w,
                           w.next_ctb % e->ctbs_w + 1);
        }
    }

    hevc_pool_leave(&w);
    g_free(w.arena);
    g_free(w.progress);
    g_free(w.state);
}

/*
 * P pictures that search for motion (h265-motion=search)
 *
 * Measured on a T31's EL150 with synthetic pictures (qemu-lab/hevcsearch):
 * the search covers the whole samples from 32 below its centre to 31 above,
 * on both axes, and finds a white-noise block at all of them but for the odd
 * shifts of the farther half; the centre is the vector the previous picture
 * had at the same 16x16, rounded to a grid of 8 samples. A shift of a
 * quarter sample is found up to 3 quarters from a whole sample, as a ring of
 * halves and one of quarters around the whole sample's best. Vectors of the
 * neighbours (and the previous picture's) are candidates too, which carries
 * a vector past the window along a row of blocks. The record of each 16x16
 * unit holds the vector and 0x100 where the block is inter and not skipped.
 *
 * Coding blocks are 32x32, or the four 16x16 where the vectors differ, as
 * one prediction unit each, the vector merged with a neighbour's or coded
 * as a difference from the AMVP predictor. The motion vector candidates are
 * derived as 8.6.2 has them for one reference picture, which the slice
 * header's slice_temporal_mvp_enabled_flag makes include the previous
 * picture's co-located vector.
 */

#define ME_PAD 96               /* the reference's border, in samples */

static const int8_t luma_taps[4][8] = {
    { 0, 0, 0, 64, 0, 0, 0, 0 }, { -1, 4, -10, 58, 17, -5, 1, 0 },
    { -1, 4, -11, 40, 40, -11, 4, -1 }, { 0, 1, -5, 17, 58, -10, 4, -1 },
};

static const int8_t chroma_taps[8][4] = {
    { 0, 64, 0, 0 }, { -2, 58, 10, -2 }, { -4, 54, 16, -2 },
    { -6, 46, 28, -4 }, { -4, 36, 36, -4 }, { -4, 28, 46, -6 },
    { -2, 16, 54, -4 }, { -2, 10, 58, -2 },
};

/*
 * The samples of a bw x bh block of a plane at (x0, y0), displaced by (mx, my)
 * in 1/4 (luma, @shift 2) or 1/8 samples (chroma, 3), as 8.5.3.3.3 predicts
 * them with the default weights; the plane's edge samples repeat outwards.
 * The filters run on a window of the plane.
 */
static void hevc_mc_win(const uint8_t *src, int ss, int bw, int bh, int taps,
                        const int8_t *tx, const int8_t *ty, bool fx, bool fy,
                        uint8_t *dst, int ds, int16_t *tmp)
{
    int before = taps / 2 - 1;

    src += before * ss + before;
    if (!fx && !fy) {
        for (int r = 0; r < bh; r++) {
            memcpy(dst + r * ds, src + r * ss, bw);
        }
        return;
    }
    if (bw < 8) {
        for (int r = 0; r < bh; r++) {
            for (int c = 0; c < bw; c++) {
                int sum = 0;

                if (!fy) {
                    for (int k = 0; k < taps; k++) {
                        sum += tx[k] * src[r * ss + c + k - before];
                    }
                    sum = (sum + 32) >> 6;
                } else if (!fx) {
                    for (int k = 0; k < taps; k++) {
                        sum += ty[k] * src[(r + k - before) * ss + c];
                    }
                    sum = (sum + 32) >> 6;
                } else {
                    for (int k = 0; k < taps; k++) {
                        int row = 0;

                        for (int j = 0; j < taps; j++) {
                            row += tx[j] * src[(r + k - before) * ss + c + j -
                                               before];
                        }
                        sum += ty[k] * row;
                    }
                    sum = ((sum >> 6) + 32) >> 6;
                }
                dst[r * ds + c] = MIN(MAX(sum, 0), 255);
            }
        }
        return;
    }
    hevc_kern->mc_h(src - before * ss - before, ss, bw, bh + taps - 1, taps, tx,
                    tmp);
    hevc_kern->mc_v(tmp, bw, bh, taps, ty, dst, ds);
}

static void hevc_mc(HevcScratch *sc, const uint8_t *ref, int w, int h, int x0,
                    int y0, int bw, int bh, int mx, int my, int shift,
                    uint8_t *dst, int ds)
{
    int fx = mx & ((1 << shift) - 1), fy = my & ((1 << shift) - 1);
    int ix = x0 + (mx >> shift), iy = y0 + (my >> shift);
    int taps = shift == 2 ? 8 : 4, before = taps / 2 - 1;
    const int8_t *tx = shift == 2 ? luma_taps[fx] : chroma_taps[fx];
    const int8_t *ty = shift == 2 ? luma_taps[fy] : chroma_taps[fy];
    int rows = bh + taps - 1, cols = bw + taps - 1;
    uint8_t *blk = sc->blk;
    const uint8_t *src;
    int ss;

    if (ix - before >= 0 && iy - before >= 0 && ix - before + cols <= w &&
        iy - before + rows <= h) {
        src = ref + (size_t)(iy - before) * w + ix - before;
        ss = w;
        if (!fx && !fy) {
            for (int r = 0; r < bh; r++) {
                memcpy(dst + r * ds, src + (r + before) * ss + before, bw);
            }
            return;
        }
    } else {
        for (int r = 0; r < rows; r++) {
            const uint8_t *row = ref + (size_t)MIN(MAX(iy - before + r, 0),
                                                   h - 1) * w;

            for (int c = 0; c < cols; c++) {
                blk[r * cols + c] = row[MIN(MAX(ix - before + c, 0), w - 1)];
            }
        }
        src = blk;
        ss = cols;
    }
    hevc_mc_win(src, ss, bw, bh, taps, tx, ty, fx, fy, dst, ds, sc->tmp);
}


/* The bits of a vector difference's component, to weigh against SAD */
static inline int hevc_mvd_bits(int d)
{
    d = abs(d);
    return d ? 2 * (32 - __builtin_clz(d)) + 1 : 1;
}

/*
 * The SAD of two n x n blocks, given up at a row (every 4th for 16 and 32)
 * once it has reached @limit, with the sum so far
 */
static uint32_t hevc_sad_lim(const uint8_t *a, int as, const uint8_t *b, int bs,
                             int n, uint32_t limit)
{
    uint32_t sum = 0;
    int step = n >= 16 ? 4 : n;

    for (int y = 0; y < n; y += step) {
        sum += hevc_sad(a + y * as, as, b + y * bs, bs, n, step);
        if (sum >= limit) {
            break;
        }
    }
    return sum;
}

#define ME_SPAN 64

#define ME_DPAD (ME_PAD / 2)

/*
 * The coarse stage: the block at half size (2x2 means of the source and of
 * the reference) in a window of 32 samples round the centre (cx, cy), by
 * its SAD, four times over, plus the cost of the vector's bits. Returns the
 * best position in half samples
 */
static HevcMv hevc_cme(const HevcEnc *e, int lam, int x0, int y0, int n, int cx,
                       int cy)
{
    const uint8_t *s = e->dsrc + (y0 / 2) * e->dsrc_stride + x0 / 2;
    int h = n / 2, hs = ME_SPAN / 2;
    int64_t best = INT64_MAX, bx[ME_SPAN / 2], by[ME_SPAN / 2];
    int ix = hs / 2, iy = hs / 2;

    for (int i = 0; i < hs; i++) {
        bx[i] = (int64_t)lam * hevc_mvd_bits(4 * (cx + 2 * (i - hs / 2)));
        by[i] = (int64_t)lam * hevc_mvd_bits(4 * (cy + 2 * (i - hs / 2)));
    }
    for (int dy = 0; dy < hs; dy++) {
        const uint8_t *r = e->dpad + (size_t)(y0 / 2 + cy / 2 + dy - hs / 2 +
                                              ME_DPAD) * e->dpad_stride +
                           x0 / 2 + cx / 2 - hs / 2 + ME_DPAD;

        for (int dx = 0; dx < hs; dx++) {
            int64_t lim = (best - bx[dx] - by[dy] + 3) / 4, c;
            uint32_t sad;

            if (lim <= 0) {
                continue;
            }
            sad = hevc_sad_lim(s, e->dsrc_stride, r + dx, e->dpad_stride, h,
                               MIN(lim, UINT32_MAX));
            c = 4 * (int64_t)sad + bx[dx] + by[dy];
            if (c < best) {
                best = c;
                ix = dx;
                iy = dy;
            }
        }
    }
    return (HevcMv){ cx / 2 + ix - hs / 2, cy / 2 + iy - hs / 2 };
}

/*
 * The best whole-sample vector of the n x n luma block at (x0, y0) in the
 * window round (cx, cy), by SAD plus the cost of the vector's bits against
 * zero, and its cost. The sums give up where they cannot win: the answer
 * is the exhaustive one.
 */
static int64_t hevc_ime_full(const HevcEnc *e, int lam, int x0, int y0, int n,
                             int cx, int cy, int span, HevcMv *out)
{
    const uint8_t *s = e->src[0] + y0 * e->src_stride[0] + x0;
    int64_t best = INT64_MAX, bx[ME_SPAN], by[ME_SPAN];
    int lo = ME_SPAN / 2 - span / 2;
    int ix = 0, iy = 0;

    for (int i = 0; i < ME_SPAN; i++) {
        bx[i] = (int64_t)lam * hevc_mvd_bits(4 * (cx + i - ME_SPAN / 2));
        by[i] = (int64_t)lam * hevc_mvd_bits(4 * (cy + i - ME_SPAN / 2));
    }
    /* the window's own centre and zero first, so the rest give up early */
    for (int k = 0; k < 2; k++) {
        int dx = k ? ME_SPAN / 2 : -cx + ME_SPAN / 2;
        int dy = k ? ME_SPAN / 2 : -cy + ME_SPAN / 2;
        const uint8_t *r;
        int64_t c;

        if (dx < 0 || dx >= ME_SPAN || dy < 0 || dy >= ME_SPAN) {
            continue;
        }
        r = e->pad + (size_t)(y0 + cy + dy - ME_SPAN / 2 + ME_PAD) *
            e->pad_stride + x0 + cx + dx - ME_SPAN / 2 + ME_PAD;
        c = hevc_sad_lim(s, e->src_stride[0], r, e->pad_stride, n, UINT32_MAX) +
            bx[dx] + by[dy];
        if (c < best) {
            best = c;
            ix = dx;
            iy = dy;
        }
    }
    for (int dy = lo; dy < lo + span; dy++) {
        const uint8_t *r = e->pad + (size_t)(y0 + cy + dy - ME_SPAN / 2 +
                                             ME_PAD) * e->pad_stride +
                           x0 + cx - ME_SPAN / 2 + ME_PAD;

        for (int dx = lo; dx < lo + span; dx++) {
            int64_t lim = best - bx[dx] - by[dy], c;
            uint32_t sad;

            if (lim <= 0) {
                continue;
            }
            sad = hevc_sad_lim(s, e->src_stride[0], r + dx, e->pad_stride, n,
                               MIN(lim, UINT32_MAX));
            c = (int64_t)sad + bx[dx] + by[dy];
            if (c < best) {
                best = c;
                ix = dx;
                iy = dy;
            }
        }
    }
    *out = (HevcMv){ 4 * (cx + ix - ME_SPAN / 2), 4 * (cy + iy - ME_SPAN / 2) };
    return best;
}

/* Whether @d, whole samples off the window's centre, is inside it */
static inline bool hevc_in_span(int d)
{
    return d >= -ME_SPAN / 2 && d < ME_SPAN / 2;
}

/* The cost of whole-sample vector (vx, vy), as the scan has it, up to @limit */
static int64_t hevc_walk_cost(const HevcEnc *e, int lam, int x0, int y0, int n,
                              int vx, int vy, int64_t limit)
{
    int64_t bits = (int64_t)lam * (hevc_mvd_bits(4 * vx) +
                                   hevc_mvd_bits(4 * vy));

    if (bits >= limit) {
        return limit;
    }
    return bits + hevc_sad_lim(e->src[0] + y0 * e->src_stride[0] + x0,
                               e->src_stride[0],
                               e->pad + (size_t)(y0 + vy + ME_PAD) *
                               e->pad_stride + x0 + vx + ME_PAD,
                               e->pad_stride, n,
                               MIN(limit - bits, UINT32_MAX));
}

/* The same of a vector of (2 vx, 2 vy), at half size, four times over */
static int64_t hevc_walk_cost2(const HevcEnc *e, int lam, int x0, int y0,
                               int n, int vx, int vy, int64_t limit)
{
    int64_t bits = (int64_t)lam * (hevc_mvd_bits(8 * vx) +
                                   hevc_mvd_bits(8 * vy));

    if (bits >= limit) {
        return limit;
    }
    return bits + 4 * (int64_t)hevc_sad_lim(
        e->dsrc + (y0 / 2) * e->dsrc_stride + x0 / 2, e->dsrc_stride,
        e->dpad + (size_t)(y0 / 2 + vy + ME_DPAD) * e->dpad_stride +
        x0 / 2 + vx + ME_DPAD, e->dpad_stride, n / 2,
        MIN((limit - bits + 3) / 4, UINT32_MAX));
}

/*
 * h265-motion=fast: in place of the two scans, no motion, the window's
 * centre, @seed and the vectors the last picture had round the block; where
 * the best of them still differs much from the source, a walk from it at half
 * size inside the window, by ever smaller steps, then the whole samples round
 * where that ends. Of the last picture alone, so that the helpers' results do
 * not depend on their order. How good a match ends it is a fit
 */
static int64_t hevc_ime_walk(const HevcEnc *e, int lam, int x0, int y0, int n,
                             int cx, int cy, const HevcMv *seed, HevcMv *out)
{
    static const int8_t nb[5][2] = {
        { 0, 0 }, { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 },
    };
    int cand[8][2] = { { 0, 0 }, { cx, cy } }, nc = 2, bx = 0, by = 0;
    int64_t best = INT64_MAX, low = n * n * 3 / 4 + 8 * lam, c;

    if (seed) {
        cand[nc][0] = seed->x >> 2;
        cand[nc++][1] = seed->y >> 2;
    }
    for (int i = 0; e->col && i < 5; i++) {
        int ux = (x0 + n / 2 + nb[i][0] * n) >> 4;
        int uy = (y0 + n / 2 + nb[i][1] * n) >> 4;
        const HevcMvf *f;

        if (ux < 0 || uy < 0 || ux >= e->w16 || uy * 16 >= e->h) {
            continue;
        }
        f = &e->col[uy * e->w16 + ux];
        if (f->inter) {
            cand[nc][0] = (f->mv.x + 2) >> 2;
            cand[nc++][1] = (f->mv.y + 2) >> 2;
        }
    }
    for (int i = 0; i < nc; i++) {
        int vx = cand[i][0], vy = cand[i][1];

        if (!hevc_in_span(vx - cx) || !hevc_in_span(vy - cy)) {
            continue;
        }
        c = hevc_walk_cost(e, lam, x0, y0, n, vx, vy, best);
        if (c < best) {
            best = c;
            bx = vx;
            by = vy;
        }
        if (best <= low) {
            break;
        }
    }
    if (best > low) {
        /* a block of 8, at the picture's edge, walks in whole samples */
        int sh = n >= 16, hx = bx >> sh, hy = by >> sh;
        int64_t hb = sh ? hevc_walk_cost2(e, lam, x0, y0, n, hx, hy,
                                          INT64_MAX) : best;

        for (int step = 8; step; step >>= 1) {
            for (int it = 0; it < 8; it++) {
                int ox = hx, oy = hy;

                for (int k = 0; k < 9; k++) {
                    int vx = ox + (k % 3 - 1) * step;
                    int vy = oy + (k / 3 - 1) * step;

                    if (k == 4 || !hevc_in_span(vx * (1 << sh) - cx) ||
                        !hevc_in_span(vy * (1 << sh) - cy)) {
                        continue;
                    }
                    c = sh ? hevc_walk_cost2(e, lam, x0, y0, n, vx, vy, hb) :
                             hevc_walk_cost(e, lam, x0, y0, n, vx, vy, hb);
                    if (c < hb) {
                        hb = c;
                        hx = vx;
                        hy = vy;
                    }
                }
                if (hx == ox && hy == oy) {
                    break;
                }
            }
        }
        for (int k = 0; k < 9 && sh; k++) {
            int vx = 2 * hx + k % 3 - 1, vy = 2 * hy + k / 3 - 1;

            if (!hevc_in_span(vx - cx) || !hevc_in_span(vy - cy)) {
                continue;
            }
            c = hevc_walk_cost(e, lam, x0, y0, n, vx, vy, best);
            if (c < best) {
                best = c;
                bx = vx;
                by = vy;
            }
        }
        if (!sh) {
            best = hb;
            bx = hx;
            by = hy;
        }
    }
    *out = (HevcMv){ 4 * bx, 4 * by };
    return best;
}

/*
 * The best whole-sample vector of a block of 16 or 32: the coarse stage's
 * best position and the whole samples round it (and zero and the centre):
 * a block no coarse match lands near is not found
 */
static int64_t hevc_ime(const HevcEnc *e, int lam, int x0, int y0, int n,
                        int cx, int cy, const HevcMv *seed, HevcMv *out)
{
    const uint8_t *s = e->src[0] + y0 * e->src_stride[0] + x0;
    HevcMv c, cand[11];
    int64_t best;
    int nc = 0;

    if (e->pic->h265_fast) {
        return hevc_ime_walk(e, lam, x0, y0, n, cx, cy, seed, out);
    }
    if (n < 16) {
        return hevc_ime_full(e, lam, x0, y0, n, cx, cy, ME_SPAN, out);
    }
    best = hevc_ime_full(e, lam, x0, y0, n, cx, cy, ME_SPAN / 2, out);
    c = hevc_cme(e, lam, x0, y0, n, cx, cy);
    cand[nc++] = (HevcMv){ 0, 0 };
    cand[nc++] = (HevcMv){ cx, cy };
    for (int k = 0; k < 9; k++) {
        cand[nc++] = (HevcMv){ 2 * c.x + k % 3 - 1, 2 * c.y + k / 3 - 1 };
    }
    for (int k = 0; k < nc; k++) {
        int vx = cand[k].x, vy = cand[k].y;
        int64_t cost;

        if (vx < cx - ME_SPAN / 2 || vx >= cx + ME_SPAN / 2 ||
            vy < cy - ME_SPAN / 2 || vy >= cy + ME_SPAN / 2) {
            continue;
        }
        cost = hevc_sad_lim(s, e->src_stride[0],
                            e->pad + (size_t)(y0 + vy + ME_PAD) * e->pad_stride +
                            x0 + vx + ME_PAD, e->pad_stride, n, UINT32_MAX) +
               (int64_t)lam * (hevc_mvd_bits(4 * vx) + hevc_mvd_bits(4 * vy));
        if (cost < best) {
            best = cost;
            *out = (HevcMv){ 4 * vx, 4 * vy };
        }
    }
    return best;
}

static inline bool hevc_mv_eq(HevcMv a, HevcMv b)
{
    return a.x == b.x && a.y == b.y;
}

/* The decoded motion of the 4x4 block at (xn, yn), if it is inter */
static bool hevc_nb(const HevcEnc *e, int xn, int yn, HevcMv *mv)
{
    uint32_t blk;

    if (xn < 0 || yn < 0 || xn >= e->w || yn >= e->h ||
        (uint32_t)yn < e->slice_y) {
        return false;
    }
    blk = (yn >> 2) * e->w4 + (xn >> 2);
    if (!e->done[blk] || !e->imap[blk]) {
        return false;
    }
    *mv = e->mvmap[blk];
    return true;
}

/*
 * The temporal candidate (8.6.2.2.2), the reference's motion at the block's
 * bottom right, in the CTB row, else at its centre. Every block of a channel
 * refers to the picture before, so the picture distances are alike and the
 * vector is not scaled.
 */
static bool hevc_tmvp(const HevcEnc *e, int x0, int y0, int n, HevcMv *mv)
{
    int xb = x0 + n, yb = y0 + n, lc = e->syn->log2_ctb;

    if (!e->col || e->syn->no_temporal_mvp) {
        return false;
    }
    if ((y0 >> lc) == (yb >> lc) && yb < e->h && xb < e->w) {
        const HevcMvf *c = &e->col[(yb >> 4) * e->w16 + (xb >> 4)];

        if (c->inter) {
            *mv = c->mv;
            return true;
        }
    }
    {
        const HevcMvf *c = &e->col[((y0 + n / 2) >> 4) * e->w16 +
                                   ((x0 + n / 2) >> 4)];

        if (c->inter) {
            *mv = c->mv;
            return true;
        }
    }
    return false;
}

/* The merge candidates of a 2Nx2N block (8.6.2.2): count, in @list */
static int hevc_merge_list(const HevcEnc *e, int x0, int y0, int n,
                           HevcMv *list)
{
    int max = e->syn->merge_cands, cnt = 0;
    HevcMv a1, b1, b0, a0, b2, t;
    bool fa1 = hevc_nb(e, x0 - 1, y0 + n - 1, &a1);
    bool fb1 = hevc_nb(e, x0 + n - 1, y0 - 1, &b1);
    bool fb0 = hevc_nb(e, x0 + n, y0 - 1, &b0);
    bool fa0 = hevc_nb(e, x0 - 1, y0 + n, &a0);
    bool fb2 = hevc_nb(e, x0 - 1, y0 - 1, &b2);
    bool ua1 = fa1, ub1 = fb1 && !(fa1 && hevc_mv_eq(a1, b1));
    bool ub0 = fb0 && !(fb1 && hevc_mv_eq(b1, b0));
    bool ua0 = fa0 && !(fa1 && hevc_mv_eq(a1, a0));
    bool ub2 = fb2 && !(fa1 && hevc_mv_eq(a1, b2)) &&
               !(fb1 && hevc_mv_eq(b1, b2)) &&
               ua1 + ub1 + ub0 + ua0 != 4;

    if (ua1) {
        list[cnt++] = a1;
    }
    if (ub1) {
        list[cnt++] = b1;
    }
    if (ub0) {
        list[cnt++] = b0;
    }
    if (ua0) {
        list[cnt++] = a0;
    }
    if (ub2) {
        list[cnt++] = b2;
    }
    if (cnt < max && hevc_tmvp(e, x0, y0, n, &t)) {
        list[cnt++] = t;
    }
    while (cnt < max) {
        list[cnt++] = (HevcMv){ 0, 0 };
    }
    return max;
}

/* The two AMVP candidates of a block (8.6.2.6) */
static void hevc_amvp(const HevcEnc *e, int x0, int y0, int n, HevcMv *cand)
{
    HevcMv a0 = { 0, 0 }, a1 = { 0, 0 }, b0 = { 0, 0 }, b1 = { 0, 0 };
    HevcMv b2 = { 0, 0 }, a = { 0, 0 }, b = { 0, 0 }, t;
    bool fa0 = hevc_nb(e, x0 - 1, y0 + n, &a0);
    bool fa1 = hevc_nb(e, x0 - 1, y0 + n - 1, &a1);
    bool fb0 = hevc_nb(e, x0 + n, y0 - 1, &b0);
    bool fb1 = hevc_nb(e, x0 + n - 1, y0 - 1, &b1);
    bool fb2 = hevc_nb(e, x0 - 1, y0 - 1, &b2);
    bool have_a = fa0 || fa1, have_b = fb0 || fb1 || fb2;
    int cnt = 0;

    if (have_a) {
        a = fa0 ? a0 : a1;
    }
    if (have_b) {
        b = fb0 ? b0 : fb1 ? b1 : b2;
    }
    if (!(fa0 || fa1) && have_b) {
        /* without a left neighbour the above one stands in for it too */
        a = b;
        have_a = true;
    }
    if (have_a) {
        cand[cnt++] = a;
    }
    if (have_b && !(have_a && hevc_mv_eq(a, b))) {
        cand[cnt++] = b;
    }
    if (cnt < 2 && hevc_tmvp(e, x0, y0, n, &t)) {
        cand[cnt++] = t;
    }
    while (cnt < 2) {
        cand[cnt++] = (HevcMv){ 0, 0 };
    }
}

/* The search window's centre: the reference's vector here, on a grid of 8 */
static void hevc_centre(const HevcEnc *e, int x0, int y0, int *cx, int *cy)
{
    *cx = *cy = 0;
    if (e->col) {
        const HevcMvf *c = &e->col[(y0 >> 4) * e->w16 + (x0 >> 4)];

        if (c->inter) {
            *cx = (((c->mv.x + 2) >> 2) + 4) & ~7;
            *cy = (((c->mv.y + 2) >> 2) + 4) & ~7;
            *cx = MIN(MAX(*cx, -48), 48);
            *cy = MIN(MAX(*cy, -48), 48);
        }
    }
}

static int64_t hevc_mv_cost(const HevcEnc *e, uint32_t sad, HevcMv mv,
                            HevcMv pred)
{
    return sad + (int64_t)e->lam_me * (hevc_mvd_bits(mv.x - pred.x) +
                                       hevc_mvd_bits(mv.y - pred.y));
}

static uint32_t hevc_mv_sad_lim(const HevcEnc *e, int x0, int y0, int n,
                                HevcMv mv, int64_t limit)
{
    const uint8_t *src = e->src[0] + y0 * e->src_stride[0] + x0;
    int ix = x0 + (mv.x >> 2), iy = y0 + (mv.y >> 2), w = e->w, h = e->h;
    HevcScratch *sc = e->sc;
    int k = mv.x & 7, rows = n + 9;
    uint32_t sad = 0;

    if (!((mv.x | mv.y) & 3) && ix >= 0 && iy >= 0 && ix + n <= w &&
        iy + n <= h) {
        return hevc_sad_lim(src, e->src_stride[0],
                            e->ref[0] + (size_t)iy * w + ix, w, n,
                            CLAMP(limit, 0, UINT32_MAX));
    }
    iy -= 3;
    if (sc->along[k].n != n || sc->along[k].x0 != x0 ||
        sc->along[k].y0 != y0 || sc->along[k].mx != mv.x ||
        iy < sc->along[k].y || iy + n + 7 > sc->along[k].y + rows) {
        int y = iy - 1, x = ix - 3;
        const uint8_t *from = sc->blk;
        int st = n + 7;

        if (x < 0 || y < 0 || x + n + 7 > w || y + rows > h) {
            for (int r = 0; r < rows; r++) {
                const uint8_t *row = e->ref[0] +
                                     (size_t)MIN(MAX(y + r, 0), h - 1) * w;

                for (int c = 0; c < n + 7; c++) {
                    sc->blk[r * (n + 7) + c] = row[MIN(MAX(x + c, 0), w - 1)];
                }
            }
        } else {
            from = e->ref[0] + (size_t)y * w + x;
            st = w;
        }
        sc->along[k].n = n;
        sc->along[k].x0 = x0;
        sc->along[k].y0 = y0;
        sc->along[k].mx = mv.x;
        sc->along[k].y = y;
        hevc_kern->mc_h(from, st, n, rows, 8, luma_taps[mv.x & 3],
                        sc->along[k].sum);
    }
    for (int y = 0; y < n && sad < limit; y += 8) {
        hevc_kern->mc_v(sc->along[k].sum + (iy - sc->along[k].y + y) * n, n, 8,
                        8, luma_taps[mv.y & 3], sc->pred, n);
        sad += hevc_sad(src + y * e->src_stride[0], e->src_stride[0], sc->pred,
                        n, n, 8);
    }
    return sad;
}

static uint32_t hevc_mv_sad(const HevcEnc *e, int x0, int y0, int n,
                            HevcMv mv)
{
    return hevc_mv_sad_lim(e, x0, y0, n, mv, INT64_MAX);
}

/* Where helpers leave memos of the CTB the block is in, or NULL */
static HevcMemo **hevc_memo_head(const HevcEnc *e, int x0, int y0)
{
    int lc = e->syn->log2_ctb;

    return e->memo ? &e->memo[(y0 >> lc) * e->ctbs_w + (x0 >> lc)] : NULL;
}

/*
 * The vector of the block at (x0, y0), from its best whole sample @m: the
 * neighbours' vectors are tried, then a ring of halves and one of quarters
 * round the best. @pred is what the vector's difference is taken from.
 */
static HevcMv hevc_search(const HevcEnc *e, int x0, int y0, int n, HevcMv m,
                          HevcMv pred)
{
    HevcMv seeds[8], from = m;
    HevcMemo **head = hevc_memo_head(e, x0, y0), *memo;
    int64_t best;
    int ns = 0;

    seeds[ns++] = (HevcMv){ 0, 0 };
    {
        HevcMv sd;
        const HevcMvf *c = e->col ? &e->col[(y0 >> 4) * e->w16 + (x0 >> 4)]
                                  : NULL;

        if (hevc_nb(e, x0 - 1, y0 + n - 1, &sd)) {
            seeds[ns++] = sd;
        }
        if (hevc_nb(e, x0 + n - 1, y0 - 1, &sd)) {
            seeds[ns++] = sd;
        }
        if (hevc_nb(e, x0 + n, y0 - 1, &sd)) {
            seeds[ns++] = sd;
        }
        if (c && c->inter) {
            seeds[ns++] = c->mv;
        }
        if (hevc_tmvp(e, x0, y0, n, &sd)) {
            seeds[ns++] = sd;
        }
    }
    for (memo = head ? *head : NULL; memo; memo = memo->next) {
        if (memo->x0 == x0 && memo->y0 == y0 && 1 << memo->log2 == n &&
            memo->kind == MEMO_SEARCH && hevc_mv_eq(memo->mv, m) &&
            hevc_mv_eq(memo->pred, pred) && memo->nseeds == ns &&
            !memcmp(memo->seeds, seeds, ns * sizeof(seeds[0]))) {
            return memo->found;
        }
    }
    best = hevc_mv_cost(e, hevc_mv_sad(e, x0, y0, n, m), m, pred);
    for (int i = 0; i < ns; i++) {
        int64_t c;

        if (hevc_mv_eq(seeds[i], m)) {
            continue;
        }
        /* the vector's bits alone may be too many */
        c = hevc_mv_cost(e, 0, seeds[i], pred);
        if (c >= best) {
            continue;
        }
        c += hevc_mv_sad_lim(e, x0, y0, n, seeds[i], best - c);
        if (c < best) {
            best = c;
            m = seeds[i];
        }
    }
    for (int step = 2; step >= 1; step--) {
        HevcMv c0 = m;

        for (int k = 0; k < 9; k++) {
            HevcMv t = { c0.x + (k % 3 - 1) * step, c0.y + (k / 3 - 1) * step };
            int64_t c;

            if (k == 4) {
                continue;
            }
            c = hevc_mv_cost(e, 0, t, pred);
            if (c >= best) {
                continue;
            }
            c += hevc_mv_sad_lim(e, x0, y0, n, t, best - c);
            if (c < best) {
                best = c;
                m = t;
            }
        }
    }
    if (e->memo_put) {
        memo = g_malloc(sizeof(*memo));
        *memo = (HevcMemo){
            .next = *head, .x0 = x0, .y0 = y0, .log2 = ctz32(n),
            .kind = MEMO_SEARCH, .nseeds = ns, .mv = from, .pred = pred,
            .found = m,
        };
        memcpy(memo->seeds, seeds, ns * sizeof(seeds[0]));
        *head = memo;
    }
    return m;
}

/* An inter coding of a block: what the stream says and what it makes */
struct HevcInter {
    HevcMv mv, mvd;
    int merge;                  /* merge_idx, or -1 for AMVP */
    int mvp;                    /* mvp_l0_flag */
    uint8_t cbf;                /* luma, Cb, Cr */
    uint64_t ssd;
    HevcBins *bins[3];          /* the levels', once an emit has made them */
    int16_t level[3][32 * 32];
    uint8_t rec[3][32 * 32];    /* the planes' blocks, each n / sub wide */
};

/*
 * Predict the block at @mv, add the residual when @res, and measure. Without
 * p_level_round the levels are rounded as hevc_inter_round() has it; with it
 * that only tells whether the block has any, and they are rounded by the other
 */
static void hevc_inter_find(const HevcEnc *e, int x0, int y0, int log2,
                            HevcMv mv, bool res, HevcInter *ic, bool merge)
{
    int n = 1 << log2, round = hevc_inter_round(e->pic);
    int last = e->pic->p_level_round ?: round;
    bool flat = !e->pic->scaling_list, any = false, dct[3] = { false };
    uint32_t ssd[3];

    ic->cbf = 0;
    ic->ssd = 0;
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, m = n / sub, sz = log2 - !!i;
        int bx = x0 / sub, by = y0 / sub, stride = e->w / sub;
        const uint8_t *src = e->src[i] + by * e->src_stride[i] + bx;
        int qpi = i ? e->qp_c[i - 1] : e->qp;
        uint32_t sad;

        hevc_mc(e->sc, e->ref[i], stride, e->h / sub, bx, by, m, m, mv.x, mv.y,
                i ? 3 : 2, ic->rec[i], m);
        hevc_kern->diff(m, src, e->src_stride[i], ic->rec[i], m, e->sc->res,
                        &sad, &ssd[i]);
        if (res && !hevc_levels_vanish(sad, ssd[i], sz, qpi,
                                       MAX(round, last))) {
            dct[i] = hevc_kern->fdct(e->sc->res, sz, e->sc->dct[i],
                                     hevc_top_coef(sz, qpi, MAX(round, last)));
            any |= dct[i] && hevc_has_level(e->sc->dct[i], sz, qpi, flat,
                                           round);
        }
    }
    for (int i = 0; i < 3 && any; i++) {
        int sub = i ? 2 : 1, m = n / sub, sz = log2 - !!i;
        const uint8_t *src = e->src[i] + y0 / sub * e->src_stride[i] + x0 / sub;
        int16_t *r = e->sc->res;
        uint8_t *rec = ic->rec[i];

        if (!dct[i] || !hevc_quant_of(r, e->sc->dct[i], sz,
                                      i ? e->qp_c[i - 1] : e->qp, flat,
                                      e->syn->sign_hiding, true, last, 0,
                                      ic->level[i], HEVC_TX_DCT, NULL)) {
            continue;
        }
        ic->cbf |= 1 << i;
        hevc_kern->recon(m, src, e->src_stride[i], rec, m, r, rec, m, &ssd[i]);
    }
    if (ic->cbf && merge && e->pic->p_level_round && e->pic->p_chroma_skip &&
        !(ic->cbf & 6)) {
        int big = 0;

        for (int k = 0; k < 1 << (2 * log2); k++) {
            big |= abs(ic->level[0][k]) > 1;
        }
        if (!big) {
            hevc_inter_find(e, x0, y0, log2, mv, false, ic, false);
            return;
        }
    }
    for (int i = 0; i < 3; i++) {
        ic->ssd += ssd[i];
    }
}

static void hevc_inter_make(const HevcEnc *e, int x0, int y0, int log2,
                            HevcMv mv, bool res, HevcInter *ic, bool merge)
{
    int kind = (res ? MEMO_RES : 0) | (merge ? MEMO_MERGE : 0);
    int n = 1 << log2, len[3] = { n * n, n * n / 4, n * n / 4 };
    HevcMemo **head = hevc_memo_head(e, x0, y0), *m;
    int16_t *level;
    uint8_t *rec;

    memset(ic->bins, 0, sizeof(ic->bins));
    for (m = head ? *head : NULL; m; m = m->next) {
        if (m->x0 == x0 && m->y0 == y0 && m->log2 == log2 && m->kind == kind &&
            hevc_mv_eq(m->mv, mv)) {
            break;
        }
    }
    if (m) {
        ic->cbf = m->cbf;
        ic->ssd = m->ssd;
        level = m->data;
        for (int i = 0; i < 3; i++) {
            if (m->cbf >> i & 1) {
                memcpy(ic->level[i], level, len[i] * sizeof(*level));
                level += len[i];
            }
        }
        rec = (uint8_t *)level;
        for (int i = 0; i < 3; i++) {
            memcpy(ic->rec[i], rec, len[i]);
            rec += len[i];
        }
        return;
    }
    hevc_inter_find(e, x0, y0, log2, mv, res, ic, merge);
    if (!e->memo_put) {
        return;
    }
    m = g_malloc(sizeof(*m) + n * n * 3 / 2 * (sizeof(*level) + 1));
    m->x0 = x0;
    m->y0 = y0;
    m->log2 = log2;
    m->kind = kind;
    m->mv = mv;
    m->cbf = ic->cbf;
    m->ssd = ic->ssd;
    level = m->data;
    for (int i = 0; i < 3; i++) {
        if (ic->cbf >> i & 1) {
            memcpy(level, ic->level[i], len[i] * sizeof(*level));
            level += len[i];
        }
    }
    rec = (uint8_t *)level;
    for (int i = 0; i < 3; i++) {
        memcpy(rec, ic->rec[i], len[i]);
        rec += len[i];
    }
    m->next = *head;
    *head = m;
}

/* merge_idx: a truncated unary code, its first bin in a context */
static void hevc_merge_idx(HevcEnc *e, int idx)
{
    int cmax = e->syn->merge_cands - 1;

    for (int i = 0; i < cmax; i++) {
        if (i) {
            cabac_bypass(&e->c, idx > i, 1);
        } else {
            cabac_bin(&e->c, CTX_MERGE_IDX, idx > 0);
        }
        if (idx <= i) {
            break;
        }
    }
}

/* mvd_coding: greater-than flags, then the remainders of EG1 and the signs */
static void hevc_mvd_code(Cabac *c, int dx, int dy)
{
    int d[2] = { dx, dy };

    cabac_bin(c, CTX_MVD_GT0, dx != 0);
    cabac_bin(c, CTX_MVD_GT0, dy != 0);
    for (int i = 0; i < 2; i++) {
        if (d[i]) {
            cabac_bin(c, CTX_MVD_GT1, abs(d[i]) > 1);
        }
    }
    for (int i = 0; i < 2; i++) {
        int v = abs(d[i]), k = 1;

        if (!d[i]) {
            continue;
        }
        if (v > 1) {
            for (v -= 2; v >= 1 << k; k++) {
                cabac_bypass(c, 1, 1);
                v -= 1 << k;
            }
            cabac_bypass(c, 0, 1);
            cabac_bypass(c, v, k);
        }
        cabac_bypass(c, d[i] < 0, 1);
    }
}

/* What a coding block leaves for the blocks after it and the deblocking */
static void hevc_mark(HevcEnc *e, int x0, int y0, int n, bool inter, HevcMv mv,
                      bool luma_levels)
{
    for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
        for (int x = x0 >> 2; x < (x0 + n) >> 2; x++) {
            uint32_t i = y * e->w4 + x;

            e->imap[i] = inter;
            e->mvmap[i] = mv;
            e->cmap[i] = luma_levels;
            e->done[i] = 1;
        }
    }
}

static void hevc_put(HevcEnc *e, int x0, int y0, int n,
                     const uint8_t rec[3][32 * 32])
{
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, m = n / sub, stride = e->w / sub;

        hevc_copy(e->rec[i] + y0 / sub * stride + x0 / sub, stride, rec[i], m,
                  m);
    }
}

/* The skipped block, as the merge candidate @idx has it */
static void hevc_pskip_emit(HevcEnc *e, int x0, int y0, int log2, int ctx,
                            int idx, HevcMv mv)
{
    int n = 1 << log2;

    cabac_bin(&e->c, CTX_SKIP + ctx, 1);
    if (e->syn->merge_cands > 1) {
        hevc_merge_idx(e, idx);
    }
    hevc_set_map(e, e->mode, x0, y0, n, MODE_DC);
    hevc_set_map(e, e->skip, x0, y0, n, 1);
    hevc_mark(e, x0, y0, n, true, mv, false);
    e->st->cus[log2 - LOG2_MIN_CB]++;
    e->st->skip_8x8 += (n / 8) * (n / 8);
}

/* An inter block that is not skipped */
static void hevc_pinter_emit(HevcEnc *e, int x0, int y0, int log2, int ctx,
                             HevcInter *ic)
{
    Cabac *c = &e->c;
    int n = 1 << log2;
    bool cbf[3] = { ic->cbf & 1, ic->cbf >> 1 & 1, ic->cbf >> 2 };

    cabac_bin(c, CTX_SKIP + ctx, 0);
    cabac_bin(c, CTX_PRED_MODE, 0);         /* MODE_INTER */
    cabac_bin(c, CTX_PART_MODE, 1);         /* PART_2Nx2N */
    cabac_bin(c, CTX_MERGE_FLAG, ic->merge >= 0);
    if (ic->merge >= 0) {
        if (e->syn->merge_cands > 1) {
            hevc_merge_idx(e, ic->merge);
        }
    } else {
        hevc_mvd_code(c, ic->mvd.x, ic->mvd.y);
        cabac_bin(c, CTX_MVP, ic->mvp);
        cabac_bin(c, CTX_RQT_ROOT, ic->cbf != 0);
    }
    if (ic->cbf) {
        const int16_t *const level[3] = { ic->level[0], ic->level[1],
                                          ic->level[2] };

        hevc_inter_tu(e, log2, ic->cbf, level, ic->bins);
    }
    hevc_set_map(e, e->mode, x0, y0, n, MODE_DC);
    hevc_mark(e, x0, y0, n, true, ic->mv, cbf[0]);
    e->st->cus[log2 - LOG2_MIN_CB]++;
}

typedef struct HevcSave {
    Cabac c;
    guint len;
    IngenicAvpuStats st;
    bool coded;
} HevcSave;

static void hevc_save(const HevcEnc *e, HevcSave *s)
{
    s->c = e->c;
    s->len = e->c.rbsp->len;
    s->st = *e->st;
    s->coded = e->qp_delta_coded;
}

static void hevc_restore(HevcEnc *e, const HevcSave *s)
{
    e->c = s->c;
    g_byte_array_set_size(e->c.rbsp, s->len);
    *e->st = s->st;
    e->qp_delta_coded = s->coded;
}
static void hevc_set_order(HevcEnc *e, int x0, int y0, int n, uint32_t v)
{
    for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
        for (int x = x0 >> 2; x < (x0 + n) >> 2; x++) {
            e->order[y * e->w4 + x] = v;
        }
    }
}


/* The best whole-sample vector of a block: the CTB's, or a search of its own */
static HevcMv hevc_block_ime(HevcEnc *e, int x0, int y0, int n)
{
    HevcMv m;
    int cx, cy;

    if (e->ime_ok && n >= 16 && x0 >= e->ime_x && y0 >= e->ime_y &&
        x0 < e->ime_x + 32 && y0 < e->ime_y + 32) {
        return e->ime[n == 32 ? 0 : 1 + (((y0 - e->ime_y) >> 4) * 2 +
                                         ((x0 - e->ime_x) >> 4))];
    }
    hevc_centre(e, x0, y0, &cx, &cy);
    hevc_ime(e, e->lam_me, x0, y0, n, cx, cy, NULL, &m);
    return m;
}

/* The AMVP predictor and difference that code @mv in the fewest bits */
static void hevc_amvp_pick(const HevcMv *amvp, HevcMv mv, HevcInter *ic)
{
    int b0 = hevc_mvd_bits(mv.x - amvp[0].x) + hevc_mvd_bits(mv.y - amvp[0].y);
    int b1 = hevc_mvd_bits(mv.x - amvp[1].x) + hevc_mvd_bits(mv.y - amvp[1].y);

    ic->mvp = b1 < b0;
    ic->mvd = (HevcMv){ mv.x - amvp[ic->mvp].x, mv.y - amvp[ic->mvp].y };
}

/*
 * The fewest bits any coding of the block but a skip takes, in 1/256: its
 * skip flag of 0, then the cheaper of an intra block's mode flag and an inter
 * one's without a residual (merge) or with a zero difference
 */
static int hevc_nonskip_bits(const HevcEnc *e, int ctx)
{
    const Cabac *c = &e->c;
    int merge = cabac_cost(c, CTX_MERGE_FLAG, 1) +
                (e->syn->merge_cands > 1 ?
                 MIN(cabac_cost(c, CTX_MERGE_IDX, 0),
                     cabac_cost(c, CTX_MERGE_IDX, 1)) : 0);
    int amvp = cabac_cost(c, CTX_MERGE_FLAG, 0) +
               2 * cabac_cost(c, CTX_MVD_GT0, 0) +
               MIN(cabac_cost(c, CTX_MVP, 0), cabac_cost(c, CTX_MVP, 1)) +
               MIN(cabac_cost(c, CTX_RQT_ROOT, 0),
                   cabac_cost(c, CTX_RQT_ROOT, 1));
    int inter = cabac_cost(c, CTX_PRED_MODE, 0) +
                cabac_cost(c, CTX_PART_MODE, 1) + MIN(merge, amvp);

    return cabac_cost(c, CTX_SKIP + ctx, 0) +
           MIN(cabac_cost(c, CTX_PRED_MODE, 1), inter);
}

/*
 * What the T32LQ does with a P block that the zero vector all but copies
 * (MEASURED on a static scene of flat, structured and noisy cells, from the
 * camera's CU logs and its pictures against the exact source): it searches
 * whole samples from the zero vector for the lowest SAD plus 2 per bit of
 * the vector (130 of 135 blocks whose search finds a vector take it, from
 * a gain of 8 on), and codes it as a vector difference; and its mode
 * decisions in such blocks all but ignore the bits (a block the vector does
 * not mend is intra in 51% at an SSD of 32 to 64, 86% above 256). It never
 * skips or merges a nonzero vector (4% of 32k such blocks do)
 */
#define HEVC_STATIC_SAD 150     /* the zero vector's SAD a sample, in 1/100 */
#define HEVC_STATIC_FLAT_SAD 70 /* and under this the block is all but flat */
#define HEVC_STATIC_LAMBDA 20    /* the lambda of such a block, in % */
#define HEVC_STATIC_ME_LAM 2

/*
 * The lambda of the mode decisions of a P block, in % of the picture's
 * (MEASURED, T32LQ, flat static cells carrying noise of sigma 0.5 to 6, QP
 * 28, exact source): the camera takes the skip below sigma 1.75 and intra
 * from 2 (the shares by sigma at 1.25, 1.5, 1.75, 2: intra 21, 12, 26, 93%),
 * which a block of the noise with the lambda of a moving block at 48% and
 * of a static one at 60% reproduces (21, 10, 9, 87%); at 100% and 20% the
 * model went intra from sigma 1.5 and skipped at 2 to 3. A block the zero
 * vector all but copies keeps its 20%
 */
#define HEVC_NOISY_LAMBDA 60
#define HEVC_MOVE_LAMBDA 48
#define HEVC_STATIC_RANGE 8     /* whole samples */

/*
 * The quarters of a split intra block in P are coded intra too, and the
 * split is charged this many bits less than the whole (fitted to the
 * camera's 48% of noise split at 32, with the 8x8 blocks below). The bonus
 * is in bits at the lambda of HEVC_SPLIT_REF_QP and scales with the block's
 * lambda: one constant keeps 58/54/63% of the noise area at 32x32 at slice
 * QPs 24, 28 and 32 against the camera's 59/53/64; 20 bits at QP 24 and 65
 * at QP 28 were needed with a fixed bonus
 */
#define HEVC_SPLIT_BONUS_32 70
#define HEVC_SPLIT_REF_QP 25

/*
 * Whether an intra block of 16x16 in a P picture is coded as four of 8x8
 * (MEASURED, T32LQ, noise cells of exact sources: 85% of the camera's 16x16
 * regions agree): the quantization error, in levels squared, that the 16x16
 * transform of the block's AC leaves over what the four 8x8 do, with a
 * dead zone of 77/512 (the DC and the prediction do not matter) and
 * more than this, in 1/4096, splits. The 8x8 blocks of the camera's noise
 * are 17% of the area; trying them by coding costs 1.8x at 4K.
 */
#define HEVC_SPLIT8_ROUND 77
#define HEVC_SPLIT8_DIFF 6144

/*
 * Noise and structure at 32x32 (MEASURED, T32LQ, QP 24, 28 and 36, a
 * checkerboard of cells that are new every frame, so that every one is
 * coded intra, and the static cells of the injected pictures): the camera
 * keeps a 32x32 cell as one block where the 16x16 transforms leave it almost
 * nothing to quantize (textures, ramps, edges, small squares: one block in
 * 47 to 98%), and splits it where they leave the AC error of noise. A cell
 * whose four 16x16 blocks leave less than this error (in 1/4096 levels
 * squared, 5 levels squared each) is structure: the split of its search
 * must save HEVC_P_SPLIT_K_FLAT vectors' worth of cost rather than
 * HEVC_P_SPLIT_K, and an intra block of it takes no split bonus. The error
 * of noise cells is 100 to 200 levels squared at QP 24 to 28.
 */
#define HEVC_NOISE32_MIN 81920
#define HEVC_P_SPLIT_K 4
#define HEVC_P_SPLIT_K_FLAT 1024
static bool hevc_noisy32(const HevcEnc *e, int x0, int y0, int qp);

/*
 * A skip is charged this much more than its bits (in 1/256 bit): the
 * T32LQ's skip and zero-vector difference of the same vector are told apart
 * by bits in 90% of its blocks, and with this the model enters the state
 * where its contexts make the difference the cheaper, as the camera's do
 */
#define HEVC_SKIP_COST 32

/*
 * 0 a block that moves, 1 one the zero vector all but copies, 2 one it
 * copies near enough
 */
static int hevc_p_class(const HevcEnc *e, int x0, int y0, int n)
{
    uint32_t limit = (uint32_t)n * n * HEVC_STATIC_SAD / 100, sad = 0;

    if (!e->syn->p_by_bits) {
        return 0;
    }
    for (int y = 0; y < n && sad <= limit; y++) {
        sad += hevc_sad(e->src[0] + (y0 + y) * e->src_stride[0] + x0,
                        e->src_stride[0], e->ref[0] + (y0 + y) * e->w + x0,
                        e->w, n, 1);
    }
    if (sad > limit) {
        return 0;
    }
    return sad <= (uint32_t)n * n * HEVC_STATIC_FLAT_SAD / 100 ? 2 : 1;
}

static int64_t hevc_class_lam(const HevcEnc *e, int cls)
{
    if (!e->syn->p_by_bits) {
        return e->lambda;
    }
    return e->lambda * (cls == 2 ? HEVC_STATIC_LAMBDA :
                        cls == 1 ? HEVC_NOISY_LAMBDA : HEVC_MOVE_LAMBDA) / 100;
}

/* The lambda of the split and skip tests, which the mode lambdas leave */
static int64_t hevc_p_lam(const HevcEnc *e, int x0, int y0, int n)
{
    return hevc_p_class(e, x0, y0, n) ?
           e->lambda * HEVC_STATIC_LAMBDA / 100 : e->lambda;
}

/* What the vector costs, if that is less than @best */
static int64_t hevc_static_cost(const HevcEnc *e, int x0, int y0, int n,
                                HevcMv m, int64_t best)
{
    int64_t c = (int64_t)HEVC_STATIC_ME_LAM * (hevc_mvd_bits(m.x) +
                                               hevc_mvd_bits(m.y));

    return c >= best ? c : c + hevc_mv_sad_lim(e, x0, y0, n, m, best - c);
}

/*
 * The vector of a static block: a descent in whole samples, then the halves
 * and quarters round it
 */
static HevcMv hevc_static_search(const HevcEnc *e, int x0, int y0, int n)
{
    HevcMemo **head = hevc_memo_head(e, x0, y0), *memo;
    HevcMv m = { 0, 0 };
    int64_t best;
    bool moved = true;

    for (memo = head ? *head : NULL; memo; memo = memo->next) {
        if (memo->x0 == x0 && memo->y0 == y0 && 1 << memo->log2 == n &&
            memo->kind == MEMO_STATIC) {
            return memo->found;
        }
    }
    best = hevc_static_cost(e, x0, y0, n, m, INT64_MAX);
    for (int it = 0; moved && it < 2 * HEVC_STATIC_RANGE; it++) {
        HevcMv c0 = m;

        moved = false;
        for (int k = 0; k < 9; k++) {
            HevcMv t = { c0.x + (k % 3 - 1) * 4, c0.y + (k / 3 - 1) * 4 };
            int64_t c;

            if (k == 4 || abs(t.x) > 4 * HEVC_STATIC_RANGE ||
                abs(t.y) > 4 * HEVC_STATIC_RANGE) {
                continue;
            }
            c = hevc_static_cost(e, x0, y0, n, t, best);
            if (c < best) {
                best = c;
                m = t;
                moved = true;
            }
        }
    }
    for (int step = 2; step >= 1; step--) {
        HevcMv c0 = m;

        for (int k = 0; k < 9; k++) {
            HevcMv t = { c0.x + (k % 3 - 1) * step, c0.y + (k / 3 - 1) * step };
            int64_t c;

            if (k == 4) {
                continue;
            }
            c = hevc_static_cost(e, x0, y0, n, t, best);
            if (c < best) {
                best = c;
                m = t;
            }
        }
    }
    if (e->memo_put) {
        memo = g_malloc(sizeof(*memo));
        *memo = (HevcMemo){
            .next = *head, .x0 = x0, .y0 = y0, .log2 = ctz32(n),
            .kind = MEMO_STATIC, .found = m,
        };
        *head = memo;
    }
    return m;
}

enum { SKIP_NO, SKIP_SURE, SKIP_STATIC };

/*
 * Whether skipping with the first merge candidate is certainly cheapest
 * (SKIP_SURE), or the candidate all but copies the block, so that only it is
 * worth coding, as a skip or with its vector as a difference (SKIP_STATIC)
 */
static int hevc_skip_sure(const HevcEnc *e, int x0, int y0, int log2, int ctx,
                          const HevcMv *ml, int64_t lam, HevcInter *ic)
{
    int64_t j;

    hevc_inter_make(e, x0, y0, log2, ml[0], false, ic, false);
    if (!e->syn->p_by_bits) {
        j = (int64_t)ic->ssd * 256 +
            lam * (cabac_cost(&e->c, CTX_SKIP + ctx, 1) +
                         (e->syn->merge_cands > 1 ?
                          cabac_cost(&e->c, CTX_MERGE_IDX, 0) : 0)) / 256;
        return j < lam * (cabac_shifts(&e->c, CTX_SKIP + ctx, 0) + 1) ?
               SKIP_SURE : SKIP_NO;
    }
    if (ml[0].x || ml[0].y) {
        /* the T32LQ codes a vector as a difference, never a skip or merge */
        return SKIP_NO;
    }
    j = (int64_t)ic->ssd * 256 +
        lam * (cabac_cost(&e->c, CTX_SKIP + ctx, 1) +
                     (e->syn->merge_cands > 1 ?
                      cabac_cost(&e->c, CTX_MERGE_IDX, 0) : 0) +
               HEVC_SKIP_COST) / 256;
    if (j < lam * hevc_nonskip_bits(e, ctx) / 256) {
        return SKIP_SURE;
    }
    return ic->ssd <= (uint64_t)4 << log2 ? SKIP_STATIC : SKIP_NO;
}

static int hevc_lam_me(const HevcEnc *e, int qp)
{
    return e->pic->lambda_p[qp][1] ?:
           MAX(lround(sqrt(0.57 * pow(2, (qp - 12) / 3.0))), 1);
}

static void hevc_ime_make(const HevcEnc *e, int lam, int x0, int y0,
                          HevcImeEnt *t)
{
    int cx, cy;

    hevc_centre(e, x0, y0, &cx, &cy);
    t->c32 = hevc_ime(e, lam, x0, y0, 32, cx, cy, NULL, &t->v[0]);
    t->c16 = 0;
    for (int q = 0; q < 4; q++) {
        t->c16 += hevc_ime(e, lam, x0 + 16 * (q & 1), y0 + 16 * (q >> 1), 16,
                           cx, cy, &t->v[0], &t->v[1 + q]);
    }
    t->lo = UINT32_MAX;
    t->hi = 0;
    for (int q = 0; q < 4; q++) {
        uint32_t sad = hevc_mv_sad(e, x0 + 16 * (q & 1), y0 + 16 * (q >> 1),
                                   16, t->v[0]);

        t->lo = MIN(t->lo, sad);
        t->hi = MAX(t->hi, sad);
    }
}

/* The block's whole-sample search: another thread's, or made here at once */
static const HevcImeEnt *hevc_ime_get(HevcEnc *e, int x0, int y0)
{
    HevcImeEnt *t = &e->ime_tab[(y0 / 32) * e->w32 + x0 / 32];

    if (qatomic_cmpxchg(&t->state, 0, 1) == 0) {
        hevc_ime_make(e, e->lam_me, x0, y0, t);
        qatomic_store_release(&t->state, 2);
    } else {
        for (int spin = 0; qatomic_load_acquire(&t->state) != 2; spin++) {
            if (spin < 1000) {
                cpu_relax();
            } else {
                g_thread_yield();
            }
        }
    }
    return t;
}

/*
 * How a CTB is coded: 0 as one 32x32 block, 1 as four of 16x16 where their
 * vectors differ, 2 as whichever costs less where one of the four holds
 * little of what the block's vector leaves to code (a flat quarter beside a
 * textured one): a transform of the whole spreads the textured quarter's
 * quantization error over the flat ones, which a search then finds the
 * vectors of
 */
static int hevc_p_split(HevcEnc *e, int x0, int y0)
{
    HevcMv ml[5];
    HevcInter *ic = &e->ic[0];
    const HevcImeEnt *t;
    bool four, flat;

    e->ime_ok = false;
    hevc_merge_list(e, x0, y0, 32, ml);
    if (e->pic->h265_fast && e->pic->el200_p) {
        /* the first candidate with nothing to code is a skip: see below */
        hevc_inter_make(e, x0, y0, 5, ml[0], true, ic, true);
        if (!ic->cbf) {
            e->first_ok = true;
            return 0;
        }
    }
    if (hevc_skip_sure(e, x0, y0, 5, hevc_skip_ctx(e, x0, y0), ml,
                       hevc_p_lam(e, x0, y0, 32), ic)) {
        return 0;
    }
    t = hevc_ime_get(e, x0, y0);
    memcpy(e->ime, t->v, sizeof(e->ime));
    e->ime_ok = true;
    e->ime_x = x0;
    e->ime_y = y0;
    /* whether the block is noisy takes its transforms: only where it tells */
    four = t->c16 + HEVC_P_SPLIT_K * e->lam_me < t->c32;
    flat = t->c16 + HEVC_P_SPLIT_K_FLAT * e->lam_me < t->c32;
    if (four == flat ? four :
        hevc_noisy32(e, x0, y0, hevc_cu_qpy(e)) ? four : flat) {
        return 1;
    }
    return t->hi >= 1024 && (uint64_t)t->lo * 8 < t->hi ? 2 : 0;
}

/*
 * Whether intra prediction may beat the inter coding of the block: where the
 * luma's variance is less than the SSD the inter coding leaves (a flat block
 * that the reference does not quite copy), or the vector predicts it little
 * better than its mean does (noise)
 */
static bool hevc_intra_worth(const HevcEnc *e, int x0, int y0, int n,
                             HevcMv mv, uint64_t ssd)
{
    uint64_t sum = 0, sq = 0, dc = 0;
    int mean;

    for (int y = 0; y < n; y++) {
        const uint8_t *p = e->src[0] + (y0 + y) * e->src_stride[0] + x0;

        for (int x = 0; x < n; x++) {
            sum += p[x];
            sq += p[x] * p[x];
        }
    }
    if (sq - sum * sum / (n * n) < ssd) {
        return true;
    }
    mean = (sum + n * n / 2) / (n * n);
    for (int y = 0; y < n; y++) {
        const uint8_t *p = e->src[0] + (y0 + y) * e->src_stride[0] + x0;

        for (int x = 0; x < n; x++) {
            dc += abs(p[x] - mean);
        }
    }
    return hevc_mv_sad(e, x0, y0, n, mv) * 10 >= dc * 7;
}

/*
 * A coding block of a P picture that searches for motion; the intra block's
 * levels where it is that, else -1
 */
static int hevc_pcu(HevcEnc *e, int x0, int y0, int log2)
{
    int n = 1 << log2, ctx = hevc_skip_ctx(e, x0, y0), nm, skip_idx = 0;
    uint32_t seq = e->seq++;
    HevcMv ml[5], amvp[2], mv;
    HevcInter *ic_skip = &e->ic[0], *ic_res = &e->ic[1], *ic_nr = &e->ic[2],
              *tmp = &e->ic[3];
    HevcSave sv;
    int64_t best_j = INT64_MAX;
    uint64_t best_ssd = 0;
    int kind = 0, sure, nz = -1;
    HevcMv best_mv, sv_mv = { 0, 0 };
    bool have_sv = false;
    int64_t lam;
    int stat;
    uint64_t t0;

    hevc_arena_reset(e->arena, true);
    hevc_set_order(e, x0, y0, n, seq);
    if (x0 > 0) {
        for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
            e->vedge[y * (e->w / 8) + (x0 >> 3)] = 1;
        }
    }
    if (y0 > 0) {
        memset(e->hedge + (y0 >> 3) * e->w4 + (x0 >> 2), 1, n >> 2);
    }
    nm = hevc_merge_list(e, x0, y0, n, ml);
    stat = hevc_p_class(e, x0, y0, n);
    lam = hevc_class_lam(e, stat);
    sure = e->p_intra_only ? SKIP_NO :
           hevc_skip_sure(e, x0, y0, log2, ctx, ml, lam, ic_skip);
    if (sure == SKIP_SURE) {
        hevc_pskip_emit(e, x0, y0, log2, ctx, 0, ml[0]);
        hevc_put(e, x0, y0, n, ic_skip->rec);
        goto done;
    }
    hevc_save(e, &sv);

    if (e->p_intra_only) {
        best_ssd = UINT64_MAX;
        best_mv = (HevcMv){ 0, 0 };
        goto intra;
    }
    hevc_amvp(e, x0, y0, n, amvp);
    if (sure != SKIP_SURE && stat) {
        sv_mv = hevc_static_search(e, x0, y0, n);
        if (sv_mv.x || sv_mv.y) {
            sure = SKIP_NO;
            have_sv = true;
        }
    }
    if (sure == SKIP_STATIC) {
        int64_t j_amvp;

        t0 = cabac_tell(&e->c);
        hevc_pskip_emit(e, x0, y0, log2, ctx, 0, ml[0]);
        best_j = (int64_t)ic_skip->ssd * 256 +
                 lam * (int64_t)(cabac_tell(&e->c) - t0) +
                 lam * HEVC_SKIP_COST / 256;
        hevc_restore(e, &sv);
        hevc_amvp_pick(amvp, ml[0], ic_nr);
        ic_nr->mv = ml[0];
        ic_nr->merge = -1;
        ic_nr->cbf = 0;
        ic_nr->ssd = ic_skip->ssd;
        memcpy(ic_nr->rec, ic_skip->rec, sizeof(ic_nr->rec));
        t0 = cabac_tell(&e->c);
        hevc_pinter_emit(e, x0, y0, log2, ctx, ic_nr);
        j_amvp = (int64_t)ic_nr->ssd * 256 +
                 lam * (int64_t)(cabac_tell(&e->c) - t0);
        hevc_restore(e, &sv);
        best_ssd = ic_skip->ssd;
        best_mv = ml[0];
        if (j_amvp < best_j) {
            best_j = j_amvp;
            kind = 2;
        }
        goto intra;
    }
    mv = have_sv ? sv_mv : hevc_search(e, x0, y0, n,
                                       hevc_block_ime(e, x0, y0, n),
                                       (HevcMv){ 0, 0 });
    best_mv = mv;
    for (int k = 0; k < nm; k++) {
        int64_t j;
        bool dup = false;

        for (int i = 0; i < k; i++) {
            dup |= hevc_mv_eq(ml[i], ml[k]);
        }
        if (dup || ((k || have_sv) && !hevc_mv_eq(ml[k], mv)) ||
            (e->syn->p_by_bits && (ml[k].x || ml[k].y))) {
            continue;
        }
        if (k) {
            hevc_inter_make(e, x0, y0, log2, ml[k], false, tmp, false);
        }
        t0 = cabac_tell(&e->c);
        hevc_pskip_emit(e, x0, y0, log2, ctx, k, ml[k]);
        j = (int64_t)(k ? tmp : ic_skip)->ssd * 256 +
            lam * (int64_t)(cabac_tell(&e->c) - t0) +
            lam * HEVC_SKIP_COST / 256;
        hevc_restore(e, &sv);
        if (j < best_j) {
            best_j = j;
            best_ssd = (k ? tmp : ic_skip)->ssd;
            skip_idx = k;
            if (k) {
                memcpy(ic_skip->rec, tmp->rec, sizeof(ic_skip->rec));
                ic_skip->ssd = tmp->ssd;
            }
        }
    }

    {
        int64_t j;
        int merge = -1;

        for (int k = 0; k < nm && merge < 0; k++) {
            if (hevc_mv_eq(ml[k], mv) &&
                !(e->syn->p_by_bits && (mv.x || mv.y))) {
                merge = k;
            }
        }
        ic_res->mv = mv;
        ic_res->merge = merge;
        hevc_amvp_pick(amvp, mv, ic_nr);
        ic_res->mvp = ic_nr->mvp;
        ic_res->mvd = ic_nr->mvd;
        hevc_inter_make(e, x0, y0, log2, mv, true, ic_res, false);
        if (merge < 0 || ic_res->cbf) {
            t0 = cabac_tell(&e->c);
            hevc_pinter_emit(e, x0, y0, log2, ctx, ic_res);
            j = (int64_t)ic_res->ssd * 256 +
                lam * (int64_t)(cabac_tell(&e->c) - t0);
            hevc_restore(e, &sv);
            if (j < best_j) {
                best_j = j;
                best_ssd = ic_res->ssd;
                kind = 1;
            }
        }
        if (e->syn->p_by_bits ? merge >= 0 || ic_res->cbf :
                                merge < 0 && ic_res->cbf) {
            /* the vector coded as a difference even where a merge has it */
            ic_nr->mv = mv;
            ic_nr->merge = -1;
            hevc_inter_make(e, x0, y0, log2, mv, false, ic_nr, false);
            t0 = cabac_tell(&e->c);
            hevc_pinter_emit(e, x0, y0, log2, ctx, ic_nr);
            j = (int64_t)ic_nr->ssd * 256 +
                lam * (int64_t)(cabac_tell(&e->c) - t0);
            hevc_restore(e, &sv);
            if (j < best_j) {
                best_j = j;
                best_ssd = ic_nr->ssd;
                kind = 2;
            }
        }
    }

intra:
    if (best_ssd > (uint64_t)40 * n * n ||
        (e->syn->p_by_bits &&
         hevc_intra_worth(e, x0, y0, n, best_mv, best_ssd))) {
        HevcCand *cd = &e->scratch;
        uint64_t j_intra;

        cd->x = x0;
        cd->y = y0;
        cd->log2 = log2;
        cd->ready = false;
        hevc_ensure_cand(e, cd);
        t0 = cabac_tell(&e->c);
        cabac_bin(&e->c, CTX_SKIP + ctx, 0);
        cabac_bin(&e->c, CTX_PRED_MODE, 1);     /* MODE_INTRA */
        hevc_intra_emit(e, cd);
        j_intra = cd->ssd_intra * 256 + lam * (int64_t)(cabac_tell(&e->c) - t0);
        if (j_intra < best_j) {
            hevc_set_map(e, e->skip, x0, y0, n, 0);
            hevc_mark(e, x0, y0, n, false, (HevcMv){ 0, 0 }, false);
            nz = hevc_split_levels(cd);
            goto done;
        }
        hevc_restore(e, &sv);
    }
    hevc_set_map(e, e->skip, x0, y0, n, 0);
    if (kind == 0) {
        hevc_pskip_emit(e, x0, y0, log2, ctx, skip_idx, ml[skip_idx]);
        hevc_put(e, x0, y0, n, ic_skip->rec);
    } else {
        HevcInter *ic = kind == 1 ? ic_res : ic_nr;

        hevc_pinter_emit(e, x0, y0, log2, ctx, ic);
        hevc_put(e, x0, y0, n, ic->rec);
    }
done:
    hevc_set_map(e, e->qpy, x0, y0, n, hevc_cu_qpy(e));
    return nz;
}

/*
 * A coding block of an EL200 P picture (MEASURED, T41NQ, HM logs of injected
 * pictures): a vector a merge candidate has is skipped where its levels are
 * all zero and merged with them where not; the AMVP is for a vector no
 * candidate has. The vector is the cheapest of the candidates' and the
 * search's. Only the first merge_tried candidates are tried (three on the
 * T41 and the T31): a vector the list has only further down is the AMVP's.
 */
static int hevc_pcu_el200(HevcEnc *e, int x0, int y0, int log2)
{
    int n = 1 << log2, ctx = hevc_skip_ctx(e, x0, y0), nm, nc = 0;
    uint32_t seq = e->seq++;
    HevcMv ml[5], amvp[2], cand[6];
    HevcInter *best = &e->ic[0], *tr = &e->ic[1];
    HevcSave sv;
    int64_t best_j = INT64_MAX, lam = e->lambda;
    int best_k = -1, nz = -1;
    uint64_t best_ssd = 0, t0;

    hevc_arena_reset(e->arena, true);
    hevc_set_order(e, x0, y0, n, seq);
    if (x0 > 0) {
        for (int y = y0 >> 2; y < (y0 + n) >> 2; y++) {
            e->vedge[y * (e->w / 8) + (x0 >> 3)] = 1;
        }
    }
    if (y0 > 0) {
        memset(e->hedge + (y0 >> 3) * e->w4 + (x0 >> 2), 1, n >> 2);
    }
    nm = hevc_merge_list(e, x0, y0, n, ml);
    if (e->pic->merge_tried) {
        nm = MIN(nm, e->pic->merge_tried);
    }
    hevc_save(e, &sv);
    hevc_amvp(e, x0, y0, n, amvp);
    /* the first candidate with nothing to code is the skip, found or not */
    if (!e->first_ok) {
        hevc_inter_make(e, x0, y0, log2, ml[0], true, best, true);
    }
    e->first_ok = false;
    if (!best->cbf) {
        best->merge = 0;
        best->mv = ml[0];
        best_k = 0;
        best_ssd = best->ssd;
        goto emit;
    }
    for (int k = 0; k < nm; k++) {
        cand[nc++] = ml[k];
    }
    cand[nc++] = hevc_search(e, x0, y0, n, hevc_block_ime(e, x0, y0, n),
                             (HevcMv){ 0, 0 });
    for (int i = 0; i < nc; i++) {
        int k = -1;
        int64_t j;
        bool dup = false, skip;

        for (int m = 0; m < i; m++) {
            dup |= hevc_mv_eq(cand[m], cand[i]);
        }
        if (dup) {
            continue;
        }
        for (int m = 0; m < nm && k < 0; m++) {
            if (hevc_mv_eq(ml[m], cand[i])) {
                k = m;
            }
        }
        hevc_inter_make(e, x0, y0, log2, cand[i], true, tr, k >= 0);
        tr->mv = cand[i];
        tr->merge = k;
        if (k < 0) {
            hevc_amvp_pick(amvp, cand[i], tr);
        }
        skip = k >= 0 && !tr->cbf;
        t0 = cabac_tell(&e->c);
        if (skip) {
            hevc_pskip_emit(e, x0, y0, log2, ctx, k, cand[i]);
        } else {
            hevc_pinter_emit(e, x0, y0, log2, ctx, tr);
        }
        j = (int64_t)tr->ssd * 256 + lam * (int64_t)(cabac_tell(&e->c) - t0);
        hevc_restore(e, &sv);
        if (j < best_j) {
            best_j = j;
            best_ssd = tr->ssd;
            best_k = skip ? k : -2;
            memcpy(best, tr, sizeof(*best));
        }
    }
    if (best_ssd > (uint64_t)40 * n * n ||
        hevc_intra_worth(e, x0, y0, n, best->mv, best_ssd)) {
        HevcCand *cd = &e->scratch;
        uint64_t j_intra;

        cd->x = x0;
        cd->y = y0;
        cd->log2 = log2;
        cd->ready = false;
        hevc_ensure_cand(e, cd);
        t0 = cabac_tell(&e->c);
        cabac_bin(&e->c, CTX_SKIP + ctx, 0);
        cabac_bin(&e->c, CTX_PRED_MODE, 1);     /* MODE_INTRA */
        hevc_intra_emit(e, cd);
        j_intra = cd->ssd_intra * 256 + lam * (int64_t)(cabac_tell(&e->c) - t0);
        if (j_intra < best_j) {
            hevc_set_map(e, e->skip, x0, y0, n, 0);
            hevc_mark(e, x0, y0, n, false, (HevcMv){ 0, 0 }, false);
            nz = hevc_split_levels(cd);
            goto done;
        }
        hevc_restore(e, &sv);
    }
emit:
    hevc_set_map(e, e->skip, x0, y0, n, 0);
    if (best_k >= 0) {
        hevc_pskip_emit(e, x0, y0, log2, ctx, best_k, best->mv);
    } else {
        hevc_pinter_emit(e, x0, y0, log2, ctx, best);
    }
    hevc_put(e, x0, y0, n, best->rec);
done:
    hevc_set_map(e, e->qpy, x0, y0, n, hevc_cu_qpy(e));
    return nz;
}

/* A CTB's state before it is coded, to code it again another way */
typedef struct HevcSnap {
    HevcSave sv;
    uint32_t seq;
    int qp_pred;
    uint8_t m4[7][64];          /* mode, depth, skip, qpy, imap, cmap, done */
    uint32_t order[64];
    HevcMv mv[64];
    uint8_t vedge[8 * 4], hedge[4 * 8];
    uint8_t rec[3][32 * 32];
} HevcSnap;

static void hevc_snap(HevcEnc *e, int x0, int y0, int n, bool put,
                      HevcSnap *sn)
{
    uint8_t *const maps[7] = { e->mode, e->depth, e->skip, e->qpy, e->imap,
                               e->cmap, e->done };
    int x4 = x0 >> 2, y4 = y0 >> 2, q = n / 4;

    if (!put) {
        hevc_save(e, &sn->sv);
        sn->seq = e->seq;
        sn->qp_pred = e->qp_pred;
    } else {
        hevc_restore(e, &sn->sv);
        e->seq = sn->seq;
        e->qp_pred = sn->qp_pred;
    }
    for (int y = 0; y < q; y++) {
        for (int x = 0; x < q; x++) {
            uint32_t i = (y4 + y) * e->w4 + x4 + x;

            for (int m = 0; m < 7; m++) {
                if (put) {
                    maps[m][i] = sn->m4[m][y * 8 + x];
                } else {
                    sn->m4[m][y * 8 + x] = maps[m][i];
                }
            }
            if (put) {
                e->order[i] = sn->order[y * 8 + x];
                e->mvmap[i] = sn->mv[y * 8 + x];
            } else {
                sn->order[y * 8 + x] = e->order[i];
                sn->mv[y * 8 + x] = e->mvmap[i];
            }
        }
        for (int x = 0; x < n / 8; x++) {
            uint8_t *v = e->vedge + (y4 + y) * (e->w / 8) + (x0 >> 3) + x;

            if (put) {
                *v = sn->vedge[y * 4 + x];
            } else {
                sn->vedge[y * 4 + x] = *v;
            }
        }
    }
    for (int y = 0; y < n / 8; y++) {
        for (int x = 0; x < q; x++) {
            uint8_t *h = e->hedge + ((y0 >> 3) + y) * e->w4 + x4 + x;

            if (put) {
                *h = sn->hedge[y * 8 + x];
            } else {
                sn->hedge[y * 8 + x] = *h;
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        int sub = i ? 2 : 1, m = n / sub, stride = e->w / sub;

        for (int y = 0; y < m; y++) {
            uint8_t *r = e->rec[i] + (y0 / sub + y) * stride + x0 / sub;

            if (put) {
                memcpy(r, sn->rec[i] + y * m, m);
            } else {
                memcpy(sn->rec[i] + y * m, r, m);
            }
        }
    }
}

static uint64_t hevc_ac_error(const HevcEnc *e, int x0, int y0, int log2,
                              int qp)
{
    int n = 1 << log2, qbits = 21 + qp / 6 - log2, sum = 0;
    QEMU_UNINITIALIZED int16_t res[32 * 32];
    QEMU_UNINITIALIZED int16_t coef[32 * 32];
    uint64_t err = 0;

    for (int y = 0; y < n; y++) {
        const uint8_t *p = e->src[0] + (y0 + y) * e->src_stride[0] + x0;

        for (int x = 0; x < n; x++) {
            sum += p[x];
        }
    }
    sum = (sum + n * n / 2) >> (2 * log2);
    for (int y = 0; y < n; y++) {
        const uint8_t *p = e->src[0] + (y0 + y) * e->src_stride[0] + x0;

        for (int x = 0; x < n; x++) {
            res[y * n + x] = p[x] - sum;
        }
    }
    hevc_kern->fdct(res, log2, coef, 0);
    for (int i = 1; i < n * n; i++) {
        uint64_t u = (uint64_t)abs(coef[i]) * quant_scale[qp % 6];
        uint64_t l = (u + ((uint64_t)HEVC_SPLIT8_ROUND << (qbits - 9))) >>
                     qbits;
        int64_t d = ((int64_t)u - (int64_t)(l << qbits)) >> (qbits - 6);

        err += d * d;
    }
    return err;
}

static bool hevc_split8(const HevcEnc *e, int x0, int y0, int qp)
{
    uint64_t q = 0;

    for (int i = 0; i < 4; i++) {
        q += hevc_ac_error(e, x0 + (i & 1) * 8, y0 + (i >> 1) * 8, 3, qp);
    }
    return hevc_ac_error(e, x0, y0, 4, qp) > q + HEVC_SPLIT8_DIFF;
}

static bool hevc_noisy32(const HevcEnc *e, int x0, int y0, int qp)
{
    uint64_t q = 0;

    for (int i = 0; i < 4; i++) {
        q += hevc_ac_error(e, x0 + (i & 1) * 16, y0 + (i >> 1) * 16, 4, qp);
    }
    return q > HEVC_NOISE32_MIN;
}

/* @split: -1 to decide, 0 for one block, 1 for four, where 32x32 fits */
static void hevc_pquadtree(HevcEnc *e, int x0, int y0, int log2, int depth,
                           int split_as)
{
    int n = 1 << log2;
    bool split, try_split = false, decided = split_as < 0;
    uint64_t t_start = 0;

    if (log2 >= e->log2_qg) {
        hevc_qg_begin(e, x0, y0, log2);
    }
    if (x0 + n <= e->w && y0 + n <= e->h && log2 > LOG2_MIN_CB) {
        int ctx = 0;

        if (x0 > 0) {
            ctx += e->depth[(y0 >> 2) * e->w4 + ((x0 - 1) >> 2)] > depth;
        }
        if (y0 > e->slice_y) {
            ctx += e->depth[((y0 - 1) >> 2) * e->w4 + (x0 >> 2)] > depth;
        }
        if (split_as < 0) {
            /* a CTB of 64 is coded as four of 32, the search's own size */
            split_as = log2 == 5 ? hevc_p_split(e, x0, y0) : log2 > 5;
        }
        if (split_as == 2) {
            HevcSnap *sn = &e->snap[2];
            const uint8_t *rec[3] = { e->rec[0], e->rec[1], e->rec[2] };
            int64_t j[2];

            hevc_snap(e, x0, y0, 32, false, sn);
            for (int k = 0; k < 2; k++) {
                uint64_t t0 = cabac_tell(&e->c);

                hevc_pquadtree(e, x0, y0, log2, depth, k);
                j[k] = (int64_t)hevc_ssd(e, x0, y0, n, rec) * 256 +
                       e->lambda * (int64_t)(cabac_tell(&e->c) - t0);
                if (!k) {
                    hevc_snap(e, x0, y0, 32, true, sn);
                }
            }
            if (j[1] < j[0]) {
                return;
            }
            hevc_snap(e, x0, y0, 32, true, sn);
            hevc_pquadtree(e, x0, y0, log2, depth, 0);
            return;
        }
        split = split_as == 1;
        if (split_as == 0 && decided && (log2 == 5 || log2 == 4) &&
            e->syn->p_by_bits) {
            try_split = true;
            hevc_snap(e, x0, y0, n, false, &e->snap[log2 - 4]);
            t_start = cabac_tell(&e->c);
        }
        cabac_bin(&e->c, CTX_SPLIT_CU + ctx, split);
    } else {
        split = log2 > LOG2_MIN_CB;
    }
    if (split) {
        int h = n / 2;

        for (int i = 0; i < 4; i++) {
            int x = x0 + (i & 1) * h, y = y0 + (i >> 1) * h;

            if (x < e->w && y < e->h) {
                hevc_pquadtree(e, x, y, log2 - 1, depth + 1, -1);
            }
        }
    } else {
        int nz;

        hevc_set_map(e, e->depth, x0, y0, n, depth);
        nz = e->pic->el200_p ? hevc_pcu_el200(e, x0, y0, log2) :
             hevc_pcu(e, x0, y0, log2);
        if (try_split && nz >= 0 && log2 == 4) {
            if (hevc_split8(e, x0, y0, hevc_cu_qpy(e))) {
                bool intra_only = e->p_intra_only;

                hevc_snap(e, x0, y0, n, true, &e->snap[0]);
                e->p_intra_only = true;
                hevc_pquadtree(e, x0, y0, log2, depth, 1);
                e->p_intra_only = intra_only;
                return;
            }
        } else if (try_split && nz >= 0) {
            /* an intra block is worth the four it could be coded as */
            const uint8_t *rec[3] = { e->rec[0], e->rec[1], e->rec[2] };
            HevcSnap *sn = &e->snap[log2 - 4];
            int64_t lam = hevc_p_lam(e, x0, y0, n);
            int64_t j0 = (int64_t)hevc_ssd(e, x0, y0, n, rec) * 256 +
                         lam * (int64_t)(cabac_tell(&e->c) - t_start);
            int64_t j1;
            bool intra_only = e->p_intra_only;

            hevc_snap(e, x0, y0, n, true, sn);
            e->p_intra_only = true;
            hevc_pquadtree(e, x0, y0, log2, depth, 1);
            e->p_intra_only = intra_only;
            j1 = (int64_t)hevc_ssd(e, x0, y0, n, rec) * 256 +
                 lam * (int64_t)(cabac_tell(&e->c) - t_start);
            if (j1 < j0 + (hevc_noisy32(e, x0, y0, hevc_cu_qpy(e)) ?
                lam * HEVC_SPLIT_BONUS_32 * e->lambda /
                (e->pic->qg_qp ? hevc_qg_lambda(HEVC_SPLIT_REF_QP) :
                 hevc_p_lambda(HEVC_SPLIT_REF_QP)) : 0)) {
                return;
            }
            hevc_snap(e, x0, y0, n, true, sn);
            hevc_pquadtree(e, x0, y0, log2, depth, 0);
            return;
        }
    }
    if (log2 >= e->log2_qg) {
        e->qp_pred = hevc_cu_qpy(e);
    }
}

/* Deblocking's boundary strength of the edge between 4x4 blocks pb and qb */
static int hevc_bs(const HevcEnc *e, uint32_t pb, uint32_t qb)
{
    HevcMv p = e->mvmap[pb], q = e->mvmap[qb];

    if (!e->imap[pb] || !e->imap[qb]) {
        return 2;
    }
    if (e->cmap[pb] || e->cmap[qb]) {
        return 1;
    }
    return abs(p.x - q.x) >= 4 || abs(p.y - q.y) >= 4;
}

/* Set up the search of a P picture: the reference with a border, the maps */
static void hevc_search_begin(HevcEnc *e, const HevcMvf *col)
{
    uint32_t w = e->w, h = e->h;
    size_t pw = w + 2 * ME_PAD, ph = h + 2 * ME_PAD;
    uint8_t *pad = g_malloc(pw * ph);

    for (size_t y = 0; y < ph; y++) {
        const uint8_t *src = e->ref[0] + MIN(MAX((int)y - ME_PAD, 0),
                                             (int)h - 1) * (size_t)w;
        uint8_t *dst = pad + y * pw;

        memset(dst, src[0], ME_PAD);
        memcpy(dst + ME_PAD, src, w);
        memset(dst + ME_PAD + w, src[w - 1], ME_PAD);
    }
    {
        uint32_t dw = w / 2, dh = h / 2, dpw = dw + 2 * ME_DPAD;
        uint8_t *dpad = g_malloc((size_t)dpw * (dh + 2 * ME_DPAD));

        e->dsrc = g_malloc((size_t)dw * dh);
        e->dsrc_stride = dw;
        for (uint32_t y = 0; y < dh; y++) {
            const uint8_t *a = e->src[0] + 2 * y * e->src_stride[0];
            const uint8_t *r = e->ref[0] + 2 * (size_t)y * w;
            uint8_t *row = dpad + (size_t)(y + ME_DPAD) * dpw + ME_DPAD;

            for (uint32_t x = 0; x < dw; x++) {
                e->dsrc[y * dw + x] = (a[2 * x] + a[2 * x + 1] +
                                       a[e->src_stride[0] + 2 * x] +
                                       a[e->src_stride[0] + 2 * x + 1] + 2) >> 2;
                row[x] = (r[2 * x] + r[2 * x + 1] + r[w + 2 * x] +
                          r[w + 2 * x + 1] + 2) >> 2;
            }
            memset(row - ME_DPAD, row[0], ME_DPAD);
            memset(row + dw, row[dw - 1], ME_DPAD);
        }
        for (uint32_t y = 0; y < ME_DPAD; y++) {
            memcpy(dpad + (size_t)y * dpw, dpad + (size_t)ME_DPAD * dpw, dpw);
            memcpy(dpad + (size_t)(dh + ME_DPAD + y) * dpw,
                   dpad + (size_t)(dh + ME_DPAD - 1) * dpw, dpw);
        }
        e->dpad = dpad;
        e->dpad_stride = dpw;
    }
    e->search = true;
    e->pad = pad;
    e->pad_stride = pw;
    e->maps = g_malloc0(3 * e->w4 * e->h4);
    e->imap = e->maps;
    e->cmap = e->maps + e->w4 * e->h4;
    e->done = e->maps + 2 * e->w4 * e->h4;
    e->mvmap = g_new0(HevcMv, e->w4 * e->h4);
    e->ic = g_new(HevcInter, 4);
    e->sc = g_new0(HevcScratch, 1);
    e->snap = g_new(HevcSnap, 3);
    e->col = col;
    e->w16 = DIV_ROUND_UP(w, 16);
    e->w32 = DIV_ROUND_UP(w, 32);
    e->ime_tab = g_new0(HevcImeEnt, e->w32 * DIV_ROUND_UP(h, 32));
    memset(e->order, 0xff, sizeof(uint32_t) * e->w4 * e->h4);
}

/* A CTB of a P picture that searches for motion */
static void hevc_search_ctb(HevcEnc *e, uint32_t i, uint32_t j)
{
    uint32_t ctb = 1 << e->syn->log2_ctb;
    int qp = e->qp = hevc_ctb_qp(e, i, j);

    e->qp_c[0] = hevc_qp_c(qp + e->pic->chroma_qp_offset);
    e->qp_c[1] = hevc_qp_c(qp + e->pic->cr_qp_offset);
    e->lambda = hevc_p_lambda(qp);
    e->lam_me = hevc_lam_me(e, qp);
    e->ime_ok = false;
    e->first_ok = false;
    if (!i && e->row_ctx_new) {
        memcpy(e->row_ctx_new[j], e->c.state, CTX_COUNT);
    }
    if (e->syn->sao_luma || e->syn->sao_chroma) {
        hevc_sao(e, i, j);
    }
    hevc_pquadtree(e, i * ctb, j * ctb, e->syn->log2_ctb, 0, -1);
    if (!e->memo_put) {
        cabac_terminate(&e->c, i == e->ctbs_w - 1 && j == e->last_row);
        if (e->memo) {
            HevcMemo *m = e->memo[j * e->ctbs_w + i], *next;

            for (; m; m = next) {
                next = m->next;
                g_free(m);
            }
        }
    }
}

/*
 * A row of CTBs coded ahead, in maps and samples of its own and with contexts
 * that are the last picture's here, or without one have only the start of the
 * row above behind them, so all it decides is a guess. What it finds out on
 * the way about each block does not depend on those, and is what takes the
 * time: the coder, which decides everything again with the right contexts,
 * finds most of it in the memo. The stream is what one thread writes, byte
 * for byte
 */
static void hevc_spec_row(HevcWave *w, uint32_t row, bool lead)
{
    g_autofree HevcEnc *sh = g_memdup2(w->spec, sizeof(*sh));
    g_autofree HevcInter *ic = g_new(HevcInter, 4);
    g_autofree HevcScratch *sc = g_new0(HevcScratch, 1);
    g_autofree HevcSnap *snap = g_new(HevcSnap, 3);
    g_autoptr(GByteArray) none = g_byte_array_new();
    HevcArena arena = { NULL };
    IngenicAvpuStats st = { 0 };
    int behind = row - 2 * (w->max_helpers + 1);

    hevc_scratch_init(sh);
    sh->ic = ic;
    sh->sc = sc;
    sh->snap = snap;
    sh->st = &st;
    sh->arena = &arena;
    cabac_init(&sh->c, sh->pic->cabac_init_idc ? 2 : 1, sh->pic->qp, none);
    sh->c.count = true;
    if (row) {
        sh->qp_pred = hevc_ctb_qp(sh, sh->ctbs_w - 1, row - 1);
        if (sh->row_ctx) {
            memcpy(sh->c.state, sh->row_ctx[row], CTX_COUNT);
        }
    }
    if (!lead && behind > 0) {
        /* no farther ahead than the memos of a few rows take memory */
        hevc_wave_wait(w, sh->ctbs_h, behind);
    }
    for (uint32_t i = 0; i < sh->ctbs_w; i++) {
        if (row && !(i % HEVC_WAVE_BATCH)) {
            hevc_wave_wait(w, row - 1,
                           MIN(i + HEVC_WAVE_BATCH + 1, sh->ctbs_w));
            if (!i && !sh->row_ctx) {
                memcpy(sh->c.state, w->state[row - 1], CTX_COUNT);
            }
        }
        /* no CTB has as many blocks, coded and coded again */
        sh->seq = (row * sh->ctbs_w + i) * 256;
        hevc_search_ctb(sh, i, row);
        if (i == MIN(1, sh->ctbs_w - 1)) {
            memcpy(w->state[row], sh->c.state, CTX_COUNT);
        }
        hevc_wave_publish(w, row, i + 1);
        if (lead) {
            hevc_wave_code(w);
        }
    }
    hevc_arena_reset(&arena, false);
}

static void hevc_search_wave(HevcEnc *e, int threads)
{
    size_t n4 = (size_t)e->w4 * e->h4, ne = (size_t)e->w4 * e->h4 / 2;
    size_t luma = (size_t)e->w * e->h;
    g_autofree HevcEnc *spec = g_memdup2(e, sizeof(*spec));
    g_autofree HevcMemo **memo = g_new0(HevcMemo *, e->ctbs_w * e->ctbs_h);
    g_autofree uint8_t *maps = g_malloc0(8 * n4 + 2 * ne);
    g_autofree uint32_t *order = g_malloc(n4 * sizeof(*order));
    g_autofree HevcMv *mvmap = g_new0(HevcMv, n4);
    g_autofree uint8_t *rec = g_malloc(luma * 3 / 2);

    memset(order, 0xff, n4 * sizeof(*order));
    e->memo = spec->memo = memo;
    spec->memo_put = true;
    spec->row_ctx_new = NULL;
    spec->order = order;
    spec->mvmap = mvmap;
    spec->mode = maps;
    spec->depth = maps + n4;
    spec->skip = maps + 2 * n4;
    spec->qpy = maps + 3 * n4;
    spec->imap = maps + 4 * n4;
    spec->cmap = maps + 5 * n4;
    spec->done = maps + 6 * n4;
    spec->amode = maps + 7 * n4;
    spec->bsmap = NULL;
    spec->vedge = maps + 8 * n4;
    spec->hedge = spec->vedge + ne;
    spec->rec[0] = rec;
    spec->rec[1] = rec + luma;
    spec->rec[2] = spec->rec[1] + luma / 4;
    hevc_run_wave(e, threads, spec, hevc_spec_row, hevc_search_ctb);
    e->memo = NULL;
}

static void hevc_search_run(HevcEnc *e, int threads)
{
    if (e->nsl == 1 && threads > 1 && e->ctbs_h > 1 &&
        (uint64_t)e->w * e->h >= 256 * 128) {
        hevc_slice_open(e, 0);
        hevc_search_wave(e, threads);
        hevc_slice_close(e, 0);
        return;
    }
    for (int s = 0; s < e->nsl; s++) {
        hevc_slice_open(e, s);
        for (uint32_t j = e->slice_y >> e->syn->log2_ctb; j <= e->last_row;
             j++) {
            for (uint32_t i = 0; i < e->ctbs_w; i++) {
                hevc_search_ctb(e, i, j);
            }
        }
        hevc_slice_close(e, s);
    }
}

/* What the picture leaves for the guest and for the next one */
static void hevc_search_end(HevcEnc *e, IngenicAvpuHevc *h)
{
    size_t units = (size_t)e->w16 * DIV_ROUND_UP(e->h, 16);
    int per = 1 << (2 * (e->syn->log2_ctb - 4));    /* 16x16 units a CTB */
    int side = 1 << (e->syn->log2_ctb - 4);
    size_t recs = (size_t)e->ctbs_w * e->ctbs_h * per;
    HevcMvf *mvf = g_new0(HevcMvf, units);

    g_free(h->mvrec);
    h->mvrec = g_new0(uint32_t, recs * 4);
    h->mvrec_n = recs * 4;
    for (uint32_t cj = 0; cj < e->ctbs_h; cj++) {
        for (uint32_t ci = 0; ci < e->ctbs_w; ci++) {
            for (int q = 0; q < per; q++) {
                /* the units in Z order */
                uint32_t ux = ci * side + ((q & 1) | (q >> 2 & 1) << 1);
                uint32_t uy = cj * side + ((q >> 1 & 1) | (q >> 3 & 1) << 1);
                uint32_t blk, *r;

                if (ux * 16 >= e->w || uy * 16 >= e->h) {
                    continue;
                }
                blk = uy * 4 * e->w4 + ux * 4;
                mvf[uy * e->w16 + ux] = (HevcMvf){
                    .mv = e->mvmap[blk], .inter = e->imap[blk],
                };
                r = h->mvrec + ((cj * e->ctbs_w + ci) * per + q) * 4;
                if (e->imap[blk]) {
                    r[0] = (uint16_t)e->mvmap[blk].x |
                           (uint32_t)(uint16_t)e->mvmap[blk].y << 16;
                    r[2] = 0x100;
                }
            }
        }
    }
    g_free(h->mvf);
    h->mvf = mvf;
}

static void hevc_search_free(HevcEnc *e)
{
    g_free((void *)e->pad);
    g_free(e->dsrc);
    g_free(e->dpad);
    g_free(e->maps);
    g_free(e->ime_tab);
    g_free(e->mvmap);
    g_free(e->ic);
    g_free(e->sc);
    g_free(e->snap);
}

/*
 * The QP generator: each 16x16 of luma takes a class by its mean deviation
 * (the sum of |sample - block mean|, libimp's "SMD", against its class
 * thresholds as they are), and the slice QP plus the class's offset, from
 * one of three tables by the slice QP. The 16x16s on the picture's edge (the
 * first and last row and column) keep the slice QP, whatever they hold.
 *
 * Measured against the coded QPs of a T32LQ for the sources it was given
 * (cells of noise, bars and textures, noise ladders, a lab scene; I pictures
 * and the P pictures after them): the QPs are 1.05 from these on average over
 * the sets, where the Sobel sum of the half size picture this replaces gave
 * 1.86. Classes 0 to 2 are libimp's (-10 -8 -3, up to slice QP 25 -10 -7 -2).
 * Above them the camera takes 0, 1 or 3 where libimp's table has 0 1 2 3 4,
 * and which one depends on the content around the block, which is not
 * understood (a block of noise takes a class more at the top of a picture
 * than below, and one more in a field of noise than among flat cells): the
 * offsets here are the nearest to the camera's over the sets measured. Its
 * busy blocks stay at 0 at slice QP 40; where the change from +1 comes
 * between 36 and 40 is assumed (38).
 */
static const int8_t qpg_ofs[3][9] = {
    { -10, -7, -2, 1, 1, 0, 0, 0, 0 },  /* slice QP up to QPG_LOW */
    { -10, -8, -3, 1, 1, 1, 0, 0, 0 },
    { -10, -8, -3, 0, 0, 0, 0, 0, 0 },  /* above QPG_HIGH */
};
#define QPG_LOW 25
#define QPG_HIGH 38
static const uint16_t qpg_smd[8] = {
    500, 1000, 2500, 5000, 8000, 18000, 23000, 27000
};

typedef struct HevcQpg {
    const uint8_t *y;
    uint32_t stride, w, h;
    int qp;
    uint8_t *out;
} HevcQpg;

static void hevc_qpg_row(void *opaque, uint32_t by)
{
    static const uint8_t zero[16];
    const HevcQpg *g = opaque;
    const uint8_t *y = g->y;
    uint32_t stride = g->stride, qw = (g->w + 15) / 16, qh = (g->h + 15) / 16;
    int qp = g->qp;
    const int8_t *ofs = qpg_ofs[qp > QPG_HIGH ? 2 : qp > QPG_LOW];
    uint8_t *out = g->out;

    for (uint32_t bx = 0; bx < qw; bx++) {
        const uint8_t *p = y + by * 16 * stride + bx * 16;
        uint8_t mean[16];
        uint32_t smd;
        int cls = 0;

        if (!by || !bx || by == qh - 1 || bx == qw - 1) {
            out[by * qw + bx] = qp;
            continue;
        }
        memset(mean, (hevc_sad(p, stride, zero, 0, 16, 16) + 128) >> 8,
               16);
        smd = hevc_sad(p, stride, mean, 0, 16, 16);
        while (cls < 8 && smd >= qpg_smd[cls]) {
            cls++;
        }
        out[by * qw + bx] = MIN(MAX(qp + ofs[cls], 0), 51);
    }
}

void ingenic_avpu_hevc_qpg(const uint8_t *y, uint32_t stride, uint32_t w,
                           uint32_t h, int qp, int threads, uint8_t *out)
{
    HevcQpg g = { y, stride, w, h, qp, out };

    ingenic_avpu_hevc_par(threads, (h + 15) / 16, hevc_qpg_row, &g);
}

const uint32_t *ingenic_avpu_hevc_mvrec(IngenicAvpuHevc *h, size_t *n)
{
    *n = h->mvrec_n;
    return h->mvrec;
}

IngenicAvpuHevc *ingenic_avpu_hevc_new(void)
{
    return g_new0(IngenicAvpuHevc, 1);
}

const uint8_t *ingenic_avpu_hevc_cu_map(const IngenicAvpuHevc *h)
{
    return h->cu_map;
}

bool ingenic_avpu_hevc_matches(const IngenicAvpuHevc *h, uint32_t width,
                               uint32_t height)
{
    return h->w == width && h->h == height;
}

uint8_t *ingenic_avpu_hevc_ref(IngenicAvpuHevc *h, uint32_t width,
                               uint32_t height)
{
    if (h->w != width || h->h != height) {
        g_free(h->ref);
        g_free(h->spare);
        g_free(h->mvf);
        h->spare = NULL;
        h->mvf = NULL;
        h->ref = g_malloc0(width * height * 3 / 2);
        h->w = width;
        h->h = height;
    }
    return h->ref;
}

uint8_t *ingenic_avpu_hevc_recon_nv12(IngenicAvpuHevc *h, uint32_t width,
                                      uint32_t height)
{
    uint8_t *out;
    size_t ysize = (size_t)width * height;
    const uint8_t *cb, *cr;

    if (!h->ref || h->w != width || h->h != height) {
        return NULL;
    }
    out = g_malloc(ysize * 3 / 2);
    memcpy(out, h->ref, ysize);
    cb = h->ref + ysize;
    cr = cb + ysize / 4;
    for (size_t i = 0; i < ysize / 4; i++) {
        out[ysize + 2 * i] = cb[i];
        out[ysize + 2 * i + 1] = cr[i];
    }
    return out;
}

void ingenic_avpu_hevc_put(QEMUFile *f, IngenicAvpuHevc *h)
{
    qemu_put_be32(f, h->ref ? h->w : 0);
    qemu_put_be32(f, h->ref ? h->h : 0);
    if (h->ref) {
        qemu_put_buffer(f, h->ref, h->w * h->h * 3 / 2);
    }
}

IngenicAvpuHevc *ingenic_avpu_hevc_get(QEMUFile *f)
{
    IngenicAvpuHevc *h = g_new0(IngenicAvpuHevc, 1);
    uint32_t w = qemu_get_be32(f), ht = qemu_get_be32(f);

    if (w > 8192 || ht > 8192) {
        g_free(h);
        return NULL;
    }
    if (w && ht) {
        qemu_get_buffer(f, ingenic_avpu_hevc_ref(h, w, ht), w * ht * 3 / 2);
    }
    return h;
}

void ingenic_avpu_hevc_free(IngenicAvpuHevc *h)
{
    if (h) {
        g_free(h->ref);
        g_free(h->spare);
        g_free(h->mvf);
        g_free(h->mvrec);
        g_free(h->cu_map);
        g_free(h->row_ctx);
        g_free(h->work);
        g_free(h);
    }
}

void ingenic_avpu_hevc_forget(IngenicAvpuHevc *h)
{
    g_free(h->mvf);
    h->mvf = NULL;
}

/* The picture's work outside of its CTBs, in bands of rows */
#define HEVC_BAND 64

typedef struct HevcBands {
    HevcEnc *e;
    int dir;
} HevcBands;

static void hevc_deblock_band(void *opaque, uint32_t i)
{
    const HevcBands *b = opaque;

    hevc_deblock_rows(b->e, b->dir, i * HEVC_BAND,
                      MIN((i + 1) * HEVC_BAND, b->e->h));
}

static void hevc_chroma_band(void *opaque, uint32_t i)
{
    const HevcBands *b = opaque;

    hevc_chroma_rows(b->e, i * HEVC_BAND,
                     MIN((i + 1) * HEVC_BAND, b->e->h));
}

/* Whether this picture is coded by the motion search */
static bool hevc_searches(const HevcEnc *e)
{
    return e->pic->h265_search && !e->pic->intra && e->ref[0] &&
           e->syn->log2_ctb <= 6;
}

bool ingenic_avpu_hevc_encode(IngenicAvpuHevc *h, const IngenicAvpuPic *pic,
                              const uint8_t *y, const uint8_t *uv,
                              uint32_t stride, GByteArray *out,
                              IngenicAvpuStats *st)
{
    IngenicAvpuSlice sl = { .rows = ~0u, .out = out };
    bool ok = ingenic_avpu_hevc_encode_slices(h, pic, y, uv, stride, &sl, 1);

    *st = sl.st;
    return ok;
}

bool ingenic_avpu_hevc_encode_slices(IngenicAvpuHevc *h,
                                     const IngenicAvpuPic *pic,
                                     const uint8_t *y, const uint8_t *uv,
                                     uint32_t stride, IngenicAvpuSlice *sl,
                                     int nsl)
{
    g_autofree uint8_t *own = NULL;
    uint8_t *planes, *src_c, *maps, *irec, *work;
    size_t work_n, maps_n;
    uint32_t cw, ch, ctbs_w, ctbs_h, w8, size, ctb, nb;
    IngenicAvpuHevcSyntax avpu = avpu_syntax;
    HevcEnc e = { .pic = pic, .syn = pic->syntax ?: &avpu, .sl = sl,
                  .nsl = nsl };
    HevcArena arena = { NULL };
    HevcBands bands = { .e = &e };
    uint32_t *order;
    uint32_t seq = 0;
    int threads;

    if (!pic->width || !pic->height || (pic->width | pic->height) & 7 ||
        pic->width > 8192 || pic->height > 8192 || pic->qp > 51) {
        return false;
    }
    hevc_tables_init();
    avpu.transform_skip = pic->transform_skip;
    if (pic->no_qp_delta) {
        avpu.qp_delta_depth = -1;
    }
    e.w = pic->width;
    e.h = pic->height;
    e.w4 = e.w / 4;
    e.h4 = e.h / 4;
    w8 = e.w / 8;
    cw = e.w / 2;
    ch = e.h / 2;
    size = e.w * e.h + 2 * cw * ch;

    /* Deinterleave the chroma; reconstruct into the picture the channel had */
    if (h && h->spare && h->w == e.w && h->h == e.h) {
        planes = g_steal_pointer(&h->spare);
    } else {
        planes = g_malloc(size);
    }
    /*
     * What the picture needs while it is coded stays with the channel: fresh
     * memory of this size costs its pages each time
     */
    maps_n = 10 * (size_t)e.w4 * e.h4 + w8 * e.h4 + e.w4 * (e.h / 8);
    work_n = 4 * (size_t)e.w4 * e.h4 + 2 * cw * ch + 2 * (size_t)size + maps_n;
    if (h && h->work_n < work_n) {
        g_free(h->work);
        h->work = g_malloc(work_n);
        h->work_n = work_n;
    }
    work = h ? h->work : (own = g_malloc(work_n));
    order = (uint32_t *)work;
    src_c = work + 4 * (size_t)e.w4 * e.h4;
    irec = src_c + 2 * cw * ch;
    maps = irec + 2 * (size_t)size;
    e.rec[0] = planes;
    e.rec[1] = e.rec[0] + e.w * e.h;
    e.rec[2] = e.rec[1] + cw * ch;
    e.src[0] = y;
    e.src_uv = uv;
    e.src_stride[0] = stride;
    e.src[1] = src_c;
    e.src[2] = src_c + cw * ch;
    e.src_stride[1] = e.src_stride[2] = cw;
    memset(maps, 0, maps_n);
    e.mode = maps;
    e.depth = maps + e.w4 * e.h4;
    e.skip = maps + 2 * e.w4 * e.h4;
    e.qpy = maps + 3 * e.w4 * e.h4;
    e.bsmap = maps + 4 * e.w4 * e.h4;
    e.vedge = maps + 5 * e.w4 * e.h4;
    e.hedge = e.vedge + w8 * e.h4;
    e.amode = e.hedge + e.w4 * (e.h / 8);

    /* the channel's last picture, if this P picture can refer to it */
    if (!pic->intra && h && h->ref && h->w == e.w && h->h == e.h) {
        e.ref[0] = h->ref;
        e.ref[1] = e.ref[0] + e.w * e.h;
        e.ref[2] = e.ref[1] + cw * ch;
        if (!hevc_searches(&e)) {
            e.irec[0] = irec;
            e.irec[1] = irec + e.w * e.h;
            e.irec[2] = e.irec[1] + cw * ch;
        }
    }
    threads = hevc_threads(pic->threads);
    nb = DIV_ROUND_UP(e.h, HEVC_BAND);

    ctb = 1 << e.syn->log2_ctb;
    ctbs_w = DIV_ROUND_UP(e.w, ctb);
    ctbs_h = DIV_ROUND_UP(e.h, ctb);
    e.ctbs_w = ctbs_w;
    e.ctbs_h = ctbs_h;
    e.exact = !e.ref[0];
    for (int i = 0; i < 3; i++) {
        e.cand[i] = e.rec[i];
    }
    e.order = order;
    e.vsplit = pic->intra && pic->intra_split && e.syn->log2_ctb >= 5;
    if (e.vsplit) {
        /* the places of the 8x8s in Z order, whatever the quadtree */
        for (uint32_t by = 0; by < e.h4; by++) {
            for (uint32_t bx = 0; bx < e.w4; bx++) {
                order[by * e.w4 + bx] =
                    ((by * 4 >> e.syn->log2_ctb) * ctbs_w +
                     (bx * 4 >> e.syn->log2_ctb)) * hevc_slots(&e) +
                    hevc_z8(&e, bx * 4, by * 4);
            }
        }
        e.csize = g_malloc0(e.w4 * e.h4);
        seq = ctbs_w * ctbs_h * hevc_slots(&e);
        e.refs_used = seq * 67;
    } else {
        for (uint32_t j = 0; j < ctbs_h; j++) {
            for (uint32_t i = 0; i < ctbs_w; i++) {
                hevc_layout(&e, i * ctb, j * ctb, e.syn->log2_ctb, &seq);
            }
        }
    }
    hevc_scratch_init(&e);
    e.arena = &arena;
    e.log2_qg = e.syn->log2_ctb - MAX(e.syn->qp_delta_depth, 0);

    if (hevc_searches(&e)) {
        bool same = h && h->w == e.w && h->h == e.h;

        ingenic_avpu_hevc_par(threads, nb, hevc_chroma_band, &bands);
        hevc_search_begin(&e, same ? h->mvf : NULL);
        e.row_ctx = same && h->rows == ctbs_h ? h->row_ctx : NULL;
        e.row_ctx_new = h ? g_malloc(ctbs_h * CTX_COUNT) : NULL;
        hevc_search_run(&e, threads);
        if (h) {
            g_free(h->row_ctx);
            h->row_ctx = e.row_ctx_new;
            h->rows = ctbs_h;
        }
    } else if (nsl == 1 && (threads > 1 || e.vsplit) && ctbs_h > 1 &&
               (uint64_t)e.w * e.h >= 256 * 128) {
        /* the candidates, made apart and in order of the CTBs */
        g_autofree HevcCand *cands = g_new0(HevcCand, seq);
        g_autofree uint32_t *ctb_first = g_new(uint32_t, ctbs_w * ctbs_h + 1);
        g_autofree uint8_t *refs_arena = g_malloc(e.refs_used);

        e.cands = cands;
        e.ctb_first = ctb_first;
        e.refs_arena = refs_arena;
        if (!e.exact) {
            uint8_t *extra = irec + size, *spec_maps = e.amode + e.w4 * e.h4;

            e.spec_mode = spec_maps;
            e.spec_skip = spec_maps + e.w4 * e.h4;
            e.spec_inter = spec_maps + 2 * e.w4 * e.h4;
            e.wrong = spec_maps + 3 * e.w4 * e.h4;
            for (int i = 0; i < 3; i++) {
                e.cand[i] = extra + (e.rec[i] - e.rec[0]);
            }
        }
        if (e.vsplit) {
            for (uint32_t k = 0; k < seq; k++) {
                cands[k].refs = refs_arena + (size_t)k * 67;
            }
        } else {
            seq = 0;
            e.refs_used = 0;
            for (uint32_t j = 0; j < ctbs_h; j++) {
                for (uint32_t i = 0; i < ctbs_w; i++) {
                    ctb_first[j * ctbs_w + i] = seq;
                    hevc_layout(&e, i * ctb, j * ctb, e.syn->log2_ctb, &seq);
                }
            }
            ctb_first[ctbs_w * ctbs_h] = seq;
        }
        hevc_slice_open(&e, 0);
        hevc_run_wave(&e, threads, NULL, hevc_wave_row, hevc_code_ctb);
        hevc_slice_close(&e, 0);
    } else {
        const uint8_t *from[3] = { e.cand[0], e.cand[1], e.cand[2] };
        HevcAn san;

        ingenic_avpu_hevc_par(threads, nb, hevc_chroma_band, &bands);

        if (e.vsplit) {
            hevc_an_init(&san, &e, from, e.cand, 0);
            e.san = &san;
        }
        for (int s = 0; s < nsl; s++) {
            hevc_slice_open(&e, s);
            for (uint32_t j = e.slice_y >> e.syn->log2_ctb; j <= e.last_row;
                 j++) {
                for (uint32_t i = 0; i < ctbs_w; i++) {
                    hevc_code_ctb(&e, i, j);
                }
            }
            hevc_slice_close(&e, s);
        }
    }

    if (h) {
        if (e.search) {
            hevc_search_end(&e, h);
        } else if (pic->h265_search && h->w == e.w && h->h == e.h) {
            /* an intra picture: the next one's motion has nothing to take */
            g_free(h->mvf);
            h->mvf = g_new0(HevcMvf, (size_t)DIV_ROUND_UP(e.w, 16) *
                                      DIV_ROUND_UP(e.h, 16));
        } else {
            g_free(h->mvf);
            h->mvf = NULL;
        }
        /* the AVPU's word 4 bit 18 leaves the reference unfiltered */
        if (pic->syntax || !pic->no_deblock) {
            for (bands.dir = 0; bands.dir < 2; bands.dir++) {
                ingenic_avpu_hevc_par(threads, nb, hevc_deblock_band, &bands);
            }
        }
        if (h->w != e.w || h->h != e.h) {
            g_free(h->ref);
            g_free(h->spare);
            g_free(h->mvf);
            h->mvf = NULL;
            h->ref = h->spare = NULL;
            h->w = e.w;
            h->h = e.h;
        }
        g_free(h->spare);
        h->spare = h->ref;
        h->ref = planes;
    } else {
        g_free(planes);
    }
    if (e.search) {
        hevc_search_free(&e);
    }
    if (h) {
        g_free(h->cu_map);
        h->cu_map = g_malloc(w8 * (e.h / 8));
        for (uint32_t by = 0; by < e.h / 8; by++) {
            for (uint32_t bx = 0; bx < w8; bx++) {
                h->cu_map[by * w8 + bx] = e.syn->log2_ctb -
                                          e.depth[by * 2 * e.w4 + bx * 2];
            }
        }
    }
    g_free(e.csize);
    hevc_arena_reset(&arena, false);
    return true;
}
