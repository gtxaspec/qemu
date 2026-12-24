/*
 * QTest testcase for the steps in which an ISP raises a frame's interrupts
 *
 * Expected: the order and places noted at the entry of each of the driver's
 * handler's runs. The core's follow its clock, in rows of the frame's width
 * and 100 clocks after the VIC's frame done, the next frame's starts the
 * sensor's lines. Noted on
 *
 * - a T32LQ (sc4336p) at three ISP clocks
 * - a T23N (sc2336) at two
 * - a T21N (ov2735b) at two
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qemu/bswap.h"
#include "qobject/qdict.h"

#define ISP             0x13300000
#define CPM_CPMPCR      0x10000014
#define CPM_CLKGR0      0x10000020
#define CPM_ISPCDR      0x10000080
#define SIZE            (1920u << 16 | 1080)
#define US              1000
#define FRAME_US        40000           /* fps=25 */
#define LINE_US         25              /* the jxq03's */
#define BLANK_US        (FRAME_US - 1080 * LINE_US)
#define ROW_CLOCKS      2020
#define BUF             0x00400000
#define AE_BUF          0x01030000
#define AF_BUF          0x01090000
#define ADR_BUF         0x010a0000
#define STEPS_MAX       16

/* Bits that rise together: the core's, modules', channels', VIC's */
typedef struct Step {
    uint32_t core, tick, done, vic;
    unsigned rows;                      /* after the VIC's frame done */
    unsigned us;                        /* and this */
    int lines;                          /* or after the next frame's first */
    bool next;
} Step;

typedef struct Part {
    const char *name, *args;
    uint32_t mpll;                      /* as the part's boot sets it */
    unsigned pll_khz, div[2];           /* and two ISP clocks out of it */
    uint32_t size, vic, vic_size, vic_ctrl, vic_stop, vic_sta, vic_clr;
    uint32_t en, sta, clr;
    uint32_t done_en;                   /* +4 clears, +8 the status */
    uint32_t tick_en;                   /* the same */
    uint32_t ch, ch_en, ch_size, y_stride, uv_stride, y_push, uv_push;
    uint32_t done_y, done_uv;
    void (*blocks)(QTestState *qts);
    unsigned near_us;                   /* steps closer than this are one */
    Step steps[STEPS_MAX];
    unsigned nsteps;
} Part;

typedef struct Seen {
    uint32_t core, tick, done, vic;
    int64_t us;
} Seen;

/* AE and AF as the driver sets them up, zones of the whole frame */
static void t32_blocks(QTestState *qts)
{
    qtest_writel(qts, ISP + 0x17040, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0x17044 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0x17054 + i * 4, 0x24242424);
        qtest_writel(qts, ISP + 0x18108 + i * 4, AF_BUF + i * 0x1000);
        qtest_writel(qts, ISP + 0x18064 + i * 4, 0x46464646);
    }
    for (int i = 0; i < 8; i++) {
        qtest_writel(qts, ISP + 0x18044 + i * 4, 0x007e007e);
    }
    qtest_writel(qts, ISP + 0x17068, AE_BUF);
    qtest_writel(qts, ISP + 0x17078, AE_BUF + 0x1000);
    qtest_writel(qts, ISP + 0x17010, 1);
    qtest_writel(qts, ISP + 0x18040, 0xf001f003);
    qtest_writel(qts, ISP + 0x18074, 0xc8f1);
    qtest_writel(qts, ISP + 0x18118, 0x10013);
}

/* AE, ADR, defog and AF, their registers the T31's too */
static void t23_blocks(QTestState *qts)
{
    qtest_writel(qts, ISP + 0xa004, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0xa008 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0xa018 + i * 4, 0x24242424);
        qtest_writel(qts, ISP + 0xb808 + i * 4, 0xeeeeeeee);
        qtest_writel(qts, ISP + 0xb818 + i * 4, 0x86868686);
        qtest_writel(qts, ISP + 0xb8a8 + i * 4, AF_BUF + i * 0x1000);
        qtest_writel(qts, ISP + 0x4494 + i * 4, ADR_BUF + i * 0x1000);
        qtest_writel(qts, ISP + 0x5b84 + i * 4, ADR_BUF + (i + 4) * 0x1000);
    }
    qtest_writel(qts, ISP + 0xa02c, AE_BUF);
    qtest_writel(qts, ISP + 0xa03c, AE_BUF + 0x1000);
    qtest_writel(qts, ISP + 0xa000, 1);
    qtest_writel(qts, ISP + 0xb804, 0x80018003);
    qtest_writel(qts, ISP + 0xb828, 0xc8f1);
    qtest_writel(qts, ISP + 0xb8b8, 3);
    qtest_writel(qts, ISP + 0x4490, 3);
    qtest_writel(qts, ISP + 0x5b80, 3);
}

/* AE and AF; the channel's buffer */
static void t21_blocks(QTestState *qts)
{
    qtest_writel(qts, ISP + 0x704, 0xf001f001);
    for (int i = 0; i < 4; i++) {
        qtest_writel(qts, ISP + 0x708 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0x718 + i * 4, 0x24242424);
        qtest_writel(qts, ISP + 0x72c + i * 4, AE_BUF + i * 0x1000);
        qtest_writel(qts, ISP + 0x73c + i * 4, AE_BUF + 0x4000 + i * 0x800);
        qtest_writel(qts, ISP + 0x83c + i * 4, ADR_BUF + i * 0x1000);
        qtest_writel(qts, ISP + 0x808 + i * 4, 0x40404040);
        qtest_writel(qts, ISP + 0x818 + i * 4, 0x24242424);
        qtest_writel(qts, ISP + 0x908 + i * 4, 0xeeeeeeee);
        qtest_writel(qts, ISP + 0x918 + i * 4, 0x86868686);
        qtest_writel(qts, ISP + 0x9a8 + i * 4, AF_BUF + i * 0x1000);
    }
    qtest_writel(qts, ISP + 0x804, 0xf001f001);
    qtest_writel(qts, ISP + 0x904, 0x80018003);
    qtest_writel(qts, ISP + 0x928, 0xc8f1);
    qtest_writel(qts, ISP + 0x9b8, 3);
}

static const Part parts[] = {
    {
        .name = "t32",
        .args = "-machine ingenic-t32 -global ingenic-t31.soc-variant=t32lq",
        .mpll = 0x06405109, .pll_khz = 1200000, .div = { 6, 12 },
        .size = 0x80, .vic = 0x80000, .vic_size = 0x14, .vic_ctrl = 0x10,
        .vic_stop = 0, .vic_sta = 0x1e0, .vic_clr = 0x1f0,
        .en = 0x30020, .sta = 0x30028, .clr = 0x30024,
        .done_en = 0x30030, .tick_en = 0x300a0,
        .ch = 0xf0100, .ch_en = 0xf0040, .ch_size = 0x04, .y_stride = 0x40,
        .uv_stride = 0x60, .y_push = 0x30, .uv_push = 0x50, .done_y = 0x38,
        .done_uv = 0x58, .blocks = t32_blocks,
        .steps = {
            { .vic = 1 },
            { .core = 1u << 24, .tick = 0x84, .rows = 2 },
            { .core = 1u << 6, .rows = 5 },
            { .core = 3u << 4, .tick = 0x30000130, .rows = 10 },
            { .core = 1, .tick = 0xcffff802, .done = 1, .rows = 32, .us = 20 },
            { .vic = 1u << 4, .next = true, .lines = -3 },
            { .core = 1u << 20, .tick = 1, .next = true, .lines = 1 },
        },
        .nsteps = 7,
    }, {
        .name = "t23", .args = "-machine ingenic-t23",
        .mpll = 0x06405109, .pll_khz = 1200000, .div = { 6, 12 },
        .size = 0x04, .vic = 0xe0000, .vic_size = 0x04, .vic_ctrl = 0,
        .vic_stop = 4, .vic_sta = 0x1e0, .vic_clr = 0x1f0,
        .en = 0xb0, .sta = 0xb4, .clr = 0xb8, .tick_en = 0,
        .ch = 0xd100, .ch_en = 0xd040, .ch_size = 0x04, .y_stride = 0x40,
        .uv_stride = 0x60, .y_push = 0x30, .uv_push = 0x50, .done_y = 0x38,
        .done_uv = 0x58, .blocks = t23_blocks, .near_us = 30,
        .steps = {
            { .vic = 1 },
            { .core = 1u << 13 },
            { .core = 1u << 16, .rows = 2 },
            { .core = 0x0c044000, .rows = 3 },
            { .core = 1u << 17, .rows = 4 },
            { .core = 0xfu << 19, .rows = 8 },
            { .core = 1u << 24, .rows = 15 },
            { .core = 1u << 31, .rows = 17 },
            { .core = 1u << 25, .rows = 21 },
            { .core = 1u << 23, .rows = 23 },
            { .core = 1, .rows = 25 },
            { .vic = 1u << 4, .next = true, .lines = -4 },
            { .core = 1u << 12, .next = true },
        },
        .nsteps = 13,
    }, {
        .name = "t21", .args = "-machine ingenic-t21",
        .mpll = 0x04a0484d, .pll_khz = 900000, .div = { 8, 9 },
        .size = 0x04, .vic = 0x10000, .vic_size = 0x04, .vic_ctrl = 0,
        .vic_stop = 2, .vic_sta = 0x100, .vic_clr = 0x108,
        .en = 0x80, .sta = 0x84, .clr = 0x88,
        .ch = 0x2400, .ch_en = 0x2304, .ch_size = 0, .y_stride = 0x80,
        .uv_stride = 0x98, .y_push = 0x6c, .uv_push = 0x84, .done_y = 0x74,
        .done_uv = 0x8c, .blocks = t21_blocks,
        .steps = {
            { .vic = 1 },
            { .core = 7u << 16, .rows = 2 },
            { .core = 1u << 27 | 1u << 29, .rows = 7 },
            { .vic = 1u << 2, .us = 150 },
            { .core = 1u << 19 | 1, .rows = 17 },
            { .vic = 1u << 1, .next = true },
        },
        .nsteps = 6,
    },
};

static void set_clock(QTestState *qts, const Part *p, unsigned div)
{
    qtest_writel(qts, CPM_CPMPCR, p->mpll);
    qtest_writel(qts, CPM_ISPCDR, 1u << 30 | 1u << 29 | (div - 1));
}

static void push(QTestState *qts, const Part *p)
{
    qtest_readl(qts, ISP + p->ch + p->done_y);
    qtest_readl(qts, ISP + p->ch + p->done_uv);
    qtest_writel(qts, ISP + p->ch + p->y_push, BUF);
    qtest_writel(qts, ISP + p->ch + p->uv_push, BUF + 0x1000);
}

static QTestState *start(const Part *p, const char *more)
{
    QTestState *qts = qtest_initf("%s -device image-sensor,model=jxq03,"
                                  "bus=i2c0,fps=25 %s", p->args, more);

    if (*more) {
        return qts;
    }
    qtest_writel(qts, CPM_CLKGR0, 0);
    set_clock(qts, p, p->div[0]);
    qtest_writel(qts, ISP + p->size, SIZE);
    qtest_writel(qts, ISP + p->vic + p->vic_size, SIZE);
    p->blocks(qts);
    qtest_writel(qts, ISP + p->ch + p->ch_size, 64 << 16 | 64);
    qtest_writel(qts, ISP + p->ch + p->y_stride, 64);
    qtest_writel(qts, ISP + p->ch + p->uv_stride, 64);
    push(qts, p);
    qtest_writel(qts, ISP + p->ch_en, 1);
    qtest_writel(qts, ISP + p->en, ~0u);
    if (p->done_en) {
        qtest_writel(qts, ISP + p->done_en, ~0u);
    }
    if (p->tick_en) {
        qtest_writel(qts, ISP + p->tick_en, ~0u);
    }
    qtest_writel(qts, ISP + p->vic + p->vic_ctrl, 1);
    return qts;
}

/* A word's status, acknowledged as the driver does */
static uint32_t ack(QTestState *qts, uint32_t sta, uint32_t clr)
{
    uint32_t v = qtest_readl(qts, ISP + sta);

    qtest_writel(qts, ISP + clr, v);
    return v;
}

static bool serve(QTestState *qts, const Part *p, Seen *s)
{
    s->vic = ack(qts, p->vic + p->vic_sta, p->vic + p->vic_clr);
    s->core = ack(qts, p->sta, p->clr);
    s->done = p->done_en ? ack(qts, p->done_en + 8, p->done_en + 4) : 0;
    s->tick = p->tick_en ? ack(qts, p->tick_en + 8, p->tick_en + 4) : 0;
    return s->vic || s->core || s->done || s->tick;
}

/* Serves for @us, looking every 5 us; what each look that found bits had */
static unsigned run(QTestState *qts, const Part *p, int64_t us, Seen *s,
                    unsigned max)
{
    unsigned n = 0;

    for (int64_t t = 0; t < us; t += 5) {
        g_assert_cmpuint(n, <, max);
        if (serve(qts, p, &s[n])) {
            s[n++].us = t;
        }
        qtest_clock_step(qts, 5 * US);
    }
    return n;
}

/* Up to 5 us before the second frame, the first one's all served */
static void to_second(QTestState *qts, const Part *p)
{
    Seen s[STEPS_MAX + 4];

    run(qts, p, FRAME_US - 5, s, ARRAY_SIZE(s));
    push(qts, p);
    qtest_clock_step(qts, 5 * US);
}

/* When a step comes, in us after the VIC's frame done */
static int64_t due(const Part *p, const Step *w, unsigned div)
{
    return w->next ? BLANK_US + w->lines * LINE_US :
           (int64_t)w->rows * ROW_CLOCKS * 1000 * div / p->pll_khz + w->us;
}

/* @p's steps as they are to be found with @div, near ones as one */
static unsigned expect(const Part *p, unsigned div, Step *want)
{
    unsigned n = 0;

    for (unsigned i = 0; i < p->nsteps; i++) {
        const Step *w = &p->steps[i], *b = i ? w - 1 : NULL;
        Step last;

        if (!b || w->vic || b->vic ||
            due(p, w, div) - due(p, b, div) >= p->near_us) {
            want[n++] = *w;
            continue;
        }
        last = want[n - 1];
        want[n - 1] = *w;
        want[n - 1].core |= last.core;
        want[n - 1].tick |= last.tick;
        want[n - 1].done |= last.done;
    }
    return n;
}

static void check(const Part *p, const Seen *s, unsigned n, unsigned from,
                  unsigned div)
{
    Step want[STEPS_MAX];

    for (unsigned i = 0; i < n; i++) {
        g_test_message("%d us: core %x modules %x done %x vic %x",
                       (int)s[i].us, s[i].core, s[i].tick, s[i].done,
                       s[i].vic);
    }
    g_assert_cmpuint(n, ==, expect(p, div, want) - from);
    for (unsigned i = 0; i < n; i++) {
        const Step *w = &want[from + i];
        int64_t at = due(p, w, div);

        g_assert_cmphex(s[i].vic, ==, w->vic);
        g_assert_cmphex(s[i].core, ==, w->core);
        g_assert_cmphex(s[i].tick, ==, w->tick);
        g_assert_cmphex(s[i].done, ==, w->done);
        if (!from) {
            /* no sooner than on the part, and within 60 us of it */
            g_assert_cmpint(s[i].us, >=, at - 5);
            g_assert_cmpint(s[i].us, <=, at + 60);
        }
    }
}

/* Served at once, each step by itself and at its time, at two ISP clocks */
static void test_steps(const void *data)
{
    const Part *p = data;
    const unsigned div[] = { p->div[0], p->div[0], p->div[1], p->div[0] };
    QTestState *qts = start(p, "");
    Seen s[STEPS_MAX + 4];

    to_second(qts, p);
    for (unsigned i = 0; i < ARRAY_SIZE(div); i++) {
        check(p, s, run(qts, p, FRAME_US - 5, s, ARRAY_SIZE(s)), 0, div[i]);
        push(qts, p);
        set_clock(qts, p, div[(i + 1) % ARRAY_SIZE(div)]);
        qtest_clock_step(qts, 5 * US);
    }
    qtest_quit(qts);
}

/* A handler that does not come gets a frame's bits all the same, in one */
static void test_unserved(const void *data)
{
    const Part *p = data;
    QTestState *qts = start(p, "");
    Seen want = { 0 }, s;

    to_second(qts, p);
    for (unsigned i = 0; i < p->nsteps; i++) {
        want.vic |= p->steps[i].vic;
        want.core |= p->steps[i].core;
        want.tick |= p->steps[i].tick;
        want.done |= p->steps[i].done;
    }
    /* the first step waits for no one, the next for 2 ms */
    qtest_clock_step(qts, 1900 * US);
    g_assert_cmphex(qtest_readl(qts, ISP + p->sta), ==, p->steps[0].core);
    qtest_clock_step(qts, (FRAME_US - 2000) * US);
    g_assert_true(serve(qts, p, &s));
    g_assert_cmphex(s.vic, ==, want.vic);
    g_assert_cmphex(s.core, ==, want.core);
    g_assert_cmphex(s.tick, ==, want.tick);
    g_assert_cmphex(s.done, ==, want.done);
    qtest_quit(qts);
}

/*
 * The VIC stopped with a frame's steps to come: none does, and the next
 * session's first frame has its own alone
 */
static void test_stop(const void *data)
{
    const Part *p = data;
    QTestState *qts = start(p, "");
    Seen s[STEPS_MAX + 4];

    to_second(qts, p);
    g_assert_cmpuint(run(qts, p, 60, s, ARRAY_SIZE(s)), >, 1);
    qtest_writel(qts, ISP + p->vic + p->vic_ctrl, p->vic_stop);
    g_assert_cmpuint(run(qts, p, FRAME_US, s, ARRAY_SIZE(s)), ==, 0);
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

/* Saved between two steps, the channel's done to come: the rest follow */
static void test_migrate(const void *data)
{
    const Part *p = data;
    g_autofree char *path = g_strdup_printf("%s/ingenic-isp-steps-%s-%d.state",
                                            g_get_tmp_dir(), p->name,
                                            getpid());
    g_autofree char *uri = g_strdup_printf("file:%s", path);
    g_autofree char *in = g_strdup_printf("-incoming %s", uri);
    QTestState *src = start(p, ""), *dst;
    Seen s[STEPS_MAX + 4];

    to_second(src, p);
    g_assert_cmpuint(run(src, p, 5, s, ARRAY_SIZE(s)), ==, 1);
    qtest_qmp_assert_success(src, "{ 'execute': 'stop' }");
    qtest_qmp_assert_success(src, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    wait_status(src, "query-migrate", "active");

    dst = start(p, in);
    wait_status(dst, "query-status", "inmigrate");
    qtest_qmp_assert_success(dst, "{ 'execute': 'cont' }");
    /* qtest's clock starts at 0 again */
    qtest_clock_step(dst, FRAME_US * US);
    check(p, s, run(dst, p, FRAME_US - 100, s, ARRAY_SIZE(s)), 1, p->div[0]);
    qtest_quit(dst);
    qtest_quit(src);
    unlink(path);
}

static uint32_t bits(const uint8_t *b, unsigned at, unsigned n)
{
    uint32_t v = 0;

    for (unsigned i = 0; i < n; i++) {
        v |= (b[(at + i) / 8] >> (at + i) % 8 & 1) << i;
    }
    return v;
}

/*
 * The T32's AF: a new buffer with its bit, the frame's number at its head,
 * eight zones of 16 bytes and then the last byte of each, seven to end a row.
 * The scene's luma sums over the zones make up that of the whole.
 */
static void test_t32_af(void)
{
    const Part *p = &parts[0];
    QTestState *qts = start(p, "");
    g_autofree uint8_t *b = g_malloc(0x1000);
    Seen s[STEPS_MAX + 4];
    uint32_t at, frame;
    uint64_t luma = 0, bright = 0;

    to_second(qts, p);
    at = qtest_readl(qts, ISP + 0x1811c);
    frame = qtest_readl(qts, ISP + 0x18120);
    qtest_memread(qts, AF_BUF + at * 0x1000, b, 0x1000);
    g_assert_cmphex(ldl_le_p(b), ==, frame);
    g_assert_cmphex(ldl_le_p(b + 4), ==, 0);
    for (unsigned y = 0; y < 15; y++) {
        for (unsigned x = 0; x < 15; x++) {
            unsigned g = x / 8, in = g ? 7 : 8;
            const uint8_t *r = b + 8 + y * 256 + g * 136;
            uint32_t l = bits(r, x % 8 * 128 + 92, 24);

            /* 126 x 70 pixels of 16 to 235 */
            g_assert_cmpuint(l, >=, 126 * 70 * 16);
            g_assert_cmpuint(l, <=, 126 * 70 * 235);
            luma += l;
            bright += bits(r, x % 8 * 128 + 116, 12) |
                      bits(r, in * 128 + x % 8 * 8, 4) << 12;
            g_assert_cmpuint(bits(r, in * 128 + x % 8 * 8 + 4, 4), ==, 0);
        }
    }
    g_assert_cmpuint(bright, >, 0);
    g_assert_cmpuint(bright * 200, <, luma);
    /* the byte that rounds a row up to 8 */
    g_assert_cmphex(b[8 + 255], ==, 0);
    run(qts, p, FRAME_US, s, ARRAY_SIZE(s));
    g_assert_cmpuint(qtest_readl(qts, ISP + 0x1811c), ==, (at + 1) % 4);
    g_assert_cmpuint(qtest_readl(qts, ISP + 0x18120), ==, frame + 1);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        void (*fn)(const void *);
    } tests[] = {
        { "steps", test_steps }, { "unserved", test_unserved },
        { "stop", test_stop }, { "migrate", test_migrate },
    };

    g_test_init(&argc, &argv, NULL);
    for (unsigned i = 0; i < ARRAY_SIZE(parts); i++) {
        for (unsigned t = 0; t < ARRAY_SIZE(tests); t++) {
            g_autofree char *path = g_strdup_printf("/ingenic-isp-steps/%s/%s",
                                                    parts[i].name,
                                                    tests[t].name);

            qtest_add_data_func(path, &parts[i], tests[t].fn);
        }
    }
    qtest_add_func("/ingenic-isp-steps/t32/af", test_t32_af);
    return g_test_run();
}
