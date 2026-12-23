/*
 * QTest testcase for the Ingenic NNA's DMA (T41, T40)
 *
 * Each case lays a chain of descriptors in the NNDMA's descriptor RAM,
 * starts it on one channel and checks where the bytes went and what the
 * channel reads back after, against a T41NQ running the same chains: the
 * three channels to the ORAM and the two to DDR, chains of one and four
 * descriptors, the index wrapping after 2047, a length with bits above
 * the low 12, and an index written without the start bit. On the T40,
 * as a T40XP: the descriptor bits its RAM keeps, a copy into the ORAM past
 * a 512 KiB L2 and one longer than 4096 units.
 *
 * The engine cases boot a program (-kernel, under TCG) that runs a stream
 * of NN instructions over generated weights, BT and features, keeping what
 * NNDRD reads: a 1x1 convolution of 8-bit data, and a 3x3 one with
 * padding at the top and left. The CRC32 of what it read is what a T41NQ
 * read running the same instructions.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "qemu/host-utils.h"
#include "qemu/units.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define DESRAM          0x12500000
#define NNDMA           0x12508000
#define SRAM            0x12600000
#define ORAM            0x12640000  /* with the L2 at its reset 256 KiB */
#define DDR             0x00800000
#define START           (1u << 31)

typedef struct {
    const char *name;
    unsigned reg;               /* channel, from NNDMA */
    unsigned idx;               /* first descriptor */
    unsigned ndesc;
    uint32_t bytes;             /* in all */
    uint32_t status;            /* the T41NQ's, after */
} Case;

static const Case cases[] = {
    { "rd0-1", 0x00, 1000, 1, 4096, 0x01fe03e9 },
    { "rd0-4", 0x00, 1000, 4, 131072, 0x01c003ec },
    { "rd0-wrap", 0x00, 2047, 1, 4096, 0x01fe0000 },
    { "rd1", 0x04, 7, 1, 65536, 0x01e00008 },
    { "rd2", 0x08, 9, 1, 4096, 0x01fe000a },
    { "wr0", 0x10, 100, 1, 131072, 0x01c00065 },
    { "wr1", 0x14, 11, 1, 4096, 0x01fe000c },
};

static void put_desc(QTestState *qts, unsigned idx, uint32_t ddr,
                     uint32_t oram, uint32_t bytes, bool link)
{
    uint32_t n = bytes / 64 - 1;

    qtest_writel(qts, DESRAM + idx * 8, ddr | link | (n >> 12 & 0x1f) << 1);
    qtest_writel(qts, DESRAM + idx * 8 + 4,
                 (n & 0xfff) << 20 | (oram - SRAM) >> 6);
}

static void fill(QTestState *qts, uint64_t addr, uint32_t bytes, uint32_t tag)
{
    g_autofree uint32_t *buf = g_new(uint32_t, bytes / 4);

    for (uint32_t i = 0; i < bytes / 4; i++) {
        buf[i] = cpu_to_le32(tag | i);
    }
    qtest_memwrite(qts, addr, buf, bytes);
}

static void check(QTestState *qts, uint64_t addr, uint32_t bytes, uint32_t tag)
{
    g_autofree uint32_t *buf = g_new(uint32_t, bytes / 4);

    qtest_memread(qts, addr, buf, bytes);
    for (uint32_t i = 0; i < bytes / 4; i++) {
        g_assert_cmphex(le32_to_cpu(buf[i]), ==, tag | i);
    }
}

static void test_case(const void *data)
{
    const Case *c = data;
    QTestState *qts = qtest_init("-machine ingenic-t41");
    bool to_oram = c->reg < 0x10;
    uint32_t per = c->bytes / c->ndesc;

    fill(qts, DDR, c->bytes + 64, 0xd0000000);
    fill(qts, ORAM, c->bytes + 64, 0x0a000000);
    for (unsigned k = 0; k < c->ndesc; k++) {
        put_desc(qts, (c->idx + k) & 2047, DDR + k * per, ORAM + k * per, per,
                 k + 1 < c->ndesc);
    }
    qtest_writel(qts, NNDMA + c->reg, c->idx | START);
    g_assert_cmphex(qtest_readl(qts, NNDMA + c->reg), ==, c->status);
    if (to_oram) {
        check(qts, ORAM, c->bytes, 0xd0000000);
        g_assert_cmphex(qtest_readl(qts, ORAM + c->bytes), ==,
                        0x0a000000 | c->bytes / 4);
    } else {
        check(qts, DDR, c->bytes, 0x0a000000);
        g_assert_cmphex(qtest_readl(qts, DDR + c->bytes), ==,
                        0xd0000000 | c->bytes / 4);
    }
    qtest_quit(qts);
}

/* 4097 units: the length's bits above the low 12 sit in bits 5:1 */
static void test_long(void)
{
    QTestState *qts = qtest_init("-machine ingenic-t41");
    uint32_t bytes = 4097 * 64;

    fill(qts, ORAM, 256 * KiB, 0x0a000000);
    put_desc(qts, 300, DDR, ORAM, bytes, false);
    qtest_writel(qts, NNDMA + 0x10, 300 | START);
    g_assert_cmphex(qtest_readl(qts, NNDMA + 0x10), ==, 0x017ff92d);
    check(qts, DDR, 256 * KiB, 0x0a000000);
    qtest_quit(qts);
}

/* without the start bit the index is set and nothing moves */
static void test_index_only(void)
{
    QTestState *qts = qtest_init("-machine ingenic-t41");

    fill(qts, DDR, 4096, 0xd0000000);
    fill(qts, ORAM, 4096, 0x0a000000);
    put_desc(qts, 1000, DDR, ORAM, 4096, false);
    qtest_writel(qts, NNDMA, 1000 << 1 | 1);
    g_assert_cmphex(qtest_readl(qts, NNDMA), ==, 0x7d1);
    check(qts, ORAM, 4096, 0x0a000000);
    qtest_quit(qts);
}

/* T40XP: lo keeps bits 31:6 and 2:0, hi bits 31:20 and 13:0 */
static void test_t40_desc_bits(void)
{
    QTestState *qts = qtest_init("-machine ingenic-t40");

    qtest_writel(qts, DESRAM + 80, 0xffffffff);
    qtest_writel(qts, DESRAM + 84, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, DESRAM + 80), ==, 0xffffffc7);
    g_assert_cmphex(qtest_readl(qts, DESRAM + 84), ==, 0xfff03fff);
    qtest_writel(qts, DESRAM + 80, 0xaaaaaaaa);
    qtest_writel(qts, DESRAM + 84, 0x55555555);
    g_assert_cmphex(qtest_readl(qts, DESRAM + 80), ==, 0xaaaaaa82);
    g_assert_cmphex(qtest_readl(qts, DESRAM + 84), ==, 0x55501555);
    qtest_quit(qts);
}

/* T40XP, ORAM at 0x12680000 (after a 512 KiB L2): one and 4097 units */
static void test_t40_copy(void)
{
    QTestState *qts = qtest_init("-machine ingenic-t40");
    uint32_t oram = 0x12681000, bytes = 4097 * 64;

    fill(qts, DDR, 4096 + 64, 0xd0000000);
    fill(qts, oram, 4096 + 64, 0x0a000000);
    put_desc(qts, 1000, DDR, oram, 4096, false);
    qtest_writel(qts, NNDMA + 4, 1000 | START);
    g_assert_cmphex(qtest_readl(qts, NNDMA + 4), ==, 0x01fe03e9);
    check(qts, oram, 4096, 0xd0000000);
    g_assert_cmphex(qtest_readl(qts, oram + 4096), ==, 0x0a000400);

    fill(qts, oram, bytes, 0x0a000000);
    put_desc(qts, 1000, DDR, oram, bytes, false);
    qtest_writel(qts, NNDMA + 0x10, 1000 | START);
    g_assert_cmphex(qtest_readl(qts, NNDMA + 0x10), ==, 0x017ffbe9);
    check(qts, DDR, bytes, 0x0a000000);
    qtest_quit(qts);
}

/* --- the engine, driven by a program of NN instructions */

#define PROG_LOAD       0x80010000
#define PROG_DATA       0x80020000  /* one 64-byte slot per instruction */
#define PROG_OUT        0x00200000  /* what NNDRD read */
#define PROG_DONE       0x00201000
#define PROG_GO         0x00201004

enum {
    NN_RWR, NN_RRD, NN_DWR, NN_DRD, NN_MAC, NN_CMD,
    NN_WAIT,    /* PROG_DONE 0x600e, then wait for PROG_GO */
};

typedef struct {
    uint8_t op;
    uint16_t imm;
    uint8_t data[64];
} NnRec;

typedef struct {
    NnRec rec[1280];
    unsigned n;
    uint32_t rng;
} NnProg;

static uint32_t rng_next(NnProg *g)
{
    uint32_t x = g->rng;

    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return g->rng = x;
}

static NnRec *add(NnProg *g, unsigned op, unsigned imm)
{
    NnRec *r = &g->rec[g->n++];

    g_assert(g->n <= ARRAY_SIZE(g->rec));
    memset(r, 0, sizeof(*r));
    r->op = op;
    r->imm = imm;
    return r;
}

static void add_word(NnProg *g, unsigned op, unsigned imm, uint32_t v)
{
    stl_le_p(add(g, op, imm)->data, v);
}

static void add_random(NnProg *g, unsigned op, unsigned imm)
{
    NnRec *r = add(g, op, imm);

    for (int i = 0; i < 64; i++) {
        r->data[i] = rng_next(g);
    }
}

/* registers, W entries, one BT block, F records: as made for the T41NQ */
static void nn_layer(NnProg *g, const uint16_t (*regs)[2], unsigned nregs,
                     unsigned wentries, unsigned nf, uint32_t tlo)
{
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    uint8_t bt[256];

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < nregs; i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x58, 0);
    add_word(g, NN_RWR, 0x59, 0x0801);
    add_word(g, NN_RWR, 0x5a, 0x01);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned e = 0; e < wentries; e++) {
        for (int q = 0; q < 4; q++) {
            add_random(g, NN_DWR, quarter[q]);
        }
    }
    add_word(g, NN_RWR, 0x5e, 0);
    for (int i = 0; i < 32; i++) {
        stl_le_p(&bt[4 * i], (rng_next(g) & 0x7ff) - 0x400);
    }
    for (int i = 0; i < 32; i++) {
        stl_le_p(&bt[128 + 4 * i], tlo + (rng_next(g) & (tlo - 1)));
    }
    for (int i = 0; i < 4; i++) {
        memcpy(add(g, NN_DWR, 0x40)->data, &bt[64 * i], 64);
    }
    add_word(g, NN_RWR, 0x50, 0);
    for (unsigned i = 0; i < nf; i++) {
        add_random(g, NN_DWR, 0x20);
    }
    add_word(g, NN_RWR, 0x30, 0);
}

/* the tail: BT, QSUM, the quantized output, then the sums CPOC copied */
static void nn_out(NnProg *g, unsigned qreads)
{
    add_word(g, NN_RWR, 0x42, 0);
    add(g, NN_CMD, 0x84);
    add(g, NN_CMD, 0x8b);
    for (unsigned i = 0; i < qreads; i++) {
        add(g, NN_DRD, 0x20);
    }
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
}

#define T0 8
#define T1 9

static uint32_t nn_insn(unsigned op, unsigned imm)
{
    switch (op) {
    case NN_RRD:
    case NN_DRD:
        return 0x7000003a | op << 21 | (imm & 0x3ff) << 11;
    case NN_CMD:
        return 0x7000003a | op << 21 | (imm & 0x7fff) << 6;
    default:
        return 0x7000003a | op << 21 | (imm >> 5 & 31) << 16 | (imm & 31) << 6;
    }
}

static uint32_t lao(int base, int off, int n, int vr)
{
    return 0x70000011 | base << 21 | (off & 31) << 16 | n << 14 | 3 << 11 |
           vr << 6;
}

static uint32_t sao(int base, int off, int n, int vr)
{
    return 0x70000015 | base << 21 | (off & 31) << 16 | vr << 11 | n << 9 |
           3 << 6;
}

static uint32_t addiu(int rt, int rs, int imm)
{
    return 0x24000000 | rs << 21 | rt << 16 | (imm & 0xffff);
}

/*
 * A uImage of the program: Status.CU2 on, then each instruction with its
 * operand loaded into vr31 word 0 (NNRWR, NNMAC) or vr0 (NNDWR), each read
 * stored to PROG_OUT, and a done mark
 */
static char *nn_image(const NnProg *g)
{
    size_t size = 0x10000 + g->n * 64;
    g_autofree uint8_t *img = g_malloc0(64 + size);
    uint8_t *code = img + 64;
    unsigned k = 0;
    char *path;
    int fd = g_file_open_tmp("ingenic-nna-prog-XXXXXX", &path, NULL);
    static const uint32_t prologue[] = {
        0x400a6000,                     /* mfc0 t2, Status */
        0x3c0b4000,                     /* lui t3, 0x4000 */
        0x014b5025,                     /* or t2, t2, t3 */
        0x408a6000,                     /* mtc0 t2, Status */
        0x000000c0,                     /* ehb */
        0x3c088002,                     /* lui t0, 0x8002: the operands */
        0x3c098020,                     /* lui t1, 0x8020: the reads */
    };
    static const uint32_t epilogue[] = {
        0x3c0a8020,                     /* lui t2, 0x8020 */
        0x240b600d,                     /* li t3, 0x600d */
        0xad4b1000,                     /* sw t3, 0x1000(t2) */
        0x1000ffff,                     /* b . */
        0x00000000,
    };

    static const uint32_t wait[] = {
        0x3c0a8020,                     /* lui t2, 0x8020 */
        0x240b600e,                     /* li t3, 0x600e */
        0xad4b1000,                     /* sw t3, 0x1000(t2) */
        0x8d4b1004,                     /* lw t3, 0x1004(t2) */
        0x1160fffe,                     /* beqz t3, back to the lw */
        0x00000000,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(prologue); i++) {
        stl_le_p(&code[4 * k++], prologue[i]);
    }
    for (unsigned i = 0; i < g->n; i++) {
        const NnRec *r = &g->rec[i];

        if (r->op == NN_WAIT) {
            for (unsigned j = 0; j < ARRAY_SIZE(wait); j++) {
                stl_le_p(&code[4 * k++], wait[j]);
            }
            stl_le_p(&code[4 * k++], addiu(T0, T0, 64));
            continue;
        }
        if (r->op == NN_RWR || r->op == NN_MAC) {
            stl_le_p(&code[4 * k++], 0x70000010 | T0 << 21 | 31 << 6);
        } else if (r->op == NN_DWR) {
            stl_le_p(&code[4 * k++], lao(T0, 0, 0, 0));
            stl_le_p(&code[4 * k++], lao(T0, 1, 1, 0));
        }
        stl_le_p(&code[4 * k++], nn_insn(r->op, r->imm));
        if (r->op == NN_RRD || r->op == NN_DRD) {
            stl_le_p(&code[4 * k++], sao(T1, 0, 0, 0));
            stl_le_p(&code[4 * k++], sao(T1, 1, 1, 0));
            stl_le_p(&code[4 * k++], addiu(T1, T1, 64));
        }
        stl_le_p(&code[4 * k++], addiu(T0, T0, 64));
        memcpy(&code[0x10000 + 64 * i], r->data, 64);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(epilogue); i++) {
        stl_le_p(&code[4 * k++], epilogue[i]);
    }
    g_assert(4 * k <= 0x10000);

    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, size);
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;                        /* Linux */
    img[29] = 5;                        /* MIPS */
    img[30] = 2;                        /* kernel */
    g_assert(write(fd, img, 64 + size) == 64 + size);
    close(fd);
    return path;
}

static uint32_t crc32_le(const uint8_t *p, size_t n)
{
    uint32_t crc = ~0u;

    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
    }
    return ~crc;
}

static void nn_wait_for(QTestState *qts, uint32_t mark)
{
    for (int i = 0; i < 1000 && qtest_readl(qts, PROG_DONE) != mark; i++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmphex(qtest_readl(qts, PROG_DONE), ==, mark);
}

static uint8_t *nn_read_on(const char *machine, const NnProg *g, size_t len)
{
    g_autofree char *image = nn_image(g);
    QTestState *qts = qtest_initf("-machine %s -m 128 -kernel %s -accel tcg",
                                  machine, image);
    uint8_t *out = g_malloc(len);

    nn_wait_for(qts, 0x600d);
    qtest_memread(qts, PROG_OUT, out, len);
    qtest_quit(qts);
    unlink(image);
    return out;
}

static void nn_run_on(const char *machine, const NnProg *g, size_t len,
                      uint32_t crc)
{
    g_autofree uint8_t *out = nn_read_on(machine, g, len);

    g_assert_cmphex(crc32_le(out, len), ==, crc);
}

static void nn_run(const NnProg *g, size_t len, uint32_t crc)
{
    nn_run_on("ingenic-t41", g, len, crc);
}

/* 8-bit, 1 tap, 8 pixels as 2 rows of 4 */
/*
 * A T41NQ's core 1 takes Reserved Instruction on an NN instruction that core
 * 0 runs: core 0 runs NNRWR, puts a handler at the general exception vector
 * and releases core 1, which runs NNRWR with CU2 on and BEV clear
 */
static void test_t41_core1_ri(void)
{
    size_t size = 4096;
    g_autofree uint8_t *img = g_malloc0(64 + size);
    uint8_t *code = img + 64;
    unsigned k = 0, entry = 0x200 / 4;
    uint32_t ent = PROG_LOAD + 4 * entry;
    g_autofree char *path = NULL;
    int fd = g_file_open_tmp("ingenic-nna-smp-XXXXXX", &path, NULL);
    static const uint32_t handler[] = {
        0x400b6800,                     /* mfc0 t3, Cause */
        0x3c0a8020,                     /* lui t2, 0x8020 */
        0xad4b0008,                     /* sw t3, 8(t2) */
        0x240b600d,                     /* li t3, 0x600d */
        0xad4b1000,                     /* sw t3, 0x1000(t2) */
        0x1000ffff,                     /* b . */
        0x00000000,
    };
    static const uint32_t cu2[] = {
        0x400a6000,                     /* mfc0 t2, Status */
        0x3c0b4000,                     /* lui t3, 0x4000: CU2 */
        0x014b5025,                     /* or t2, t2, t3 */
    };
    QTestState *qts;
    uint32_t cause;
    int i;

    for (i = 0; i < ARRAY_SIZE(cu2); i++) {
        stl_le_p(&code[4 * k++], cu2[i]);
    }
    stl_le_p(&code[4 * k++], 0x408a6000);  /* mtc0 t2, Status */
    stl_le_p(&code[4 * k++], 0x000000c0);  /* ehb */
    stl_le_p(&code[4 * k++], nn_insn(NN_RWR, 0));
    stl_le_p(&code[4 * k++], 0x3c098020);  /* lui t1, 0x8020 */
    stl_le_p(&code[4 * k++], 0x240b1111);  /* li t3, 0x1111 */
    stl_le_p(&code[4 * k++], 0xad2b0000);  /* sw t3, 0(t1) */
    stl_le_p(&code[4 * k++], 0x3c088000);  /* lui t0, 0x8000 */
    for (i = 0; i < ARRAY_SIZE(handler); i++) {
        stl_le_p(&code[4 * k++], 0x3c0b0000 | handler[i] >> 16);
        stl_le_p(&code[4 * k++], 0x356b0000 | (handler[i] & 0xffff));
        stl_le_p(&code[4 * k++], 0xad0b0180 + 4 * i);
    }
    stl_le_p(&code[4 * k++], 0x3c08b220);  /* lui t0, 0xb220: the CCU */
    stl_le_p(&code[4 * k++], 0x3c0a0000 | ent >> 16);
    stl_le_p(&code[4 * k++], 0x354a0000 | (ent & 0xffff));
    stl_le_p(&code[4 * k++], 0xad0a0f00);  /* sw t2, RER */
    stl_le_p(&code[4 * k++], 0x8d0a0040);  /* lw t2, CSRR */
    stl_le_p(&code[4 * k++], 0x314afffd);  /* andi t2, t2, 0xfffd */
    stl_le_p(&code[4 * k++], 0xad0a0040);  /* core 1 out of reset */
    stl_le_p(&code[4 * k++], 0x1000ffff);  /* b . */
    stl_le_p(&code[4 * k++], 0);
    g_assert(k <= entry);
    k = entry;                              /* core 1 */
    for (i = 0; i < ARRAY_SIZE(cu2); i++) {
        stl_le_p(&code[4 * k++], cu2[i]);
    }
    stl_le_p(&code[4 * k++], 0x3c0bffbf);  /* lui t3, 0xffbf */
    stl_le_p(&code[4 * k++], 0x356bfffb);  /* BEV and ERL clear */
    stl_le_p(&code[4 * k++], 0x014b5024);  /* and t2, t2, t3 */
    stl_le_p(&code[4 * k++], 0x408a6000);  /* mtc0 t2, Status */
    stl_le_p(&code[4 * k++], 0x000000c0);  /* ehb */
    stl_le_p(&code[4 * k++], nn_insn(NN_RWR, 0));
    stl_le_p(&code[4 * k++], 0x3c098020);  /* lui t1, 0x8020 */
    stl_le_p(&code[4 * k++], 0x240b2222);  /* li t3, 0x2222 */
    stl_le_p(&code[4 * k++], 0xad2b0004);  /* sw t3, 4(t1) */
    stl_le_p(&code[4 * k++], 0x240b600d);  /* li t3, 0x600d */
    stl_le_p(&code[4 * k++], 0xad2b1000);  /* sw t3, 0x1000(t1) */
    stl_le_p(&code[4 * k++], 0x1000ffff);  /* b . */
    stl_le_p(&code[4 * k++], 0);

    stl_be_p(img, 0x27051956);
    stl_be_p(img + 12, size);
    stl_be_p(img + 16, PROG_LOAD);
    stl_be_p(img + 20, PROG_LOAD);
    img[28] = 5;
    img[29] = 5;
    img[30] = 2;
    g_assert(write(fd, img, 64 + size) == 64 + size);
    close(fd);

    qts = qtest_initf("-machine ingenic-t41 -smp 2 -m 128 -kernel %s"
                      " -accel tcg", path);
    for (i = 0; i < 1000 && qtest_readl(qts, PROG_DONE) != 0x600d; i++) {
        g_usleep(10 * 1000);
    }
    g_assert_cmphex(qtest_readl(qts, PROG_DONE), ==, 0x600d);
    g_assert_cmphex(qtest_readl(qts, PROG_OUT), ==, 0x1111);
    g_assert_cmphex(qtest_readl(qts, PROG_OUT + 4), ==, 0);
    cause = qtest_readl(qts, PROG_OUT + 8);
    g_assert_cmphex((cause >> 2) & 0x1f, ==, 10);           /* RI */
    qtest_quit(qts);
    unlink(path);
}

static void test_engine_1x1(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 3 }, { 0x46, 3 }, { 0x29, 0 }, { 0x2b, 0 }, { 0x3b, 0x33 },
        { 0x55, 2 }, { 0x44, 3 }, { 0x45, 2 }, { 0x43, 0 }, { 0x3e, 1 },
        { 0x38, 0x12 }, { 0x3c, 0 }, { 0x37, 8 }, { 0x39, 4 },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);

    g->rng = 0x1234567;
    nn_layer(g, regs, ARRAY_SIZE(regs), 4, 4, 16384);
    add_word(g, NN_MAC, 1, 0);
    nn_out(g, 4);
    nn_run(g, 1280, 0x1d1e99e2);
}

/* 8-bit, 9 taps, rows 12 pixels apart; MACTL_FP_X/Y -1 pad the top-left */
static void test_engine_3x3(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 3 }, { 0x46, 3 }, { 0x3b, 0x33 }, { 0x55, 2 }, { 0x44, 3 },
        { 0x45, 2 }, { 0x43, 0 }, { 0x3e, 0x1ff }, { 0x38, 0x12 },
        { 0x3c, 0 }, { 0x3d, 0 }, { 0x37, 0x30 }, { 0x39, 0xc }, { 0x2c, 15 },
        { 0x2e, 15 }, { 0x2f, 0 },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);

    g->rng = 0x89abcdef;
    nn_layer(g, regs, ARRAY_SIZE(regs), 36, 24, 65536);
    add_word(g, NN_MAC, 1, 1);
    nn_out(g, 4);
    nn_run(g, 1280, 0x90f5b996);
}

/* The add tile's two inputs, a line of 4 pixels of each in turn */
static const uint8_t in_a[8][8] = {
    { 135, 130, 127, 137, 128, 152, 126, 129 },
    { 150, 127, 131, 139, 135, 148, 127, 134 },
    { 119, 152, 148, 139, 125, 127, 139, 123 },
    { 134, 127, 127, 133, 127, 137, 127, 127 },
    { 129, 132, 132, 126, 128, 153, 125, 136 },
    { 136, 128, 128, 128, 137, 146, 128, 150 },
    { 120, 169, 137, 128, 126, 127, 124, 122 },
    { 128, 128, 128, 130, 134, 140, 125, 128 },
};

static const uint8_t in_b[8][8] = {
    { 141, 128, 162, 162, 126, 128, 139, 127 },
    { 196, 125, 143, 148, 121, 142, 164, 122 },
    { 143, 157, 127, 159, 255, 125, 153, 201 },
    { 172, 234, 148, 163, 125, 124, 147, 125 },
    { 139, 128, 157, 139, 127, 127, 146, 127 },
    { 184, 125, 144, 144, 120, 127, 154, 124 },
    { 134, 169, 130, 162, 255, 123, 153, 177 },
    { 154, 221, 154, 158, 124, 124, 151, 127 },
};

/*
 * A residual add's tile as Venus 0.1.2.5 runs one for a YOLOv5s, with the
 * settings issue 20 varies: msf_mode (0x46), 0x28, the widths (0x3b), the
 * QSUM shift (0x43) and output width (0x44), B and T for every channel, the
 * two taps' weights on the diagonal, and the inputs: in_a and in_b, or with
 * @seed the xorshift's low bytes. QSUM, then its 4 reads and the 16 reads of
 * the sums CPOC copied.
 */
static void nn_tile(NnProg *g, unsigned msf, unsigned r28, unsigned r3b,
                    unsigned r43, unsigned r44, int32_t b, int32_t t,
                    unsigned w0, unsigned w1, uint32_t seed)
{
    const uint16_t regs[][2] = {
        { 0x28, r28 }, { 0x46, msf }, { 0x29, 0 }, { 0x2b, 0 },
        { 0x3b, r3b }, { 0x55, 2 }, { 0x44, r44 }, { 0x45, 2 },
        { 0x43, r43 }, { 0x3e, 9 }, { 0x38, 0x12 }, { 0x3a, 0x10 },
        { 0x3c, 0 }, { 0x37, 0x10 }, { 0x39, 4 }, { 0x58, 0 },
        { 0x59, 0x0801 }, { 0x5a, 1 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    const unsigned weight[2] = { w0, w1 };
    unsigned wbit = (r3b >> 3 & 7) + 2;
    uint8_t bt[256], w[256], f[128];

    g->rng = seed;
    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add(g, NN_CMD, 0x60);
    /* W: a tap's weight on the diagonal, wbit/2 slices of 2 bits */
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned tp = 0; tp < 2; tp++) {
        for (unsigned k = 0; k < wbit / 2; k++) {
            memset(w, 0, sizeof(w));
            for (unsigned c = 0; c < 32; c++) {
                w[c * 8 + c / 4] = (weight[tp] >> (2 * k) & 3) << (2 * (c % 4));
            }
            for (int q = 0; q < 4; q++) {
                memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
            }
        }
    }
    add_word(g, NN_RWR, 0x5e, 0);
    for (int i = 0; i < 32; i++) {
        stl_le_p(&bt[4 * i], b);
        stl_le_p(&bt[128 + 4 * i], t);
    }
    for (int i = 0; i < 4; i++) {
        memcpy(add(g, NN_DWR, 0x40)->data, &bt[64 * i], 64);
    }
    /* F: lines of 4 pixels, a row of the first input, then of the second */
    add_word(g, NN_RWR, 0x50, 0);
    for (unsigned line = 0; line < 4; line++) {
        const uint8_t (*in)[8] = line & 1 ? in_b : in_a;

        for (unsigned i = 0; i < 128; i++) {
            f[i] = seed ? rng_next(g) : in[line / 2 * 4 + i / 32][i % 8];
        }
        memcpy(add(g, NN_DWR, 0x20)->data, f, 64);
        memcpy(add(g, NN_DWR, 0x20)->data, f + 64, 64);
    }
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 1, 0);
    nn_out(g, 4);
}

/*
 * The add tile with Venus's settings (msf_mode 0, unsigned weights, QSUM
 * shift 5): the numbers are a tile of that network's first add, 8 of its
 * channels, and the outputs what Ingenic's PC executor (magik_executor
 * 2.1.0) computes for them, which a T41NQ gives too.
 */
static void test_engine_add(void)
{
    static const uint8_t want[8][8] = {
        { 143, 129, 160, 164, 126, 137, 138, 127 },
        { 201, 125, 143, 151, 124, 149, 162, 124 },
        { 139, 164, 134, 162, 248, 125, 156, 196 },
        { 172, 229, 147, 163, 125, 127, 146, 125 },
        { 139, 129, 157, 138, 127, 136, 144, 130 },
        { 184, 125, 143, 143, 124, 133, 153, 132 },
        { 131, 182, 133, 161, 249, 123, 151, 173 },
        { 153, 217, 153, 157, 126, 128, 149, 127 },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;

    nn_tile(g, 0, 2, 0x33, 1, 3, -2858675, 17050, 95, 255, 0);
    out = nn_read_on("ingenic-t41", g, 256);
    for (unsigned i = 0; i < 256; i++) {
        g_assert_cmpuint(out[i], ==, want[i / 32][i % 8]);
    }
}

/*
 * NNMAC's bit 1, as Uranus (Magik 3.1.7) uses it for a YOLOv5s at 640x384:
 * a 1x1 layer of two planes with the plane count in 0x3d alone, and a
 * second MAC of a tile that leaves the W pointer at the tile's start. The
 * weights are on the diagonal, 3 for the first group and 9 for the second
 * in msf_mode 0, so a sum is 3 * a + 9 * b of the two planes' features, and
 * 6 * a + 9 * b when the third MAC of the second tile reads the first group
 * again. Each plane has two F rows of 4 pixels, 0x39 apart.
 */
static void test_engine_mac_bit1(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 0 }, { 0x29, 0 }, { 0x2b, 0 }, { 0x3b, 0x33 },
        { 0x55, 2 }, { 0x44, 3 }, { 0x45, 2 }, { 0x3a, 0 }, { 0x37, 0x20 },
        { 0x39, 0x10 }, { 0x3e, 1 }, { 0x3d, 1 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    static const uint8_t weight[2] = { 3, 9 };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;
    uint8_t w[256], f[2][8][32];

    for (unsigned pl = 0; pl < 2; pl++) {
        for (unsigned px = 0; px < 8; px++) {
            for (unsigned c = 0; c < 32; c++) {
                f[pl][px][c] = pl * 97 + px * 31 + c * 7 + 5;
            }
        }
    }
    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x58, 0);
    add_word(g, NN_RWR, 0x59, 0x801);
    add_word(g, NN_RWR, 0x5a, 1);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned t = 0; t < 2; t++) {
        for (unsigned k = 0; k < 4; k++) {
            memset(w, 0, sizeof(w));
            for (unsigned c = 0; c < 32; c++) {
                w[c * 8 + c / 4] = (weight[t] >> (2 * k) & 3) << (2 * (c % 4));
            }
            for (int q = 0; q < 4; q++) {
                memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
            }
        }
    }
    /* F: a plane is 128 pixels on (0x37), a row 16 (0x39), 4 to a line */
    for (unsigned px = 0; px < 16; px += 4) {
        add_word(g, NN_RWR, 0x50, px / 8 * 32 + px % 8);
        memcpy(add(g, NN_DWR, 0x20)->data, f[px / 8][px % 8], 64);
        memcpy(add(g, NN_DWR, 0x20)->data, f[px / 8][px % 8 + 2], 64);
    }
    /* both planes in one MAC: 0x3c is 0, the count is 0x3d's */
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 3, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    /* a plane each, the second by bit 1 alone, then the first group again */
    add_word(g, NN_RWR, 0x3d, 0);
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 1, 0);
    add_word(g, NN_MAC, 2, 128);
    add_word(g, NN_MAC, 1, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    out = nn_read_on("ingenic-t41", g, 2048);
    for (unsigned i = 0; i < 256; i++) {
        int a = f[0][i / 32][i % 32], b = f[1][i / 32][i % 32];

        g_assert_cmpint((int32_t)ldl_le_p(&out[4 * i]), ==, 3 * a + 9 * b);
        g_assert_cmpint((int32_t)ldl_le_p(&out[1024 + 4 * i]), ==,
                        6 * a + 9 * b);
    }
}

/*
 * Issue 20, as a T41NQ answers: 0x28 picks the 2-bit weight slices that
 * take msf_mode's offset (0 or 1 none, 2 the top one, 3 all), and QSUM's
 * (sum << shift) + B wraps at 32 bits. Each tile is one the model got wrong
 * before; the CRCs are of the chip's QSUM bytes and of its sums.
 */
static void test_engine_msf_pick(void)
{
    static const struct {
        uint8_t msf, r28, r3b, r43, r44;
        int32_t b, t;
        uint8_t w0, w1;
        uint32_t seed, qcrc, scrc;
    } tiles[] = {
        { 1, 2, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0xae930655, 0x0cb22547 },
        { 1, 3, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0xe0ac2ac7, 0xb06d6371 },
        { 2, 0, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0xb6229fcb, 0x375ae9c6 },
        { 2, 3, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0x8b96c9d6, 0x63880fbd },
        { 3, 0, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0xb6229fcb, 0x851a24bf },
        { 3, 2, 0x33, 1, 3, 0, 1000000, 95, 255, 0, 0xea21781f, 0x8fff6db3 },
        /* 6-, 4- and 2-bit weights */
        { 1, 3, 0x23, 1, 3, 0, 1048576, 63, 0, 1, 0xd734a128, 0x7245f102 },
        { 2, 3, 0x13, 1, 3, 0, 1048576, 15, 0, 2, 0xe4dd6937, 0x7e6a28cc },
        { 3, 2, 0x03, 1, 3, 0, 1048576, 3, 0, 1, 0xafe3118b, 0x59c214ae },
        /* shift 10: the sums times 1024 past 2^31 */
        { 3, 3, 0x33, 2, 3, 0, 262144, 95, 255, 3, 0xf42e2ddd, 0x6ee09837 },
    };

    for (unsigned i = 0; i < ARRAY_SIZE(tiles); i++) {
        g_autofree NnProg *g = g_new0(NnProg, 1);
        g_autofree uint8_t *out = NULL;

        nn_tile(g, tiles[i].msf, tiles[i].r28, tiles[i].r3b, tiles[i].r43,
                tiles[i].r44, tiles[i].b, tiles[i].t, tiles[i].w0,
                tiles[i].w1, tiles[i].seed);
        out = nn_read_on("ingenic-t41", g, 1280);
        g_assert_cmphex(crc32_le(out, 256), ==, tiles[i].qcrc);
        g_assert_cmphex(crc32_le(out + 256, 1024), ==, tiles[i].scrc);
    }
}

/*
 * A T40 layer: registers, W from entry 0 (0x40), F records from line 0
 * (0x57) as NNDWR 0x21 and 0x29 pairs, the W pointer at 0
 */
static void nn_t40_layer(NnProg *g, const uint16_t (*regs)[2], unsigned nregs,
                         unsigned wentries, unsigned flines)
{
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < nregs; i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x40, 0);
    for (unsigned e = 0; e < wentries; e++) {
        for (int q = 0; q < 4; q++) {
            add_random(g, NN_DWR, quarter[q]);
        }
    }
    add_word(g, NN_RWR, 0x57, 0);
    for (unsigned i = 0; i < flines; i++) {
        add_random(g, NN_DWR, 0x21);
        add_random(g, NN_DWR, 0x29);
    }
    add_word(g, NN_RWR, 0x30, 0);
}

static void nn_t40_reads(NnProg *g)
{
    for (unsigned i = 0; i < 8; i++) {
        add(g, NN_DRD, i);
    }
}

/*
 * T40, 1 tap, w - 128 weights: one plane, then two (0x3d) with bit 2
 * sending the W pointer back; a second pass advancing from there
 */
static void test_engine_t40_1x1(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 2 }, { 0x3b, 0x33 }, { 0x55, 2 }, { 0x3e, 1 },
        { 0x3c, 0 }, { 0x3d, 1 }, { 0x37, 8 }, { 0x39, 4 }, { 0x51, 1 },
        { 0x29, 0 }, { 0x2b, 0 }, { 0x2c, 15 }, { 0x2e, 15 },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);

    g->rng = 0x40a40a4;
    nn_t40_layer(g, regs, ARRAY_SIZE(regs), 20, 16);
    add_word(g, NN_MAC, 3, 0);
    add_word(g, NN_MAC, 6, 4);
    add(g, NN_CMD, 0x83);
    nn_t40_reads(g);
    add_word(g, NN_RWR, 0x32, 12);
    add_word(g, NN_MAC, 7, 8);
    add(g, NN_CMD, 0x83);
    nn_t40_reads(g);
    nn_run_on("ingenic-t40", g, 1024, 0xf7f6bbab);
}

/*
 * T40, 9 taps of stride 2 padded at the top-left: a row, then down a
 * row (0xa0), then back up and right (0xc0)
 */
static void test_engine_t40_3x3(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 2 }, { 0x3b, 0x33 }, { 0x55, 2 }, { 0x3e, 0x1ff },
        { 0x3c, 0 }, { 0x3d, 0 }, { 0x37, 0x30 }, { 0x39, 0xc }, { 0x3a, 0x11 },
        { 0x51, 1 }, { 0x29, 0xfff }, { 0x2b, 0xfff }, { 0x2c, 15 },
        { 0x2e, 15 }, { 0x2f, 0x80 },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);

    g->rng = 0x3a3a3a3;
    nn_t40_layer(g, regs, ARRAY_SIZE(regs), 36, 24);
    add_word(g, NN_MAC, 2, 0xffffffff);
    add(g, NN_CMD, 0x83);
    add(g, NN_CMD, 0xa0);
    add_word(g, NN_MAC, 2, 0x17);
    add(g, NN_CMD, 0x83);
    nn_t40_reads(g);
    add(g, NN_CMD, 0xc0);
    add_word(g, NN_MAC, 2, 7);
    add(g, NN_CMD, 0x83);
    nn_t40_reads(g);
    nn_run_on("ingenic-t40", g, 1024, 0x3e980461);
}

/*
 * The T41's F RAM in a layout of two planes 128 pixels apart (0x37 = 0x20)
 * and rows 16 pixels apart (0x39): 40 lines of full bytes written in turn
 * from line 0 by engine/add's WFCW program. Slice k of a line's bytes is
 * kept 0x37 / 4 * k = 8 lines on, over what was there, so the lines the
 * planes read hold slices of several written lines, and a read sums its
 * four slices back. One tap, the planes of 0x3c, weights 3 and 9 on the
 * diagonal: a sum is 3 * a + 9 * b of the two planes' features, as a T41NQ
 * gives it for this fill.
 */
static void test_engine_f_slices(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 0 }, { 0x29, 0 }, { 0x2b, 0 }, { 0x3b, 0x33 },
        { 0x55, 2 }, { 0x44, 3 }, { 0x45, 2 }, { 0x3a, 0 }, { 0x37, 0x20 },
        { 0x39, 0x10 }, { 0x3e, 1 }, { 0x3c, 1 }, { 0x58, 0 },
        { 0x59, 0x0801 }, { 0x5a, 1 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    static const uint8_t weight[2] = { 3, 9 };
    enum { LINES = 40, D = 0x20 / 4 };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;
    uint8_t w[256], line[128], ram[LINES + 3 * D][128] = { 0 };

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned t = 0; t < 2; t++) {
        for (unsigned k = 0; k < 4; k++) {
            memset(w, 0, sizeof(w));
            for (unsigned c = 0; c < 32; c++) {
                w[c * 8 + c / 4] = (weight[t] >> (2 * k) & 3) << (2 * (c % 4));
            }
            for (int q = 0; q < 4; q++) {
                memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
            }
        }
    }
    add_word(g, NN_RWR, 0x50, 0);
    for (unsigned l = 0; l < LINES; l++) {
        for (unsigned i = 0; i < 128; i++) {
            line[i] = l * 29 + i * 7 + 3;
            for (unsigned k = 0; k < 4; k++) {
                ram[l + k * D][i] = line[i] >> (2 * k) & 3;
            }
        }
        memcpy(add(g, NN_DWR, 0x20)->data, line, 64);
        memcpy(add(g, NN_DWR, 0x20)->data, line + 64, 64);
    }
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 1, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    out = nn_read_on("ingenic-t41", g, 1024);
    for (unsigned i = 0; i < 256; i++) {
        unsigned px = i / 32, col = px % 4 * 32 + i % 32;
        unsigned l = px / 4 * 4;
        int a = 0, b = 0;

        for (unsigned k = 0; k < 4; k++) {
            a |= ram[l + k * D][col] << (2 * k);
            b |= ram[l + 32 + k * D][col] << (2 * k);
        }
        g_assert_cmpint((int32_t)ldl_le_p(&out[4 * i]), ==, 3 * a + 9 * b);
    }
}

/*
 * 4-bit features in the layout Ingenic's personvehiclepetDet runs its
 * 4-bit layers in: two planes 4 lines apart (0x37 = 8, 16-byte vectors),
 * rows a line apart (0x39 = 4), each plane two lines written in turn
 * (plane 0 at lines 0 and 1, plane 1 at 4 and 5). A 4-bit feature keeps
 * two 2-bit slices, 0x37 / 4 = 2 lines apart, so the planes do not meet
 * and a one-tap MAC over both reads back what was written: sums of 3 * a
 * + 9 * b, as a T41NQ runs the sample's layers. Four slices to a byte
 * would put plane 0's top slices on plane 1's lines.
 */
static void test_engine_f_slices_4bit(void)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 0 }, { 0x29, 0 }, { 0x2b, 0 }, { 0x3b, 0x31 },
        { 0x55, 1 }, { 0x44, 3 }, { 0x45, 2 }, { 0x3a, 0 }, { 0x37, 8 },
        { 0x39, 4 }, { 0x3e, 1 }, { 0x3c, 1 }, { 0x58, 0 },
        { 0x59, 0x0801 }, { 0x5a, 1 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    static const uint8_t weight[2] = { 3, 9 };
    static const uint8_t lines[4] = { 0, 1, 4, 5 };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;
    uint8_t w[256], ram[6][64] = { 0 };

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned t = 0; t < 2; t++) {
        for (unsigned k = 0; k < 4; k++) {
            memset(w, 0, sizeof(w));
            for (unsigned c = 0; c < 32; c++) {
                w[c * 8 + c / 4] = (weight[t] >> (2 * k) & 3) << (2 * (c % 4));
            }
            for (int q = 0; q < 4; q++) {
                memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
            }
        }
    }
    for (unsigned n = 0; n < ARRAY_SIZE(lines); n++) {
        unsigned l = lines[n];

        if (n % 2 == 0) {
            add_word(g, NN_RWR, 0x50, l);
        }
        for (unsigned i = 0; i < 64; i++) {
            ram[l][i] = l * 29 + i * 7 + 3;
        }
        memcpy(add(g, NN_DWR, 0x20)->data, ram[l], 64);
    }
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 1, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    out = nn_read_on("ingenic-t41", g, 1024);
    for (unsigned i = 0; i < 256; i++) {
        unsigned px = i / 32, ch = i % 32, row = px / 4;
        unsigned b = px % 4 * 16 + ch / 2, sh = 4 * (ch % 2);
        int a = ram[row][b] >> sh & 0xf, c = ram[row + 4][b] >> sh & 0xf;

        g_assert_cmpint((int32_t)ldl_le_p(&out[4 * i]), ==, 3 * a + 9 * c);
    }
}

/*
 * F lines written in one feature width and read in the other: 8 lines of
 * hashed bytes from line 0 (0x37 = 0x20, rows 0x10 pixels apart), then a
 * one-tap MAC over one plane with identity weights, so each sum is the
 * feature the MAC read. The RAM keeps 2-bit slices of each pixel's
 * channels: 8-bit data read as 4-bit give each channel's low 4 bits, 4-bit
 * data read as 8-bit each channel's 4 bits. The CRCs are a T41NQ's for the
 * same stream (f4probe pack, run after clearing F RAM).
 */
static void nn_cross_width(unsigned wbits, uint32_t crc)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x46, 0 }, { 0x29, 0 }, { 0x2b, 0 }, { 0x44, 3 },
        { 0x45, 2 }, { 0x3a, 0 }, { 0x37, 0x20 }, { 0x39, 0x10 },
        { 0x3e, 1 }, { 0x3c, 0 }, { 0x58, 0 }, { 0x59, 0x0801 },
        { 0x5a, 1 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    uint8_t w[256], line[128];

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x3b, wbits == 8 ? 0x33 : 0x31);
    add_word(g, NN_RWR, 0x55, wbits == 8 ? 2 : 1);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x50, 0);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned k = 0; k < 4; k++) {
        memset(w, 0, sizeof(w));
        for (unsigned c = 0; c < 32 && !k; c++) {
            w[c * 8 + c / 4] = 1 << (2 * (c % 4));
        }
        for (int q = 0; q < 4; q++) {
            memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
        }
    }
    for (unsigned l = 0; l < 8; l++) {
        for (unsigned i = 0; i < 128; i++) {
            line[i] = (uint32_t)(l * 128 + i + 1) * 2654435761u >> 24;
        }
        memcpy(add(g, NN_DWR, 0x20)->data, line, 64);
        if (wbits == 8) {
            memcpy(add(g, NN_DWR, 0x20)->data, line + 64, 64);
        }
    }
    add_word(g, NN_RWR, 0x3b, wbits == 8 ? 0x31 : 0x33);
    add_word(g, NN_RWR, 0x55, wbits == 8 ? 1 : 2);
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_RWR, 0x31, 0);
    add_word(g, NN_MAC, 1, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    nn_run(g, 1024, crc);
}

static void test_engine_f_8w4r(void)
{
    nn_cross_width(8, 0x44109737);
}

static void test_engine_f_4w8r(void)
{
    nn_cross_width(4, 0x35f47e8b);
}

/*
 * A T41NQ's W RAM holds 288 entries (72 KiB) and a write past them wraps
 * to entry 0. 73 groups of 4 entries are written in turn: group g puts
 * (g % 100) + 1 on oc 0 and g / 100 + 1 on oc 1 for input channel 0 (8-bit,
 * msf_mode 2, 0x28 at 2: w = v - 128), 0 elsewhere. Channel 0 of every
 * pixel is 1, so one MAC at W entry 0 sums the weights of the group there:
 * group 72's, 73 and 1, as a T41NQ gives it (group 0's would be 1 and 1).
 */
/*
 * 0x5b bit 0 (venus: stride - 1) puts a WFCW program's slots in pairs, on
 * lines L and L + 1, the program stepping once a pair. Marker pixel n holds
 * n / 32 + 1 in channel n % 32 and the weights are the identity, so a MAC's
 * 8 output pixels each name the pixel they read (-1: none). The expected
 * reads are a T41NQ's.
 */
static NnProg *nn_pairs_start(unsigned r5b, const uint16_t *prog,
                              unsigned nprog, unsigned pitch)
{
    static const uint16_t regs[][2] = {
        { 0x28, 2 }, { 0x3b, 0x33 }, { 0x46, 0 }, { 0x55, 2 }, { 0x38, 0x12 },
        { 0x3f, 0xff }, { 0x2f, 0 }, { 0x2e, 0x7ff }, { 0x2c, 0x7ff },
        { 0x3e, 1 }, { 0x3c, 0 }, { 0x3a, 0 }, { 0x37, 0x10 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    NnProg *g = g_new0(NnProg, 1);
    uint8_t w[256];

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x39, pitch);
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned k = 0; k < 4; k++) {
        memset(w, 0, sizeof(w));
        if (!k) {
            for (unsigned c = 0; c < 32; c++) {
                w[c * 8 + c / 4] = 1 << (2 * (c % 4));
            }
        }
        for (int q = 0; q < 4; q++) {
            memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
        }
    }
    add_word(g, NN_RWR, 0x5b, r5b);
    add_word(g, NN_RWR, 0x45, 2);
    add_word(g, NN_RWR, 0x58, 0);
    for (unsigned i = 0; i < nprog; i++) {
        add_word(g, NN_RWR, 0x59, prog[i]);
    }
    add_word(g, NN_RWR, 0x5a, nprog);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x50, 0);
    return g;
}

/* two pixels of marker data, as one NNDWR 0x20 record, from pixel n */
static void nn_marker(NnProg *g, unsigned n)
{
    NnRec *r = add(g, NN_DWR, 0x20);

    for (unsigned i = 0; i < 2; i++) {
        r->data[32 * i + (n + i) % 32] = (n + i) / 32 + 1;
    }
}

static void nn_pairs_read(NnProg *g, unsigned word)
{
    add_word(g, NN_RWR, 0x29, 0);
    add_word(g, NN_RWR, 0x2b, 0);
    add_word(g, NN_RWR, 0x31, 0);
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 0, word);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
}

static void nn_pairs_check(NnProg *g, const int8_t (*want)[8], unsigned macs)
{
    g_autofree uint8_t *out = nn_read_on("ingenic-t41", g, macs * 1024);

    for (unsigned mac = 0; mac < macs; mac++) {
        for (unsigned p = 0; p < 8; p++) {
            for (unsigned ch = 0; ch < 32; ch++) {
                int v = ldl_le_p(&out[mac * 1024 + p * 128 + ch * 4]);

                g_assert_cmpint(v, ==, want[mac][p] == (int)ch ? 1 : 0);
            }
        }
    }
    g_free(g);
}

/* tiles of 8 records, each read by two MACs 4 lines apart */
static void nn_pairs(unsigned r5b, const uint16_t *prog, unsigned nprog,
                     const int8_t (*want)[8])
{
    NnProg *g = nn_pairs_start(r5b, prog, nprog, 8);

    for (unsigned t = 0; t < 2; t++) {
        for (unsigned i = 0; i < 8; i++) {
            nn_marker(g, t * 16 + i * 2);
        }
        for (unsigned m = 0; m < 2; m++) {
            nn_pairs_read(g, t * 64 + 4 * m);
        }
    }
    nn_pairs_check(g, want, 4);
}

static void test_engine_f_pairs(void)
{
    static const uint16_t two[] = { 0x802, 0x80e }, one[] = { 0x801 };
    static const int8_t paired[4][8] = {
        { 0, 1, 2, 3, 8, 9, 10, 11 }, { 4, 5, 6, 7, 12, 13, 14, 15 },
        { 16, 17, 18, 19, 24, 25, 26, 27 }, { 20, 21, 22, 23, 28, 29, 30, 31 },
    }, plain[4][8] = {
        { 0, 1, 2, 3, 4, 5, 6, 7 }, { -1, -1, -1, -1, -1, -1, -1, -1 },
        { 8, 9, 10, 11, 12, 13, 14, 15 }, { -1, -1, -1, -1, -1, -1, -1, -1 },
    }, overlap[4][8] = {
        { 0, 1, 2, 3, 12, 13, 14, 15 }, { 8, 9, 10, 11, -1, -1, -1, -1 },
        { -1, -1, -1, -1, -1, -1, -1, -1 }, { -1, -1, -1, -1, -1, -1, -1, -1 },
    };

    nn_pairs(1, two, 2, paired);
    nn_pairs(0, two, 2, plain);
    nn_pairs(1, one, 1, overlap);
}

/*
 * Writing 0x50 moves the line, not the program: its position and a pair's
 * second slot carry on. Three slots, 0x50 = 64, then three more (a T41NQ's).
 */
static void test_engine_f_line_keeps_program(void)
{
    static const uint16_t two[] = { 0x802, 0x80e };
    static const int8_t want[4][8] = {
        { 0, 1, 2, 3, 4, 5, 6, 7 }, { 8, 9, 10, 11, -1, -1, -1, -1 },
        { -1, -1, -1, -1, 12, 13, 14, 15 }, { 16, 17, 18, 19, 20, 21, 22, 23 },
    };
    NnProg *g = nn_pairs_start(1, two, 2, 4);

    for (unsigned i = 0; i < 6; i++) {
        nn_marker(g, i * 2);
    }
    add_word(g, NN_RWR, 0x50, 64);
    for (unsigned i = 6; i < 12; i++) {
        nn_marker(g, i * 2);
    }
    nn_pairs_read(g, 0);
    nn_pairs_read(g, 8);
    nn_pairs_read(g, 256);
    nn_pairs_read(g, 312);
    nn_pairs_check(g, want, 4);
}

/*
 * A port's 8 WFCW words and its length: the lines a T41LQ writes with them.
 * The whole of a line carries its number in turn + 1 in base 4 in channels
 * 0-3, which keeps it in one F slice; the reads look for it where silicon
 * has it.
 */
static NnProg *nn_wfcw_start(const uint16_t *prog)
{
    NnProg *g = nn_pairs_start(0, prog, 16, 4);

    add_word(g, NN_RWR, 0x37, 0x1fc);
    return g;
}

static void nn_wfcw_go(NnProg *g, unsigned len)
{
    add_word(g, NN_RWR, 0x5a, len);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x50, 0);
    add_word(g, NN_RWR, 0x51, 0);
}

/* halves @first to @end of the lines, a NNDWR each */
static void nn_wfcw_halves(NnProg *g, unsigned port, unsigned first,
                           unsigned end)
{
    for (unsigned i = first; i < end; i++) {
        NnRec *r = add(g, NN_DWR, 0x20 + port);

        for (unsigned ch = 0; ch < 4; ch++) {
            r->data[ch] = r->data[32 + ch] = (i / 2 + 1) >> (2 * ch) & 3;
        }
    }
}

static void nn_wfcw_lines(NnProg *g, unsigned port, unsigned first, unsigned n)
{
    nn_wfcw_halves(g, port, 2 * first, 2 * (first + n));
}

static void nn_wfcw_reads(NnProg *g, const uint16_t *want, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        add_word(g, NN_RWR, 0x29, 0);
        add_word(g, NN_RWR, 0x2b, 0);
        add_word(g, NN_RWR, 0x30, 0);
        add_word(g, NN_MAC, 0, want[i] * 4);
        add(g, NN_CMD, 0x83);
        add(g, NN_DRD, 0);
    }
}

static void nn_wfcw_ids(const uint8_t *out, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        unsigned id = 0;

        for (unsigned ch = 0; ch < 4; ch++) {
            id |= (ldl_le_p(&out[i * 64 + ch * 4]) & 3) << (2 * ch);
        }
        g_assert_cmpuint(id, ==, i + 1);
    }
}

static void nn_wfcw_check(NnProg *g, const uint16_t *want, unsigned n)
{
    g_autofree uint8_t *out = NULL;

    nn_wfcw_reads(g, want, n);
    out = nn_read_on("ingenic-t41", g, n * 64);
    nn_wfcw_ids(out, n);
    g_free(g);
}

/* 0x5a = 0 runs all 8 words of the port's own (issue 63), 7 all but the last */
static void test_engine_f_wfcw_len0(void)
{
    static const uint16_t p0[] = {
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x880,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t p1[] = {
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x880,
    };
    static const uint16_t last[] = {
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x1003,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t all8[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 57, 89, 153, 217, 281, 409, 410, 412,
    };
    static const uint16_t all8_last[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 57, 89, 153, 217, 281, 284, 287, 288,
    };
    static const uint16_t seven[] = {
        13, 17, 25, 41, 57, 89, 153, 217, 281, 282, 284, 286, 290,
    };
    static const uint16_t *const len0[] = { p0, last };
    static const uint16_t *const want[] = { all8, all8_last };
    NnProg *g;

    for (unsigned i = 0; i < 2; i++) {
        g = nn_wfcw_start(len0[i]);
        nn_wfcw_go(g, 0);
        nn_wfcw_lines(g, 0, 0, 17);
        nn_wfcw_check(g, want[i], 17);
    }
    g = nn_wfcw_start(p1);
    nn_wfcw_go(g, 0x01);
    nn_wfcw_lines(g, 1, 0, 17);
    nn_wfcw_check(g, all8, 17);

    /* 5 lines with no mark first: one of them is covered later on */
    g = nn_wfcw_start(p0);
    nn_wfcw_go(g, 0x07);
    for (unsigned i = 0; i < 10; i++) {
        add(g, NN_DWR, 0x20);
    }
    nn_wfcw_lines(g, 0, 0, 13);
    nn_wfcw_check(g, seven, 13);
}

/* a loop's end of 0 is 8 too, and an inner loop drops the outer one */
static void test_engine_f_wfcw_loops(void)
{
    static const uint16_t end0[] = {
        0x801, 0x7802, 0x1002, 0x1804, 0x808, 0x810, 0x820, 0x840,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t nested[] = {
        0x801, 0x7f01, 0x1002, 0x7e02, 0x808, 0x810, 0x820, 0x840,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t end0_lines[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 73, 137, 139, 141, 145, 149, 153, 161,
        177, 209, 273, 275, 277, 281, 285, 289, 297, 313, 345, 409, 410,
    };
    static const uint16_t nested_lines[] = {
        0, 1, 3, 5, 13, 29, 37, 53, 61, 77, 109, 173, 174, 176, 178, 186,
    };
    NnProg *g = nn_wfcw_start(end0);

    nn_wfcw_go(g, 0);
    nn_wfcw_lines(g, 0, 0, 30);
    nn_wfcw_check(g, end0_lines, 30);

    g = nn_wfcw_start(nested);
    nn_wfcw_go(g, 0);
    nn_wfcw_lines(g, 0, 0, 16);
    nn_wfcw_check(g, nested_lines, 16);
}

/*
 * What holds both ports on one step: a word written with no NNCMD 0x60 after
 * it, or a program of jumps on either port. NNCMD 0 makes jumps of 0 into
 * counts of 1, which don't.
 */
static void test_engine_f_wfcw_stuck(void)
{
    static const uint16_t steps[] = {
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x880,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t jumps1[] = {
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x880,
        0, 0, 0, 0, 0, 0, 0, 0,
    };
    static const uint16_t rewritten[] = { 0, 1, 3, 5, 9, 13, 17, 21 };
    static const uint16_t ones[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    static const uint16_t counts1[] = { 0, 1, 3, 7, 15, 31, 63, 127, 255, 256 };
    NnProg *g = nn_wfcw_start(steps);

    nn_wfcw_go(g, 0);
    nn_wfcw_lines(g, 0, 0, 4);
    add_word(g, NN_RWR, 0x58, 0);
    add_word(g, NN_RWR, 0x59, 0x801);
    nn_wfcw_lines(g, 0, 4, 4);
    nn_wfcw_check(g, rewritten, 8);

    g = nn_wfcw_start(jumps1);
    nn_wfcw_go(g, 0);
    nn_wfcw_lines(g, 0, 0, 10);
    nn_wfcw_check(g, ones, 10);

    g = nn_wfcw_start(jumps1);
    add(g, NN_CMD, 0);
    add_word(g, NN_RWR, 0x28, 2);
    add_word(g, NN_RWR, 0x3b, 0x33);
    add_word(g, NN_RWR, 0x55, 2);
    add_word(g, NN_RWR, 0x3e, 1);
    add_word(g, NN_RWR, 0x39, 4);
    add_word(g, NN_RWR, 0x37, 0x1fc);
    nn_wfcw_go(g, 0);
    nn_wfcw_lines(g, 0, 0, 10);
    nn_wfcw_check(g, counts1, 10);
}

/*
 * Make a saved state's ingenic-nna section one of version 4 or 5. Version 6
 * added port_limit and the 128 bytes a write waits for; version 4 had
 * port_slot (the slots since NNCMD 0x60) where later ones have a sequencer.
 */
static void nn_state_to(unsigned version, const char *path, uint32_t slot)
{
    static const char id[] = "\x0bingenic-nna";
    g_autofree gchar *file = NULL;
    gsize len;
    char *v, *end;
    /* window, nndma, reg, wfcw, 5 pointers, port_line, port_half */
    const size_t before = 64 * KiB + 8 * 4 + 0x80 * 4 + 32 + 5 * 4 + 8 + 8;
    const size_t seq = 5 * 8;       /* port_pc to loop_left */
    const size_t pair = 8 + 3 + 4 + 8 + 64;

    g_assert(g_file_get_contents(path, &file, &len, NULL));
    file = g_realloc(file, len + 8);
    end = file + len;
    for (v = file; memcmp(v, id, strlen(id)); v++) {
        g_assert(v + strlen(id) + 8 + before + 8 + seq + 2 + pair < end);
    }
    v += strlen(id) + 4;
    g_assert_cmpuint(ldl_be_p(v), ==, 6);
    stl_be_p(v, version);
    v += 4 + before;
    if (version == 4) {
        /* port_slot, port_phase, then what follows the pair */
        memmove(v + 16, v + 8 + seq + 2 + pair,
                end - (v + 8 + seq + 2 + pair));
        memmove(v + 8, v, 8);
        stl_be_p(v, slot);
        stl_be_p(v + 4, 0);
        len = len + 8 - seq - 2 - pair;
    } else {
        /* port_phase, port_first, port_odd and port_invert, the sequencer */
        memmove(v + 8 + 6 + seq + 2, v + 8 + seq + 2 + pair,
                end - (v + 8 + seq + 2 + pair));
        memmove(v + 8 + 6, v + 8, seq + 2);
        memset(v + 8, 0, 6);
        len = len + 6 - pair;
    }
    g_assert(g_file_set_contents(path, file, len, NULL));
}

static void nn_wait_status(QTestState *qts, const char *cmd, const char *want)
{
    for (int i = 0; i < 6000; i++) {
        QDict *rsp = qtest_qmp(qts, "{ 'execute': %s }", cmd);
        const char *st = qdict_get_try_str(qdict_get_qdict(rsp, "return"),
                                           "status");
        bool done = st && !strcmp(st, want);

        g_assert(!st || strcmp(st, "failed"));
        qobject_unref(rsp);
        if (done) {
            return;
        }
        g_usleep(10 * 1000);
    }
    g_assert_not_reached();
}

/*
 * Stop after @first NNDWRs of @n lines, save, load as a state of @version (4:
 * at @slot) and go on
 */
static void nn_wfcw_saved(const uint16_t *prog, unsigned len, unsigned version,
                          unsigned slot, const uint16_t *want, unsigned first,
                          unsigned n)
{
    g_autofree char *path = g_strdup_printf("%s/ingenic-nna-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree uint8_t *out = g_malloc(n * 64);
    g_autofree NnProg *g = nn_wfcw_start(prog);
    g_autofree char *image = NULL;
    QTestState *src, *dst;

    nn_wfcw_go(g, len);
    nn_wfcw_halves(g, 0, 0, first);
    add(g, NN_WAIT, 0);
    nn_wfcw_halves(g, 0, first, 2 * n);
    nn_wfcw_reads(g, want, n);
    image = nn_image(g);

    src = qtest_initf("-machine ingenic-t41 -m 128 -kernel %s -accel tcg",
                      image);
    nn_wait_for(src, 0x600e);
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    nn_wait_status(src, "query-migrate", "completed");
    qtest_quit(src);
    if (version < 6) {
        nn_state_to(version, path, slot);
    }

    dst = qtest_initf("-machine ingenic-t41 -m 128 -kernel %s -accel tcg "
                      "-incoming %s", image, uri);
    nn_wait_status(dst, "query-migrate", "completed");
    qtest_writel(dst, PROG_GO, 1);
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    nn_wait_for(dst, 0x600d);
    qtest_memread(dst, PROG_OUT, out, n * 64);
    nn_wfcw_ids(out, n);
    qtest_quit(dst);
    unlink(path);
    unlink(image);
}

static void test_engine_f_wfcw_vmstate(void)
{
    static const uint16_t steps[] = {
        0x801, 0x1002, 0x1804, 0x808, 0x1010, 0x820, 0x1840, 0x880,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t loop[] = {
        0x801, 0x7f02, 0x1002, 0x1804, 0x808, 0x810, 0x820, 0x840,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint16_t steps7[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 57, 89, 153, 217, 281, 282, 284, 286,
    };
    static const uint16_t steps8[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 57, 89, 153, 217, 281, 409, 410, 412,
    };
    static const uint16_t loop7[] = {
        0, 1, 3, 5, 9, 13, 17, 25, 41, 73, 75, 77, 81, 85, 89, 97, 113, 145,
        147, 149, 153, 157, 161, 169, 185, 217, 218, 220, 222, 226,
    };
    /* version 4 has no place in 8 words: word 0 again after 5 lines */
    static const uint16_t again8[] = { 0, 1, 3, 5, 9, 13, 14, 16, 18, 22 };

    nn_wfcw_saved(steps, 0, 6, 0, steps8, 22, 17);
    nn_wfcw_saved(steps, 0, 6, 0, steps8, 23, 17);
    nn_wfcw_saved(loop, 7, 6, 0, loop7, 24, 30);
    nn_wfcw_saved(steps, 0, 5, 0, steps8, 22, 17);
    nn_wfcw_saved(loop, 7, 5, 0, loop7, 24, 30);
    nn_wfcw_saved(steps, 7, 4, 11, steps7, 22, 17);
    /* the same place, 5 passes of 13 slots on */
    nn_wfcw_saved(steps, 7, 4, 11 + 5 * 13, steps7, 22, 17);
    nn_wfcw_saved(loop, 7, 4, 12, loop7, 24, 30);
    nn_wfcw_saved(steps, 0, 4, 5, again8, 10, 10);
}

/* bit 10 of a word inverts the top bit of the values written with it */
static void test_engine_f_wfcw_invert(void)
{
    static const uint16_t prog[] = {
        0xc01, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint8_t want[3] = { 0x91, 0x11, 0x91 };
    g_autofree NnProg *g = nn_wfcw_start(prog);
    g_autofree uint8_t *out = NULL;

    nn_wfcw_go(g, 2);
    for (unsigned i = 0; i < 6; i++) {
        memset(add(g, NN_DWR, 0x20)->data, 0x11, 64);
    }
    add_word(g, NN_RWR, 0x29, 0);
    add_word(g, NN_RWR, 0x2b, 0);
    for (unsigned i = 0; i < 3; i++) {
        add_word(g, NN_RWR, 0x30, 0);
        add_word(g, NN_MAC, 0, i * 4);
        add(g, NN_CMD, 0x83);
        add(g, NN_DRD, 0);
    }
    out = nn_read_on("ingenic-t41", g, 3 * 64);
    for (unsigned i = 0; i < 3; i++) {
        g_assert_cmphex(ldl_le_p(&out[i * 64]), ==, want[i]);
    }
}

/*
 * Issue 23: with 0x5a = 0 the words an earlier program left run, and one of
 * them, for the last of 4 lines, has bit 10. Plane 1's second row then reads
 * with its top bits inverted, here 5 + 9 * (37 ^ 0x80), as a T41LQ has it.
 */
static void test_engine_f_wfcw_leftover(void)
{
    static const uint16_t prog[] = {
        0x801, 0x801, 0x801, 0xc01, 0x801, 0x801, 0x801, 0x801,
        0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };
    static const uint8_t line[4] = { 0, 4, 32, 36 }, data[4] = { 5, 5, 37, 37 };
    g_autofree NnProg *g = nn_wfcw_start(prog);
    g_autofree uint8_t *out = NULL;

    /* W entry 4: the second plane's weights, 9 */
    add_word(g, NN_RWR, 0x5c, 4);
    for (unsigned k = 0; k < 2; k++) {
        NnRec *r = add(g, NN_DWR, 0x00);

        for (unsigned c = 0; c < 8; c++) {
            r->data[c * 8 + c / 4] = (9 >> (2 * k) & 3) << (2 * (c % 4));
        }
        add(g, NN_DWR, 0x07);
    }
    add_word(g, NN_RWR, 0x37, 0x20);
    add_word(g, NN_RWR, 0x39, 0x10);
    add_word(g, NN_RWR, 0x3c, 1);
    nn_wfcw_go(g, 0);
    for (unsigned i = 0; i < 4; i++) {
        add_word(g, NN_RWR, 0x50, line[i]);
        memset(add(g, NN_DWR, 0x20)->data, data[i], 64);
        memset(add(g, NN_DWR, 0x20)->data, data[i], 64);
    }
    nn_pairs_read(g, 0);
    out = nn_read_on("ingenic-t41", g, 1024);
    for (unsigned p = 0; p < 8; p++) {
        g_assert_cmpint(ldl_le_p(&out[p * 128]), ==,
                        5 + 9 * (p < 4 ? 37 : 37 ^ 0x80));
    }
}

/* every F line, 2 bits a channel, two lines to a NNDWR, zero or as @word */
static void nn_f_fill(NnProg *g, uint32_t (*word)(unsigned px))
{
    add_word(g, NN_RWR, 0x3b, 0);
    add_word(g, NN_RWR, 0x55, 0);
    add_word(g, NN_RWR, 0x5b, 0);
    add_word(g, NN_RWR, 0x58, 0);
    add_word(g, NN_RWR, 0x59, 0x801);
    add_word(g, NN_RWR, 0x5a, 1);
    add(g, NN_CMD, 0x60);
    add_word(g, NN_RWR, 0x50, 0);
    for (unsigned px = 0; px < 4096; px += 8) {
        NnRec *r = add(g, NN_DWR, 0x20);

        for (unsigned i = 0; word && i < 8; i++) {
            stl_le_p(&r->data[8 * i], word(px + i));
        }
    }
}

/* 8 pixels' channels, 2 bits each */
static void nn_f_cells(NnProg *g, unsigned word)
{
    add_word(g, NN_RWR, 0x30, 150);
    add_word(g, NN_MAC, 0, word);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
}

/* a pixel's number, bit 13 set, in channels 0-6 */
static uint32_t nn_f_number(unsigned px)
{
    return px | 1 << 13;
}

/* channel c's weight 1 for output c: W entry @entry */
static void nn_w_identity(NnProg *g, unsigned entry)
{
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };

    add_word(g, NN_RWR, 0x5c, entry);
    for (unsigned q = 0; q < 4; q++) {
        NnRec *r = add(g, NN_DWR, quarter[q]);

        for (unsigned c = 8 * q; c < 8 * q + 8; c++) {
            r->data[c % 8 * 8 + c / 4] = 1 << (2 * (c % 4));
        }
    }
}

/*
 * Where a MAC reads F, on layouts taken from 1000 random ones a T41LQ ran:
 * each F cell holds 2 bits of its pixel's number, so a sum's bits 2k and
 * 2k + 1 spell the pixel that slice k was read from. Only the last W group
 * has weights, its last tap in the last plane. Plane k is 0x37 * ifbit / 2 *
 * k pixels on, slice k 0x37 * k, whatever 0x55 says.
 */
static void test_engine_f_reads(void)
{
    static const struct {
        uint8_t r3b, r55, imm, planes, r3a, r38;
        uint16_t r37, r39, taps, r29, r2b, word;
        uint16_t want[8];
    } t[] = {
        /* 2-bit features */
        { 0, 0, 1, 5, 0x10, 0x12, 0xa8, 0x1c, 0x20, 0xfff, 0xfff, 3396,
          { 170, 171, 172, 173, 226, 227, 228, 229 } },
        { 0, 2, 1, 1, 0, 0x12, 0x180, 0x20, 0x1ff, 0xfff, 5, 3108,
          { 3558, 3559, 3560, 3561, 3590, 3591, 3592, 3593 } },
        { 0, 1, 3, 3, 0x11, 0x12, 0x40, 0x14, 0x10c, 0, 0, 1908,
          { 2142, 2144, 2146, 2148, 2182, 2184, 2186, 2188 } },
        /* 4-bit */
        { 1, 1, 1, 4, 0x11, 0x13, 0xa0, 8, 0x20, 6, 1, 2800,
          { 4090, 4092, 4094, 0, 10, 12, 14, 16 } },
        { 1, 2, 1, 2, 0, 0, 0x1b8, 0x10, 0x20, 0, 0, 0,
          { 1778, 1779, 1780, 1781, 1782, 1783, 1784, 1785 } },
        { 1, 3, 0, 2, 0, 0x13, 0x40, 4, 0x102, 0xfff, 0, 2464,
          { 2730, 2731, 2732, 2733, 2734, 2735, 2736, 2737 } },
        /* 8-bit */
        { 3, 2, 1, 3, 0x11, 1, 0x1f8, 0x20, 0x1ff, 0xfff, 0xfff, 13024,
          { 2754, 2756, 2758, 2760, 2762, 2764, 2766, 2768 } },
        { 3, 0, 0, 4, 0x11, 0x12, 0x130, 8, 0x40, 0xfff, 1, 324,
          { 1108, 1110, 1112, 1114, 1124, 1126, 1128, 1130 } },
    };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;

    add(g, NN_CMD, 0);
    nn_w_identity(g, 150);
    nn_f_fill(g, nn_f_number);
    for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
        unsigned last = ctpop16(t[i].taps) * (t[i].planes + 1) - 1;

        add(g, NN_CMD, 0);
        add_word(g, NN_RWR, 0x3b, t[i].r3b);
        add_word(g, NN_RWR, 0x55, t[i].r55);
        add_word(g, NN_RWR, t[i].imm & 2 ? 0x3d : 0x3c, t[i].planes);
        add_word(g, NN_RWR, 0x3a, t[i].r3a);
        add_word(g, NN_RWR, 0x38, t[i].r38);
        add_word(g, NN_RWR, 0x37, t[i].r37);
        add_word(g, NN_RWR, 0x39, t[i].r39);
        add_word(g, NN_RWR, 0x3e, t[i].taps);
        add_word(g, NN_RWR, 0x29, t[i].r29);
        add_word(g, NN_RWR, 0x2b, t[i].r2b);
        add_word(g, NN_RWR, 0x30, 150 - last);
        add_word(g, NN_MAC, t[i].imm, t[i].word);
        add(g, NN_CMD, 0x83);
        for (unsigned p = 0; p < 8; p++) {
            add(g, NN_DRD, 2 * p);
        }
    }
    out = nn_read_on("ingenic-t41", g, ARRAY_SIZE(t) * 512);
    for (unsigned i = 0; i < ARRAY_SIZE(t) * 8; i++) {
        for (unsigned k = 0; k <= t[i / 8].r3b; k++) {
            unsigned px = 0;

            for (unsigned c = 0; c < 7; c++) {
                px |= (ldl_le_p(&out[i * 64 + c * 4]) >> (2 * k) & 3) <<
                      (2 * c);
            }
            g_assert_cmpuint(px, ==, 1 << 13 |
                             (t[i / 8].want[i % 8] + k * t[i / 8].r37) % 4096);
        }
    }
}

/*
 * How F writes land, by 0x55 (the width of a channel in the data), 0x5b (the
 * lines to a step), ifbit and the ports: random data, then the 2-bit cells of
 * 32 pixels from each of two places. In "seq" 0 and 1 are NNDWRs to a port,
 * L is 0x50 = 40, M 0x51 = 60, C NNCMD 0x60 and W a word written again. The
 * CRCs are a T41LQ's.
 */
static void test_engine_f_writes(void)
{
    static const struct {
        uint8_t r3b, r55, r5b, r37;
        const char *seq;
        uint16_t word[2];
        uint32_t crc;
    } t[] = {
        /* the ports share a pair, which goes where the first one's port is */
        { 3, 2, 0, 0x20, "LM01011100", { 160, 240 }, 0xf97bf3b4 },
        /* 0x50 and NNCMD 0x60 inside a pair are for the next one */
        { 3, 2, 0, 0x20, "0L000C0M11", { 0, 160 }, 0x1eb7854e },
        /* 4-bit data: two lines to a pair, and a jump stops the ports */
        { 1, 1, 0, 0x20, "LM0101110000", { 160, 240 }, 0x9fcc1a3e },
        { 1, 1, 0, 0x20, "L00W0000M11", { 160, 240 }, 0xacdac2c5 },
        /* 2-bit data: two lines to a NNDWR */
        { 0, 0, 0, 0x20, "LM01001", { 160, 240 }, 0xe35d041c },
        /* 16-bit data: half a line to a pair */
        { 7, 3, 1, 0x20, "LM00110000", { 160, 240 }, 0xdc119206 },
        /* 4 lines to a step, and 8 on 4 lines */
        { 3, 2, 2, 0x20, "L000000000000", { 160, 192 }, 0xb6afcd8b },
        { 1, 1, 3, 0x20, "L000000000000", { 160, 192 }, 0xa28b217d },
        /* 8 bits a feature from 4-bit data, on lines that meet */
        { 3, 1, 0, 4, "L000000", { 160, 192 }, 0x1acdd7df },
    };
    static const uint16_t prog[] = {
        0xc01, 0x1002, 0x3, 0x801, 0x7f01, 0x801, 0x802, 0x801,
        0x801, 0x1402, 0x801, 0x801, 0x801, 0x801, 0x801, 0x801,
    };

    for (unsigned i = 0; i < ARRAY_SIZE(t); i++) {
        g_autofree NnProg *g = g_new0(NnProg, 1);

        g->rng = 0x23232323 + i;
        add(g, NN_CMD, 0);
        nn_w_identity(g, 150);
        nn_f_fill(g, NULL);
        add_word(g, NN_RWR, 0x3b, t[i].r3b);
        add_word(g, NN_RWR, 0x55, t[i].r55);
        add_word(g, NN_RWR, 0x5b, t[i].r5b);
        add_word(g, NN_RWR, 0x37, t[i].r37);
        add_word(g, NN_RWR, 0x58, 0);
        for (unsigned k = 0; k < ARRAY_SIZE(prog); k++) {
            add_word(g, NN_RWR, 0x59, prog[k]);
        }
        add_word(g, NN_RWR, 0x5a, 0x37);
        add(g, NN_CMD, 0x60);
        add_word(g, NN_RWR, 0x51, 0);
        add_word(g, NN_RWR, 0x50, 0);
        for (const char *q = t[i].seq; *q; q++) {
            switch (*q) {
            case 'L':
                add_word(g, NN_RWR, 0x50, 40);
                break;
            case 'M':
                add_word(g, NN_RWR, 0x51, 60);
                break;
            case 'C':
                add(g, NN_CMD, 0x60);
                break;
            case 'W':
                add_word(g, NN_RWR, 0x58, 15);
                add_word(g, NN_RWR, 0x59, 0x802);
                break;
            default:
                add_random(g, NN_DWR, 0x20 + *q - '0');
                break;
            }
        }
        add(g, NN_CMD, 0);
        add_word(g, NN_RWR, 0x3e, 1);
        add_word(g, NN_RWR, 0x38, 2);
        add_word(g, NN_RWR, 0x29, 0);
        add_word(g, NN_RWR, 0x2b, 0);
        for (unsigned m = 0; m < 4; m++) {
            nn_f_cells(g, t[i].word[m / 2] + 8 * (m % 2));
        }
        nn_run(g, 4096, t[i].crc);
    }
}

/*
 * 0x48 and 0x49 order QSUM's output: nibble k names the pixel that place k
 * of the 8 takes. Venus 0.1.2.5 sets 0x5410 and 0x7632 for a layer with
 * 8-bit outputs and no table (the 3x3 convolution before a residual add of
 * its ReLU6 YOLOv5n) and takes the 4 reads as pixels 0-1 of the tile's two
 * rows, then pixels 2-3: with that the network's heads are a T41NQ's byte
 * for byte (issue 76). Marker pixels on lines 0 and 1, identity weights, B
 * 0 and T 1: the channel of 132 in a place names the pixel there.
 */
static void nn_out_order(uint16_t r48, uint16_t r49, const uint8_t *want)
{
    static const uint16_t one[] = { 0x801 };
    NnProg *g = nn_pairs_start(0, one, 1, 4);
    g_autofree uint8_t *out = NULL;
    uint8_t bt[256] = { 0 };

    for (unsigned i = 0; i < 4; i++) {
        nn_marker(g, i * 2);
    }
    for (unsigned i = 0; i < 32; i++) {
        stl_le_p(&bt[128 + 4 * i], 1);
    }
    add_word(g, NN_RWR, 0x5e, 0);
    for (unsigned i = 0; i < 4; i++) {
        memcpy(add(g, NN_DWR, 0x40)->data, &bt[64 * i], 64);
    }
    add_word(g, NN_RWR, 0x43, 0);
    add_word(g, NN_RWR, 0x44, 3);
    add_word(g, NN_RWR, 0x48, r48);
    add_word(g, NN_RWR, 0x49, r49);
    add_word(g, NN_RWR, 0x29, 0);
    add_word(g, NN_RWR, 0x2b, 0);
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_RWR, 0x42, 0);
    add_word(g, NN_MAC, 0, 0);
    add(g, NN_CMD, 0x84);
    add(g, NN_CMD, 0x8b);
    for (unsigned i = 0; i < 4; i++) {
        add(g, NN_DRD, 0x20);
    }
    out = nn_read_on("ingenic-t41", g, 256);
    for (unsigned k = 0; k < 8; k++) {
        for (unsigned ch = 0; ch < 32; ch++) {
            g_assert_cmpuint(out[k * 32 + ch], ==, ch == want[k] ? 132 : 128);
        }
    }
    g_free(g);
}

static void test_engine_out_order(void)
{
    static const uint8_t reset[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    static const uint8_t venus[8] = { 0, 1, 4, 5, 2, 3, 6, 7 };

    nn_out_order(0x3210, 0x7654, reset);
    nn_out_order(0x5410, 0x7632, venus);
}

static void test_engine_w_wrap(void)
{
    static const uint16_t regs[][2] = {
        { 0x3b, 0x33 }, { 0x46, 2 }, { 0x28, 2 }, { 0x55, 2 }, { 0x38, 0x12 },
        { 0x3f, 0xff }, { 0x2f, 0 }, { 0x2e, 0x7ff }, { 0x2c, 0x7ff },
        { 0x3e, 1 }, { 0x3c, 0 }, { 0x3a, 0 }, { 0x39, 4 }, { 0x37, 8 },
    };
    static const uint8_t quarter[4] = { 0x00, 0x02, 0x04, 0x07 };
    enum { GROUPS = 73 };
    g_autofree NnProg *g = g_new0(NnProg, 1);
    g_autofree uint8_t *out = NULL;
    uint8_t w[256], f[64] = { 0 };

    add(g, NN_CMD, 0);
    for (unsigned i = 0; i < ARRAY_SIZE(regs); i++) {
        add_word(g, NN_RWR, regs[i][0], regs[i][1]);
    }
    add_word(g, NN_RWR, 0x5c, 0);
    for (unsigned grp = 0; grp < GROUPS; grp++) {
        unsigned v[2] = { grp % 100 + 1 + 128, grp / 100 + 1 + 128 };

        for (unsigned k = 0; k < 4; k++) {
            /* weight 0 is v = 128: only slice 3 is set (2) */
            memset(w, k == 3 ? 0xaa : 0, sizeof(w));
            for (unsigned o = 0; o < 2; o++) {
                w[o * 8] = (w[o * 8] & ~3) | (v[o] >> (2 * k) & 3);
            }
            for (int q = 0; q < 4; q++) {
                memcpy(add(g, NN_DWR, quarter[q])->data, &w[64 * q], 64);
            }
        }
    }
    add_word(g, NN_RWR, 0x5b, 0);
    add_word(g, NN_RWR, 0x45, 2);
    add_word(g, NN_RWR, 0x58, 0);
    add_word(g, NN_RWR, 0x59, 0x0801);
    add_word(g, NN_RWR, 0x5a, 1);
    add(g, NN_CMD, 0x60);
    f[0] = f[32] = 1;
    add_word(g, NN_RWR, 0x50, 0);
    for (int i = 0; i < 4; i++) {
        memcpy(add(g, NN_DWR, 0x20)->data, f, 64);
    }
    add_word(g, NN_RWR, 0x29, 0);
    add_word(g, NN_RWR, 0x2b, 0);
    add_word(g, NN_RWR, 0x31, 0);
    add_word(g, NN_RWR, 0x30, 0);
    add_word(g, NN_MAC, 1, 0);
    add(g, NN_CMD, 0x83);
    for (unsigned i = 0; i < 16; i++) {
        add(g, NN_DRD, i);
    }
    out = nn_read_on("ingenic-t41", g, 1024);
    g_assert_cmpint((int32_t)ldl_le_p(&out[0]), ==, 73);
    g_assert_cmpint((int32_t)ldl_le_p(&out[4]), ==, 1);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *path = g_strdup_printf("ingenic/nna/nndma/%s",
                                                cases[i].name);

        qtest_add_data_func(path, &cases[i], test_case);
    }
    qtest_add_func("ingenic/nna/nndma/long", test_long);
    qtest_add_func("ingenic/nna/nndma/index-only", test_index_only);
    qtest_add_func("ingenic/nna/t40/desc-bits", test_t40_desc_bits);
    qtest_add_func("ingenic/nna/t40/copy", test_t40_copy);
    qtest_add_func("ingenic/nna/t41-core1-ri", test_t41_core1_ri);
    qtest_add_func("ingenic/nna/engine/1x1", test_engine_1x1);
    qtest_add_func("ingenic/nna/engine/3x3", test_engine_3x3);
    qtest_add_func("ingenic/nna/engine/add", test_engine_add);
    qtest_add_func("ingenic/nna/engine/mac-bit1", test_engine_mac_bit1);
    qtest_add_func("ingenic/nna/engine/msf-pick", test_engine_msf_pick);
    qtest_add_func("ingenic/nna/engine/t40-1x1", test_engine_t40_1x1);
    qtest_add_func("ingenic/nna/engine/t40-3x3", test_engine_t40_3x3);
    qtest_add_func("ingenic/nna/engine/f-slices", test_engine_f_slices);
    qtest_add_func("ingenic/nna/engine/f-slices-4bit",
                   test_engine_f_slices_4bit);
    qtest_add_func("ingenic/nna/engine/f-8w4r", test_engine_f_8w4r);
    qtest_add_func("ingenic/nna/engine/f-4w8r", test_engine_f_4w8r);
    qtest_add_func("ingenic/nna/engine/w-wrap", test_engine_w_wrap);
    qtest_add_func("ingenic/nna/engine/f-pairs", test_engine_f_pairs);
    qtest_add_func("ingenic/nna/engine/f-line-keeps-program",
                   test_engine_f_line_keeps_program);
    qtest_add_func("ingenic/nna/engine/f-wfcw-len0", test_engine_f_wfcw_len0);
    qtest_add_func("ingenic/nna/engine/f-wfcw-loops",
                   test_engine_f_wfcw_loops);
    qtest_add_func("ingenic/nna/engine/f-wfcw-stuck",
                   test_engine_f_wfcw_stuck);
    qtest_add_func("ingenic/nna/engine/f-wfcw-vmstate",
                   test_engine_f_wfcw_vmstate);
    qtest_add_func("ingenic/nna/engine/f-wfcw-invert",
                   test_engine_f_wfcw_invert);
    qtest_add_func("ingenic/nna/engine/f-wfcw-leftover",
                   test_engine_f_wfcw_leftover);
    qtest_add_func("ingenic/nna/engine/f-reads", test_engine_f_reads);
    qtest_add_func("ingenic/nna/engine/f-writes", test_engine_f_writes);
    qtest_add_func("ingenic/nna/engine/out-order", test_engine_out_order);
    return g_test_run();
}
