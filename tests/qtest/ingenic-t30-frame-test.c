/*
 * QTest testcase for the T30's frame: when its interrupts come
 *
 * A T30X (sc4236, 2048x1536 at 25 fps) raises the core's frame start with the
 * frame's first line and the VIC's done 32 ms later, after its last one; then
 * the AE event, 15 rows of 2048 ISP clocks after that, the AWB event 5 rows
 * on, the frame end with the FR writer's done and the DS1 output's end
 * another 2, and 60 us after those the noise reducer's done and the
 * multi-scaler's. The rows follow the ISP's clock.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bitops.h"

#define CPM             0x10000000
#define ISP             0x13300000
#define TOP_CLR         (ISP + 0x20004)
#define TOP_STA         (ISP + 0x2000c)
#define CORE            (ISP + 0x80000)
#define NCU             0x13090000
#define MSCA            0x130b0000
#define BUF             0x02000000

#define VIC_DONE        BIT(16)
/* the slots as tx-isp gives them out */
#define END             (BIT(0) | BIT(5) | BIT(13))
#define AE              BIT(3)
#define AWB             BIT(4)
#define START           BIT(7)
/* here for the multi-scaler's done */
#define OUT             BIT(31)

#define ARGS            "-machine ingenic-t30 " \
                        "-device image-sensor,model=sc4236,bus=i2c0,fps=25 "

/* An interrupt source as the INTC has it */
static bool irq(QTestState *qts, unsigned n)
{
    return qtest_readl(qts, 0x10001000 + n / 32 * 0x20) & BIT(n % 32);
}

/* What came since the last call; all of it cleared */
static uint32_t events(QTestState *qts)
{
    uint32_t v = qtest_readl(qts, TOP_STA);

    if (v) {
        qtest_writel(qts, CORE + 0xa4, 0);
        qtest_writel(qts, CORE + 0xa4, 0xffff);
        qtest_writel(qts, TOP_CLR, VIC_DONE);
    }
    if (qtest_readl(qts, MSCA + 0x0c)) {
        g_assert_cmphex(qtest_readl(qts, MSCA + 0x0c), ==, BIT(1));
        qtest_writel(qts, MSCA + 0x14, 0x1ff);
        g_assert_cmphex(qtest_readl(qts, MSCA + 0x274), ==, BUF);
        g_assert_true(irq(qts, 33));
        qtest_writel(qts, NCU + 0x010, 3);
        v |= OUT;
    }
    return v;
}

static void push(QTestState *qts)
{
    qtest_writel(qts, NCU + 0x00c, 5);
    qtest_writel(qts, MSCA + 0x284, BUF + 64 * 48);
    qtest_writel(qts, MSCA + 0x26c, BUF);
}

static QTestState *start(const char *args, unsigned div)
{
    static const uint32_t slots[] = {
        0x00000017, 0x000b0000, 0x000e0009, 0x0018000f, 0, 0, 0x00320001, 0,
    };
    QTestState *qts = qtest_init(args);

    qtest_writel(qts, CPM + 0x20, 0);
    qtest_writel(qts, CPM + 0x28, 0);
    /* MPLL at 1 GHz, as U-Boot leaves it, over @div */
    qtest_writel(qts, CPM + 0x14, 124u << 20 | 2 << 14 | 1 << 11 | 1);
    qtest_writel(qts, CPM + 0x80, 0x60000000 | (div - 1));
    for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
        qtest_writel(qts, CORE + 0x80 + i * 4, slots[i]);
    }
    qtest_writel(qts, CORE + 0x10, 2048);
    qtest_writel(qts, CORE + 0x14, 1536);
    qtest_writel(qts, ISP + 0x20014, 0x7fffff);
    /* the FR writer, into the line buffer */
    qtest_writel(qts, CORE + 0xb04, 1536 << 16 | 2048);
    qtest_writel(qts, CORE + 0xb00, BIT(9) | 13);
    qtest_writel(qts, CORE + 0xb24, 2);
    qtest_writel(qts, NCU + 0x02c, 1536 << 16 | 2048);
    qtest_writel(qts, NCU + 0x000, 0);
    qtest_writel(qts, NCU + 0x00c, 5);
    qtest_writel(qts, NCU + 0x010, 1);
    qtest_writel(qts, NCU + 0x004, 2);
    qtest_writel(qts, MSCA + 0x200, 64 << 16 | 48);
    qtest_writel(qts, MSCA + 0x22c, 64 << 16 | 48);
    qtest_writel(qts, MSCA + 0x234, 1);
    qtest_writel(qts, MSCA + 0x280, 64);
    qtest_writel(qts, MSCA + 0x298, 64);
    qtest_writel(qts, MSCA + 0x004, BIT(1));
    push(qts);
    qtest_writel(qts, ISP, 1);
    return qts;
}

/* Steps of 2 us until something comes, which is @want, at @us (+- 3) */
static void expect(QTestState *qts, uint32_t want, unsigned us)
{
    uint32_t v = 0;
    unsigned t;

    if (us > 100) {
        qtest_clock_step(qts, (us - 50) * 1000);
        g_assert_cmphex(events(qts), ==, 0);
    }
    for (t = us > 100 ? us - 50 : 0; !v && t < us + 100; t += 2) {
        qtest_clock_step(qts, 2000);
        v = events(qts);
    }
    g_test_message("%x after %u us, meant %x after %u", v, t, want, us);
    g_assert_cmphex(v, ==, want);
    g_assert_cmpint(ABS((int)t - (int)us), <=, 3);
}

/* 1000 MHz over 7, as the driver sets it, and over 9 */
static void test_steps(const void *data)
{
    unsigned div = GPOINTER_TO_UINT(data);
    unsigned row = 2048 * div;          /* ns */
    QTestState *qts = start(ARGS, div);

    qtest_clock_step(qts, 1000);
    g_assert_cmphex(events(qts), ==, START);
    for (unsigned f = 0; f < 3; f++) {
        expect(qts, VIC_DONE, 32000);
        expect(qts, AE, 15 * row / 1000);
        expect(qts, AWB, 5 * row / 1000);
        expect(qts, END, 2 * row / 1000);
        expect(qts, OUT, 60);
        push(qts);
        expect(qts, START, 8000 - 60 - 22 * row / 1000);
    }
    qtest_quit(qts);
}

/* A handler that comes late finds them together, and nothing twice */
static void test_unserved(void)
{
    QTestState *qts = start(ARGS, 7);

    qtest_clock_step(qts, 32050000);
    g_assert_true(irq(qts, 29));
    qtest_clock_step(qts, 400000);
    g_assert_cmphex(events(qts), ==, START | VIC_DONE | AE | AWB | END | OUT);
    g_assert_false(irq(qts, 29));
    qtest_clock_step(qts, 1000000);
    g_assert_cmphex(events(qts), ==, 0);
    qtest_quit(qts);
}

/* Stopped between the VIC's done and the end, it raises no more */
static void test_stop(void)
{
    QTestState *qts = start(ARGS, 7);

    qtest_clock_step(qts, 32050000);
    g_assert_cmphex(events(qts), ==, START | VIC_DONE);
    qtest_writel(qts, ISP, BIT(2));
    qtest_clock_step(qts, 100000000);
    g_assert_cmphex(events(qts), ==, 0);
    qtest_writel(qts, ISP, 1);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(events(qts), ==, START);
    expect(qts, VIC_DONE, 32000);
    expect(qts, AE, 215);
    qtest_quit(qts);
}

/* A snapshot between two steps goes on where it was */
static void test_migrate(void)
{
    g_autofree char *path = g_strdup_printf("%s/t30-XXXXXX", g_get_tmp_dir());
    g_autofree char *uri = NULL;
    QTestState *qts;
    int64_t now;
    int fd = g_mkstemp(path);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);
    qts = start(ARGS, 7);
    qtest_clock_step(qts, 1000);
    g_assert_cmphex(events(qts), ==, START);
    expect(qts, VIC_DONE, 32000);
    expect(qts, AE, 215);
    now = qtest_clock_step(qts, 1);
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "STOP");
    qtest_quit(qts);
    /* loaded once the test listens, or RESUME can be gone before it does */
    qts = qtest_init(ARGS "-incoming defer");
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate-incoming', "
                             "'arguments': { 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "RESUME");
    /* a test's clock does not come along */
    qtest_clock_set(qts, now);
    expect(qts, AWB, 72);
    expect(qts, END, 29);
    expect(qts, OUT, 60);
    qtest_quit(qts);
    unlink(path);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("ingenic-t30-frame/143MHz", GUINT_TO_POINTER(7),
                        test_steps);
    qtest_add_data_func("ingenic-t30-frame/111MHz", GUINT_TO_POINTER(9),
                        test_steps);
    qtest_add_func("ingenic-t30-frame/unserved", test_unserved);
    qtest_add_func("ingenic-t30-frame/stop", test_stop);
    qtest_add_func("ingenic-t30-frame/migrate", test_migrate);
    return g_test_run();
}
