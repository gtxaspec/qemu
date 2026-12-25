/*
 * QTest of the T32 ISP's stages between its noise reducer and the channels
 *
 * NV12 pictures put in by the raw RDMA behind the reducer and taken by the
 * raw WDMA behind each stage, against what a T32LQ made of the same ones.
 * The pictures are noise and blocks made here; the YSP's are in the data.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define ISP             0x13300000
#define VIC             (ISP + 0x80000)
#define WDMA            (ISP + 0x20000)
#define RDMA            (ISP + 0x21000)
#define CPM_CLKGR0      0x10000020
#define IN              0x01000000
#define OUT             0x01800000
#define W               2560
#define H               1440
#define BYPASS          0x007ffe04      /* every stage passed by */
#define YDNS            (1 << 12)
#define BCSH            (1 << 13)
#define YSP             (1 << 15)

typedef struct T32Stage {
    const char *name;
    unsigned pic;
    struct {
        uint32_t off, val;
    } regs[64];
    const char *y, *uv;
    unsigned corner;            /* 1: the picture's first, 2: its last */
} T32Stage;

typedef struct T32Ysp {
    const char *name;
    struct {
        uint32_t off, val;
    } regs[48];
    const char *in, *out;       /* 36 x 12 and, of these, the middle 32 x 8 */
} T32Ysp;

#include "ingenic-isp-stage-data.inc"

typedef struct T32Reg {
    uint32_t off, val;
} T32Reg;

typedef struct T32Sweep {
    uint32_t stage;             /* YDNS or BCSH */
    unsigned pic;
    uint32_t y, uv;             /* a T32LQ's CRC32s */
    T32Reg regs[8];
} T32Sweep;

#include "ingenic-isp-stage-sweep.inc"

static uint32_t hash(uint32_t x, uint32_t y, uint32_t seed)
{
    uint32_t h = x * 0x9e3779b1u ^ y * 0x85ebca77u ^ seed * 0xc2b2ae3du;

    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    return h ^ h >> 15;
}

/* Noise of @amp either way, in cells of @cell samples (or pairs), on @p */
static void add(uint8_t *p, bool uv, uint32_t seed, int amp, unsigned cell)
{
    p += uv ? W * H : 0;
    for (unsigned y = 0; y < (uv ? H / 2 : H); y++) {
        for (unsigned x = 0; x < W; x++, p++) {
            uint32_t h = uv ? hash(x / 2 / cell, y / cell, seed * 2 + x % 2)
                            : hash(x / cell, y / cell, seed);
            int v = *p + (int)(h % (2 * amp + 1)) - amp;

            *p = MIN(MAX(v, 0), 255);
        }
    }
}

static void box(uint8_t *p, unsigned x, unsigned y, unsigned w, unsigned h,
                int v)
{
    for (unsigned j = y; j < y + h; j++) {
        for (unsigned i = x; i < x + w; i++) {
            p[j * W + i] = MIN(MAX(p[j * W + i] + v, 0), 255);
        }
    }
}

static uint8_t *picture(unsigned n)
{
    static const int points[] = { 8, 16, 32, 64, 100, -16, -64 };
    static const int blocks[] = { 8, 16, 32, 64, -32 };
    uint8_t *p = g_malloc(W * H * 3 / 2);

    memset(p, n == 1 ? 120 : n == 2 ? 100 : 128, W * H);
    memset(p + W * H, 128, W * H / 2);
    switch (n) {
    case 0:
        add(p, false, 1, 127, 1);
        add(p, true, 3, 127, 4);
        break;
    case 1:
        add(p, false, 1, 90, 24);
        add(p, false, 2, 15, 1);
        add(p, true, 3, 60, 16);
        add(p, true, 4, 8, 1);
        break;
    default:
        add(p, false, 5, 6, 1);
        add(p, true, 6, 5, 1);
        for (unsigned i = 0; i < ARRAY_SIZE(points); i++) {
            box(p, 644 + 12 * i, 404, 1, 1, points[i]);
        }
        for (unsigned i = 0; i < ARRAY_SIZE(blocks); i++) {
            box(p, 644 + 16 * i, 412, 8, 16, blocks[i]);
            box(p + W * H, 644 + 16 * i, 202, 8, 8, blocks[i]);
        }
        break;
    }
    return p;
}

static QTestState *start_with(const uint8_t *p, unsigned module)
{
    QTestState *qts = qtest_init("-machine ingenic-t32 -device image-sensor,"
                                 "model=sc4336p,bus=i2c0,fps=30");

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, 0x10054000 + 0x0c, 1);        /* DPHY_RSTZ */
    qtest_writel(qts, 0x10054000 + 0x10, 1);        /* CSI2_RESETN */
    qtest_writel(qts, 0x10023000 + 0x0c, 1);
    qtest_writel(qts, 0x10023000 + 0x10, 1);
    qtest_writel(qts, VIC + 0x01c, 2);              /* MIPI */
    qtest_writel(qts, VIC + 0x024, 1);              /* RAW10 */
    qtest_writel(qts, VIC + 0x014, W << 16 | H);
    qtest_bufwrite(qts, IN, p, W * H * 3 / 2);

    qtest_writel(qts, RDMA + 0x64, module);
    qtest_writel(qts, RDMA + 0x54, W);
    qtest_writel(qts, RDMA + 0x58, W);
    qtest_writel(qts, RDMA + 0x48, 5);
    qtest_writel(qts, WDMA + 0x54, 1 << 24 | 4 << 16 | 52);
    qtest_writel(qts, WDMA + 0x60, W << 16 | W);
    qtest_writel(qts, WDMA + 0x58, OUT);
    qtest_writel(qts, WDMA + 0x5c, OUT + W * H);
    qtest_writel(qts, WDMA + 0x64, 1);
    return qts;
}

static QTestState *start(unsigned pic, unsigned module)
{
    g_autofree uint8_t *p = picture(pic);

    return start_with(p, module);
}

static void run(QTestState *qts)
{
    qtest_writel(qts, RDMA + 0x4c, IN);
    qtest_writel(qts, RDMA + 0x50, IN + W * H);
    qtest_clock_step(qts, 18900000);
}

static void check(QTestState *qts, uint32_t addr, const char *want,
                  unsigned rows)
{
    for (unsigned y = 0; y < rows; y++) {
        uint8_t got[32];
        char hex[65];
        g_autofree char *row = g_strndup(want + y * 64, 64);

        qtest_memread(qts, addr + y * W, got, sizeof(got));
        for (unsigned i = 0; i < sizeof(got); i++) {
            sprintf(hex + 2 * i, "%02x", got[i]);
        }
        g_assert_cmpstr(hex, ==, row);
    }
}

static void test_stage(const void *data)
{
    static const uint32_t at[3][2] = {
        { 420 * W + 640, 204 * W + 640 }, { 0, 0 },
        { (H - 7) * W - 32, (H / 2 - 3) * W - 32 },
    };
    const T32Stage *t = data;
    QTestState *qts = start(t->pic, 38);

    qtest_writel(qts, ISP + 0x40,
                 BYPASS & ~(g_str_has_prefix(t->name, "ydns") ? YDNS : BCSH));
    for (unsigned i = 0; i < ARRAY_SIZE(t->regs) && t->regs[i].off; i++) {
        qtest_writel(qts, ISP + t->regs[i].off, t->regs[i].val);
    }
    run(qts);
    check(qts, OUT + at[t->corner][0], t->y, 8);
    check(qts, OUT + W * H + at[t->corner][1], t->uv, 4);
    qtest_quit(qts);
}

/* The YSP on a patch of its own in flat grey */
static void test_ysp(const void *data)
{
    const T32Ysp *t = data;
    g_autofree uint8_t *p = g_malloc(W * H * 3 / 2), *got = NULL;
    const uint32_t at = 420 * W + 640;
    QTestState *qts;

    memset(p, 128, W * H * 3 / 2);
    for (unsigned i = 0; i < 36 * 12; i++) {
        p[at - 2 * W - 2 + i / 36 * W + i % 36] =
            g_ascii_xdigit_value(t->in[2 * i]) << 4 |
            g_ascii_xdigit_value(t->in[2 * i + 1]);
    }
    qts = start_with(p, 38);
    for (unsigned i = 0; i < ARRAY_SIZE(t32_ysp_regs); i++) {
        qtest_writel(qts, ISP + 0x11040 + i * 4, t32_ysp_regs[i]);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t->regs) && t->regs[i].off; i++) {
        qtest_writel(qts, ISP + t->regs[i].off, t->regs[i].val);
    }
    qtest_writel(qts, ISP + 0x40, BYPASS & ~YSP);
    run(qts);
    check(qts, OUT + at, t->out, 8);
    /* nothing to do in the flat, and none of the chroma's business */
    got = g_malloc(W * H * 3 / 2);
    qtest_bufread(qts, OUT, got, W * H * 3 / 2);
    g_assert(!memcmp(got, p, 400 * W));
    g_assert(!memcmp(got + 440 * W, p + 440 * W, W * H * 3 / 2 - 440 * W));

    /* a setting that isn't modelled: the picture as it is */
    qtest_writel(qts, ISP + 0x11098, 0x00000400);
    run(qts);
    qtest_bufread(qts, OUT, got, W * H * 3 / 2);
    g_assert(!memcmp(got, p, W * H * 3 / 2));
    qtest_quit(qts);
}

/* Passed by, the picture comes out as it went in; so behind the stage */
static void test_bypass(void)
{
    g_autofree uint8_t *p = picture(1), *got = g_malloc(W * H * 3 / 2);
    QTestState *qts = start(1, 38);

    qtest_writel(qts, ISP + 0xe050, 0x11);
    qtest_writel(qts, ISP + 0xe068, 0xff000000);
    qtest_writel(qts, ISP + 0x40, BYPASS);
    run(qts);
    qtest_bufread(qts, OUT, got, W * H * 3 / 2);
    g_assert(!memcmp(p, got, W * H * 3 / 2));

    qtest_writel(qts, ISP + 0x40, BYPASS & ~YDNS);
    run(qts);
    qtest_bufread(qts, OUT, got, W * H * 3 / 2);
    g_assert(memcmp(p, got, W * H));
    g_assert(!memcmp(p + W * H, got + W * H, W * H / 2));

    qtest_writel(qts, RDMA + 0x64, 49);
    run(qts);
    qtest_bufread(qts, OUT, got, W * H * 3 / 2);
    g_assert(!memcmp(p, got, W * H * 3 / 2));

    /* at the module it goes in at the WDMA takes nothing */
    qtest_memset(qts, OUT, 0xa5, 64);
    qtest_writel(qts, WDMA + 0x54, 1 << 24 | 4 << 16 | 49);
    run(qts);
    g_assert_cmphex(qtest_readl(qts, OUT), ==, 0xa5a5a5a5);
    qtest_quit(qts);
}

static uint32_t window_crc(QTestState *qts, uint32_t addr, unsigned w,
                           unsigned h)
{
    uint32_t crc = ~0u;

    for (unsigned y = 0; y < h; y++) {
        uint8_t row[128];

        qtest_memread(qts, addr + y * W, row, w);
        for (unsigned x = 0; x < w; x++) {
            crc ^= row[x];
            for (unsigned k = 0; k < 8; k++) {
                crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
            }
        }
    }
    return ~crc;
}

/* Every setting the part was given on picture @data, each from the defaults */
static void test_sweep(const void *data)
{
    unsigned pic = (uintptr_t)data, bad = 0;
    QTestState *qts = start(pic, 38);

    for (unsigned i = 0; i < ARRAY_SIZE(t32_sweep); i++) {
        const T32Sweep *t = &t32_sweep[i];
        bool ydns = t->stage == YDNS;
        const T32Reg *df = ydns ? ydns_defaults : bcsh_defaults;
        unsigned ndf = ydns ? ARRAY_SIZE(ydns_defaults)
                            : ARRAY_SIZE(bcsh_defaults);
        unsigned w = ydns ? 96 : 128;
        uint32_t y, uv;

        if (t->pic != pic) {
            continue;
        }
        qtest_writel(qts, ISP + 0x40, BYPASS & ~t->stage);
        for (unsigned r = 0; r < ndf; r++) {
            qtest_writel(qts, ISP + df[r].off, df[r].val);
        }
        for (unsigned r = 0; r < ARRAY_SIZE(t->regs) && t->regs[r].off; r++) {
            qtest_writel(qts, ISP + t->regs[r].off, t->regs[r].val);
        }
        run(qts);
        y = window_crc(qts, OUT + 400 * W + 640, w, 64);
        uv = window_crc(qts, OUT + W * H + 200 * W + 640, w, ydns ? 16 : 32);
        if (y != t->y || uv != t->uv) {
            g_test_message("setting %u: Y 0x%08x, the part 0x%08x; "
                           "UV 0x%08x, the part 0x%08x", i, y, t->y, uv,
                           t->uv);
            bad++;
        }
    }
    g_assert_cmpuint(bad, ==, 0);
    qtest_quit(qts);
}

static int by_value(const void *a, const void *b)
{
    return *(const uint8_t *)a - *(const uint8_t *)b;
}

/* The reference @r with YDNS's weight 0x80 and no edge spared, into @o */
static void smooth(const uint8_t *r, uint8_t *o, int w, int h)
{
    const uint8_t *c = r + w * h;
    g_autofree uint8_t *v = g_memdup2(c, w * h / 2);
    int along[2];

    for (int i = 0; i < w * h; i++) {
        uint8_t n[9];

        for (int k = 0; k < 9; k++) {
            int x = CLAMP(i % w + k % 3 - 1, 0, w - 1);
            int y = CLAMP(i / w + k / 3 - 1, 0, h - 1);

            n[k] = r[y * w + x];
        }
        qsort(n, 9, 1, by_value);
        o[i] = r[i] + (((n[4] - r[i]) * 0x80 + 128) >> 8);
    }
    for (int i = w; i < w * h / 2; i++) {
        v[i] = (v[i - w] * 0xc0 + c[i] * 0x40 + 128) >> 8;
    }
    for (int i = 0; i < w * h / 2; i++) {
        int *a = &along[i % 2];

        *a = i % w < 2 ? c[i] : (*a * 0xc0 + c[i] * 0x40 + 128) >> 8;
        o[w * h + i] = c[i] + (((((v[i] + *a + 1) >> 1) - c[i]) * 0x80 +
                                128) >> 8);
    }
}

/*
 * A stream's channel takes the noise reducer's reference through the YDNS,
 * which the reference in memory does not show; passed by, or with no weight
 * for the blocks' ages, the reference itself
 */
static void test_scene(void)
{
    enum { SW = 640, SH = 256, REF = 0x02000000, CH = 0x02100000 };
    const uint32_t len = SW * SH * 3 / 2;
    g_autofree uint8_t *ref = g_malloc(len), *got = g_malloc(len);
    g_autofree uint8_t *want = g_malloc(len);
    QTestState *qts = qtest_init("-machine ingenic-t32 -device image-sensor,"
                                 "model=gc4653,bus=i2c0,fps=30,noise=on,"
                                 "object=on");

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, 0x10000090, 0);
    qtest_writel(qts, ISP + 0x80, SW << 16 | SH);
    qtest_writel(qts, ISP + 0xd040, REF);
    qtest_writel(qts, ISP + 0xd044, SW);
    qtest_writel(qts, ISP + 0xd048, REF + SW * SH);
    qtest_writel(qts, ISP + 0xd04c, SW);
    qtest_writel(qts, ISP + 0xd100, 32);
    qtest_writel(qts, ISP + 0xd10c, (SH / 32) << 16 | SW / 32);
    qtest_writel(qts, ISP + 0xe050, 0x11);
    qtest_writel(qts, ISP + 0xe060, 0x12ff);
    qtest_writel(qts, ISP + 0xe070, 0x00c0c001);
    qtest_writel(qts, ISP + 0xf0040, 1);
    qtest_writel(qts, ISP + 0xf0104, SW << 16 | SH);
    qtest_writel(qts, ISP + 0xf0140, SW);
    qtest_writel(qts, ISP + 0xf0160, SW);
    qtest_writel(qts, ISP + 0x80010, 1);
    qtest_clock_step(qts, 1000000000 / 30 * 3 / 2);
    for (unsigned f = 0; f < 3; f++) {
        static const uint32_t at[4] = { 0xe064, 0xe068, 0xe074, 0xe078 };

        for (unsigned i = 0; i < 4; i++) {
            qtest_writel(qts, ISP + at[i], f == 2 ? 0 : 0x80808080);
        }
        qtest_writel(qts, ISP + 0x40, f ? BYPASS & ~YDNS : BYPASS);
        qtest_writel(qts, ISP + 0xf0130, CH);
        qtest_writel(qts, ISP + 0xf0150, CH + SW * SH);
        qtest_clock_step(qts, 1000000000 / 30);
        qtest_memread(qts, REF, ref, len);
        qtest_memread(qts, CH, got, len);
        g_assert_cmphex(qtest_readl(qts, ISP + 0xf0138), ==, CH);
        smooth(ref, want, SW, SH);
        g_assert(memcmp(want, ref, SW * SH));
        g_assert(!memcmp(got, f == 1 ? want : ref, len));
    }
    qtest_quit(qts);
}

/*
 * Eight frames of a stream whose reference is coded, so not in memory; the
 * channel has a buffer for those of @take, each put at @got in turn, through
 * the YDNS as @on has it
 */
static void coded_run(uint32_t take, uint32_t on, uint8_t *got)
{
    enum { SW = 640, SH = 256, AGES = 0x02000000, CH = 0x02100000 };
    const uint32_t len = SW * SH * 3 / 2;
    QTestState *qts = qtest_init("-machine ingenic-t32 -device image-sensor,"
                                 "model=gc4653,bus=i2c0,fps=30,noise=on,"
                                 "object=on");

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, 0x10000090, 0);
    qtest_writel(qts, ISP + 0x40, BYPASS & ~YDNS);
    qtest_writel(qts, ISP + 0x80, SW << 16 | SH);
    qtest_writel(qts, ISP + 0xd050, AGES);
    qtest_writel(qts, ISP + 0xd054, 16);
    qtest_writel(qts, ISP + 0xd100, 32);
    qtest_writel(qts, ISP + 0xd10c, (SH / 32) << 16 | SW / 32);
    /* a weight an age, the gate shut for some samples and not for others */
    qtest_writel(qts, ISP + 0xd144, 4);
    qtest_writel(qts, ISP + 0xd14c, 0xff00);
    qtest_writel(qts, ISP + 0xd150, 0xff00);
    qtest_writel(qts, ISP + 0xd154, 0xa0806020);
    qtest_writel(qts, ISP + 0xd158, 0xd0c8c0b0);
    qtest_writel(qts, ISP + 0xe050, on);
    qtest_writel(qts, ISP + 0xe060, 0x12ff);
    qtest_writel(qts, ISP + 0xe064, 0x80808080);
    qtest_writel(qts, ISP + 0xe068, 0x80808080);
    qtest_writel(qts, ISP + 0xe070, 0x00c0c001);
    qtest_writel(qts, ISP + 0xe074, 0x80808080);
    qtest_writel(qts, ISP + 0xe078, 0x80808080);
    qtest_writel(qts, ISP + 0xf0040, 1);
    qtest_writel(qts, ISP + 0xf0104, SW << 16 | SH);
    qtest_writel(qts, ISP + 0xf0140, SW);
    qtest_writel(qts, ISP + 0xf0160, SW);
    qtest_writel(qts, ISP + 0x80010, 1);
    qtest_clock_step(qts, 1000000000 / 30 * 3 / 2);
    for (unsigned f = 0; f < 8; f++) {
        if (take & (1 << f)) {
            qtest_writel(qts, ISP + 0xf0130, CH);
            qtest_writel(qts, ISP + 0xf0150, CH + SW * SH);
        }
        qtest_clock_step(qts, 1000000000 / 30);
        if (take & (1 << f)) {
            g_assert_cmphex(qtest_readl(qts, ISP + 0xf0138), ==, CH);
            qtest_memread(qts, CH, got, len);
            got += len;
        }
    }
    qtest_quit(qts);
}

/*
 * With a coded reference the noise reducer goes on from its own last output:
 * the pictures are the same whether the frames before were taken or not, and
 * the YDNS works on them and does not get into the next
 */
static void test_coded(void)
{
    enum { SW = 640, SH = 256, LEN = SW * SH * 3 / 2 };
    static const unsigned at[3] = { 3, 4, 7 };
    g_autofree uint8_t *all = g_malloc(8 * LEN), *some = g_malloc(3 * LEN);
    g_autofree uint8_t *want = g_malloc(LEN);

    coded_run(0xff, 0, all);
    g_assert(memcmp(all, all + LEN, SW * SH));
    for (unsigned on = 0; on < 4; on++) {
        coded_run(0x98, (on & 1) | (on & 2) << 3, some);
        for (unsigned i = 0; i < 3; i++) {
            const uint8_t *in = all + at[i] * LEN, *got = some + i * LEN;

            smooth(in, want, SW, SH);
            g_assert(!memcmp(got, on & 1 ? want : in, SW * SH));
            g_assert(!memcmp(got + SW * SH,
                             (on & 2 ? want : in) + SW * SH, SW * SH / 2));
        }
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (!qtest_has_machine("ingenic-t32")) {
        return 0;
    }
    qtest_add_data_func("ingenic-isp-stage/t32/sweep/noise", (void *)0,
                        test_sweep);
    qtest_add_data_func("ingenic-isp-stage/t32/sweep/cells", (void *)1,
                        test_sweep);
    qtest_add_data_func("ingenic-isp-stage/t32/sweep/blocks", (void *)2,
                        test_sweep);
    qtest_add_func("ingenic-isp-stage/t32/bypass", test_bypass);
    qtest_add_func("ingenic-isp-stage/t32/scene", test_scene);
    qtest_add_func("ingenic-isp-stage/t32/coded", test_coded);
    for (unsigned i = 0; i < ARRAY_SIZE(t32_stages); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-isp-stage/t32/%s",
                                                t32_stages[i].name);

        qtest_add_data_func(path, &t32_stages[i], test_stage);
    }
    for (unsigned i = 0; i < ARRAY_SIZE(t32_ysps); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-isp-stage/t32/ysp/%s",
                                                t32_ysps[i].name);

        qtest_add_data_func(path, &t32_ysps[i], test_ysp);
    }
    return g_test_run();
}
