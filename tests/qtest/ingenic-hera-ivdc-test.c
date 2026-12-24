/*
 * QTest testcase for the T32's HERA in silicon-time, coding a main stream
 * over IVDC beside another channel's
 *
 * HERA codes one job at a time and reads a frame over IVDC as the ISP sends
 * it: a T32LQ's main of 2560x1440 at 30 frames a second kept it from the
 * frame's start until 55 lines after its last, and the other channel had the
 * vertical blank to start its job in, or waited for the next main's end. Its
 * buffer then came back after the next frame had begun, which had to do
 * without: with two buffers it lost every third frame.
 *
 * The channels' done come 32 rows of the ISP's clock after the sensor's last
 * line (446 us at 2560 wide and 200 MHz), the next IVDC frame a vertical
 * blank after them: 1.25 to 1.36 ms on the T32LQ, whose blank is 1.33.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define ISP             0x13300000
#define ISP_DONE_CLR    (ISP + 0x30034)
#define ISP_DONE        (ISP + 0x30038)
#define ISP_CH_EN       (ISP + 0xf0040)
#define ISP_CH(n)       (ISP + 0xf0100 + (n) * 0x100)
#define ISP_VIC         (ISP + 0x80010)
#define ISP_VIC_MASK    (ISP + 0x801e8)
#define IVDC            0x13100000
#define INT_FRM_START   (1u << 17)
#define HERA            0x13200000
#define CPM_CLKGR0      0x10000020
#define CPM_CLKGR1      0x10000028
#define CPM_CPMPCR      0x10000014
#define CPM_ISPCDR      0x10000080
#define CPM_CIMCDR      0x10000090
#define SRC_Y           0x00800000
#define SRC_C           0x00820000
#define LIST            0x00860000
#define BS0             0x00880000
#define SUB             0x00900000
#define HL_VLD          (1u << 31)
#define HL_TERM         (1u << 30)
#define INTR_STAT       0x2c
#define INTR_CLR        0x30
#define INTR_ENDF       1
#define SIZE            64
#define LINES           1440
#define MS              1000000
#define FRAME_NS        40000000
#define LINE_NS         25000           /* the JXQ03: 1600 lines, 25 fps */
#define BLANK_NS        (FRAME_NS - LINES * LINE_NS)

/* An H.264 I picture of SIZE x SIZE from @y_addr */
static void list_run(QTestState *qts, uint32_t y_addr)
{
    const uint32_t regs[][2] = {
        { 0x2000c, y_addr },
        { 0x20010, y_addr & (1u << 31) ? 0x81000000 : SRC_C },
        { 0x20014, SIZE | SIZE << 16 },
        { 0x20180, 1u << 16 },
        { 0x68008, (SIZE / 16) << 16 | (SIZE / 16) << 24 },
        { 0x68018, 1 | 30 << 8 },
        { 0x20004, 1 },
    };
    uint32_t pairs[2 * ARRAY_SIZE(regs)];

    for (int i = 0; i < ARRAY_SIZE(regs); i++) {
        pairs[2 * i] = cpu_to_le32(regs[i][1]);
        pairs[2 * i + 1] = cpu_to_le32(HL_VLD | regs[i][0] |
                                       (i == ARRAY_SIZE(regs) - 1 ? HL_TERM
                                                                  : 0));
    }
    qtest_memwrite(qts, LIST, pairs, sizeof(pairs));
    qtest_writel(qts, HERA + 0x90008, BS0);
    qtest_writel(qts, HERA + 0x90064, 0);
    qtest_writel(qts, HERA + 0x9005c, 0);
    qtest_writel(qts, HERA + 0x90068, LIST);
    qtest_writel(qts, HERA + 0x8, 1);
}

/* Whether the job has ended, once the host has had time to code it */
static bool ended(QTestState *qts)
{
    g_usleep(200000);
    return qtest_readl(qts, HERA + INTR_STAT) & INTR_ENDF;
}

static void push(QTestState *qts, int n, uint32_t y, uint32_t uv)
{
    /* channel 0 goes over IVDC unscaled only */
    qtest_writel(qts, ISP_CH(n) + 0x04, n ? SIZE << 16 | SIZE
                                          : 2560 << 16 | LINES);
    qtest_writel(qts, ISP_CH(n) + 0x30, y);
    qtest_writel(qts, ISP_CH(n) + 0x50, uv);
}

/* Whether an IVDC frame has started, and channel 1 is done, since last asked */
static bool started(QTestState *qts)
{
    uint32_t sta = qtest_readl(qts, IVDC + 0x44);

    qtest_writel(qts, IVDC + 0x54, sta);
    return sta & INT_FRM_START;
}

static bool sub_done(QTestState *qts)
{
    uint32_t sta = qtest_readl(qts, ISP_DONE);

    qtest_writel(qts, ISP_DONE_CLR, sta);
    qtest_readl(qts, ISP_CH(0) + 0x38);
    if (sta & 2) {
        qtest_readl(qts, ISP_CH(1) + 0x38);
    }
    return sta & 2;
}

static QTestState *start(const char *args)
{
    g_autofree char *cmd = g_strdup_printf(
        "-machine ingenic-t32 -device image-sensor,model=jxq03,bus=i2c0,"
        "fps=25 %s", args);
    QTestState *qts = qtest_init(cmd);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, CPM_CLKGR1, 0);
    qtest_writel(qts, CPM_CIMCDR, 0);
    /* the ISP at 200 MHz, as the T32LQ's was */
    qtest_writel(qts, CPM_CPMPCR, 0x06405109);
    qtest_writel(qts, CPM_ISPCDR, 5);
    qtest_writel(qts, ISP + 0x80, 2560 << 16 | LINES);
    qtest_writel(qts, ISP + 0x80014, 2560 << 16 | LINES);
    qtest_writel(qts, IVDC + 0x10, LINES << 16);
    /* the line ring libimp sets up: 720 lines, two thirds of them Y */
    qtest_writel(qts, IVDC + 0x28, 0x26004c);
    qtest_writel(qts, IVDC + 0x30, 360 << 16 | 720);
    qtest_writel(qts, IVDC + 0x40, 0xffffffff);
    /* nobody serves the VIC, for which the frame's next bits would wait */
    qtest_writel(qts, ISP_VIC_MASK, 0xffffffff);
    qtest_writel(qts, ISP_CH_EN, 3);
    for (int i = 0; i < 4; i++) {
        push(qts, 0, 0x80000000, 0x81000000);
    }
    push(qts, 1, SUB, SUB + 0x8000);
    push(qts, 1, SUB + 0x10000, SUB + 0x18000);
    qtest_writel(qts, ISP_VIC, 1);
    for (int i = 0; !sub_done(qts); i++) {
        g_assert_cmpint(i, <, 1000);
        qtest_clock_step(qts, MS / 10);
    }
    g_assert_true(started(qts));
    return qts;
}

static void test_order(void)
{
    QTestState *qts = start("-global ingenic-hera.silicon-time=on");

    /* the first main frame, taken 5 ms late: its lines have not waited */
    qtest_clock_step(qts, 5 * MS);
    qtest_writel(qts, IVDC + 0x70, 1);
    list_run(qts, 0x80000000);
    g_assert_false(ended(qts));

    /*
     * Channel 1's next frame is out a blank before the next main starts, and
     * the job still has the first main's last lines to code
     */
    qtest_clock_step(qts, FRAME_NS - 5 * MS + MS / 10);
    g_assert_true(sub_done(qts));
    qtest_clock_step(qts, BLANK_NS - MS / 5);
    g_assert_false(started(qts));
    qtest_clock_step(qts, MS / 5);
    g_assert_true(started(qts));
    g_assert_true(ended(qts));
    qtest_writel(qts, HERA + INTR_CLR, INTR_ENDF);

    /* channel 1's job: 16 macroblocks at 1.69 us and 0.1 ms */
    list_run(qts, SRC_Y);
    g_assert_false(ended(qts));
    qtest_clock_step(qts, MS / 10);
    g_assert_false(ended(qts));
    qtest_clock_step(qts, MS / 20);
    g_assert_true(ended(qts));
    qtest_writel(qts, HERA + INTR_CLR, INTR_ENDF);

    /* a main started now: its end is 36 ms of lines and 55 more away */
    qtest_writel(qts, IVDC + 0x70, 1);
    list_run(qts, 0x80000000);
    qtest_clock_step(qts, LINES * LINE_NS);
    g_assert_false(ended(qts));
    qtest_clock_step(qts, 55 * LINE_NS);
    g_assert_true(ended(qts));
    qtest_quit(qts);
}

/* A buffer returned with the frame begun waits for the one after it */
static void test_buffer(const void *data)
{
    bool silicon = data;
    QTestState *qts = start(silicon ? "-global ingenic-hera.silicon-time=on"
                                    : "");

    qtest_writel(qts, IVDC + 0x70, 1);
    qtest_clock_step(qts, FRAME_NS);
    g_assert_true(sub_done(qts));
    /* both buffers are out; one comes back 5 ms into the frame */
    qtest_clock_step(qts, 5 * MS);
    started(qts);
    qtest_writel(qts, IVDC + 0x70, 1);
    push(qts, 0, 0x80000000, 0x81000000);
    push(qts, 1, SUB, SUB + 0x8000);
    qtest_clock_step(qts, FRAME_NS - 5 * MS);
    g_assert_cmpint(sub_done(qts), ==, !silicon);
    if (silicon) {
        qtest_clock_step(qts, 5 * MS);
        started(qts);
        qtest_writel(qts, IVDC + 0x70, 1);
        qtest_clock_step(qts, FRAME_NS - 5 * MS);
        g_assert_true(sub_done(qts));
    }
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("ingenic-hera-ivdc/order", test_order);
    qtest_add_data_func("ingenic-hera-ivdc/buffer", NULL, test_buffer);
    qtest_add_data_func("ingenic-hera-ivdc/buffer/silicon-time", (void *)1,
                        test_buffer);
    return g_test_run();
}
