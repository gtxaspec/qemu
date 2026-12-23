/*
 * QTest testcase for when a T31's and a T41's ISP and VIC raise their
 * interrupts
 *
 * A T31X's (gc2053, 1080p, and gc4653, 1440p, both at 30 fps): the VIC's
 * interrupt (isp-w02) once a frame, as it takes the frame in, and the core's
 * frame start 0.7 ms after it; at the frame's end its statistics, channel
 * dones, frame end and other bits in steps that follow the ISP's clock, six
 * at 200 and 240 MHz (isp-m0).
 * tx-isp serves every one of its blocks from either line, so a VIC bit
 * raised with the core's is cleared before the VIC's line is taken.
 *
 * Copyright (C) 2026 Andy <andylee77@users.noreply.github.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define ISP             0x13300000
#define CPM_CPMPCR      0x10000014
#define CPM_CLKGR0      0x10000020
#define CPM_ISPCDR      0x10000080
#define INT_EN          0x0b0
#define INT_STA         0x0b4
#define INT_CLR         0x0b8
#define CH_EN           0x9804
#define CH0             0x9900
#define VIC_CTRL        0xe0000
#define VIC_STA         0xe01e0
#define VIC_CLR         0xe01f0
#define FRAME_NS        40000000        /* fps=25 */
#define END_NS          (FRAME_NS / 16 * 15)
#define US              1000
#define MS              1000000
#define BUF             0x00400000
#define AE_BUF          0x01030000
#define AWB_BUF         0x01080000      /* 4 buffers of 4 KiB */
#define AF_BUF          0x01090000

#define FRAME_START     (1u << 12)
#define FRAME_END       (1u << 13)
#define CH0_DONE        (1u << 0)
#define AE_ZONES        (1u << 26)
#define AE_HIST         (1u << 27)
#define AWB             (1u << 30)
#define AF              (1u << 31)
/* the end's second step, and its bits with no name */
#define END_SECOND       (FRAME_END | 1u << 16)
#define END_US          328
#define END_REST        0x03ea4000
#define END_STEPS       6

#define T31_ARGS        "-machine ingenic-t31 -device image-sensor," \
                        "model=jxq03,bus=i2c0,fps=25"

static QTestState *start_on(const char *args, uint32_t size)
{
    QTestState *qts = qtest_init(args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, ISP + 0x4, size);
    /* AF: 8x8 zones of 238x134 */
    qtest_writel(qts, ISP + 0xb804, 0x80018003);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0xb808 + i * 4, 0xeeeeeeee);
        qtest_writel(qts, ISP + 0xb818 + i * 4, 0x86868686);
        qtest_writel(qts, ISP + 0xb8a8 + i * 4, AF_BUF + i * 0x1000);
    }
    qtest_writel(qts, ISP + 0xb828, 0xc8f1);
    qtest_writel(qts, ISP + 0xb8b8, 3);
    /* AE: its zones and histogram */
    qtest_writel(qts, ISP + 0xa004, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0xa008 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0xa018 + i * 4, 0x24242424);
    }
    qtest_writel(qts, ISP + 0xa02c, AE_BUF);
    qtest_writel(qts, ISP + 0xa03c, AE_BUF + 0x1000);
    qtest_writel(qts, ISP + 0xa000, 1);
    /* AWB */
    qtest_writel(qts, ISP + 0xb004, 15u << 28 | 1 << 16 | 15 << 12 | 1);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0xb008 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0xb018 + i * 4, 0x24242424);
        qtest_writel(qts, ISP + 0xb03c + i * 4, AWB_BUF + i * 0x1000);
    }
    qtest_writel(qts, ISP + 0xb038, 1 << 16 | 240 << 8 | 9);
    qtest_writel(qts, ISP + 0xb04c, 3);
    qtest_writel(qts, ISP + 0xb000, 1);
    /* channel 0, 64x64, one buffer */
    qtest_writel(qts, ISP + CH0 + 0x00, 64 << 16 | 64);
    qtest_writel(qts, ISP + CH0 + 0x80, 64);
    qtest_writel(qts, ISP + CH0 + 0x98, 64);
    qtest_writel(qts, ISP + CH0 + 0x6c, BUF);
    qtest_writel(qts, ISP + CH0 + 0x84, BUF + 0x1000);
    qtest_writel(qts, ISP + CH_EN, 1);
    return qts;
}

static QTestState *start(void)
{
    return start_on(T31_ARGS, 1920 << 16 | 1080);
}

static uint32_t sta(QTestState *qts)
{
    return qtest_readl(qts, ISP + INT_STA);
}

/*
 * The VIC's bit as it takes the frame in, the core's frame start a few
 * lines on, the statistics not before the frame's end
 */
static void test_start(void)
{
    QTestState *qts = start();

    qtest_writel(qts, ISP + VIC_CTRL, 1);
    g_assert_cmphex(qtest_readl(qts, ISP + VIC_STA) & 1, ==, 1);
    g_assert_cmphex(sta(qts), ==, 0);
    /* served just in time: the start is at its own */
    qtest_clock_step(qts, 700 * US);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_clock_step(qts, 6 * US);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_clock_step(qts, US);
    g_assert_cmphex(sta(qts), ==, FRAME_START);
    qtest_clock_step(qts, 2 * MS - 707 * US);
    g_assert_cmphex(sta(qts), ==, FRAME_START);
    qtest_clock_step(qts, END_NS - 2 * MS - US);
    g_assert_cmphex(sta(qts), ==, FRAME_START);
    qtest_quit(qts);
}

/*
 * The frame's end: the statistics, the channel's done, the frame end and the
 * rest within 0.33 ms, none of them before it
 */
static void test_end(void)
{
    QTestState *qts = start();

    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_clock_step(qts, 2 * MS);
    qtest_writel(qts, ISP + INT_CLR, sta(qts));
    qtest_clock_step(qts, END_NS - 2 * MS - US);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_clock_step(qts, US);
    g_assert_cmphex(sta(qts), ==, AF);
    qtest_clock_step(qts, END_US * US);
    g_assert_cmphex(sta(qts), ==, AE_ZONES | AE_HIST | AWB | CH0_DONE |
                                  AF | END_SECOND | END_REST);
    qtest_writel(qts, ISP + INT_CLR, sta(qts));
    /* the next frame: the VIC's bit first, again */
    qtest_clock_step(qts, FRAME_NS - END_NS - END_US * US);
    g_assert_cmphex(qtest_readl(qts, ISP + VIC_STA) & 1, ==, 1);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_quit(qts);
}

/*
 * A handler late with the VIC's interrupt: the core's frame start waits for
 * it, so that both are taken, but no longer than 2 ms
 */
static void test_start_late(void)
{
    QTestState *qts = start();

    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_clock_step(qts, 1500 * US);
    g_assert_cmphex(qtest_readl(qts, ISP + VIC_STA) & 1, ==, 1);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_clock_step(qts, 49 * US);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_clock_step(qts, US);
    g_assert_cmphex(sta(qts), ==, FRAME_START);
    qtest_writel(qts, ISP + INT_CLR, FRAME_START);

    /* the next frame's VIC interrupt is not served at all */
    qtest_clock_step(qts, FRAME_NS - 1550 * US);
    g_assert_cmphex(qtest_readl(qts, ISP + VIC_STA) & 1, ==, 1);
    qtest_writel(qts, ISP + INT_CLR, ~0u);
    qtest_clock_step(qts, 2706 * US);
    g_assert_cmphex(sta(qts) & FRAME_START, ==, 0);
    qtest_clock_step(qts, US);
    g_assert_cmphex(sta(qts) & FRAME_START, ==, FRAME_START);

    /* a VIC stopped as it waits: no frame start */
    qtest_writel(qts, ISP + VIC_CTRL, 4);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_writel(qts, ISP + INT_CLR, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_clock_step(qts, MS);
    qtest_writel(qts, ISP + VIC_CTRL, 4);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_clock_step(qts, 5 * MS);
    g_assert_cmphex(sta(qts), ==, 0);
    qtest_quit(qts);
}

static void wait_status(QTestState *qts, const char *key, const char *busy)
{
    for (int i = 0; i < 6000; i++) {
        QDict *rsp = qtest_qmp(qts, "{ 'execute': %s }", key);
        QDict *ret = qdict_get_qdict(rsp, "return");
        const char *st = qdict_get_try_str(ret, "status");
        bool done = st && strcmp(st, busy) && strcmp(st, "setup") &&
                    strcmp(st, "device");

        if (done) {
            g_assert_cmpstr(st, !=, "failed");
            qobject_unref(rsp);
            return;
        }
        qobject_unref(rsp);
        g_usleep(10000);
    }
    g_assert_not_reached();
}

/*
 * Saved while the frame start waits, for its time or (@data) for the VIC's
 * interrupt to be served: the loading QEMU raises it, and not at once
 */
static void test_migrate(const void *data)
{
    g_autofree char *path = g_strdup_printf("%s/ingenic-isp-irq-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src = start(), *dst;

    qtest_writel(src, ISP + VIC_CTRL, 1);
    qtest_clock_step(src, data ? MS : 100 * US);
    g_assert_cmphex(sta(src), ==, 0);
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = qtest_initf(T31_ARGS " -incoming %s", uri);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    g_assert_cmphex(sta(dst), ==, 0);
    qtest_writel(dst, ISP + VIC_CLR, 1);
    qtest_clock_step(dst, 3 * MS);
    g_assert_cmphex(sta(dst), ==, FRAME_START);

    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

/* The bits each look at the core's word finds in @ns, 10 us apart, served */
static unsigned t31_run(QTestState *qts, int64_t ns, uint32_t *bits,
                        int64_t *at, unsigned max)
{
    unsigned n = 0;

    for (int64_t t = 0; t < ns; t += 10 * US) {
        uint32_t v = sta(qts);

        if (v) {
            g_assert_cmpuint(n, <, max);
            qtest_writel(qts, ISP + INT_CLR, v);
            bits[n] = v;
            at[n++] = t;
        }
        v = qtest_readl(qts, ISP + VIC_STA);
        qtest_writel(qts, ISP + VIC_CLR, v);
        qtest_clock_step(qts, 10 * US);
    }
    return n;
}

static const uint32_t t31_steps[END_STEPS] = {
    AF, END_SECOND, 1u << 14 | 1u << 17 | AE_ZONES | AE_HIST | AWB,
    1u << 19 | 1u << 21 | 1u << 22, 1u << 24,
    1u << 25 | 1u << 23 | CH0_DONE,
};

/* The channel's done read and its buffer given again */
static void t31_push(QTestState *qts)
{
    qtest_readl(qts, ISP + CH0 + 0x74);
    qtest_readl(qts, ISP + CH0 + 0x8c);
    qtest_writel(qts, ISP + CH0 + 0x6c, BUF);
    qtest_writel(qts, ISP + CH0 + 0x84, BUF + 0x1000);
}

/*
 * Served at once, a frame is seven interrupts of the core, at their times: 3
 * lines of the sensor (25 us each) after AF's bit, and 2, 6, 10, 17 and 25 of
 * the core's rows (2020 clocks at 200 MHz, 10.1 us) after that
 */
static void test_steps(void)
{
    static const int64_t us[END_STEPS] = { 0, 95, 135, 176, 246, 327 };
    QTestState *qts = start();
    uint32_t bits[16];
    int64_t at[16];

    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    for (int f = 0; f < 3; f++) {
        unsigned n = t31_run(qts, END_NS + MS, bits, at, ARRAY_SIZE(bits));

        g_assert_cmpuint(n, ==, 1 + END_STEPS);
        g_assert_cmphex(bits[0], ==, FRAME_START);
        g_assert_cmpint(at[0], ==, 710 * US);
        for (unsigned i = 0; i < END_STEPS; i++) {
            g_assert_cmphex(bits[1 + i], ==, t31_steps[i]);
            /* the last comes 21 us on, but not within 50 of the serving */
            g_assert_cmpint(at[1 + i], >=, END_NS + us[i] * US);
            g_assert_cmpint(at[1 + i], <=, END_NS + (us[i] + 40) * US);
        }
        t31_push(qts);
        qtest_clock_step(qts, FRAME_NS - END_NS - MS);
    }
    qtest_quit(qts);
}

/*
 * The end's bits follow the ISP's clock, as set in mid-stream: closer
 * together they are fewer interrupts. A T31X (gc4653 at 1440p) counts 5.9,
 * 6.7, 7.1, 7.7 and 7.9 at these
 */
static void test_clock(void)
{
    static const struct {
        unsigned mhz, n, rows_us;
    } c[] = {
        { 300, 6, 221 }, { 240, 7, 277 }, { 200, 7, 332 },
        { 150, 8, 443 }, { 133, 8, 498 }, { 300, 6, 221 },
    };
    const int64_t period = 33333333;
    QTestState *qts = start_on("-machine ingenic-t31 -device image-sensor,"
                               "model=gc4653,bus=i2c0,fps=30",
                               2560 << 16 | 1440);
    uint32_t bits[16];
    int64_t at[16];

    /* the MPLL at 1200 MHz */
    qtest_writel(qts, CPM_CPMPCR, 100u << 20 | 1u << 14 | 2u << 11 | 1u << 8 |
                 9);
    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    for (unsigned i = 0; i < ARRAY_SIZE(c); i++) {
        int64_t end = period / 16 * 15, last;
        unsigned n;

        qtest_writel(qts, CPM_ISPCDR, 1u << 30 | 1u << 29 |
                     (1200 / c[i].mhz - 1));
        n = t31_run(qts, end + MS, bits, at, ARRAY_SIZE(bits));
        g_assert_cmpuint(n, ==, c[i].n);
        g_assert_cmphex(bits[0], ==, FRAME_START);
        g_assert_cmphex(bits[1], ==, AF);
        g_assert_cmphex(bits[n - 1] & CH0_DONE, ==, CH0_DONE);
        last = at[n - 1] - end;
        g_assert_cmpint(last, >=, (62 + c[i].rows_us) * US - 10 * US);
        g_assert_cmpint(last, <=, (62 + c[i].rows_us) * US + 60 * US);
        t31_push(qts);
        qtest_clock_step(qts, period - QEMU_ALIGN_UP(end + MS, 10 * US));
    }
    qtest_quit(qts);
}

/*
 * A handler 0.4 ms late with the first step gets the channel's done with the
 * next, as it is due by then, and the others one by one
 */
static void test_late(void)
{
    QTestState *qts = start();
    uint32_t bits[16];
    int64_t at[16];

    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    t31_run(qts, END_NS, bits, at, ARRAY_SIZE(bits));
    qtest_clock_step(qts, 400 * US);
    g_assert_cmpuint(t31_run(qts, MS, bits, at, ARRAY_SIZE(bits)), ==,
                     END_STEPS);
    for (unsigned i = 0; i < END_STEPS; i++) {
        uint32_t want = t31_steps[i] & ~CH0_DONE;

        g_assert_cmphex(bits[i], ==, want | (i == 1 ? CH0_DONE : 0));
    }
    qtest_quit(qts);
}

/* A handler that does not come gets them all, 2 ms apart, in one */
static void test_unserved(void)
{
    QTestState *qts = start();

    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    qtest_clock_step(qts, 2 * MS);
    qtest_writel(qts, ISP + INT_CLR, sta(qts));
    qtest_clock_step(qts, END_NS - 2 * MS + MS);
    g_assert_cmphex(sta(qts), ==, AF);
    qtest_clock_step(qts, FRAME_NS / 2);
    qtest_writel(qts, ISP + VIC_CLR, 1);
    g_assert_cmphex(sta(qts), ==, FRAME_START | AE_ZONES | AE_HIST | AWB |
                                  CH0_DONE | AF | END_SECOND |
                                  END_REST);
    qtest_quit(qts);
}

/*
 * A VIC stopped, or the core's clock, in the steps of a frame's end: no more
 * of them, or the others once it runs again
 */
static void test_stopped(const void *data)
{
    bool gate = data;
    QTestState *qts = start();
    uint32_t bits[16];
    int64_t at[16];
    unsigned n;

    qtest_writel(qts, ISP + INT_EN, ~0u);
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    t31_run(qts, END_NS + 130 * US, bits, at, ARRAY_SIZE(bits));
    if (gate) {
        uint32_t gates = qtest_readl(qts, CPM_CLKGR0);

        qtest_writel(qts, CPM_CLKGR0, gates | 1u << 23);
        qtest_clock_step(qts, 5 * MS);
        qtest_writel(qts, CPM_CLKGR0, gates);
        g_assert_cmphex(sta(qts), ==, 0);
        n = t31_run(qts, MS, bits, at, ARRAY_SIZE(bits));
        g_assert_cmpuint(n, ==, END_STEPS - 2);
        for (unsigned i = 0; i < n; i++) {
            g_assert_cmphex(bits[i], ==, t31_steps[2 + i]);
        }
    } else {
        qtest_writel(qts, ISP + VIC_CTRL, 4);
        g_assert_cmpuint(t31_run(qts, 5 * MS, bits, at, ARRAY_SIZE(bits)), ==,
                         0);
        /* nor the core's start of a frame stopped before it */
        qtest_writel(qts, ISP + VIC_CTRL, 1);
        qtest_clock_step(qts, 100 * US);
        qtest_writel(qts, ISP + VIC_CTRL, 4);
        qtest_writel(qts, ISP + INT_CLR, sta(qts));
        g_assert_cmpuint(t31_run(qts, 5 * MS, bits, at, ARRAY_SIZE(bits)), ==,
                         0);
    }
    qtest_quit(qts);
}

/* Saved in the steps of a frame's end: the loading QEMU goes on with them */
static void test_steps_migrate(void)
{
    g_autofree char *path = g_strdup_printf("%s/ingenic-isp-irq-t31-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src = start(), *dst;
    uint32_t bits[16];
    int64_t at[16];
    unsigned n;

    qtest_writel(src, ISP + INT_EN, ~0u);
    qtest_writel(src, ISP + VIC_CTRL, 1);
    t31_run(src, END_NS + 130 * US, bits, at, ARRAY_SIZE(bits));
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = qtest_initf(T31_ARGS " -incoming %s", uri);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    /* qtest's clock starts at 0 again */
    qtest_clock_step(dst, END_NS + 130 * US);
    n = t31_run(dst, MS, bits, at, ARRAY_SIZE(bits));
    g_assert_cmpuint(n, ==, END_STEPS - 2);
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(bits[i], ==, t31_steps[2 + i]);
    }
    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

/*
 * A T41's frame, as polled on a T41NQ (gc4023) and a T41LQ (gc5603), both
 * at 30 fps: the driver's handler finds the core's bits in seven steps and
 * the VIC's in two
 */
#define T41_SIZE        (2560 << 16 | 1440)
#define T41_FIRST       (135 * MS)
#define T41_FRAME       (50 * MS)       /* fps=20 */
#define T41_A           0x40020         /* the core's enable, clear, status */
#define T41_B           0x400a0         /* its modules' done */
#define T41_C           0x400b0         /* its DMAs' */
#define T41_VIC         0x80000
#define T41_AE          (1u << 4 | 1u << 5)
#define T41_LCE         (1u << 8)       /* on at reset */
#define T41_START       (1u << 20)
#define T41_STEP_WAIT   (2 * MS)

static QTestState *t41_start(const char *args)
{
    QTestState *qts = qtest_initf("-machine ingenic-t41 -device image-sensor,"
                                  "model=gc4023,bus=i2c0,fps=20 %s", args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, 0x10000090, qtest_readl(qts, 0x10000090) & ~(1u << 27));
    qtest_writel(qts, ISP + 0x80, T41_SIZE);
    qtest_writel(qts, ISP + T41_VIC + 0x4, T41_SIZE);
    /* AE */
    qtest_writel(qts, ISP + 0x19004, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0x19008 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0x19018 + i * 4, 0x24242424);
    }
    qtest_writel(qts, ISP + 0x1902c, AE_BUF);
    qtest_writel(qts, ISP + 0x1903c, AE_BUF + 0x1000);
    qtest_writel(qts, ISP + 0x19000, 1);
    /* channel 0, 64x64, one buffer */
    qtest_writel(qts, ISP + 0xf0100, 64 << 16 | 64);
    qtest_writel(qts, ISP + 0xf012c, 64 << 16 | 64);
    qtest_writel(qts, ISP + 0xf0180, 64);
    qtest_writel(qts, ISP + 0xf0198, 64);
    qtest_writel(qts, ISP + 0xf0010, 1);
    qtest_writel(qts, ISP + 0xf0008, 1);
    qtest_writel(qts, ISP + 0x40, 1u << 20);    /* no lens correction */
    qtest_writel(qts, ISP + 0x1000, 1);
    /* as tx-isp enables them */
    qtest_writel(qts, ISP + T41_VIC + 0x1e8, 0);
    qtest_writel(qts, ISP + T41_A, 0xfffeffff);
    qtest_writel(qts, ISP + T41_B, ~0u);
    qtest_writel(qts, ISP + T41_C, 0x3f);
    qtest_writel(qts, ISP + T41_VIC, 1);
    return qts;
}

/* The buffer again, its done read */
static void t41_push(QTestState *qts)
{
    qtest_readl(qts, ISP + 0xf0174);
    qtest_readl(qts, ISP + 0xf018c);
    qtest_writel(qts, ISP + 0xf016c, BUF);
    qtest_writel(qts, ISP + 0xf0184, BUF + 0x1000);
}

typedef struct T41Step {
    uint32_t a, b, c, vic;
    int64_t at;
} T41Step;

/* A word's status, acknowledged as the driver does */
static uint32_t t41_ack(QTestState *qts, uint32_t word)
{
    uint32_t v = qtest_readl(qts, ISP + word + 8);

    qtest_writel(qts, ISP + word + 4, v);
    return v;
}

static bool t41_serve(QTestState *qts, T41Step *st)
{
    st->vic = qtest_readl(qts, ISP + T41_VIC + 0x1e0);
    qtest_writel(qts, ISP + T41_VIC + 0x1f0, st->vic);
    st->a = t41_ack(qts, T41_A);
    st->b = t41_ack(qts, T41_B);
    st->c = t41_ack(qts, T41_C);
    return st->a || st->b || st->c || st->vic;
}

/* Serves for @ns, looking every 10 us; what each look that found bits had */
static unsigned t41_run(QTestState *qts, int64_t ns, T41Step *st, unsigned max)
{
    unsigned n = 0;

    for (int64_t t = 0; t < ns; t += 10 * US) {
        g_assert_cmpuint(n, <, max);
        if (t41_serve(qts, &st[n])) {
            st[n++].at = t;
        }
        qtest_clock_step(qts, 10 * US);
    }
    return n;
}

static T41Step t41_all(const T41Step *st, unsigned n)
{
    T41Step all = { 0 };

    for (unsigned i = 0; i < n; i++) {
        all.a |= st[i].a;
        all.b |= st[i].b;
        all.c |= st[i].c;
        all.vic |= st[i].vic;
    }
    return all;
}

static void t41_check(const T41Step *st, unsigned n)
{
    static const T41Step want[] = {
        { .a = T41_AE },
        { .b = 0x3800013e, .vic = 1 },
        { .a = T41_LCE, .b = 0x4403fec0, .c = 0xd },
        { .a = 1, .b = 0x82fc0000 & 0x7effffff },
        { .vic = 1 << 4 },
        { .b = 1 },
        { .a = T41_START },
    };

    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(st[i].a, ==, want[i].a);
        g_assert_cmphex(st[i].b, ==, want[i].b);
        g_assert_cmphex(st[i].c, ==, want[i].c);
        g_assert_cmphex(st[i].vic, ==, want[i].vic);
    }
    /* the frame done some 0.6 ms on, its last bits before the next's start */
    g_assert_cmpint(st[1].at - st[0].at, >, 500 * US);
    g_assert_cmpint(st[1].at - st[0].at, <, 1000 * US);
    g_assert_cmpint(st[3].at - st[1].at, <, 400 * US);
}

static void test_t41_steps(void)
{
    QTestState *qts = t41_start("");
    T41Step st[16];

    /* the first frame's starts come with it: none came before */
    t41_push(qts);
    qtest_clock_step(qts, T41_FIRST);
    g_assert_true(t41_serve(qts, &st[0]));
    g_assert_cmphex(st[0].a, ==, T41_AE | T41_START);
    g_assert_cmphex(st[0].b, ==, 1);
    g_assert_cmphex(st[0].vic, ==, 1 << 4);
    t41_run(qts, T41_FRAME - 20 * US, st, ARRAY_SIZE(st));

    for (int f = 0; f < 3; f++) {
        t41_push(qts);
        t41_check(st, t41_run(qts, T41_FRAME, st, ARRAY_SIZE(st)));
    }
    qtest_quit(qts);
}

/* A step waits for the last one to be served, but not for ever */
static void test_t41_unserved(void)
{
    QTestState *qts = t41_start("");
    T41Step st, last[16];

    qtest_clock_step(qts, T41_FIRST);
    t41_run(qts, T41_FRAME - 10 * US, last, ARRAY_SIZE(last));
    qtest_clock_step(qts, 100 * US);
    g_assert_cmphex(qtest_readl(qts, ISP + T41_A + 8), ==, T41_AE);
    qtest_clock_step(qts, MS);
    g_assert_cmphex(qtest_readl(qts, ISP + T41_VIC + 0x1e0), ==, 0);
    /* seven waits, and the sensor's blanking */
    qtest_clock_step(qts, 7 * T41_STEP_WAIT + 14 * MS);
    g_assert_true(t41_serve(qts, &st));
    g_assert_cmphex(st.a, ==, T41_AE | T41_LCE | T41_START);
    g_assert_cmphex(st.b, ==, 0x7effffff);
    g_assert_cmphex(st.c, ==, 0xd);
    g_assert_cmphex(st.vic, ==, 0x11);
    qtest_quit(qts);
}

/* A VIC stopped in a frame's steps raises no more of them */
static void test_t41_stop(void)
{
    QTestState *qts = t41_start("");
    T41Step st[16];

    qtest_clock_step(qts, T41_FIRST);
    g_assert_true(t41_serve(qts, &st[0]));
    qtest_writel(qts, ISP + T41_VIC, 1 << 1);           /* reset */
    g_assert_cmpuint(t41_run(qts, 15 * MS, st, ARRAY_SIZE(st)), ==, 0);
    qtest_quit(qts);
}

/*
 * A T40's, as polled on a T40XP (imx307, 30 fps); the driver's frame start is
 * 13. The second pipeline's (here with no channel) come together
 */
#define T40_ARGS_FPS(n) "-machine ingenic-t40 -device image-sensor," \
                        "model=gc4653,bus=i2c0,fps=" #n
#define T40_ARGS        T40_ARGS_FPS(20)
#define T40_CH0         0x16100
#define T40_AE          (1u << 4 | 1u << 5)
#define T40_START       (1u << 13)
#define T40_RAM         (1u << 7 | 1u << 8)     /* GSM, LCE */
#define T40_MODULES     (1u << 25 | 1u << 27 | 1u << 29)

static void t40_ae(QTestState *qts)
{
    qtest_writel(qts, ISP + 0x19004, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0x19008 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0x19018 + i * 4, 0x24242424);
    }
    qtest_writel(qts, ISP + 0x1902c, AE_BUF);
    qtest_writel(qts, ISP + 0x1903c, AE_BUF + 0x1000);
    qtest_writel(qts, ISP + 0x19000, 1);
}

/* Blocks for the LCE of the frame's whole size, and the GSM */
static void t40_ram(QTestState *qts)
{
    qtest_writel(qts, ISP + 0xe000, (T41_SIZE & 0xffff) / 5 << 16 |
                                    (T41_SIZE >> 16) / 9);
    qtest_writel(qts, ISP + 0x1b020, 0x4080);
    qtest_writel(qts, ISP + 0x1b060, 0x4080);
}

/* As the handler takes them: the banks and histograms given back */
static void t40_ram_ack(QTestState *qts)
{
    qtest_writel(qts, ISP + 0xe010, 1);
    qtest_writel(qts, ISP + 0xe010, 1 << 16);
    qtest_writel(qts, ISP + 0x1b000, 1);
    qtest_writel(qts, ISP + 0x1b040, 1);
}

static void t40_push(QTestState *qts)
{
    qtest_readl(qts, ISP + T40_CH0 + 0x74);
    qtest_readl(qts, ISP + T40_CH0 + 0x8c);
    qtest_writel(qts, ISP + T40_CH0 + 0x6c, BUF);
    qtest_writel(qts, ISP + T40_CH0 + 0x84, BUF + 0x1000);
}

static QTestState *t40_start_all(const char *args)
{
    QTestState *qts = qtest_init(args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, ISP + 0x80, T41_SIZE);
    qtest_writel(qts, ISP + T41_VIC + 0x4, T41_SIZE);
    t40_ae(qts);
    t40_ram(qts);
    qtest_writel(qts, ISP + T40_CH0, 64 << 16 | 64);
    qtest_writel(qts, ISP + T40_CH0 + 0x80, 64);
    qtest_writel(qts, ISP + T40_CH0 + 0x98, 64);
    t40_push(qts);
    qtest_writel(qts, ISP + 0x16008, 1);
    /* as tx-isp enables them */
    qtest_writel(qts, ISP + T41_VIC + 0x1e8, 0);
    qtest_writel(qts, ISP + T41_A, ~0u);
    qtest_writel(qts, ISP + T41_B, T40_MODULES);
    qtest_writel(qts, ISP + T41_VIC, 1);
    return qts;
}

static QTestState *t40_start(const char *args)
{
    g_autofree char *all = g_strdup_printf(T40_ARGS " %s", args);

    return t40_start_all(all);
}

static void t40_check(const T41Step *st, unsigned n)
{
    static const T41Step want[] = {
        { .vic = 1 },
        { .a = T40_AE, .b = 1u << 29 },
        { .a = CH0_DONE | T40_RAM, .b = 1u << 25 | 1u << 27 },
        { .vic = 1 << 4 },
        { .a = T40_START },
        { .a = 1u << 14 },
    };

    g_assert_cmpuint(n, ==, ARRAY_SIZE(want));
    for (unsigned i = 0; i < n; i++) {
        g_assert_cmphex(st[i].a, ==, want[i].a);
        g_assert_cmphex(st[i].b, ==, want[i].b);
        g_assert_cmphex(st[i].vic, ==, want[i].vic);
    }
}

static void test_t40_steps(void)
{
    QTestState *qts = t40_start("");
    T41Step st[16], all;

    /* the first frame's starts come with it */
    g_assert_true(t41_serve(qts, &st[0]));
    g_assert_cmphex(st[0].a, ==, T40_START);
    g_assert_cmphex(st[0].vic, ==, 1 << 4);
    t41_run(qts, T41_FRAME - 20 * US, st, ARRAY_SIZE(st));
    t40_push(qts);
    qtest_clock_step(qts, 20 * US);
    for (int f = 0; f < 2; f++) {
        t40_check(st, t41_run(qts, T41_FRAME - 20 * US, st, ARRAY_SIZE(st)));
        t40_push(qts);
        qtest_clock_step(qts, 20 * US);
    }
    /* its interrupts switched off, a frame's bits do not wait in the status */
    qtest_writel(qts, ISP + T41_A, 0);
    all = t41_all(st, t41_run(qts, T41_FRAME, st, ARRAY_SIZE(st)));
    g_assert_cmphex(all.a, ==, 0);
    g_assert_cmphex(all.b, ==, T40_MODULES);
    g_assert_cmphex(all.vic, ==, 0x11);
    qtest_writel(qts, ISP + T41_A, ~0u);
    /* a reset of the core in a frame: the VIC's bits still come */
    qtest_writel(qts, ISP + 0x24, 1);
    g_assert_cmpuint(t41_run(qts, 20 * MS, st, ARRAY_SIZE(st)), ==, 2);
    g_assert_cmphex(st[0].a | st[1].a | st[0].b | st[1].b, ==, 0);
    g_assert_cmphex(st[0].vic, ==, 1);
    g_assert_cmphex(st[1].vic, ==, 1 << 4);
    /* and a stop of the VIC: nothing */
    qtest_clock_step(qts, T41_FRAME - 20 * MS);
    qtest_writel(qts, ISP + T41_VIC, 1 << 1);           /* reset */
    g_assert_cmpuint(t41_run(qts, 20 * MS, st, ARRAY_SIZE(st)), ==, 0);
    qtest_quit(qts);
}

static void test_t40_migrate(void)
{
    g_autofree char *path = g_strdup_printf("%s/ingenic-isp-irq-t40-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src = t40_start(""), *dst;
    T41Step st[16];
    uint32_t sum = 0;

    t41_run(src, T41_FRAME - 20 * US, st, ARRAY_SIZE(st));
    t40_push(src);
    qtest_clock_step(src, 20 * US);
    g_assert_false(t41_serve(src, st));
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = qtest_initf(T40_ARGS " -incoming %s", uri);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    /* qtest's clock starts at 0 again */
    qtest_clock_step(dst, T41_FRAME);
    t40_check(st, t41_run(dst, 25 * MS, st, ARRAY_SIZE(st)));
    /* the statistics came along: a bank and both histograms, unread */
    g_assert_cmphex(qtest_readl(dst, ISP + 0xe014) & 0x101, !=, 0);
    g_assert_cmpuint(qtest_readl(dst, ISP + 0x1b004), ==, 1);
    qtest_writel(dst, ISP + 0x501a0, 0x201);
    for (int i = 0; i < 256; i++) {
        sum += qtest_readl(dst, ISP + 0x501a8);
    }
    g_assert_cmpuint(sum, ==, (T41_SIZE >> 16) * (T41_SIZE & 0xffff) / 2);
    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

/* A T40XP's: both GSM flags and one of the LCE's banks rise with their bits */
static void test_t40_ram(void)
{
    QTestState *qts = t40_start("");
    T41Step run[16], st;

    t41_run(qts, T41_FRAME - 20 * US, run, ARRAY_SIZE(run));
    t40_ram_ack(qts);
    t40_push(qts);
    qtest_clock_step(qts, 20 * US);
    for (int f = 0; f < 4; f++) {
        uint32_t gone = 0;
        unsigned i;

        for (i = 0; i < 1000; i++) {
            uint32_t flags = qtest_readl(qts, ISP + 0x1b004) |
                             qtest_readl(qts, ISP + 0x1b044) |
                             (qtest_readl(qts, ISP + 0xe014) & 0x101);

            t41_serve(qts, &st);
            gone |= st.a;
            if (st.a & T40_RAM) {
                g_assert_cmphex(st.a & T40_RAM, ==, T40_RAM);
                break;
            }
            g_assert_cmphex(flags, ==, 0);
            qtest_clock_step(qts, 10 * US);
        }
        g_assert_cmpuint(i, <, 1000);
        g_assert_cmphex(gone & T40_AE, ==, T40_AE);
        g_assert_cmpuint(qtest_readl(qts, ISP + 0x1b004), ==, 1);
        g_assert_cmpuint(qtest_readl(qts, ISP + 0x1b044), ==, 1);
        /* the banks in turn: the first frame's was 0, this one's 1 */
        g_assert_cmphex(qtest_readl(qts, ISP + 0xe014), ==,
                        f & 1 ? 0x00001 : 0x10100);
        t40_ram_ack(qts);
        t40_push(qts);
        t41_run(qts, T41_FRAME - i * 10 * US, run, ARRAY_SIZE(run));
    }
    qtest_quit(qts);
}

/*
 * A handler so late that frames overtake each other's steps: the LCE's bit
 * never comes without a bank to take
 */
static void test_t40_lce_late(void)
{
    QTestState *qts = t40_start_all(T40_ARGS_FPS(200));
    unsigned served = 0;
    T41Step st;

    for (int i = 0; i < 2000; i++) {
        t41_serve(qts, &st);
        if (st.a & (1u << 8)) {
            g_assert_cmphex(qtest_readl(qts, ISP + 0xe014) & 0x101, !=, 0);
            t40_ram_ack(qts);
            served++;
        }
        /* two frames late, then quick */
        qtest_clock_step(qts, i % 100 ? 100 * US : 12 * MS);
    }
    g_assert_cmpuint(served, >, 20);
    qtest_quit(qts);
}

/* Two sensors: pipeline 1's frames neither step nor touch pipeline 0's */
static void test_t40_second(void)
{
    QTestState *qts = t40_start("-device image-sensor,model=gc4653,bus=i2c1,"
                                "input=1,fps=20");
    T41Step st[16];

    t41_run(qts, 2 * MS, st, ARRAY_SIZE(st));
    qtest_writel(qts, ISP + 0x90000 + 0x4, T41_SIZE);
    qtest_writel(qts, ISP + 0x90000, 1);
    g_assert_cmphex(qtest_readl(qts, ISP + 0x901e0) & 0x11, ==, 0x11);
    /* its frame's module bits, and none of pipeline 0's with them */
    t41_serve(qts, &st[0]);
    g_assert_cmphex(st[0].b, ==, T40_MODULES);
    g_assert_cmphex(st[0].a, ==, 0);
    qtest_quit(qts);
}

/*
 * The handler of one frame still at work in the next's passes, when the
 * BQL is out: its acknowledgements of the modules' and DMAs' words take
 * effect at once, and none of them is made again after the frame's own bits
 */
static void test_ack_in_pass(const void *data)
{
    bool t41 = data;
    QTestState *qts;
    T41Step st, run[16];
    QDict *rsp;

    if (t41) {
        qts = t41_start("-global ingenic-isp.x-poke="
                        "0x400a4=0xffffffff,0x400b4=0xffffffff");
        qtest_clock_step(qts, T41_FIRST + 5 * MS);
    } else {
        qts = qtest_init("-machine ingenic-t40 -device image-sensor,"
                         "model=jxq03,bus=i2c0,fps=20 -global ingenic-isp."
                         "x-poke=0x400a4=0xffffffff");
        qtest_writel(qts, CPM_CLKGR0, 0);
        qtest_writel(qts, ISP + 0x80, 1920 << 16 | 1080);
        qtest_writel(qts, ISP + 0x19004, 0xf001f001);
        for (int i = 0; i < 4; i++) {
            qtest_writel(qts, ISP + 0x19008 + i * 4, 0x40404040);
            qtest_writel(qts, ISP + 0x19018 + i * 4, 0x24242424);
        }
        qtest_writel(qts, ISP + 0x1902c, AE_BUF);
        qtest_writel(qts, ISP + 0x1903c, AE_BUF + 0x1000);
        qtest_writel(qts, ISP + 0x19000, 1);
        qtest_writel(qts, ISP + T41_B, ~0u);
        qtest_writel(qts, ISP + T41_VIC, 1);
    }
    /* unserved until the next frame's passes, and on a T40 its frame done */
    qtest_clock_step(qts, T41_FRAME + (t41 ? -4 : 12) * MS);
    rsp = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': {'path': "
                    "'/machine/soc/isp', 'property': 'x-poke-passes'}}");
    g_assert_cmpint(qdict_get_int(rsp, "return"), >, 0);
    qobject_unref(rsp);
    t41_serve(qts, &st);
    if (t41) {
        /* the last frame's are gone, its own are to come */
        g_assert_cmphex(st.b, ==, 0);
        g_assert_cmphex(st.c, ==, 0);
        st = t41_all(run, t41_run(qts, 20 * MS, run, ARRAY_SIZE(run)));
        g_assert_cmphex(st.b, ==, 0x7effffff);
        g_assert_cmphex(st.c, ==, 0xd);
    } else {
        g_assert_cmphex(st.b, ==, 1u << 25 | 1u << 27 | 1u << 29);
    }
    qtest_quit(qts);
}

/* Saved between two steps: the loading QEMU goes on with the next */
static void test_t41_migrate(void)
{
    g_autofree char *path = g_strdup_printf("%s/ingenic-isp-irq-t41-%d.state",
                                            g_get_tmp_dir(), getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    QTestState *src = t41_start(""), *dst;
    T41Step st[16], all;
    unsigned n;

    qtest_clock_step(src, T41_FIRST);
    g_assert_true(t41_serve(src, st));
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = qtest_initf("-machine ingenic-t41 -device image-sensor,"
                      "model=gc4023,bus=i2c0,fps=20 -incoming %s", uri);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    /* qtest's clock starts at 0 again */
    qtest_clock_step(dst, T41_FIRST);
    g_assert_false(t41_serve(dst, st));
    n = t41_run(dst, 15 * MS, st, ARRAY_SIZE(st));
    g_assert_cmpuint(n, ==, 6);
    all = t41_all(st, n);
    g_assert_cmphex(all.a, ==, T41_LCE | T41_START);
    g_assert_cmphex(all.b, ==, 0x7effffff);
    g_assert_cmphex(all.c, ==, 0xd);
    g_assert_cmphex(all.vic, ==, 0x11);

    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

/*
 * The LCE's two banks fill in turn, one still unread not again. Handed back
 * in the next frames' passes, as above, bank 0 is free for the third frame
 */
static void test_lce_bank_in_pass(void)
{
    QTestState *qts = t41_start("-global ingenic-isp.x-poke=0xe010=1");

    qtest_clock_step(qts, T41_FIRST + 5 * MS);
    g_assert_cmphex(qtest_readl(qts, ISP + 0xe014) & 0x101, ==, 0x001);
    qtest_clock_step(qts, T41_FRAME);
    g_assert_cmphex(qtest_readl(qts, ISP + 0xe014) & 0x101, ==, 0x100);
    qtest_clock_step(qts, T41_FRAME);
    g_assert_cmphex(qtest_readl(qts, ISP + 0xe014) & 0x101, ==, 0x101);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    qtest_add_func("/ingenic-isp-irq/t31/start", test_start);
    qtest_add_func("/ingenic-isp-irq/t31/end", test_end);
    qtest_add_func("/ingenic-isp-irq/t31/start-late", test_start_late);
    qtest_add_data_func("/ingenic-isp-irq/t31/migrate", NULL, test_migrate);
    qtest_add_data_func("/ingenic-isp-irq/t31/migrate-late", (void *)true,
                        test_migrate);
    qtest_add_func("/ingenic-isp-irq/t31/steps", test_steps);
    qtest_add_func("/ingenic-isp-irq/t31/clock", test_clock);
    qtest_add_func("/ingenic-isp-irq/t31/late", test_late);
    qtest_add_func("/ingenic-isp-irq/t31/unserved", test_unserved);
    qtest_add_data_func("/ingenic-isp-irq/t31/gate", (void *)true,
                        test_stopped);
    qtest_add_data_func("/ingenic-isp-irq/t31/stop", NULL, test_stopped);
    qtest_add_func("/ingenic-isp-irq/t31/steps-migrate", test_steps_migrate);
    qtest_add_func("/ingenic-isp-irq/t40/steps", test_t40_steps);
    qtest_add_func("/ingenic-isp-irq/t40/migrate", test_t40_migrate);
    qtest_add_func("/ingenic-isp-irq/t40/ram", test_t40_ram);
    qtest_add_func("/ingenic-isp-irq/t40/lce-late", test_t40_lce_late);
    qtest_add_func("/ingenic-isp-irq/t40/second", test_t40_second);
    qtest_add_func("/ingenic-isp-irq/t41/steps", test_t41_steps);
    qtest_add_func("/ingenic-isp-irq/t41/unserved", test_t41_unserved);
    qtest_add_func("/ingenic-isp-irq/t41/stop", test_t41_stop);
    qtest_add_func("/ingenic-isp-irq/t41/migrate", test_t41_migrate);
    qtest_add_data_func("/ingenic-isp-irq/t41/ack-in-pass", (void *)true,
                        test_ack_in_pass);
    qtest_add_data_func("/ingenic-isp-irq/t40/ack-in-pass", NULL,
                        test_ack_in_pass);
    qtest_add_func("/ingenic-isp-irq/t41/lce-bank-in-pass",
                   test_lce_bank_in_pass);
    return g_test_run();
}
