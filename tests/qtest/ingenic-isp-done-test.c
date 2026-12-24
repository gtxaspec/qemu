/*
 * QTest testcase for a T32's, a T40's and a T41's done FIFOs
 *
 * An MSCA channel queues the address of each frame it puts out, whether the
 * guest has read the last one or not. Read on a T32LQ, a T40XP and a T41NQ
 * while they streamed: the status word's empty bit, count and pointers (mod
 * 5); that an entry left behind, two dones having come as one interrupt,
 * stays, every later read giving the frame before; and that with two buffers
 * half the frames are lost then, a frame taking only a buffer queued before it
 * begins (seen on the T32LQ and T40XP), or all of them once both buffers are
 * in the FIFO; that a T32LQ's main over IVDC keeps its rate. The sixth entry's
 * loss, with its data landing, is a T31X's.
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
#define MS              1000000
#define FRAME_NS        (40 * MS)       /* fps=25 */
#define LOOK_NS         (20 * MS)       /* mid-frame, the last one's done up */
#define BUF             0x00400000
#define BUF_SIZE        0x2000
#define W               64
#define H               64

typedef struct Part {
    const char *machine;
    uint32_t ch_en, ch;
    unsigned n;                 /* a channel its driver reads once */
    uint32_t int_en;            /* the done's enable; its status */
    uint32_t int_sta, int_clr;
    uint32_t vic_ctrl;
    /* a channel's registers */
    uint32_t size, y_push, done_y, done_sta, y_stride;
    uint32_t uv_push, done_uv, uv_stride, clr_done_y, clr_done_uv;
    uint32_t frame_size, latch; /* the ISP's frame size, T41: MSCA's latch */
    int64_t first;              /* its first frame, from the VIC's start */
    bool reset;                 /* the ISP resets through its register */
} Part;

#define T40_REGS \
    .int_en = 0x40020, .int_clr = 0x40024, .int_sta = 0x40028, \
    .vic_ctrl = 0x80000, .size = 0x00, .y_push = 0x6c, .done_y = 0x74, \
    .done_sta = 0x7c, .y_stride = 0x80, .uv_push = 0x84, .done_uv = 0x8c, \
    .uv_stride = 0x98, .clr_done_y = 0xa4, .clr_done_uv = 0xa8, .reset = true

static const Part t40 = {
    .machine = "ingenic-t40", .ch_en = 0x16008, .ch = 0x16100, .n = 1,
    T40_REGS,
};

static const Part t41 = {
    .machine = "ingenic-t41", .ch_en = 0xf0008, .ch = 0xf0100, .n = 0,
    T40_REGS,
    .frame_size = 0x80, .latch = 0xf0010, .first = 135 * MS,
};

#define T32_REGS \
    .machine = "ingenic-t32", .ch_en = 0xf0040, .ch = 0xf0100, \
    .int_en = 0x30030, .int_clr = 0x30034, .int_sta = 0x30038, \
    .vic_ctrl = 0x80010, .size = 0x04, .y_push = 0x30, .done_y = 0x38, \
    .done_sta = 0x3c, .y_stride = 0x40, .uv_push = 0x50, .done_uv = 0x58, \
    .uv_stride = 0x60, .clr_done_y = 0x48, .clr_done_uv = 0x68, \
    .frame_size = 0x80

static const Part t32_main = { T32_REGS, .n = 0 };
static const Part t32_sub = { T32_REGS, .n = 1 };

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
    qtest_writel(qts, reg(p, p->y_push), y);
    qtest_writel(qts, reg(p, p->uv_push), y + W * H);
}

static uint32_t status(QTestState *qts, const Part *p)
{
    return qtest_readl(qts, reg(p, p->done_sta));
}

static uint32_t pop(QTestState *qts, const Part *p)
{
    uint32_t y = qtest_readl(qts, reg(p, p->done_y));

    if (y) {
        g_assert_cmphex(qtest_readl(qts, reg(p, p->done_uv)), ==, y + W * H);
    }
    return y;
}

/* The channel's done, served as the driver does: acknowledged, then read */
static bool served(QTestState *qts, const Part *p)
{
    uint32_t sta = qtest_readl(qts, ISP + p->int_sta);

    qtest_writel(qts, ISP + p->int_clr, sta);
    return sta & (1u << p->n);
}

static void setup(QTestState *qts, const Part *p)
{
    qtest_writel(qts, reg(p, p->size), W << 16 | H);
    qtest_writel(qts, reg(p, p->y_stride), W);
    qtest_writel(qts, reg(p, p->uv_stride), W);
    qtest_writel(qts, ISP + p->ch_en, 1u << p->n);
    if (p->latch) {
        qtest_writel(qts, ISP + p->latch, 1);
    }
    qtest_writel(qts, ISP + p->int_en, UINT32_MAX);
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
static QTestState *stream_with(const Part *p, unsigned bufs, const char *args)
{
    QTestState *qts = start(p, args);

    setup(qts, p);
    for (unsigned i = 0; i < bufs; i++) {
        push(qts, p, buf(i));
    }
    if (p->frame_size) {
        qtest_writel(qts, ISP + p->frame_size, W << 16 | H);
    }
    qtest_writel(qts, ISP + p->vic_ctrl, 1);
    qtest_clock_step(qts, p->first + LOOK_NS);
    return qts;
}

static QTestState *stream(const Part *p, unsigned bufs)
{
    return stream_with(p, bufs, "");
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
    if (p->frame_size) {
        qtest_writel(qts, ISP + p->frame_size, W << 16 | H);
    }
    qtest_writel(qts, ISP + p->vic_ctrl, 1);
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

    qtest_writel(qts, reg(p, p->clr_done_y), 1);
    qtest_writel(qts, reg(p, p->clr_done_uv), 1);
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
    if (!p->reset) {
        qtest_quit(qts);
        return;
    }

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

/*
 * A T32LQ's handler kept off for 20 ms loses nothing, for more than a frame
 * it does; one whose CPU the host does not run must not, its frame waits
 */
static void test_t32_away(void)
{
    const Part *p = &t32_sub;
    QTestState *qts = stream_with(p, 2, "-global ingenic-isp.x-cpu-away=on");

    g_assert_cmphex(status(qts, p), ==, 0x10100);
    qtest_clock_step(qts, 5 * FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x10100);
    g_assert_true(served(qts, p));
    g_assert_cmphex(pop(qts, p), ==, buf(0));
    push(qts, p, buf(0));
    qtest_clock_step(qts, LOOK_NS / 2);
    g_assert_cmphex(status(qts, p), ==, 0x21100);

    /* a second at most, for a guest that never comes back */
    qtest_clock_step(qts, 24 * FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x21100);
    qtest_clock_step(qts, 3 * FRAME_NS);
    g_assert_cmphex(status(qts, p), ==, 0x31200);
    qtest_quit(qts);
}

/* Over IVDC the main keeps an entry too, and its rate; the sub loses half */
static void test_t32_ivdc(void)
{
    const Part *m = &t32_main, *p = &t32_sub;
    const uint32_t ring = 0x80000000;
    QTestState *qts = start(p, "");

    setup(qts, m);
    setup(qts, p);
    qtest_writel(qts, ISP + p->ch_en, 3);
    for (unsigned i = 0; i < 2; i++) {
        push(qts, m, ring);
        push(qts, p, buf(i));
    }
    qtest_writel(qts, ISP + p->frame_size, W << 16 | H);
    qtest_writel(qts, ISP + p->vic_ctrl, 1);
    qtest_clock_step(qts, LOOK_NS + FRAME_NS);
    g_assert_cmphex(status(qts, m), ==, 0x20200);
    g_assert_cmphex(status(qts, p), ==, 0x20200);
    for (unsigned i = 0; i < 8; i++) {
        uint32_t sta = qtest_readl(qts, ISP + p->int_sta);

        /* each main frame; every second one of the sub, after the first */
        g_assert_cmphex(sta, ==, i & 1 ? 1 : 3);
        qtest_writel(qts, ISP + p->int_clr, sta);
        g_assert_cmphex(pop(qts, m), ==, ring);
        push(qts, m, ring);
        g_assert_cmphex(status(qts, m) & 0xf00, ==, 0x100);
        if (sta & 2) {
            g_assert_cmphex(pop(qts, p), ==, buf(i / 2 % 2));
            push(qts, p, buf(i / 2 % 2));
        }
        g_assert_cmphex(status(qts, p) & 0xf00, ==, 0x100);
        qtest_clock_step(qts, FRAME_NS);
    }
    qtest_quit(qts);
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
        g_free(a);
        g_free(b);
        a = g_strdup_printf("/ingenic-isp-done/t32/main/%s", tests[i].name);
        b = g_strdup_printf("/ingenic-isp-done/t32/sub/%s", tests[i].name);
        qtest_add_data_func(a, &t32_main, tests[i].fn);
        qtest_add_data_func(b, &t32_sub, tests[i].fn);
    }
    qtest_add_func("/ingenic-isp-done/t32/away", test_t32_away);
    qtest_add_func("/ingenic-isp-done/t32/ivdc", test_t32_ivdc);
    return g_test_run();
}
