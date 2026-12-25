/*
 * QTest testcase for the encoders' registers around a job, as silicon reads
 *
 * A T30X's RADIX (H.265) and a T23N's HELIX (H.264, JPEG) were driven from
 * memory with command lists of libimp's, and read before the job, while it
 * ran, at its end and after the driver's clear. What does not follow the
 * coder's own choices is kept here, for a small picture.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define CPM_SRBC        0x100000c4
#define RADIX           0x13600000
#define HELIX           0x13100000

#define W               128
#define H               64
#define MBS             (W / 16 * H / 16)

#define SRC_Y           0x00800000
#define SRC_C           0x00810000
#define REF_Y           0x00820000
#define REF_C           0x00830000
#define BS              0x00840000
#define LIST            0x00850000
#define REC_Y           0x00860000
#define REC_C           0x00870000

#define CL_VLD          (1u << 31)
#define CL_TERM         (1u << 30)

typedef uint32_t Reg[2];

static void run_list(QTestState *qts, const Reg *regs, size_t n, uint32_t start)
{
    for (size_t i = 0; i < n; i++) {
        qtest_writel(qts, LIST + 8 * i, regs[i][1]);
        qtest_writel(qts, LIST + 8 * i + 4, CL_VLD | regs[i][0] |
                                            (i == n - 1 ? CL_TERM : 0));
    }
    qtest_writel(qts, start, LIST | 1);
}

static uint32_t wait_end(QTestState *qts, uint32_t reg, uint32_t end,
                         uint32_t busy)
{
    uint32_t v = 0;

    for (int i = 0; i < 40000; i++) {
        v = qtest_readl(qts, reg);
        if (v & end) {
            break;
        }
        g_assert_cmphex(v, ==, busy);
        g_usleep(500);
    }
    return v;
}

static void check(QTestState *qts, uint32_t base, const Reg *regs, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        g_test_message("0x%05x", regs[i][0]);
        g_assert_cmphex(qtest_readl(qts, base + regs[i][0]), ==, regs[i][1]);
    }
}

/* The upper half flat, the lower half, luma only, too busy to code exactly */
static void source(QTestState *qts)
{
    uint8_t y[W * H], uv[W * H / 2];
    uint32_t seed = 1;

    memset(y, 128, sizeof(y));
    memset(uv, 128, sizeof(uv));
    for (int i = sizeof(y) / 2; i < sizeof(y); i++) {
        seed = seed * 1103515245 + 12345;
        y[i] = seed >> 16;
    }
    qtest_memwrite(qts, SRC_Y, y, sizeof(y));
    qtest_memwrite(qts, SRC_C, uv, sizeof(uv));
}

static void test_t30_radix(void)
{
    static const Reg reset[] = {
        { 0x00040, 0x24 }, { 0x00044, 0 }, { 0x20018, 0 }, { 0x40000, 0 },
    };
    static const Reg job[] = {
        { 0x68000, 2 << 2 | 30 << 5 | 1 << 4 | 5 << 11 }, { 0x68008, BS },
        { 0x20004, H << 16 | W }, { 0x2000c, SRC_Y }, { 0x20010, SRC_C },
        { 0x20014, W | W << 16 }, { 0x10014, REC_Y }, { 0x10018, REC_C },
        { 0x50010, 0 }, { 0x50018, 0x003f007f }, { 0x3807c, 0x00400080 },
        { 0x30000, 0x11 }, { 0x38004, 1 }, { 0x40000, 1 }, { 0x48000, 1 },
        { 0x70000, 0x0fff9b31 },
        /* more than one 256 byte block of the list */
        { 0x30010, 1 }, { 0x30010, 2 }, { 0x30010, 3 }, { 0x30010, 4 },
        { 0x30010, 5 }, { 0x30010, 6 }, { 0x30010, 7 }, { 0x30010, 8 },
        { 0x30010, 9 }, { 0x30010, 10 }, { 0x30010, 11 }, { 0x30010, 12 },
        { 0x30010, 13 }, { 0x30010, 14 }, { 0x30010, 15 }, { 0x30010, 16 },
        { 0x30010, 0x801e8031 }, { 0x20018, 1 },
    };
    static const Reg end[] = {
        { 0x00008, LIST + 0x100 }, { 0x20018, 0x80000004 },
        { 0x30000, 0x10 }, { 0x30010, 0x801e8031 }, { 0x38004, 0 },
        { 0x3807c, 0 }, { 0x40000, 2 }, { 0x48000, 0 }, { 0x50018, 0 },
        { 0x70000, 0x0fff9b30 },
    };
    QTestState *qts = qtest_init("-machine ingenic-t30");
    uint32_t len;

    check(qts, RADIX, reset, ARRAY_SIZE(reset));
    source(qts);
    run_list(qts, job, ARRAY_SIZE(job), RADIX + 0x08);
    g_assert_cmphex(wait_end(qts, RADIX + 0x40, 0x100, 1), ==, 0x12d);
    check(qts, RADIX, end, ARRAY_SIZE(end));
    len = qtest_readl(qts, RADIX + 0x44);
    g_assert_cmpuint(len, >, 0);
    g_assert_cmpuint(qtest_readl(qts, RADIX + 0x68024), ==, len);

    /* the driver's clear, and what writes reach */
    qtest_writel(qts, RADIX + 0x40, 0x12d & ~0x104);
    g_assert_cmphex(qtest_readl(qts, RADIX + 0x40), ==, 0x2d);
    qtest_writel(qts, RADIX + 0x40, 0);
    g_assert_cmphex(qtest_readl(qts, RADIX + 0x40), ==, 0x2c);
    qtest_writel(qts, RADIX + 0x40, 0xffffffff);
    g_assert_cmphex(qtest_readl(qts, RADIX + 0x40), ==, 0x12f);

    /* the CPM's soft reset */
    qtest_writel(qts, CPM_SRBC, 1u << 28);
    qtest_writel(qts, CPM_SRBC, 0);
    check(qts, RADIX, reset, ARRAY_SIZE(reset));
    g_assert_cmphex(qtest_readl(qts, RADIX + 0x08), ==, LIST + 0x100);
    qtest_quit(qts);
}

static void test_t23_helix(void)
{
    static const Reg reset[] = {
        { 0x00034, 0 }, { 0x00084, 0 }, { 0x1000c, 0 },
        { 0x4000c, 0x13100000 }, { 0x40018, 0x13100000 },
        { 0x40030, 0x13100000 }, { 0x70064, 0x03ff0222 },
        { 0x70070, 0x03ff0222 }, { 0x80048, 1 }, { 0x90000, 0 },
    };
    enum { QP = 32, LAST = (H / 16 - 1) << 8 | (W / 16 - 1) };
    static const Reg end[] = {
        { 0x00084, 0 }, { 0x1000c, 0 }, { 0x40010, SRC_Y + W * H },
        { 0x40014, SRC_C + W * H / 2 }, { 0x40034, W * H / 2 },
        { 0x400a4, QP * MBS }, { 0x400b0, 0 }, { 0x400bc, 0 },
        { 0x50000, 0x544f19b0 }, { 0x50104, 0 }, { 0x70064, 0x03ff02a2 },
        { 0x70070, 0x03ff02a2 }, { 0x70094, 0x03ff02a2 }, { 0x8002c, 0 },
        { 0x80048, 1 }, { 0x80050, 0x80000800 }, { 0x8007c, 0xffff8000 },
        { 0x90000, LAST << 16 | 3 }, { 0x90004, 0 }, { 0x9001c, 0 },
    };
    QTestState *qts = qtest_init("-machine ingenic-t23");

    check(qts, HELIX, reset, ARRAY_SIZE(reset));
    source(qts);
    for (int p = 0; p < 2; p++) {
        const Reg job[] = {
            { 0x30004, BS }, { 0x30040, 64 }, { 0x40004, LAST },
            { 0x40010, SRC_Y }, { 0x40014, SRC_C }, { 0x40034, 0 },
            { 0x40038, W << 16 | W }, { 0x40074, p ? 0x2d142015 : 0x2a111d00 },
            { 0x4007c, 0x012c0096 }, { 0x40080, 0x03e80190 },
            { 0x40084, 0x0fa007d0 }, { 0x400b0, 0xaf8c7864 },
            { 0x400bc, 0x003e3c3a }, { 0x50000, 0x544f19b1 },
            { 0x50104, 0x131c4800 }, { 0x60004, 0 }, { 0x60008, REC_Y },
            { 0x6000c, REC_C }, { 0x60010, W << 16 | W / 2 },
            { 0x8002c, 0x58 }, { 0x80050, 0x80000b00 },
            { 0x8007c, 0xffff8002 }, { 0x90000, 0 }, { 0x90004, 2 },
            { 0x9001c, 0x131c5600 }, { 0xb0014, REC_Y }, { 0xb0018, REC_C },
            { 0x40000, 0xc000002b | QP << 8 | p << 4 },
        };
        uint32_t len, inexact, hist = 0;

        run_list(qts, job, ARRAY_SIZE(job), HELIX + 0x84);
        g_assert_cmphex(wait_end(qts, HELIX + 0x34, 1, 0x80000), ==, 0x301);
        check(qts, HELIX, end, ARRAY_SIZE(end));
        g_assert_cmphex(qtest_readl(qts, HELIX + 0x40110), ==,
                        LAST << 16 | (p ? LAST : 0));
        len = qtest_readl(qts, HELIX + 0x90038);
        g_assert_cmpuint(len, >, 0);
        g_assert_cmpuint(qtest_readl(qts, HELIX + 0x9002c), ==, len);
        /*
         * What is not coded exactly: half the luma, and what the deblocking
         * reaches of the other half; of the chroma nothing
         */
        inexact = qtest_readl(qts, HELIX + 0x800f8);
        g_assert_cmpuint(inexact, >=, MBS / 2);
        g_assert_cmpuint(inexact, <, MBS);
        for (int i = 0; i < 4; i++) {
            uint32_t v = qtest_readl(qts, HELIX + 0x40094 + 4 * i);

            hist += (v & 0xffff) + (v >> 16);
        }
        g_assert_cmpuint(hist, ==, p ? MBS : 0);

        /* the driver's clear */
        qtest_writel(qts, HELIX + 0x90000,
                     qtest_readl(qts, HELIX + 0x90000) & ~2u);
        qtest_writel(qts, HELIX + 0x70070,
                     qtest_readl(qts, HELIX + 0x70070) & ~1u);
        g_assert_cmphex(qtest_readl(qts, HELIX + 0x34), ==, 0x100);
        g_assert_cmphex(qtest_readl(qts, HELIX + 0x90000), ==,
                        LAST << 16 | 1);
        g_assert_cmphex(qtest_readl(qts, HELIX + 0x70070), ==, 0x03ff02a2);
    }
    qtest_writel(qts, CPM_SRBC, 1u << 31);
    qtest_writel(qts, CPM_SRBC, 0);
    check(qts, HELIX, reset, ARRAY_SIZE(reset));
    qtest_quit(qts);
}

static void test_t23_jpeg(void)
{
    static const Reg job[] = {
        { 0x40004, (H / 16 - 1) << 16 | (W / 16 - 1) },
        { 0x40010, SRC_Y }, { 0x40014, SRC_C }, { 0x40034, 0 },
        { 0x40038, W << 16 | W }, { 0xe0004, 0x000a0121 },
        { 0xe0008, 0 }, { 0xe000c, BS + 0x40 }, { 0xe0000, 7 },
        { 0x40000, 0x400b },
    };
    static const Reg end[] = {
        { 0x40000, 0x400a }, { 0x40010, SRC_Y + W * H },
        { 0x40014, SRC_C + W * H / 2 }, { 0x40034, W * H / 2 },
        { 0x40110, (H / 16) << 16 }, { 0x70070, 0x03ff0222 },
        { 0xe0004, 0x000a0109 }, { 0xe0064, MBS },
    };
    QTestState *qts = qtest_init("-machine ingenic-t23");
    uint32_t len;

    source(qts);
    run_list(qts, job, ARRAY_SIZE(job), HELIX + 0x84);
    g_assert_cmphex(wait_end(qts, HELIX + 0x34, 1, 0), ==, 0x11);
    check(qts, HELIX, end, ARRAY_SIZE(end));
    len = qtest_readl(qts, HELIX + 0xe0008);
    g_assert_cmphex(len >> 24, ==, 0x80);
    g_assert_cmphex(qtest_readl(qts, HELIX + 0xe006c), ==, len);
    g_assert_cmphex(qtest_readl(qts, HELIX + 0xe000c), ==,
                    (BS + 0x40 + (len & 0xffffff)) & ~127u);
    qtest_writel(qts, HELIX + 0xe0008, len & ~(1u << 31));
    g_assert_cmphex(qtest_readl(qts, HELIX + 0x34), ==, 0);
    g_assert_cmphex(qtest_readl(qts, HELIX + 0xe0008), ==, len & 0xffffff);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ingenic/vpu-regs/t30-radix", test_t30_radix);
    qtest_add_func("ingenic/vpu-regs/t23-helix", test_t23_helix);
    qtest_add_func("ingenic/vpu-regs/t23-jpeg", test_t23_jpeg);
    return g_test_run();
}
