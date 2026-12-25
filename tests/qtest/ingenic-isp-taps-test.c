/*
 * QTest of the T32 ISP's taps: RAW16, RGB and NV12 frames of the raw RDMA's
 * through the stages from the black level to the CSC, taken by the raw WDMA
 *
 * The frames are made here from a hash. The sums are of what a T32LQ put out
 * for the same ones, with strides shorter than the lines, so that a line keeps
 * its first part and a whole frame fits a small camera's free memory.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bitops.h"
#include "qemu/bswap.h"
#include "libqtest.h"
#include <math.h>

#define ISP             0x13300000
#define VIC             (ISP + 0x80000)
#define WDMA            (ISP + 0x20000)
#define RDMA            (ISP + 0x21000)
#define DMA_STA         (ISP + 0x300b8)
#define CPM_CLKGR0      0x10000020
#define IN              0x01000000
#define OUT             0x01800000
#define W               2560
#define H               1440
#define BYPASS          0x007ffe04      /* every stage behind the CSC */
#define MACHINE         "-machine ingenic-t32 -device image-sensor," \
                        "model=sc4336p,bus=i2c0,fps=30"
#define FRAME_NS        18900000        /* the RDMA's, on silicon */

typedef struct Tap {
    const char *name;
    unsigned in, out;                   /* modules */
    uint32_t top;                       /* the TOP's bypass word */
    uint32_t off, val;                  /* a register of its own */
    uint32_t sum[3];                    /* Y or samples: 32 KiB twice; */
                                        /* Cb, Cr: 16 KiB; 0: not compared */
} Tap;

/* @x the line, as the sums were made: a line's first 512 samples or so */
static uint32_t hash(uint32_t x, uint32_t y, uint32_t seed)
{
    uint32_t h = x * 0x9e3779b1u ^ y * 0x85ebca77u ^ seed * 0xc2b2ae3du;

    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    return h ^ h >> 15;
}

/* @rows lines of 512 samples from @lo to @hi in cells of @cell, or pixels */
static uint8_t *cells(uint8_t *p, bool rgb, unsigned rows, uint32_t seed,
                      uint32_t lo, uint32_t hi, unsigned cell)
{
    for (unsigned y = 0; y < rows; y++) {
        for (unsigned x = 0; x < 512; x++) {
            uint32_t v[3];

            for (unsigned c = 0; c < 3; c++) {
                v[c] = lo + hash(x / cell, y / cell, rgb ? seed * 3 + c :
                                 seed) % (hi - lo + 1);
            }
            if (rgb) {
                stl_le_p(p, v[0] << 16 | v[1] << 8 | v[2]);
                p += 4;
            } else {
                stw_le_p(p, v[0]);
                p += 2;
            }
        }
    }
    return p;
}

static void regs(QTestState *qts, const uint32_t (*r)[2], unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        qtest_writel(qts, ISP + r[i][0], r[i][1]);
    }
}

static void gamma_table(QTestState *qts, uint32_t port, double power)
{
    uint32_t last = 0;

    qtest_writel(qts, ISP + port, 0x101);
    for (unsigned i = 1; i <= 128; i++) {
        uint32_t v = pow(i / 128.0, power) * 4095 + 0.5;

        qtest_writel(qts, ISP + port + 4, v << 12 | last);
        last = v;
    }
    qtest_writel(qts, ISP + port, 0x7f0102);
}

/* The lens shading's gains, 1024 to 1279 */
static void lsc_table(QTestState *qts)
{
    qtest_writel(qts, ISP + 0x32020, 0x101);
    for (unsigned i = 0; i < 1152; i++) {
        qtest_writel(qts, ISP + 0x32024,
                     (hash(i, 0, 9) & 0xff0ff0ff) | 0x00400400);
        qtest_writel(qts, ISP + 0x32024,
                     (hash(i, 1, 9) & 0xf0ff0ff0) | 0x04004004);
        qtest_writel(qts, ISP + 0x32024, (hash(i, 2, 9) & 0xf) | 0x40);
    }
    qtest_writel(qts, ISP + 0x32020, 1151 << 16 | 0x102);
}

static void setup_regs(QTestState *qts)
{
    static const uint32_t set[][2] = {
        /* black level by the place in a 4 x 4 cell, slope, gains */
        { 0x3040, 1 }, { 0x3044, 0x01080100 }, { 0x3048, 0x01040110 },
        { 0x317c, 0x01200103 }, { 0x3180, 0x00fe0114 }, { 0x304c, 1 },
        { 0x3050, 0x1116 }, { 0x3054, 1 }, { 0x3058, 0x04200433 },
        { 0x305c, 0x04000515 },
        /* lens shading: nodes 48 samples apart; white balance */
        { 0x5040, 0x18302830 }, { 0x5044, 0x001c0111 },
        { 0x5050, 0x00ff00ff }, { 0x6040, 0x04000688 },
        { 0x6044, 0x04c006f0 },
        /* the colour matrix, its limits and gains by hue */
        { 0x9040, 0x3f3a064d }, { 0x9044, 0x02f83fc1 },
        { 0x9048, 0x3f710683 }, { 0x904c, 0x3f0101c2 },
        { 0x9050, 0x01110564 }, { 0x9054, 0x50800401 },
        { 0x9058, 0x8de80200 }, { 0x905c, 0x0028ff78 },
        { 0x9060, 0x60c00401 }, { 0x9064, 0x70601200 },
        { 0x9068, 0x00333100 }, { 0x906c, 0x001400a0 },
        { 0x9070, 0x007ff748 }, { 0x9074, 0x732cc333 },
        { 0x9078, 0x04a803e8 }, { 0x907c, 0x04b00570 },
        { 0x9080, 0x044c044c }, { 0x9084, 0x04800480 },
        { 0x9088, 0x04800480 }, { 0x908c, 0x04800480 },
        { 0x9090, 0x40404040 }, { 0x9094, 0x00004040 },
        /* the CSC */
        { 0xb048, 0x04ab70da }, { 0xb04c, 0x20062c75 },
        { 0xb050, 0x02f74600 }, { 0xb054, 0x00008000 },
        { 0xb058, 0xff00ff00 },
    };

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, 0x10054000 + 0x0c, 1);        /* DPHY_RSTZ */
    qtest_writel(qts, 0x10054000 + 0x10, 1);        /* CSI2_RESETN */
    qtest_writel(qts, 0x10023000 + 0x0c, 1);
    qtest_writel(qts, 0x10023000 + 0x10, 1);
    qtest_writel(qts, VIC + 0x01c, 2);              /* MIPI */
    qtest_writel(qts, VIC + 0x024, 1);              /* RAW10 */
    qtest_writel(qts, VIC + 0x014, W << 16 | H);
    regs(qts, set, ARRAY_SIZE(set));
    lsc_table(qts);
    gamma_table(qts, 0x32040, 0.45);
    gamma_table(qts, 0x32060, 0.5);
    gamma_table(qts, 0x32080, 0.6);
}

static QTestState *start(void)
{
    QTestState *qts = qtest_init(MACHINE);

    setup_regs(qts);
    return qts;
}

/* The RAW16 frame, of the lines the sums go over */
static void bayer(QTestState *qts)
{
    g_autofree uint8_t *pic = g_malloc0(0x400 * 96);
    uint8_t *p = pic;

    p = cells(p, false, 32, 41, 0, 0xffff, 1);
    p = cells(p, false, 32, 42, 0x1800, 0xc000, 9);
    cells(p, false, 32, 43, 0x3000, 0x9000, 40);
    qtest_bufwrite(qts, IN, pic, 0x400 * 96);
}

static uint32_t sum(QTestState *qts, uint32_t addr, unsigned len)
{
    g_autofree uint8_t *p = g_malloc(len);
    uint32_t h = 0;

    qtest_bufread(qts, addr, p, len);
    for (unsigned i = 0; i < len; i += 4) {
        h = h * 31 + ldl_le_p(p + i);
    }
    return h;
}

/* The WDMA to module @tap with lines @stride apart, the RDMA to @in */
static void setup(QTestState *qts, unsigned in, unsigned tap, uint32_t stride)
{
    unsigned fmt = tap <= 24 ? 1 : tap <= 34 ? 2 : 0x104;

    qtest_writel(qts, RDMA + 0x64, in);
    qtest_writel(qts, RDMA + 0x54, in < 32 ? 0x400 : 0x800);
    qtest_writel(qts, RDMA + 0x48, in < 32 ? 1 : 0x602);
    qtest_writel(qts, WDMA + 0x54, fmt << 16 | tap);
    qtest_writel(qts, WDMA + 0x60, stride << 16 | stride);
    qtest_writel(qts, WDMA + 0x58, OUT);
    qtest_writel(qts, WDMA + 0x5c, OUT + stride * H + 0x4000);
    qtest_writel(qts, WDMA + 0x64, 1);
}

static void test_tap(const void *data)
{
    const Tap *t = data;
    uint32_t stride = t->out >= 25 && t->out <= 34 ? 0x800 : 0x400;
    QTestState *qts = start();

    if (t->in >= 32) {
        g_autofree uint8_t *pic = g_malloc0(0x800 * 96);
        uint8_t *p = pic;

        p = cells(p, true, 8, 51, 0, 255, 1);
        p = cells(p, true, 4, 52, 90, 150, 1);
        p = cells(p, true, 4, 53, 0, 40, 1);
        p = cells(p, true, 16, 54, 0, 255, 5);
        p = cells(p, true, 32, 55, 60, 200, 12);
        cells(p, true, 32, 56, 20, 220, 30);
        qtest_bufwrite(qts, IN, pic, 0x800 * 96);
    } else {
        bayer(qts);
    }
    qtest_writel(qts, ISP + 0x40, t->top);
    if (t->off) {
        qtest_writel(qts, ISP + t->off, t->val);
    }
    setup(qts, t->in, t->out, stride);
    qtest_writel(qts, RDMA + 0x4c, IN);
    qtest_clock_step(qts, FRAME_NS);

    for (unsigned i = 0; i < 2; i++) {
        uint32_t got = sum(qts, OUT + i * 0x8000, 0x8000);

        g_test_message("%s %u: 0x%08x", t->name, i, got);
        if (t->sum[i]) {
            g_assert_cmphex(got, ==, t->sum[i]);
        }
    }
    if (t->sum[2]) {
        g_assert_cmphex(sum(qts, OUT + stride * H + 0x4000, 0x4000), ==,
                        t->sum[2]);
    }
    qtest_quit(qts);
}

/* Its passes: the driver's coefficients, others, and other limits */
static void test_csc(void)
{
    static const struct {
        uint32_t y, u, v, off, lim, sum[2];
    } c[] = {
        { 0x04ab70da, 0x20062c75, 0x02f74600, 0x8000, 0xff00ff00,
          { 0x111fb0ee, 0xa7b2f19d } },
        { 0x03312345, 0x01a53c71, 0x01d2a5e7, 0x8000, 0xff00ff00,
          { 0xe83ac277, 0xd94fabed } },
        { 0x04ab70da, 0x20062c75, 0x02f74600, 0x6010, 0xe010d020,
          { 0x40a96764, 0xc0b2d8a2 } },
        { 0x04ab70da, 0x20062c75, 0x02f74600, 0x2030, 0xff00ff00,
          { 0x347af392, 0x0db73c1f } },
    };
    g_autofree uint8_t *pic = g_malloc0(0x800 * 16);
    QTestState *qts = start();

    cells(pic + 0x800 * 8, true, 8, 2, 0, 255, 1);
    qtest_bufwrite(qts, IN, pic, 0x800 * 16);
    qtest_writel(qts, ISP + 0x40, BYPASS & ~BIT(9));
    setup(qts, 34, 35, 0x200);
    for (unsigned i = 0; i < ARRAY_SIZE(c); i++) {
        qtest_writel(qts, ISP + 0xb048, c[i].y);
        qtest_writel(qts, ISP + 0xb04c, c[i].u);
        qtest_writel(qts, ISP + 0xb050, c[i].v);
        qtest_writel(qts, ISP + 0xb054, c[i].off);
        qtest_writel(qts, ISP + 0xb058, c[i].lim);
        qtest_writel(qts, RDMA + 0x4c, IN);
        qtest_clock_step(qts, FRAME_NS);
        g_assert_cmphex(sum(qts, OUT + 0x1000, 0x1000), ==, c[i].sum[0]);
        g_assert_cmphex(sum(qts, OUT + 0x200 * H + 0x4800, 0x800), ==,
                        c[i].sum[1]);
    }
    qtest_quit(qts);
}

/*
 * A frame is done 18.90 ms after the write, the WDMA's a little before; one
 * written meanwhile waits. Of six at once the fifth and sixth take the places
 * of the first two in the ring, of eight none goes in.
 */
static void test_queue(void)
{
    static const uint8_t order[] = { 5, 6, 3, 4, 5, 6 };
    QTestState *qts = start();

    for (unsigned n = 1; n <= 8; n++) {
        qtest_memset(qts, IN + n * 0x4000, n << 4, W * 2);
    }
    setup(qts, 16, 19, 0x400);
    qtest_writel(qts, RDMA + 0x54, 0);
    qtest_writel(qts, DMA_STA - 4, 0xffffffff);
    qtest_writel(qts, RDMA + 0x4c, IN + 0x4000);
    qtest_clock_step(qts, FRAME_NS - 700000);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0);
    qtest_clock_step(qts, 600000);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x10);
    g_assert_cmphex(qtest_readw(qts, OUT), ==, 0x1010);
    qtest_clock_step(qts, 100000);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x30);

    for (unsigned n = 1; n <= 6; n++) {
        /* the ring goes on from its second place */
        qtest_writel(qts, RDMA + 0x4c, IN + n * 0x4000);
    }
    for (unsigned n = 0; n < 6; n++) {
        qtest_writel(qts, DMA_STA - 4, 0xffffffff);
        qtest_clock_step(qts, FRAME_NS);
        g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x30);
        g_assert_cmphex(qtest_readw(qts, OUT), ==, order[n] * 0x1010);
    }
    for (unsigned n = 1; n <= 8; n++) {
        qtest_writel(qts, RDMA + 0x4c, IN + n * 0x4000);
    }
    qtest_writel(qts, DMA_STA - 4, 0xffffffff);
    qtest_clock_step(qts, 3 * FRAME_NS);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0);

    /* NV12 at the last module: a frame, but none for the WDMA */
    qtest_writel(qts, RDMA + 0x64, 52);
    qtest_writel(qts, RDMA + 0x48, 5);
    qtest_writel(qts, WDMA + 0x54, 0x104 << 16 | 52);
    qtest_memset(qts, OUT, 0xa5, 64);
    qtest_writel(qts, RDMA + 0x4c, IN);
    qtest_writel(qts, RDMA + 0x50, IN);
    qtest_clock_step(qts, FRAME_NS);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x20);
    g_assert_cmphex(qtest_readl(qts, OUT), ==, 0xa5a5a5a5);
    qtest_quit(qts);
}

/* A module behind one that is not modelled puts nothing out */
static void test_unknown(void)
{
    static const uint8_t taps[] = { 24, 32, 33, 34 };
    QTestState *qts = start();

    qtest_writel(qts, ISP + 0x40, BYPASS);
    for (unsigned i = 0; i < ARRAY_SIZE(taps); i++) {
        setup(qts, 16, taps[i], 0x400);
        qtest_memset(qts, OUT, 0xa5, 64);
        qtest_writel(qts, DMA_STA - 4, 0xffffffff);
        qtest_writel(qts, RDMA + 0x4c, IN);
        qtest_clock_step(qts, FRAME_NS);
        g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x20);
        g_assert_cmphex(qtest_readl(qts, OUT), ==, 0xa5a5a5a5);
    }
    qtest_quit(qts);
}

/* A frame under way and the tables go along in a snapshot */
static void test_migrate(void)
{
    g_autofree char *path = g_strdup_printf("%s/taps-XXXXXX", g_get_tmp_dir());
    g_autofree char *uri = NULL;
    QTestState *qts = start();
    int fd = g_mkstemp(path);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);
    bayer(qts);
    qtest_writel(qts, ISP + 0x40, 0x00704330);
    setup(qts, 16, 33, 0x800);
    qtest_writel(qts, RDMA + 0x4c, IN);
    qtest_clock_step(qts, FRAME_NS / 2);
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "STOP");
    qtest_quit(qts);
    /* loaded once the test listens, or RESUME can be gone before it does */
    qts = qtest_init(MACHINE " -incoming defer");
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate-incoming', "
                             "'arguments': { 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "RESUME");
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0);
    /* the test's clock starts from 0 again, the frame's end does not */
    qtest_clock_step(qts, FRAME_NS);
    g_assert_cmphex(qtest_readl(qts, DMA_STA) & 0x30, ==, 0x30);
    g_assert_cmphex(sum(qts, OUT, 0x8000), ==, 0x70361079);
    qtest_quit(qts);
    unlink(path);
}

int main(int argc, char **argv)
{
    static const Tap taps[] = {
        { "black-level-tap", 16, 19, 0x00704100, 0, 0,
          { 0x19d4fbb0, 0x8d066eb0, 0 } },
        { "black-level", 16, 20, 0x00704100, 0, 0,
          { 0xb1271eb8, 0x70f18807, 0 } },
        { "lens-shading", 16, 21, 0x00704100, 0, 0,
          { 0xe9c97aa1, 0xdc46f341, 0 } },
        { "white-balance", 16, 22, 0x00704100, 0, 0,
          { 0x2814e96c, 0xcb088b77, 0 } },
        { "tone-passed", 16, 24, 0x00704110, 0, 0,
          { 0x594af0a0, 0x5fa4c580, 0 } },
        { "all-passed", 16, 22, 0x0070410e, 0, 0,
          { 0x8d8fc74f, 0x5ee6320a, 0 } },
        { "no-gains", 16, 20, 0x00704100, 0x3054, 0,
          { 0x5871f1c9, 0xc7e154aa, 0 } },
        { "grey-rgb", 16, 25, 0x00704130, 0, 0,
          { 0x6b01a729, 0x298c8f28, 0 } },
        { "bayer-gamma", 16, 33, 0x00704330, 0, 0,
          { 0x70361079, 0xee7d36d2, 0 } },
        { "bayer-nv12", 16, 35, 0x00704330, 0, 0,
          { 0x4b7b6610, 0x205905b3, 0xa12e17f3 } },
        { "bayer-last", 16, 52, 0x007ffe30, 0, 0,
          { 0, 0x205905b3, 0 } },
        { "ccm", 32, 33, 0x00704304, 0, 0,
          { 0, 0x1de6ab8a, 0 } },
        { "defog", 32, 34, 0x00704304, 0, 0,
          { 0, 0x1de6ab8a, 0 } },
        { "gamma", 33, 34, 0x00704304, 0, 0,
          { 0x50550c8a, 0x1c8654ca, 0 } },
        { "rgb-nv12", 32, 35, 0x00704304, 0, 0,
          { 0, 0x2d1b72ce, 0 } },
        { "rgb-last", 32, 52, 0x007ffe04, 0, 0,
          { 0, 0x2d1b72ce, 0 } },
    };

    g_test_init(&argc, &argv, NULL);

    if (!qtest_has_machine("ingenic-t32")) {
        return 0;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(taps); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-isp-taps/t32/%s",
                                                taps[i].name);

        qtest_add_data_func(path, &taps[i], test_tap);
    }
    qtest_add_func("ingenic-isp-taps/t32/csc", test_csc);
    qtest_add_func("ingenic-isp-taps/t32/queue", test_queue);
    qtest_add_func("ingenic-isp-taps/t32/unknown", test_unknown);
    qtest_add_func("ingenic-isp-taps/t32/migrate", test_migrate);
    return g_test_run();
}
