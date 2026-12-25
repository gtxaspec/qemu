/*
 * QTest testcase for the encoders' registers around a job, as silicon reads
 *
 * A T30X's RADIX (H.265) was driven from memory with command lists of
 * libimp's, and read before the job, while it ran, at its end and after the
 * driver's clear. What does not follow the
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

#define W               128
#define H               64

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

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ingenic/vpu-regs/t30-radix", test_t30_radix);
    return g_test_run();
}
