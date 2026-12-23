/*
 * QTest testcase for a T40's and a T41's done FIFOs
 *
 * An MSCA channel queues the address of each frame it puts out, whether the
 * guest has read the last one or not. Read on a T40XP and a T41NQ while they
 * streamed: the status word's empty bit, count and pointers (mod 5); that an
 * entry left behind, two dones having come as one interrupt, stays, every
 * later read giving the frame before; and that with two buffers half the
 * frames are lost then, a frame taking only a buffer queued before it begins
 * (seen on the T40XP), or all of them once both buffers are in the FIFO. The
 * sixth entry's loss, with its data landing, is a T31X's.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define ISP             0x13300000
#define CPM_CLKGR0      0x10000020
#define CPM_CIMCDR      0x10000090
#define CORE_RESET      0x00024
#define INT_EN          0x40020
#define INT_CLR         0x40024
#define INT_STA         0x40028
#define VIC_CTRL        0x80000
#define MS              1000000
#define FRAME_NS        (40 * MS)       /* fps=25 */
#define LOOK_NS         (20 * MS)       /* mid-frame, the last one's done up */
#define BUF             0x00400000
#define BUF_SIZE        0x2000
#define W               64
#define H               64

/* a channel's */
#define Y_PUSH          0x6c
#define DONE_Y          0x74
#define DONE_STA        0x7c
#define Y_STRIDE        0x80
#define UV_PUSH         0x84
#define DONE_UV         0x8c
#define UV_STRIDE       0x98
#define CLR_DONE_Y      0xa4
#define CLR_DONE_UV     0xa8

typedef struct Part {
    const char *machine;
    uint32_t ch_en, ch;
    unsigned n;                 /* the channel its driver reads once */
    uint32_t vic_size, latch;   /* T41: its frame size, the MSCA's latch */
    int64_t first;              /* its first frame, from the VIC's start */
} Part;

static const Part t40 = {
    .machine = "ingenic-t40", .ch_en = 0x16008, .ch = 0x16100, .n = 1,
};

static const Part t41 = {
    .machine = "ingenic-t41", .ch_en = 0xf0008, .ch = 0xf0100, .n = 0,
    .vic_size = 0x80, .latch = 0xf0010, .first = 135 * MS,
};

static uint32_t reg(const Part *p, uint32_t off)
{
    return ISP + p->ch + p->n * 0x100 + off;
}

static uint32_t buf(unsigned i)
{
    return BUF + i * BUF_SIZE;
}

static void push(QTestState *qts, const Part *p, uint32_t y)
{
    qtest_writel(qts, reg(p, Y_PUSH), y);
    qtest_writel(qts, reg(p, UV_PUSH), y + W * H);
}

static uint32_t status(QTestState *qts, const Part *p)
{
    return qtest_readl(qts, reg(p, DONE_STA));
}

static uint32_t pop(QTestState *qts, const Part *p)
{
    uint32_t y = qtest_readl(qts, reg(p, DONE_Y));

    if (y) {
        g_assert_cmphex(qtest_readl(qts, reg(p, DONE_UV)), ==, y + W * H);
    }
    return y;
}

/* The channel's done, served as the driver does: acknowledged, then read */
static bool served(QTestState *qts, const Part *p)
{
    uint32_t sta = qtest_readl(qts, ISP + INT_STA);

    qtest_writel(qts, ISP + INT_CLR, sta);
    return sta & (1u << p->n);
}

static void setup(QTestState *qts, const Part *p)
{
    qtest_writel(qts, reg(p, 0), W << 16 | H);
    qtest_writel(qts, reg(p, Y_STRIDE), W);
    qtest_writel(qts, reg(p, UV_STRIDE), W);
    qtest_writel(qts, ISP + p->ch_en, 1u << p->n);
    if (p->latch) {
        qtest_writel(qts, ISP + p->latch, 1);
    }
    qtest_writel(qts, ISP + INT_EN, UINT32_MAX);
}

static QTestState *start(const Part *p, const char *args)
{
    QTestState *qts = qtest_initf("-machine %s -device image-sensor,"
                                  "model=jxq03,bus=i2c0,fps=25 %s",
                                  p->machine, args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, CPM_CIMCDR, 0);
    return qts;
}

/* Streaming with @bufs buffers, in the middle of a frame, the first out */
static QTestState *stream(const Part *p, unsigned bufs)
{
    QTestState *qts = start(p, "");

    setup(qts, p);
    for (unsigned i = 0; i < bufs; i++) {
        push(qts, p, buf(i));
    }
    if (p->vic_size) {
        qtest_writel(qts, ISP + p->vic_size, W << 16 | H);
    }
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_clock_step(qts, p->first + LOOK_NS);
    return qts;
}

/* Two frames out, their dones come as one, and one entry read of the two */
static QTestState *parked(const Part *p)
{
    QTestState *qts = stream(p, 2);

    g_assert_cmphex(status(qts, p), ==, 0x10100);
    qtest_clock_step(qts, FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x20200);
    g_assert_true(served(qts, p));
    g_assert_false(served(qts, p));
    g_assert_cmphex(pop(qts, p), ==, buf(0));
    g_assert_cmphex(status(qts, p), ==, 0x21100);
    return qts;
}

/* Read in time, every frame goes out, a buffer given back mid-frame too */
static void test_read(const void *data)
{
    const Part *p = data;
    QTestState *qts = stream(p, 2);

    for (unsigned i = 0; i < 11; i++) {
        unsigned rd = i % 5, wr = (i + 1) % 5;

        g_assert_cmphex(status(qts, p), ==, wr << 16 | rd << 12 | 0x100);
        g_assert_true(served(qts, p));
        g_assert_cmphex(pop(qts, p), ==, buf(i % 2));
        g_assert_cmphex(status(qts, p), ==, wr << 16 | wr << 12 | 1);
        g_assert_cmphex(pop(qts, p), ==, 0);
        g_assert_cmphex(status(qts, p), ==, wr << 16 | wr << 12 | 1);
        push(qts, p, buf(i % 2));
        qtest_clock_step(qts, FRAME_NS);
    }
    qtest_quit(qts);
}

/* One buffer: each frame's is given back as the next runs, none is lost */
static void test_one(const void *data)
{
    const Part *p = data;
    QTestState *qts = stream(p, 1);

    for (unsigned i = 0; i < 6; i++) {
        g_assert_true(served(qts, p));
        g_assert_cmphex(pop(qts, p), ==, buf(0));
        push(qts, p, buf(0));
        qtest_clock_step(qts, FRAME_NS);
    }
    qtest_quit(qts);
}

/* An entry left behind: half the frames, each read a frame old */
static void test_merged(const void *data)
{
    const Part *p = data;
    QTestState *qts = parked(p);
    uint32_t y = buf(0);

    for (unsigned i = 0; i < 6; i++) {
        uint32_t sta = status(qts, p);

        push(qts, p, y);
        /* queued since the frame began, so this one has none */
        qtest_clock_step(qts, FRAME_NS);
        g_assert_false(served(qts, p));
        g_assert_cmphex(status(qts, p), ==, sta);
        qtest_clock_step(qts, FRAME_NS);
        g_assert_true(served(qts, p));
        g_assert_cmphex(status(qts, p) & 0xf00, ==, 0x200);
        y = pop(qts, p);
        g_assert_cmphex(y, ==, buf((i + 1) % 2));
        g_assert_cmphex(status(qts, p) & 0xf01, ==, 0x100);
    }

    /* read until empty, all of them again */
    push(qts, p, y);
    push(qts, p, pop(qts, p));
    g_assert_cmphex(status(qts, p) & 0xf01, ==, 1);
    for (unsigned i = 0; i < 6; i++) {
        qtest_clock_step(qts, FRAME_NS);
        g_assert_true(served(qts, p));
        push(qts, p, pop(qts, p));
        g_assert_cmphex(status(qts, p) & 0xf01, ==, 1);
    }
    qtest_quit(qts);
}

/* The one buffer back before the next frame begins: a frame old, none lost */
static void test_blanking(const void *data)
{
    const Part *p = data;
    QTestState *qts = parked(p);
    uint32_t y = buf(0);

    push(qts, p, y);
    qtest_clock_step(qts, FRAME_NS * 2 - LOOK_NS + MS);
    for (unsigned i = 0; i < 6; i++) {
        g_assert_cmphex(status(qts, p) & 0xf00, ==, 0x200);
        y = pop(qts, p);
        g_assert_cmphex(y, ==, buf((i + 1) % 2));
        push(qts, p, y);
        qtest_clock_step(qts, FRAME_NS);
    }
    qtest_quit(qts);
}

/* Both buffers in the FIFO and no done to come: no frame any more */
static void test_dead(const void *data)
{
    const Part *p = data;
    QTestState *qts = stream(p, 2);

    qtest_clock_step(qts, FRAME_NS);
    g_assert_true(served(qts, p));
    for (unsigned i = 0; i < 5; i++) {
        qtest_clock_step(qts, FRAME_NS);
        g_assert_false(served(qts, p));
        g_assert_cmphex(status(qts, p), ==, 0x20200);
    }
    qtest_quit(qts);
}

/* Five entries: the sixth frame lands, its entry is lost */
static void test_full(const void *data)
{
    const Part *p = data;
    QTestState *qts = start(p, "");

    setup(qts, p);
    qtest_memset(qts, BUF, 0xa5, 7 * BUF_SIZE);
    for (unsigned i = 0; i < 7; i++) {
        push(qts, p, buf(i));
    }
    if (p->vic_size) {
        qtest_writel(qts, ISP + p->vic_size, W << 16 | H);
    }
    qtest_writel(qts, ISP + VIC_CTRL, 1);
    qtest_clock_step(qts, p->first + LOOK_NS + 3 * FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x40400);
    for (unsigned i = 5; i <= 7; i++) {
        g_assert_cmphex(qtest_readl(qts, buf(i - 1)), ==, 0xa5a5a5a5);
        qtest_clock_step(qts, FRAME_NS);
        g_assert_cmphex(qtest_readl(qts, buf(i - 1)), !=, 0xa5a5a5a5);
        g_assert_cmphex(status(qts, p), ==, 0x510);
    }
    for (unsigned i = 0; i < 5; i++) {
        g_assert_cmphex(pop(qts, p), ==, buf(i));
    }
    g_assert_cmphex(status(qts, p), ==, 1);

    /* and goes on */
    served(qts, p);
    push(qts, p, buf(0));
    qtest_clock_step(qts, FRAME_NS);
    g_assert_true(served(qts, p));
    g_assert_cmphex(status(qts, p), ==, 0x10100);
    g_assert_cmphex(pop(qts, p), ==, buf(0));
    qtest_quit(qts);
}

/* The driver's clears as a channel starts, and the ISP's reset at a close */
static void test_off(const void *data)
{
    const Part *p = data;
    QTestState *qts = parked(p);

    qtest_writel(qts, reg(p, CLR_DONE_Y), 1);
    qtest_writel(qts, reg(p, CLR_DONE_UV), 1);
    g_assert_cmphex(status(qts, p) & 0xf01, ==, 1);
    push(qts, p, buf(0));
    push(qts, p, buf(1));
    for (unsigned i = 0; i < 4; i++) {
        qtest_clock_step(qts, FRAME_NS);
        g_assert_true(served(qts, p));
        g_assert_cmphex(pop(qts, p), ==, buf(i % 2));
        push(qts, p, buf(i % 2));
    }
    qtest_clock_step(qts, FRAME_NS);
    g_assert_cmphex(status(qts, p) & 0xf00, ==, 0x100);

    qtest_writel(qts, ISP + CORE_RESET, 1);
    qtest_writel(qts, ISP + CORE_RESET, 0);
    g_assert_cmphex(status(qts, p), ==, 1);
    g_assert_cmphex(pop(qts, p), ==, 0);
    setup(qts, p);
    push(qts, p, buf(0));
    qtest_clock_step(qts, FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x10100);
    qtest_quit(qts);
}

/* Saved with an entry behind and a buffer come too late for its frame */
static void test_migrate(const void *data)
{
    const Part *p = data;
    QTestState *src = parked(p), *dst;
    g_autofree char *uri = g_strdup_printf("unix:/tmp/isp-done-%d.sock",
                                           getpid());
    g_autofree char *args = g_strdup_printf("-incoming %s", uri);
    int64_t now;
    bool done = false;

    push(src, p, buf(0));
    now = qtest_clock_step(src, 1);
    dst = start(p, args);
    qtest_qmp_assert_success(src, "{'execute': 'migrate', 'arguments': "
                             "{'uri': %s}}", uri);
    for (int i = 0; i < 30000 && !done; i++) {
        QDict *r = qtest_qmp(src, "{'execute': 'query-migrate'}");
        const char *st = qdict_get_str(qdict_get_qdict(r, "return"), "status");

        g_assert_cmpstr(st, !=, "failed");
        done = !strcmp(st, "completed");
        qobject_unref(r);
        g_usleep(1000);
    }
    g_assert_true(done);
    qtest_quit(src);
    qtest_clock_step(dst, now);

    g_assert_cmphex(status(dst, p), ==, 0x21100);
    qtest_clock_step(dst, FRAME_NS);
    g_assert_false(served(dst, p));
    g_assert_cmphex(status(dst, p), ==, 0x21100);
    qtest_clock_step(dst, FRAME_NS);
    g_assert_true(served(dst, p));
    g_assert_cmphex(status(dst, p), ==, 0x31200);
    g_assert_cmphex(pop(dst, p), ==, buf(1));
    g_assert_cmphex(pop(dst, p), ==, buf(0));
    qtest_quit(dst);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        GTestDataFunc fn;
    } tests[] = {
        { "read", test_read },
        { "one-buffer", test_one },
        { "merged", test_merged },
        { "blanking", test_blanking },
        { "dead", test_dead },
        { "full", test_full },
        { "off", test_off },
        { "migrate", test_migrate },
    };

    g_test_init(&argc, &argv, NULL);
    for (unsigned i = 0; i < ARRAY_SIZE(tests); i++) {
        g_autofree char *a = g_strdup_printf("/ingenic-isp-done/t40/%s",
                                             tests[i].name);
        g_autofree char *b = g_strdup_printf("/ingenic-isp-done/t41/%s",
                                             tests[i].name);

        qtest_add_data_func(a, &t40, tests[i].fn);
        qtest_add_data_func(b, &t41, tests[i].fn);
    }
    return g_test_run();
}
