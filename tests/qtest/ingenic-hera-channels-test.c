/*
 * QTest testcase for the H.265 pictures of a T32's channels taking turns
 *
 * The device keeps its coders and buffers from one job to the next. Whatever
 * they held, a channel's pictures come out as when it has the core to
 * itself, at any thread count, and as they were before it kept any: two
 * channels of a panning texture with noise, their pictures in turn, against
 * each alone, and the hash of them all.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define HERA            0x13200000
#define SRC_Y           0x00800000
#define SRC_C           0x00840000
#define LIST            0x00880000
#define BS              0x008a0000
#define REC(c, p)       (0x00900000 + (c) * 0x100000 + (p) * 0x40000)
#define HL_VLD          (1u << 31)
#define HL_TERM         (1u << 30)
#define PICTURES        4

static const struct {
    uint32_t w, h, qp;
} chans[2] = { { 512, 288, 26 }, { 200, 136, 37 } };

static uint32_t hash2(uint32_t x, uint32_t y)
{
    uint32_t h = (x * 73856093u) ^ (y * 19349663u);

    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return h;
}

/* Picture @t of channel @c: squares that move, half of them more, and noise */
static void scene(unsigned c, unsigned t, uint8_t *y, uint8_t *uv)
{
    uint32_t w = chans[c].w, h = chans[c].h;

    for (uint32_t j = 0; j < h; j++) {
        for (uint32_t i = 0; i < w; i++) {
            uint32_t x = j / 64 & 1 ? i + 5 * t : i;

            y[j * w + i] = 60 + (hash2(x / 12, (j + 2 * t) / 12 + c) & 127) +
                           (hash2(i + 977 * t, j) % 5);
        }
    }
    for (uint32_t j = 0; j < h / 2; j++) {
        for (uint32_t i = 0; i < w; i++) {
            uv[j * w + i] = 100 + (hash2(i / 16 * 2 + (i & 1), j / 8) & 31);
        }
    }
}

static void job(QTestState *qts, unsigned c, unsigned t, GChecksum *sum)
{
    uint32_t w = chans[c].w, h = chans[c].h, pairs[40], n = 0, len;
    g_autofree uint8_t *y = g_malloc(w * h), *uv = g_malloc(w * h / 2);
    g_autofree uint8_t *out = NULL;
    const struct {
        uint32_t reg, val;
    } regs[] = {
        { 0x2000c, SRC_Y }, { 0x20010, SRC_C }, { 0x20014, w | w << 16 },
        { 0x68004, w << 16 | h },
        /* cu_qp_delta to a depth of 2, sign hiding, transform trees */
        { 0x68000, (t ? 1 : 2) << 2 | 1 << 4 | 1 << 14 | 2 << 18 | 3 << 22 |
                   1u << 31 },
        { 0x60004, chans[c].qp << 1 },
        { 0x10008, REC(c, t & 1) },
        { 0x1000c, REC(c, t & 1) + 0x28000 },
        { 0x28014, REC(c, ~t & 1) },
        { 0x28018, REC(c, ~t & 1) + 0x28000 },
        { 0x20004, 1 },
    };

    scene(c, t, y, uv);
    qtest_memwrite(qts, SRC_Y, y, w * h);
    qtest_memwrite(qts, SRC_C, uv, w * h / 2);
    for (int i = 0; i < ARRAY_SIZE(regs); i++) {
        pairs[n++] = cpu_to_le32(regs[i].val);
        pairs[n++] = cpu_to_le32(HL_VLD | (i == ARRAY_SIZE(regs) - 1 ?
                                           HL_TERM : 0) | regs[i].reg);
    }
    qtest_memwrite(qts, LIST, pairs, n * 4);
    qtest_writel(qts, HERA + 0x2c, 0x7ff);
    qtest_writel(qts, HERA + 0x90008, BS);
    qtest_writel(qts, HERA + 0x90068, LIST);
    qtest_writel(qts, HERA + 0x8, 1);
    for (int i = 0; i < 20000 && !(qtest_readl(qts, HERA + 0x2c) & 1); i++) {
        g_usleep(500);
    }
    g_assert_cmphex(qtest_readl(qts, HERA + 0x2c) & 1, ==, 1);
    len = qtest_readl(qts, HERA + 0x44);
    g_assert_cmpuint(len, >, 0);
    g_assert_cmpuint(len, <, 0x60000);
    out = g_malloc(MAX(len, w * h * 3 / 2));
    qtest_memread(qts, BS, out, len);
    g_checksum_update(sum, out, len);
    /* and the reconstruction */
    qtest_memread(qts, REC(c, t & 1), out, w * h);
    g_checksum_update(sum, out, w * h);
    qtest_memread(qts, REC(c, t & 1) + 0x28000, out, w * h / 2);
    g_checksum_update(sum, out, w * h / 2);
    qtest_writel(qts, HERA + 0x30, 0x7ff);
}

/* @only: a channel, or both in turn */
static void run(const char *motion, int threads, int only, GChecksum *sum[2])
{
    QTestState *qts = qtest_initf(
        "-machine ingenic-t32 -global ingenic-hera.h265-motion=%s "
        "-global ingenic-hera.h265-threads=%d", motion, threads);

    for (unsigned t = 0; t < PICTURES; t++) {
        for (unsigned c = 0; c < 2; c++) {
            if (only < 0 || only == c) {
                job(qts, c, t, sum[c]);
            }
        }
    }
    qtest_quit(qts);
}

static void test_turns(const void *data)
{
    const char *const *arg = data;      /* the search, and the hash */
    static const int threads[] = { 1, 4 };

    for (int k = 0; k < ARRAY_SIZE(threads); k++) {
        g_autoptr(GChecksum) both = g_checksum_new(G_CHECKSUM_SHA256);
        GChecksum *turns[2], *alone[2];

        for (int c = 0; c < 2; c++) {
            turns[c] = g_checksum_new(G_CHECKSUM_SHA256);
            alone[c] = g_checksum_new(G_CHECKSUM_SHA256);
        }
        run(arg[0], threads[k], -1, turns);
        run(arg[0], threads[k], 0, alone);
        run(arg[0], threads[k], 1, alone);
        for (int c = 0; c < 2; c++) {
            const char *got = g_checksum_get_string(turns[c]);

            g_assert_cmpstr(got, ==, g_checksum_get_string(alone[c]));
            g_checksum_update(both, (const guchar *)got, -1);
            g_checksum_free(turns[c]);
            g_checksum_free(alone[c]);
        }
        g_test_message("%s, %d threads: %s", arg[0], threads[k],
                       g_checksum_get_string(both));
        g_assert_cmpstr(g_checksum_get_string(both), ==, arg[1]);
    }
}

int main(int argc, char **argv)
{
    static const char *const off[] = {
        "off",
        "2b342438189d8206890e67aaab6e1c652fb5fa16ade289f00ebce570e483e568",
    };
    static const char *const search[] = {
        "search",
        "5b05bdf307d2ad21ebbef0906923a49fd15037d63451605f562a900ea8bcf7ca",
    };
    static const char *const fast[] = {
        "fast",
        "2d4ea4eccef4b8b8e46ccce3ef1dc8da5e599dca5b6d98ba31f2b77cc7e8e516",
    };

    g_test_init(&argc, &argv, NULL);
    qtest_add_data_func("ingenic/hera-channels/off", off, test_turns);
    qtest_add_data_func("ingenic/hera-channels/search", search, test_turns);
    qtest_add_data_func("ingenic/hera-channels/fast", fast, test_turns);
    return g_test_run();
}
