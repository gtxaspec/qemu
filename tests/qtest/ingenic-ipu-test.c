/*
 * QTest testcase for the Ingenic IPU (ipu_v13)
 *
 * Each case programs the IPU as the vendor driver's ipu_start does, over a
 * 32x8 NV12 frame with an 8x4 OSD picture at (8, 2), and checks the CRC32
 * of the frame (an OSD blend, in place) or of the output (the CSC command)
 * against a T31X's for the same job at U-Boot: pictures taken as AYUV and
 * through PARA bit 25's RGB to YUV, byte orders, alpha per pixel, global,
 * multiplied and premultiplied, NV12 and NV21 pictures, the 16-bit pictures
 * of type 4; the CSC command to NV21, ARGB and HSV, each plane one row
 * longer than the frame, read from past it.
 *
 * libimp's COVER, the blend modes and jobs of several channels are checked
 * against a T40XP's frames for the same jobs, sent through its driver over
 * 48x32 frames of pseudo-random bytes.
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "libqtest.h"

#define IPU             0x13080000
#define IPU_STATUS      0x004
#define IPU_D_FMT       0x008
#define IPU_Y_ADDR      0x00c
#define IPU_U_ADDR      0x010
#define IPU_IN_FM_GS    0x018
#define IPU_Y_STRIDE    0x01c
#define IPU_UV_STRIDE   0x020
#define IPU_OUT_ADDR    0x024
#define IPU_OUT_STRIDE  0x02c
#define IPU_OUT_V_ADDR  0x030
#define IPU_OUT_V_STRIDE 0x034
#define IPU_REG_CTRL    0x064
#define IPU_TRIGGER     0x074
#define IPU_NV_OUT_ADDR 0x0b4
#define IPU_NV_OUT_STRIDE 0x0b8
#define IPU_OSD_Y_ADDR  0x0bc
#define IPU_OSD_Y_STRIDE 0x0c0
#define IPU_OSD_UV_ADDR 0x0c4
#define IPU_OSD_UV_STRIDE 0x0c8
#define IPU_OSD_GS      0x0fc
#define IPU_OSD_POS     0x10c
#define IPU_OSD_PARA    0x11c
#define IPU_CH_BK_PARA  0x12c
#define IPU_OSD_BAK     0x130
#define IPU_CH_B_BAK    0x140
#define IPU_CSC(i)      (0x148 + (i) * 4)

#define BG              0x01000000
#define OSD             0x01100000
#define OUT             0x01200000
#define W               32

enum { PIC_RAMP, PIC_RAMP_PREM, PIC_COLOURS, PIC_COLOURS_BGRA, PIC_NV12,
       PIC_1555, PIC_ARGB };

typedef struct {
    const char *name;
    int pic;
    uint32_t para;              /* an OSD job, or */
    const char *out;            /* a CSC command to this */
    unsigned h, len;
    uint32_t crc;               /* of the T31X's frame or output */
    bool dfmt0;                 /* an OSD job with D_FMT 0, as older libimp */
} Case;

static const Case cases[] = {
    { "ayuv", PIC_RAMP, 0x000007f9, NULL, 8, 384, 0xb4baa983 },
    { "csc-colours", PIC_COLOURS, 0x020007f9, NULL, 8, 384, 0xe8f99756 },
    { "csc-order-bgra", PIC_COLOURS_BGRA, 0x020347f9, NULL, 8, 384,
      0xe8f99756 },
    { "csc-ramp", PIC_RAMP, 0x020007f9, NULL, 8, 384, 0x29dd3310 },
    { "csc-prem", PIC_RAMP_PREM, 0x020407f9, NULL, 8, 384, 0x9159be19 },
    { "csc-mul80", PIC_RAMP, 0x02000405, NULL, 8, 384, 0x010cf6ac },
    { "csc-global80", PIC_RAMP, 0x02000403, NULL, 8, 384, 0xb60ff3ad },
    { "nv12-ga40", PIC_NV12, 0x00001203, NULL, 8, 384, 0x94b4b982 },
    { "nv12-ga81", PIC_NV12, 0x0000140b, NULL, 8, 384, 0x75b77018 },
    { "1555-raw-o3", PIC_1555, 0x0000e7f9, NULL, 8, 384, 0x009b3f15 },
    { "1555-csc-o5", PIC_1555, 0x020167f9, NULL, 8, 384, 0x4ae31c1b },
    { "1555-csc-mul80", PIC_1555, 0x02002405, NULL, 8, 384, 0xfd7949f0 },
    { "dfmt0", PIC_ARGB, 0x000007f9, NULL, 8, 384, 0xc5571e54, true },
    { "cmd-nv21", 0, 0, "nv21", 8, 640, 0xe8b3562c },
    { "cmd-argb", 0, 0, "argb", 6, 1024, 0x8d6f7b35 },
    { "cmd-hsv", 0, 0, "hsv", 8, 1280, 0xff0c065f },
};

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

/* The NV12 frame, then 256 bytes of a known pattern past it */
static size_t frame(uint8_t *p, unsigned h)
{
    size_t n = 0;

    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < W; x++) {
            p[n++] = x * 7 + y * 23 + 16;
        }
    }
    for (unsigned y = 0; y < h / 2; y++) {
        for (unsigned x = 0; x < W; x++) {
            p[n++] = x & 1 ? x * 3 + y * 17 + 200 : x * 11 + y * 5 + 40;
        }
    }
    for (unsigned i = 0; i < 256; i++) {
        p[n + i] = i * 13 + 7;
    }
    return n;
}

/* The 8x4 OSD picture; its size in bytes */
static size_t picture(uint8_t *p, int kind)
{
    static const uint8_t first[8][3] = {
        { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 },
        { 0, 0, 0 }, { 128, 128, 128 }, { 255, 255, 0 }, { 0, 255, 255 },
    };

    for (int i = 0; i < 32; i++) {
        int a = MIN(255, i * 8 + (i == 31) * 7);
        uint8_t rgb[3] = { 200, 60, 30 };

        switch (kind) {
        case PIC_RAMP:
        case PIC_RAMP_PREM:
            for (int c = 0; c < 3 && kind == PIC_RAMP_PREM; c++) {
                rgb[c] = (rgb[c] * a + 127) / 255;
            }
            p[4 * i] = a;
            memcpy(p + 4 * i + 1, rgb, 3);
            break;
        case PIC_COLOURS:
        case PIC_COLOURS_BGRA:
            if (i < 8) {
                memcpy(rgb, first[i], 3);
            } else {
                rgb[0] = (i - 8) * 53 + 11;
                rgb[1] = (i - 8) * 97 + 31;
                rgb[2] = (i - 8) * 151 + 71;
            }
            if (kind == PIC_COLOURS) {
                p[4 * i] = 255;
                memcpy(p + 4 * i + 1, rgb, 3);
            } else {
                p[4 * i] = rgb[2];
                p[4 * i + 1] = rgb[1];
                p[4 * i + 2] = rgb[0];
                p[4 * i + 3] = 255;
            }
            break;
        case PIC_NV12:
            p[i] = i * 29 + 5;
            if (i < 16) {
                p[32 + i] = i * 61 + 77;
            }
            break;
        case PIC_ARGB:
            p[4 * i] = i * 255 / 31;
            p[4 * i + 1] = i * 37 + 20;
            p[4 * i + 2] = i * 59 + 90;
            p[4 * i + 3] = i * 83 + 160;
            break;
        case PIC_1555: {
            uint16_t v = (i % 3 != 0) << 15 | ((i * 3) & 31) << 10 |
                         ((i * 7 + 4) & 31) << 5 | ((i * 11 + 9) & 31);

            p[2 * i] = v;
            p[2 * i + 1] = v >> 8;
            break;
        }
        }
    }
    return kind == PIC_NV12 ? 48 : kind == PIC_1555 ? 64 : 128;
}

static void w32(QTestState *qts, uint32_t off, uint32_t v)
{
    qtest_writel(qts, IPU + off, v);
}

/* @rows rows of @w bytes to guest memory, @stride apart */
static void put_rows(QTestState *qts, uint32_t addr, const uint8_t *p,
                     unsigned w, unsigned rows, unsigned stride)
{
    for (unsigned y = 0; y < rows; y++) {
        qtest_memwrite(qts, addr + y * stride, p + y * w, w);
    }
}

/*
 * An OSD job of the T31X's with every line further from the next than it is
 * long, each plane by a distance of its own, the frame's and the picture's:
 * the same frame comes out, and nothing is written between its lines
 */
static void test_strides(const void *data)
{
    /* the picture's rows start at multiples of 8 (t40-picture-rows) */
    enum { YS = 40, UVS = 48, OYS = 40, OUVS = 16, FUV = BG + 0x1000,
           PUV = OSD + 0x1000 };
    static const uint32_t csc[2][6] = {
        { 0x133 | 0x25a << 20, 0x75 | 0x97 << 20, 0x128 | 0x1bf << 20,
          0x276 | 0x210 << 20, 0x67, 0x10 | 0x80 << 16 },
        { 0x400, 0x490 | 0x400 << 20, 0x190 | 0x252 << 20,
          0x400 | 0x81f << 20, 0, 0x10 | 0x80 << 16 },
    };
    const Case *c = data;
    QTestState *qts = qtest_init("-machine ingenic-t31");
    unsigned bpp = c->pic == PIC_NV12 ? 1 : 4;
    uint8_t mem[1024], pic[128], gap[UVS - W];

    frame(mem, 8);
    picture(pic, c->pic);
    qtest_memset(qts, BG, 0xa5, 0x2000);
    put_rows(qts, BG, mem, W, 8, YS);
    put_rows(qts, FUV, mem + W * 8, W, 4, UVS);
    put_rows(qts, OSD, pic, 8 * bpp, 4, OYS);
    put_rows(qts, PUV, pic + 32, 8, 2, OUVS);
    w32(qts, IPU_TRIGGER, 2);
    w32(qts, IPU_TRIGGER, 8);
    w32(qts, IPU_IN_FM_GS, W << 16 | 8);
    w32(qts, IPU_Y_STRIDE, YS);
    w32(qts, IPU_UV_STRIDE, UVS << 16 | UVS);
    w32(qts, IPU_Y_ADDR, BG);
    w32(qts, IPU_U_ADDR, FUV);
    w32(qts, IPU_CH_B_BAK, 0xffaa7733);
    w32(qts, IPU_OUT_STRIDE, YS);
    w32(qts, IPU_NV_OUT_STRIDE, UVS);
    w32(qts, IPU_CH_BK_PARA, 2 << 11 | 1 << 18 | 1);
    w32(qts, IPU_D_FMT, 0x2);
    w32(qts, IPU_OUT_ADDR, BG);
    w32(qts, IPU_NV_OUT_ADDR, FUV);
    w32(qts, IPU_OSD_Y_STRIDE, OYS);
    w32(qts, IPU_OSD_UV_STRIDE, OUVS);
    w32(qts, IPU_OSD_GS, (8 * bpp) << 16 | 4);
    w32(qts, IPU_OSD_POS, 8 << 16 | 2);
    for (int i = 0; i < 6; i++) {
        w32(qts, IPU_CSC(i), csc[bpp == 1][i]);
    }
    w32(qts, IPU_OSD_BAK, 0);
    w32(qts, IPU_OSD_PARA, c->para);
    w32(qts, IPU_OSD_Y_ADDR, OSD);
    w32(qts, IPU_OSD_UV_ADDR, PUV);
    w32(qts, IPU_STATUS, 0);
    w32(qts, IPU_REG_CTRL, 0xffffffff);
    w32(qts, IPU_TRIGGER, 1);
    g_assert_cmphex(qtest_readl(qts, IPU + IPU_STATUS) & 1, ==, 1);
    for (unsigned y = 0; y < 12; y++) {
        bool uv = y >= 8;
        uint32_t at = uv ? FUV + (y - 8) * UVS : BG + y * YS;
        unsigned len = (uv ? UVS : YS) - W;

        qtest_memread(qts, at, mem + y * W, W);
        qtest_memread(qts, at + W, gap, len);
        for (unsigned i = 0; i < len; i++) {
            g_assert_cmphex(gap[i], ==, 0xa5);
        }
    }
    g_assert_cmphex(crc32_le(mem, W * 12), ==, c->crc);
    qtest_quit(qts);
}

static void test_case(const void *data)
{
    const Case *c = data;
    QTestState *qts = qtest_init("-machine ingenic-t31");
    unsigned h = c->h;
    uint8_t mem[1024];
    g_autofree uint8_t *buf = g_malloc(c->len);
    size_t n = frame(mem, h);

    qtest_memwrite(qts, BG, mem, n + 256);
    w32(qts, IPU_TRIGGER, 2);
    w32(qts, IPU_TRIGGER, 8);
    w32(qts, IPU_IN_FM_GS, W << 16 | h);
    w32(qts, IPU_Y_STRIDE, W);
    w32(qts, IPU_UV_STRIDE, W << 16 | W);
    w32(qts, IPU_Y_ADDR, BG);
    w32(qts, IPU_U_ADDR, BG + W * h);
    if (c->out) {
        static const uint32_t yuv2rgb[6] = {
            0x4ad, 0x669 | 0x4ad << 20, 0x193 | 0x344 << 20,
            0x4ad | 0x81a << 20, 0, 0x10 | 0x80 << 16,
        };

        memset(buf, 0x5a, c->len);
        qtest_memwrite(qts, OUT, buf, c->len);
        if (!strcmp(c->out, "nv21")) {
            w32(qts, IPU_D_FMT, 0x3);
            w32(qts, IPU_OUT_STRIDE, W);
            w32(qts, IPU_NV_OUT_STRIDE, W);
            w32(qts, IPU_OUT_ADDR, OUT);
            w32(qts, IPU_NV_OUT_ADDR, OUT + W * h);
        } else if (!strcmp(c->out, "hsv")) {
            w32(qts, IPU_D_FMT, 0x4);
            w32(qts, IPU_OUT_STRIDE, W);
            w32(qts, IPU_NV_OUT_STRIDE, 2 * W);
            w32(qts, IPU_OUT_V_STRIDE, W);
            w32(qts, IPU_OUT_ADDR, OUT + 2 * W * h);
            w32(qts, IPU_NV_OUT_ADDR, OUT);
            w32(qts, IPU_OUT_V_ADDR, OUT + 3 * W * h);
        } else {
            w32(qts, IPU_D_FMT, 0x0);
            w32(qts, IPU_OUT_STRIDE, 4 * W);
            w32(qts, IPU_OUT_ADDR, OUT);
        }
        w32(qts, IPU_OSD_PARA, 0x010417fa);
        w32(qts, IPU_CH_BK_PARA, 0x141000);
        for (int i = 0; i < 6; i++) {
            w32(qts, IPU_CSC(i), yuv2rgb[i]);
        }
    } else {
        static const uint32_t rgb2yuv[6] = {
            0x133 | 0x25a << 20, 0x75 | 0x97 << 20, 0x128 | 0x1bf << 20,
            0x276 | 0x210 << 20, 0x67, 0x10 | 0x80 << 16,
        };
        static const uint32_t yuv[6] = {
            0x400, 0x490 | 0x400 << 20, 0x190 | 0x252 << 20,
            0x400 | 0x81f << 20, 0, 0x10 | 0x80 << 16,
        };
        uint8_t pic[128];
        size_t len = picture(pic, c->pic);
        unsigned bpp = c->pic == PIC_NV12 ? 1 : c->pic == PIC_1555 ? 2 : 4;

        qtest_memwrite(qts, OSD, pic, len);
        w32(qts, IPU_CH_B_BAK, 0xffaa7733);
        w32(qts, IPU_OUT_STRIDE, W);
        w32(qts, IPU_NV_OUT_STRIDE, W);
        w32(qts, IPU_CH_BK_PARA, 2 << 11 | 1 << 18 | 1);
        w32(qts, IPU_D_FMT, c->dfmt0 ? 0 : 0x2);
        w32(qts, IPU_OUT_ADDR, BG);
        w32(qts, IPU_NV_OUT_ADDR, BG + W * h);
        w32(qts, IPU_OSD_Y_STRIDE, 8 * bpp);
        if (bpp == 1) {
            w32(qts, IPU_OSD_UV_STRIDE, 8);
        }
        w32(qts, IPU_OSD_GS, (8 * bpp) << 16 | 4);
        w32(qts, IPU_OSD_POS, 8 << 16 | 2);
        for (int i = 0; i < 6; i++) {
            w32(qts, IPU_CSC(i), bpp > 1 ? rgb2yuv[i] : yuv[i]);
        }
        w32(qts, IPU_OSD_BAK, 0);
        w32(qts, IPU_OSD_PARA, c->para);
        w32(qts, IPU_OSD_Y_ADDR, OSD);
        w32(qts, IPU_OSD_UV_ADDR, OSD + 32);
    }
    w32(qts, IPU_STATUS, 0);
    w32(qts, IPU_REG_CTRL, 0xffffffff);
    w32(qts, IPU_TRIGGER, 1);
    g_assert_cmphex(qtest_readl(qts, IPU + IPU_STATUS) & 1, ==, 1);
    qtest_memread(qts, c->out ? OUT : BG, buf, c->len);
    g_assert_cmphex(crc32_le(buf, c->len), ==, c->crc);
    qtest_quit(qts);
}

static uint8_t mixv(int bg, int fg, int a)
{
    return a == 255 ? fg : (fg * a + bg * (255 - a) + 128) >> 8;
}

typedef struct {
    uint32_t para, bak;
} Mask;

/*
 * libimp's COVER job: PARA bit 23 and no picture fills the window with
 * BAK_ARGB as AYUV, blended by its A; the frame outside it is untouched
 */
static void test_mask(const void *data)
{
    const Mask *m = data;
    QTestState *qts = qtest_init("-machine ingenic-t31");
    uint8_t mem[1024], want[1024], got[1024];
    size_t n = frame(mem, 8);
    int a = m->bak >> 24;

    memcpy(want, mem, n + 256);
    for (unsigned y = 2; y < 6; y++) {
        for (unsigned x = 8; x < 16; x++) {
            want[y * W + x] = mixv(mem[y * W + x], 0x42, a);
        }
    }
    for (unsigned y = 1; y < 3; y++) {
        for (unsigned x = 8; x < 16; x += 2) {
            uint8_t *c = want + W * 8 + y * W + x;

            c[0] = mixv(c[0], 0x5a, a);
            c[1] = mixv(c[1], 0xf0, a);
        }
    }
    qtest_memwrite(qts, BG, mem, n + 256);
    w32(qts, IPU_TRIGGER, 2);
    w32(qts, IPU_TRIGGER, 8);
    w32(qts, IPU_IN_FM_GS, W << 16 | 8);
    w32(qts, IPU_Y_STRIDE, W);
    w32(qts, IPU_UV_STRIDE, W << 16 | W);
    w32(qts, IPU_Y_ADDR, BG);
    w32(qts, IPU_U_ADDR, BG + W * 8);
    w32(qts, IPU_OUT_ADDR, BG);
    w32(qts, IPU_NV_OUT_ADDR, BG + W * 8);
    w32(qts, IPU_OUT_STRIDE, W);
    w32(qts, IPU_NV_OUT_STRIDE, W);
    w32(qts, IPU_D_FMT, 0x12);
    w32(qts, IPU_CH_BK_PARA, 2 << 11 | 1 << 18 | 1);
    w32(qts, IPU_OSD_Y_ADDR, 0);
    w32(qts, IPU_OSD_Y_STRIDE, 32);
    w32(qts, IPU_OSD_GS, 32 << 16 | 4);
    w32(qts, IPU_OSD_POS, 8 << 16 | 2);
    w32(qts, IPU_OSD_BAK, m->bak);
    w32(qts, IPU_OSD_PARA, m->para);
    w32(qts, IPU_STATUS, 0);
    w32(qts, IPU_TRIGGER, 1);
    g_assert_cmphex(qtest_readl(qts, IPU + IPU_STATUS) & 1, ==, 1);
    qtest_memread(qts, BG, got, n + 256);
    g_assert_cmpmem(got, n + 256, want, n + 256);
    qtest_quit(qts);
}

/* bit 20 set as well: still nothing drawn */
static void test_mask_hidden(void)
{
    QTestState *qts = qtest_init("-machine ingenic-t31");
    uint8_t mem[1024], got[1024];
    size_t n = frame(mem, 8);

    qtest_memwrite(qts, BG, mem, n);
    w32(qts, IPU_TRIGGER, 8);
    w32(qts, IPU_IN_FM_GS, W << 16 | 8);
    w32(qts, IPU_Y_ADDR, BG);
    w32(qts, IPU_U_ADDR, BG + W * 8);
    w32(qts, IPU_OUT_ADDR, BG);
    w32(qts, IPU_NV_OUT_ADDR, BG + W * 8);
    w32(qts, IPU_OSD_GS, 32 << 16 | 4);
    w32(qts, IPU_OSD_POS, 8 << 16 | 2);
    w32(qts, IPU_OSD_BAK, 0xff425af0);
    w32(qts, IPU_OSD_PARA, 0x029007f9);
    w32(qts, IPU_TRIGGER, 1);
    qtest_memread(qts, BG, got, n);
    g_assert_cmpmem(got, n, mem, n);
    qtest_quit(qts);
}

#define JW              48
#define JH              32
#define JLEN            (JW * JH * 3 / 2)

typedef struct {
    uint32_t para, bak;
    unsigned x, y, w, h;
    uint32_t pic;               /* the seed of a 32-bit picture, 0 a cover */
} Channel;

static void noise(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        p[i] = seed >> 11;
    }
}

/* One job on a frame of @seed's noise, the frame appended to @out */
static void run_job(QTestState *qts, GByteArray *out, uint32_t seed,
                    const Channel *ch, int channels)
{
    uint8_t buf[JLEN];

    noise(buf, sizeof(buf), seed);
    qtest_memwrite(qts, BG, buf, sizeof(buf));
    w32(qts, IPU_TRIGGER, 2);
    w32(qts, IPU_TRIGGER, 8);
    w32(qts, IPU_IN_FM_GS, JW << 16 | JH);
    w32(qts, IPU_CH_B_BAK, 0xffaa7733);
    w32(qts, IPU_D_FMT, 2);
    w32(qts, IPU_OUT_STRIDE, JW);
    w32(qts, IPU_NV_OUT_STRIDE, JW);
    w32(qts, IPU_Y_STRIDE, JW);
    w32(qts, IPU_UV_STRIDE, JW << 16 | JW);
    w32(qts, IPU_CH_BK_PARA, 2 << 11 | 1 << 18 | 1);
    w32(qts, IPU_Y_ADDR, BG);
    w32(qts, IPU_U_ADDR, BG + JW * JH);
    w32(qts, IPU_OUT_ADDR, BG);
    w32(qts, IPU_NV_OUT_ADDR, BG + JW * JH);
    for (int i = 0; i < channels; i++, ch++) {
        unsigned type = ch->para >> 11 & 7;
        unsigned bpp = type == 4 ? 2 : type == 2 || type == 3 ? 1 : 4;
        static const uint32_t rgb2yuv[6] = {
            0x25a00133, 0x09700075, 0x1bf00128, 0x21000276, 0x67, 0x00800010,
        };

        w32(qts, IPU_OSD_Y_STRIDE + 16 * i, ch->w * bpp);
        w32(qts, IPU_OSD_GS + 4 * i, ch->w * bpp << 16 | ch->h);
        w32(qts, IPU_OSD_POS + 4 * i, ch->x << 16 | ch->y);
        for (int k = 0; k < 6; k++) {
            w32(qts, IPU_CSC(k) + 0x18 * i, rgb2yuv[k]);
        }
        w32(qts, IPU_OSD_BAK + 4 * i, ch->bak);
        w32(qts, IPU_OSD_PARA + 4 * i, ch->para);
        w32(qts, IPU_OSD_Y_ADDR + 16 * i, ch->pic ? OSD : 0);
        if (bpp == 1) {
            w32(qts, IPU_OSD_UV_ADDR + 16 * i, OSD + ch->w * ch->h);
            w32(qts, IPU_OSD_UV_STRIDE + 16 * i, ch->w);
        }
        if (ch->pic) {
            size_t len = ch->w * ch->h * 4;
            g_autofree uint8_t *pic = g_malloc(len);

            noise(pic, len, ch->pic);
            qtest_memwrite(qts, OSD, pic, len);
        }
    }
    w32(qts, IPU_STATUS, 0);
    w32(qts, IPU_REG_CTRL, 0xffffffff);
    w32(qts, IPU_TRIGGER, 1);
    g_assert_cmphex(qtest_readl(qts, IPU + IPU_STATUS) & 1, ==, 1);
    qtest_memread(qts, BG, buf, sizeof(buf));
    g_byte_array_append(out, buf, sizeof(buf));
}

/* BAK_ARGB's A is the alpha, whatever the PARA's and its bits 1 and 2 are */
static void jobs_alpha(QTestState *qts, GByteArray *out)
{
    static const uint8_t pa[] = { 0, 0x40, 0xff };
    static const uint8_t ba[] = { 0, 1, 0x90, 0xff };
    uint32_t seed = 1;

    for (unsigned bits = 0; bits < 8; bits += 2) {
        for (int i = 0; i < ARRAY_SIZE(pa); i++) {
            for (int j = 0; j < ARRAY_SIZE(ba); j++) {
                Channel ch = { 0x02800001 | bits | pa[i] << 3,
                               (uint32_t)ba[j] << 24 | 0x36c8e1,
                               5, 3, 17, 9 };

                run_job(qts, out, seed++, &ch, 1);
            }
        }
    }
}

/* Odd edges, the frame's corners, a window of one pixel, the whole frame */
static void jobs_shape(QTestState *qts, GByteArray *out)
{
    static const uint8_t win[][4] = {
        { 0, 0, 1, 1 }, { 47, 31, 1, 1 }, { 0, 0, 48, 32 }, { 1, 1, 46, 30 },
        { 3, 5, 7, 9 }, { 41, 21, 7, 11 }, { 0, 31, 48, 1 },
    };

    for (int i = 0; i < ARRAY_SIZE(win); i++) {
        Channel ch = { 0x028003fd, 0x7f803622,
                       win[i][0], win[i][1], win[i][2], win[i][3] };

        run_job(qts, out, 1 + i, &ch, 1);
    }
}

/* The byte order does not matter, the type only for the window's width */
static void jobs_form(QTestState *qts, GByteArray *out)
{
    for (unsigned i = 0; i < 24; i++) {
        Channel ch = { 0x028007fd | (i < 16 ? i << 14 : (i - 16) << 11),
                       0x9036c8e1, 5, 3, 17, 9 };

        run_job(qts, out, 1 + i, &ch, 1);
    }
}

/* Four covers in one job, each over the ones before it */
static void jobs_overlap(QTestState *qts, GByteArray *out)
{
    static const Channel ch[] = {
        { 0x028007fd, 0xff425af0, 0, 0, 20, 20 },
        { 0x02800405, 0x80803622, 10, 7, 21, 13 },
        { 0x02800645, 0xc819f06e, 3, 15, 30, 9 },
        { 0x0280019d, 0x33db8080, 25, 1, 23, 31 },
    };

    run_job(qts, out, 1, ch, ARRAY_SIZE(ch));
}

/* PARA bits 22:19, covers then pictures, plain then premultiplied */
static void jobs_modes(QTestState *qts, GByteArray *out)
{
    for (unsigned i = 0; i < 64; i++) {
        unsigned mode = i & 15, prem = i >> 4 & 1, mask = i < 32;
        Channel ch = { 0x020347fd | prem << 18 | mode << 19 | mask << 23,
                       0x9036c8e1, 5, 3, 17, 9, mask ? 0 : 0x1000 + mode };

        run_job(qts, out, 1 + i, &ch, 1);
    }
}

/* A picture with PARA bits 1 and 2 both set: the alphas are multiplied */
static void jobs_both(QTestState *qts, GByteArray *out)
{
    static const Channel ch[] = {
        { 0x020343ff, 0, 5, 3, 17, 9, 0x207f },
        { 0x020347ff, 0, 5, 3, 17, 9, 0x20ff },
    };

    run_job(qts, out, 1, &ch[0], 1);
    run_job(qts, out, 2, &ch[1], 1);
}

/* Pictures of any width, rows packed: ARGB, 16-bit, NV12 and NV21 */
static void jobs_rows(QTestState *qts, GByteArray *out)
{
    static const uint32_t para[] = {
        0x020347f9, 0x020367f9, 0x00001603, 0x00001e03,
    };

    for (unsigned i = 0; i < 96; i++) {
        Channel ch = { para[i / 24], 0, 6, 4, i % 24 + 1, 7, 0x3000 + i };

        run_job(qts, out, 1 + i, &ch, 1);
    }
}

typedef struct {
    const char *name;
    void (*jobs)(QTestState *qts, GByteArray *out);
    uint32_t crc;               /* of a T40XP's frames, in order */
} JobSet;

static const JobSet job_sets[] = {
    { "t40-mask-alpha", jobs_alpha, 0xbd9a029f },
    { "t40-mask-shape", jobs_shape, 0x0e170e98 },
    { "t40-mask-form", jobs_form, 0xaa98176d },
    { "t40-mask-overlap", jobs_overlap, 0xa2ef2e49 },
    { "t40-blend-modes", jobs_modes, 0x23889562 },
    { "t40-alpha-both", jobs_both, 0x33b5bb6d },
    { "t40-picture-rows", jobs_rows, 0x44f2c8c7 },
};

static void test_jobs(const void *data)
{
    const JobSet *set = data;
    QTestState *qts = qtest_init("-machine ingenic-t40");
    g_autoptr(GByteArray) out = g_byte_array_new();

    set->jobs(qts, out);
    g_assert_cmphex(crc32_le(out->data, out->len), ==, set->crc);
    qtest_quit(qts);
}

/* A reset through the trigger clears the OSD channels' registers */
static void test_reset(void)
{
    static const uint32_t regs[] = {
        IPU_OSD_Y_ADDR + 0x10, IPU_OSD_Y_STRIDE + 0x30, IPU_OSD_UV_ADDR + 0x20,
        IPU_OSD_GS + 4, IPU_OSD_POS + 8, IPU_OSD_PARA + 12, IPU_OSD_BAK + 4,
        IPU_CSC(0) + 0x18, IPU_CSC(5) + 0x48,
    };
    QTestState *qts = qtest_init("-machine ingenic-t40");

    for (int i = 0; i < ARRAY_SIZE(regs); i++) {
        w32(qts, regs[i], 0x00130474);
        g_assert_cmphex(qtest_readl(qts, IPU + regs[i]), ==, 0x00130474);
    }
    /* a UV address is a word's */
    w32(qts, IPU_OSD_UV_ADDR, 0x0100000f);
    g_assert_cmphex(qtest_readl(qts, IPU + IPU_OSD_UV_ADDR), ==, 0x0100000c);
    w32(qts, IPU_TRIGGER, 8);
    for (int i = 0; i < ARRAY_SIZE(regs); i++) {
        g_assert_cmphex(qtest_readl(qts, IPU + regs[i]), ==, 0);
    }
    qtest_quit(qts);
}

int main(int argc, char **argv)
{
    /* libimp's jobs: opaque, half (T32, T41), T40 with gAlphaEn 0 */
    static const struct {
        const char *name;
        Mask m;
    } masks[] = {
        { "ingenic-ipu/mask", { 0x028007f9, 0xff425af0 } },
        { "ingenic-ipu/mask-t32-half", { 0x02800403, 0x80425af0 } },
        { "ingenic-ipu/mask-t41-half", { 0x028003fd, 0x7f425af0 } },
        { "ingenic-ipu/mask-t41-opaque", { 0x028007fd, 0xff425af0 } },
        { "ingenic-ipu/mask-colour-alpha", { 0x028007fd, 0x80425af0 } },
    };

    g_test_init(&argc, &argv, NULL);

    for (int i = 0; i < ARRAY_SIZE(cases); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-ipu/%s",
                                                cases[i].name);
        qtest_add_data_func(path, &cases[i], test_case);
        if (cases[i].pic == PIC_NV12 || cases[i].pic == PIC_COLOURS) {
            g_autofree char *wide = g_strdup_printf("%s/strides", path);

            qtest_add_data_func(wide, &cases[i], test_strides);
        }
    }
    for (int i = 0; i < ARRAY_SIZE(masks); i++) {
        qtest_add_data_func(masks[i].name, &masks[i].m, test_mask);
    }
    qtest_add_func("ingenic-ipu/mask-bit20", test_mask_hidden);
    for (int i = 0; i < ARRAY_SIZE(job_sets); i++) {
        g_autofree char *path = g_strdup_printf("ingenic-ipu/%s",
                                                job_sets[i].name);
        qtest_add_data_func(path, &job_sets[i], test_jobs);
    }
    qtest_add_func("ingenic-ipu/t40-reset", test_reset);
    return g_test_run();
}
