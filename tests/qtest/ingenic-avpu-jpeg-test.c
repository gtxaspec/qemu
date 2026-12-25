/*
 * QTest testcase for the AVPU's JPEG core (the EL150's: T31, T40)
 *
 * Whole files, up to 1920x1088, of pictures made here: noise, a gradient
 * with a little noise, noise of 0 and 255, and cells, with quantizers that
 * differ between luma and chroma, lines further apart than they are long,
 * sizes that end within an MCU, densities and restart intervals. Each
 * file's length and CRC32 are those a T40XP's core gave for the same
 * registers, tables and picture, sent through its driver.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/bswap.h"
#include "libqtest.h"

#define AVPU            0x13200000
#define IRQ             0x8018
#define ZONE            0x8400          /* core 1 */
#define START           0x85e4
#define SRC             0x01000000
#define TABLES          0x01800000
#define OUT             0x01900000
#define ROOM            0x800000

typedef enum { NOISE, GRADIENT, EXTREMES, CELLS } Picture;

typedef struct {
    const char *name;
    unsigned w, h, stride;
    Picture pic;
    unsigned set;               /* of quantizers */
    uint32_t seed, units, density, restart;
    uint32_t len, crc;
} Job;

static const Job jobs[] = {
    { "64x32-noise", 64, 32, 64, NOISE, 1, 1, 0,
      0x00010001, 0, 2508, 0xa1d91951 },
    { "1080p-gradient", 1920, 1080, 1920, GRADIENT, 1, 2, 0,
      0x00010001, 0, 62359, 0x1414e868 },
    { "1080p-noise", 1920, 1080, 1920, NOISE, 2, 3, 0,
      0x00010001, 0, 981191, 0xb39374ae },
    { "720p-cells", 1280, 720, 1344, CELLS, 1, 4, 1,
      0x012c00c8, 0, 178309, 0xbd9ad4b2 },
    { "368p-noise", 640, 368, 640, NOISE, 0, 5, 2,
      0x00480064, 0, 521622, 0xab8ac483 },
    { "368p-extremes", 640, 368, 704, EXTREMES, 2, 6, 0,
      0x00010001, 0, 147032, 0xc67efb59 },
    { "1000x600-cells", 1000, 600, 1024, CELLS, 1, 7, 0,
      0x00010001, 0, 117001, 0xec797115 },
    { "1088p-cells", 1920, 1088, 2048, CELLS, 2, 8, 0,
      0x00010001, 0, 216511, 0xc620123b },
    { "360p-restart40", 640, 360, 640, GRADIENT, 1, 9, 0,
      0x00010001, 40, 7873, 0x5ff6a75f },
    { "720p-restart7", 1280, 720, 1280, NOISE, 1, 10, 0,
      0x00010001, 7, 828862, 0x75a24b34 },
    { "90x50-noise", 90, 50, 128, NOISE, 1, 11, 0,
      0x00010001, 0, 5319, 0x09512959 },
    { "84x44-noise", 84, 44, 96, NOISE, 2, 12, 0,
      0x00010001, 0, 2812, 0xea6f88db },
    { "120x58-noise", 120, 58, 128, NOISE, 1, 13, 0,
      0x00010001, 0, 7902, 0x97d9eb75 },
};

static uint8_t *picture(const Job *j)
{
    uint8_t *pic = g_malloc(j->stride * j->h * 3 / 2), *p = pic;
    uint32_t s = j->seed;

    for (int uv = 0; uv < 2; uv++) {
        for (int y = 0; y < (uv ? (j->h + 1) / 2 : j->h); y++) {
            for (int x = 0; x < j->stride; x++) {
                int v, r;

                s = s * 1664525 + 1013904223;
                r = s >> 24;
                switch (j->pic) {
                case NOISE:
                    v = r;
                    break;
                case GRADIENT:
                    v = (uv ? 60 + (x & 1 ? 100 : 0) + x / 32 + y / 8
                            : x / 8 + y / 16) + r % 5 - 2;
                    break;
                case EXTREMES:
                    v = r & 1 ? 255 : 0;
                    break;
                default:
                    v = ((x >> uv) / 12 * 53 + y / 20 * 91 +
                         uv * (x & 1) * 77) % 200 + 28 + r % 9 - 4;
                    break;
                }
                *p++ = MIN(MAX(v, 0), 255);
            }
        }
    }
    return pic;
}

/*
 * The core's table buffer: the quantizers in zigzag order, luma's then
 * chroma's, and libimp's reciprocals of them in natural order. The part's
 * also holds the Huffman tables, Annex K's, which the model has built in.
 */
static void tables(uint8_t *t, unsigned set)
{
    static const uint8_t zigzag[64] = {
        0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5,
        12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
        35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
        58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    };

    for (int c = 0; c < 2; c++) {
        for (int k = 0; k < 64; k++) {
            int q = set == 0 ? 1 + c :
                    set == 1 ? (c ? 70 - k : 3 + k / 2) :
                               (c ? 40 + k * 3 : 16 + k * 2);

            t[c * 64 + k] = q;
            stw_le_p(t + 0x80 + c * 128 + zigzag[k] * 2,
                     ((q >> 1) + 0x10000) / q - 1);
        }
    }
}

static uint32_t crc32_le(const uint8_t *p, size_t n)
{
    uint32_t crc = ~0u;

    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
        }
    }
    return ~crc;
}

typedef struct {
    const Job *job;
    const char *machine;
} Case;

static void test_job(const void *data)
{
    const Case *c = data;
    const Job *j = c->job;
    QTestState *qts = qtest_initf("-machine %s -m 64M", c->machine);
    g_autofree uint8_t *pic = picture(j), *out = NULL;
    uint8_t tab[0x180];
    const struct {
        uint32_t reg, val;
    } regs[] = {
        { 0x00, 0x131 | j->units << 12 | j->restart << 16 },
        { 0x04, (j->w - 1) << 16 | (j->h - 1) }, { 0x08, j->density },
        { 0x0c, j->stride }, { 0x10, SRC }, { 0x14, SRC + j->stride * j->h },
        { 0x18, TABLES }, { 0x1c, OUT }, { 0x20, ROOM }, { 0x24, 0 },
        { 0x28, ROOM },
    };
    uint32_t len;

    tables(tab, j->set);
    qtest_memwrite(qts, SRC, pic, j->stride * j->h * 3 / 2);
    qtest_memwrite(qts, TABLES, tab, sizeof(tab));
    qtest_writel(qts, AVPU + 0x8014, 0x10);
    qtest_writel(qts, AVPU + 0x85f4, 1);
    qtest_writel(qts, AVPU + 0x85f0, 1);
    for (int i = 0; i < ARRAY_SIZE(regs); i++) {
        qtest_writel(qts, AVPU + ZONE + regs[i].reg, regs[i].val);
    }
    qtest_writel(qts, AVPU + START, 1);
    for (int i = 0; i < 60000 && !(qtest_readl(qts, AVPU + IRQ) & 0x10);
         i++) {
        g_usleep(1000);
    }
    g_assert_cmphex(qtest_readl(qts, AVPU + IRQ) & 0x10, ==, 0x10);
    g_assert_cmphex(qtest_readl(qts, AVPU + ZONE + 0x38), ==, 0);
    len = qtest_readl(qts, AVPU + ZONE + 0x34);
    g_test_message("%s: %u bytes", j->name, len);
    g_assert_cmpuint(len, ==, j->len);
    out = g_malloc(len);
    qtest_memread(qts, OUT, out, len);
    g_assert_cmphex(crc32_le(out, len), ==, j->crc);
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    static const char *const machines[] = { "ingenic-t31", "ingenic-t40" };
    static Case cases[ARRAY_SIZE(jobs) + 1];

    g_test_init(&argc, &argv, NULL);
    for (int i = 0; i <= ARRAY_SIZE(jobs); i++) {
        g_autofree char *path = NULL;

        /* the T40's core with one of them */
        cases[i].job = &jobs[i % ARRAY_SIZE(jobs)];
        cases[i].machine = machines[i == ARRAY_SIZE(jobs)];
        path = g_strdup_printf("%s/avpu-jpeg/%s", cases[i].machine,
                               cases[i].job->name);
        qtest_add_data_func(path, &cases[i], test_job);
    }
    return g_test_run();
}
