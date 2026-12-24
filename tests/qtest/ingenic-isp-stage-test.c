/*
 * QTest of the T32 ISP's stages between its noise reducer and the channels
 *
 * NV12 pictures put in by the raw RDMA behind the reducer and taken by the
 * raw WDMA behind each stage, against what a T32LQ made of the same ones.
 * The pictures are noise and blocks made here.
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

typedef struct T32Stage {
    const char *name;
    unsigned pic;
    struct {
        uint32_t off, val;
    } regs[64];
    const char *y, *uv;
} T32Stage;

#include "ingenic-isp-stage-data.inc"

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

static QTestState *start(unsigned pic, unsigned module)
{
    g_autofree uint8_t *p = picture(pic);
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

static void run(QTestState *qts)
{
    qtest_writel(qts, RDMA + 0x4c, IN);
    qtest_writel(qts, RDMA + 0x50, IN + W * H);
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
    const T32Stage *t = data;
    QTestState *qts = start(t->pic, 38);

    qtest_writel(qts, ISP + 0x40,
                 BYPASS & ~(g_str_has_prefix(t->name, "ydns") ? YDNS : BCSH));
    for (unsigned i = 0; i < ARRAY_SIZE(t->regs) && t->regs[i].off; i++) {
        qtest_writel(qts, ISP + t->regs[i].off, t->regs[i].val);
    }
    run(qts);
    check(qts, OUT + 420 * W + 640, t->y, 8);
    check(qts, OUT + (H + 204) * W + 640, t->uv, 4);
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

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);

    if (!qtest_has_machine("ingenic-t32")) {
        return 0;
    }
    qtest_add_func("ingenic-isp-stage/t32/bypass", test_bypass);
    for (unsigned i = 0; i < ARRAY_SIZE(t32_stages); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-isp-stage/t32/%s",
                                                t32_stages[i].name);

        qtest_add_data_func(path, &t32_stages[i], test_stage);
    }
    return g_test_run();
}
