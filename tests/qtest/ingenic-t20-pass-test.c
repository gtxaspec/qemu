/*
 * QTest testcase for what a frame of the Apical ISP (T10, T20, T30) puts out
 * with its work done beside the guest, without the BQL
 *
 * The same frames three times: worked in the timer's callback, where nothing
 * comes between; from the bottom half that releases the BQL (x-frame-bh);
 * and so with writes to the settings while the work goes on (x-poke), which
 * the test takes back before the next frame. Pictures, statistics and
 * Temper's frame are the same to the byte, and the poked settings read back.
 *
 * And no frame with the ISP's clock gated, which is all tx-isp does as it
 * closes, nor after the CPM reset it until its VIC is started again: Temper's
 * store may be another's by then.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"
#include "qobject/qdict.h"

#define CPM_CLKGR0      0x10000020
#define CPM_SRBC        0x100000c4
#define ISP_GATE        (1u << 23)
#define ISP_RESET       (1u << 22)
#define CORE            0x13380000
#define FR              (CORE + 0xb00)
#define DS1             (CORE + 0xc00)
#define WB              (CORE + 0x300)
#define FR_BUF          0x02000000
#define DS_BUF          0x02200000
#define TEMPER          0x02400000
#define W               640             /* large enough to work in bands */
#define H               360
#define DW              320
#define DH              180
#define FRAME_NS        (1000000000 / 30)
#define FRAMES          8

/* The T30's noise reducer and multi-scaler */
#define NCU             0x13090000
#define MSCALER         0x130b0000
#define NCU_REF         0x02800000
#define NCU_STA         0x02a00000

typedef struct Part {
    const char *name, *machine;
    uint32_t vic;                       /* starts its frames, bit 0 */
    bool t30;
} Part;

static const Part parts[] = {
    { "t20", "ingenic-t20", 0x13300000 },
    { "t10", "ingenic-t10", 0x13300020 },
    { "t30", "ingenic-t30", 0x13300000, true },
};

static const uint32_t gains[FRAMES][4] = {
    { 0x100, 0x100, 0x100, 0x100 }, { 0x180, 0x100, 0x100, 0x140 },
    { 0x1fa, 0x100, 0x100, 0x1cc }, { 0x1fa, 0x110, 0x110, 0x1cc },
    { 0x1c0, 0x100, 0x100, 0x1c0 }, { 0x140, 0x0e0, 0x0e0, 0x180 },
    { 0x1fa, 0x100, 0x100, 0x1cc }, { 0x100, 0x100, 0x100, 0x100 },
};

/* While a frame is worked: the gains, Temper off, a bin's edge, the bypass */
#define POKE    "0x80300=0x40,0x80304=0x3ff,0x80308=0x3ff,0x8030c=0x40," \
                "0x802c0=0,0x80800=0x01010101,0x802c4=0x10,0x80040=0"

/* The noise reducer's as a T30X's libimp has them in a room, line buffer in */
static const uint32_t ncu_regs[][2] = {
    { 0x024, 0x022acf00 }, { 0x028, 0xff00ff00 }, { 0x088, 0x00000031 },
    { 0x0b0, 0x02060101 }, { 0x0b4, 0x02060101 }, { 0x0b8, 0x00200030 },
    { 0x0e0, 0x00000ee5 }, { 0x1d0, 0x00000203 }, { 0x1d4, 0x1ff0741d },
    { 0x1d8, 0x0007fdff }, { 0x1dc, 0x00250025 }, { 0x1e0, 0x00250025 },
    { 0x1fc, 0x0000ffff }, { 0x200, 0x0000147f }, { 0x204, 0x00000025 },
    { 0x220, 0x6802d428 }, { 0x254, 0x04c804c8 }, { 0x288, 0x04c804c8 },
    { 0x2a0, 0x0e70a10f }, { 0x2a4, 0x002500e7 }, { 0x2a8, 0x00000003 },
    { 0x2ac, 0x00010001 }, { 0x2b0, 0x00000014 }, { 0x2b4, 0x00360036 },
    { 0x2b8, 0x00000028 }, { 0x2bc, 0x000000ff }, { 0x2c0, 0x00000c0c },
    { 0x2d0, 0x0000000b }, { 0x2d4, 0x00000010 }, { 0x340, 0x00390001 },
    { 0x344, 0x00ff00ff }, { 0x348, 0x001f001f }, { 0x34c, 0x01ff01ff },
    { 0x350, 0x00390039 }, { 0x354, 0x00000039 }, { 0x390, 0x00000080 },
    { 0x3ac, 0x00000028 }, { 0x3b0, 0x00ff00ff }, { 0x3cc, 0x000000b6 },
    { 0x3d0, 0x00ff00ff }, { 0x3e0, 0x0dc0a0f1 }, { 0x3e4, 0x003900dc },
    { 0x3ec, 0x00000014 }, { 0x3f0, 0x00360036 }, { 0x3f4, 0x00000014 },
    { 0x3f8, 0x00018006 }, { 0x3fc, 0x00000e0e },
};

static void writer(QTestState *qts, uint32_t at, uint32_t buf, uint32_t w,
                   uint32_t h)
{
    for (unsigned p = 0; p < 2; p++, at += 0x80, buf += w * h) {
        for (unsigned i = 0; i < 4; i++) {
            qtest_writel(qts, at + 8 + i * 4, buf);
        }
        qtest_writel(qts, at + 0x04, h << 16 | w);
        qtest_writel(qts, at + 0x20, w);
        qtest_writel(qts, at, 1 << 9 | p << 6 | 13);
        qtest_writel(qts, at + 0x24, 2);
    }
}

static void t30_setup(QTestState *qts)
{
    for (unsigned i = 0; i < ARRAY_SIZE(ncu_regs); i++) {
        qtest_writel(qts, NCU + ncu_regs[i][0], ncu_regs[i][1]);
    }
    qtest_writel(qts, NCU + 0x038, NCU_REF);
    qtest_writel(qts, NCU + 0x048, NCU_REF + W * H);
    qtest_writel(qts, NCU + 0x050, NCU_REF);
    qtest_writel(qts, NCU + 0x058, NCU_REF + W * H);
    for (uint32_t r = 0x034; r <= 0x05c; r += 8) {
        qtest_writel(qts, NCU + r, W);
    }
    qtest_writel(qts, NCU + 0x02c, H << 16 | W);
    qtest_writel(qts, NCU + 0x08c, NCU_STA);
    qtest_writel(qts, NCU + 0x090, 64);
    qtest_writel(qts, NCU + 0x094, 0x1000);
    qtest_writel(qts, NCU + 0x000, 0);
    qtest_writel(qts, NCU + 0x00c, 5);
    qtest_writel(qts, NCU + 0x004, 2);
    qtest_writel(qts, MSCALER + 0x100, H << 16 | W);
    qtest_writel(qts, MSCALER + 0x180, W);
    qtest_writel(qts, MSCALER + 0x198, W);
    qtest_writel(qts, MSCALER + 0x004, 1);
}

static void t30_push(QTestState *qts)
{
    qtest_writel(qts, MSCALER + 0x16c, FR_BUF);
    qtest_writel(qts, MSCALER + 0x184, FR_BUF + W * H);
}

static void settle(QTestState *qts, const char *isp)
{
    for (int t = 0; t < 10000; t++) {
        QDict *r = qtest_qmp(qts, "{'execute': 'qom-get', 'arguments': {"
                             "'path': %s, 'property': 'x-due'}}", isp);
        bool due = qdict_get_bool(r, "return");

        qobject_unref(r);
        if (!due) {
            return;
        }
        g_usleep(1000);
    }
    g_assert_not_reached();
}

/*
 * Time goes on by half a frame. A T30's end comes in steps of its timer, and
 * with a bottom half to each the clock may not run past the next.
 */
static void half(QTestState *qts, const Part *p, const char *isp, bool bh,
                 int64_t ns)
{
    int64_t slice = p->t30 && bh ? 100000 : ns;

    for (; ns > 0; ns -= slice) {
        qtest_clock_step(qts, MIN(ns, slice));
        if (bh) {
            settle(qts, isp);
        }
    }
}

static void add(GChecksum *sum, QTestState *qts, uint32_t at, uint32_t size)
{
    g_autofree uint8_t *p = g_malloc(size);

    qtest_memread(qts, at, p, size);
    g_checksum_update(sum, p, size);
}

/* The checksums of each frame: its pictures, statistics and Temper's words */
static void frames(const Part *p, const char *args, bool bh, bool poked,
                   char *out[FRAMES][3])
{
    const char *isp = "/machine/soc/t20-isp";
    QTestState *qts = qtest_initf("-machine %s -device image-sensor,"
                                  "model=jxf23,bus=i2c0,fps=30 %s",
                                  p->machine, args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, CORE + 0x10, W);
    qtest_writel(qts, CORE + 0x14, H);
    qtest_writel(qts, CORE + 0xa18, TEMPER);
    qtest_writel(qts, CORE + 0xa1c, TEMPER);
    qtest_writel(qts, CORE + 0xa24, W * 4);
    qtest_writel(qts, CORE + 0xa28, 1);
    qtest_writel(qts, CORE + 0x2cc, 2);
    qtest_writel(qts, CORE + 0x830, 15 << 8 | 15);      /* AE's zones */
    qtest_writel(qts, CORE + 0x840, 0x3ff);
    qtest_writel(qts, CORE + 0x848, 0xfff);
    qtest_writel(qts, CORE + 0x850, 0xfff);
    qtest_writel(qts, CORE + 0x870, 15 << 8 | 15);
    for (unsigned i = 0; i < 0x200; i += 4) {
        qtest_writel(qts, CORE + 0x1e00 + i, 0x0f0f0f0f);
    }
    if (p->t30) {
        t30_setup(qts);
    } else {
        writer(qts, FR, FR_BUF, W, H);
        writer(qts, DS1, DS_BUF, DW, DH);
    }
    for (unsigned f = 0; f < FRAMES; f++) {
        GChecksum *sum[3];

        /* what the pokes wrote, taken back */
        for (unsigned i = 0; i < 4; i++) {
            qtest_writel(qts, WB + i * 4, gains[f][i]);
        }
        qtest_writel(qts, CORE + 0x2c0, 0x83);
        qtest_writel(qts, CORE + 0x2c4, 100);
        qtest_writel(qts, CORE + 0x800, 0x20);
        qtest_writel(qts, CORE + 0x40, 0x137cf3fe);
        if (p->t30) {
            t30_push(qts);
            qtest_writel(qts, NCU + 0x00c, 5);
        }
        if (!f) {
            qtest_writel(qts, p->vic, 1);
            qtest_clock_step(qts, 1);
            if (bh) {
                settle(qts, isp);
            }
        }
        /* the frame's second half: out; then the next one starts */
        half(qts, p, isp, bh, FRAME_NS / 2 + 1000);
        if (poked) {
            g_assert_cmphex(qtest_readl(qts, WB), ==, 0x40);
            g_assert_cmphex(qtest_readl(qts, WB + 4), ==, 0x3ff);
            g_assert_cmphex(qtest_readl(qts, CORE + 0x2c0), ==, 0);
        } else {
            g_assert_cmphex(qtest_readl(qts, WB), ==, gains[f][0]);
        }
        for (unsigned i = 0; i < 3; i++) {
            sum[i] = g_checksum_new(G_CHECKSUM_MD5);
        }
        add(sum[0], qts, FR_BUF, W * H * 3 / 2);
        if (p->t30) {
            qtest_readl(qts, MSCALER + 0x174);
            qtest_writel(qts, NCU + 0x010, 3);
            add(sum[0], qts, NCU_REF, W * H * 3 / 2);
        } else {
            add(sum[0], qts, DS_BUF, DW * DH * 3 / 2);
        }
        add(sum[2], qts, TEMPER, W * H * 4);
        for (uint32_t r = 0x820; r < 0x8d0; r += 4) {
            uint32_t v = qtest_readl(qts, CORE + r);

            g_checksum_update(sum[1], (uint8_t *)&v, 4);
        }
        for (uint32_t r = 0x8000; r < 0x9000; r += 4) {
            uint32_t v = qtest_readl(qts, CORE + r);

            g_checksum_update(sum[1], (uint8_t *)&v, 4);
        }
        for (uint32_t r = 0x10000; r < 0x10400; r += 4) {
            uint32_t v = qtest_readl(qts, CORE + r);

            g_checksum_update(sum[1], (uint8_t *)&v, 4);
        }
        for (unsigned i = 0; i < 3; i++) {
            out[f][i] = g_strdup(g_checksum_get_string(sum[i]));
            g_checksum_free(sum[i]);
        }
        g_test_message("%s %s frame %u: picture %s statistics %s Temper %s",
                       p->name, poked ? "poked" : bh ? "beside" : "alone", f,
                       out[f][0], out[f][1], out[f][2]);
        /* the next frame's start */
        half(qts, p, isp, bh, FRAME_NS / 2);
    }
    qtest_quit(qts);
}

static void test_pass(const void *data)
{
    const Part *p = data;
    char *want[FRAMES][3], *got[FRAMES][3];
    unsigned differ[3] = { 0 };

    frames(p, "", false, false, want);
    for (unsigned f = 1; f < FRAMES; f++) {
        for (unsigned i = 0; i < 3; i++) {
            differ[i] += !g_str_equal(want[f][i], want[f - 1][i]);
        }
    }
    /* the frames are not all one: they move, and their gains change */
    g_assert_cmpuint(differ[0], >=, FRAMES - 2);
    g_assert_cmpuint(differ[1], >=, FRAMES - 2);
    g_assert_cmpuint(differ[2], >=, FRAMES - 2);
    for (unsigned run = 0; run < 2; run++) {
        frames(p, run ? "-global ingenic-t20-isp.x-frame-bh=on "
                        "-global ingenic-t20-isp.x-poke=" POKE :
                        "-global ingenic-t20-isp.x-frame-bh=on",
               true, run, got);
        for (unsigned f = 0; f < FRAMES; f++) {
            for (unsigned i = 0; i < 3; i++) {
                g_assert_cmpstr(got[f][i], ==, want[f][i]);
                g_free(got[f][i]);
            }
        }
    }
    for (unsigned f = 0; f < FRAMES; f++) {
        for (unsigned i = 0; i < 3; i++) {
            g_free(want[f][i]);
        }
    }
}

/* Whether Temper writes its store in three frames' time */
static bool temper_writes(QTestState *qts)
{
    qtest_memset(qts, TEMPER, 0xa5, W * H * 4);
    for (unsigned i = 0; i < 30; i++) {
        qtest_clock_step(qts, FRAME_NS / 10);
    }
    for (unsigned y = 0; y < H; y += 8) {
        if (qtest_readl(qts, TEMPER + y * W * 4) != 0xa5a5a5a5) {
            return true;
        }
    }
    return false;
}

/* Saved, and loaded by another QEMU */
static QTestState *moved(QTestState *qts, const char *args)
{
    g_autofree char *path = g_strdup_printf("%s/t20-XXXXXX", g_get_tmp_dir());
    g_autofree char *uri = NULL, *in = NULL;
    int64_t now = qtest_clock_step(qts, 1);
    int fd = g_mkstemp(path);

    g_assert_cmpint(fd, >=, 0);
    close(fd);
    uri = g_strdup_printf("file:%s", path);
    in = g_strdup_printf("%s -incoming defer", args);
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate', 'arguments': "
                             "{ 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "STOP");
    qtest_quit(qts);
    qts = qtest_init(in);
    qtest_qmp_assert_success(qts, "{ 'execute': 'migrate-incoming', "
                             "'arguments': { 'uri': %s } }", uri);
    qtest_qmp_eventwait(qts, "RESUME");
    qtest_clock_set(qts, now);
    unlink(path);
    return qts;
}

static void test_stop(const void *data)
{
    const Part *p = data;
    g_autofree char *args = g_strdup_printf("-machine %s -device image-sensor,"
                                            "model=jxf23,bus=i2c0,fps=30",
                                            p->machine);
    QTestState *qts = qtest_init(args);

    qtest_writel(qts, CPM_CLKGR0, 0);
    qtest_writel(qts, CORE + 0x10, W);
    qtest_writel(qts, CORE + 0x14, H);
    qtest_writel(qts, CORE + 0xa18, TEMPER);
    qtest_writel(qts, CORE + 0xa1c, TEMPER);
    qtest_writel(qts, CORE + 0xa24, W * 4);
    qtest_writel(qts, CORE + 0xa28, 1);
    qtest_writel(qts, CORE + 0x2cc, 2);
    qtest_writel(qts, CORE + 0x2c0, 0x83);
    qtest_writel(qts, CORE + 0x2c4, 100);
    qtest_writel(qts, CORE + 0x40, 0x137cf3fe);
    g_assert_false(temper_writes(qts));
    qtest_writel(qts, p->vic, 1);
    g_assert_true(temper_writes(qts));
    qts = moved(qts, args);
    g_assert_true(temper_writes(qts));
    qtest_writel(qts, CPM_CLKGR0, ISP_GATE);
    g_assert_false(temper_writes(qts));
    qts = moved(qts, args);
    g_assert_false(temper_writes(qts));
    qtest_writel(qts, CPM_CLKGR0, 0);
    g_assert_true(temper_writes(qts));
    qtest_writel(qts, CPM_SRBC, ISP_RESET);
    qtest_writel(qts, CPM_SRBC, 0);
    g_assert_false(temper_writes(qts));
    qtest_writel(qts, p->vic, 1);
    g_assert_true(temper_writes(qts));
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    for (unsigned i = 0; i < ARRAY_SIZE(parts); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-t20-pass/%s",
                                                parts[i].name);

        g_autofree char *stop = g_strdup_printf("ingenic-t20-pass/%s-stop",
                                                parts[i].name);

        qtest_add_data_func(path, &parts[i], test_pass);
        qtest_add_data_func(stop, &parts[i], test_stop);
    }
    return g_test_run();
}
